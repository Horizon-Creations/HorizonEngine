#include "doctest.h"
#include "RvtOffScope.h"
#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <set>
#include <string>
#include <vector>

#include <ContentManager/Assets.h>
#include <ContentManager/ContentManager.h>
#include <MaterialGraph/AutoLandscapeMaterial.h>
#include <Trails/TrailClipmap.h>
#include <MaterialGraph/ProceduralSurfaceFunctions.h>
#include <MaterialGraph/WeatherMaterialFunctions.h>
#include <MaterialGraph/SeasonMaterialFunctions.h>
#include <MaterialGraph/UIEffectMaterials.h>
#include <UIWidget/UIElement.h>               // UIStateEffect, for the state effect material
#include <MaterialGraph/MaterialGraph.h>
// he_materialshader is linked into he_tests in every flavour (the stub answers the
// compiles); only the cross-compile TEST CASES below are gated on HE_TESTS_HAVE_SHADERC.
#include <material/MaterialShaderLibrary.h>
#include <material/MaterialShaderBake.h>
#include <Renderer/IRenderer.h>
#include <HorizonRendering/LightPacking.h>   // FillMaterialWind
#include <Renderer/IRenderer.h>              // IRenderer::SetQualitySettings publishes the quality lane
#include <HorizonRendering/SkyFrameParams.h> // CloudWindVector (the compass it must share)
#include <cmath>

using HE::MaterialGraph;
using HE::MatNodeType;

// Build the demo graph used across tests: lerp(orange, blue, fresnel) → lit output,
// with a time-driven sine on metallic — exercises inputs, math, shading and coercion.
static MaterialGraph makeDemoGraph()
{
	MaterialGraph g;
	const int out  = g.addNode(MatNodeType::Output);
	const int a    = g.addNode(MatNodeType::ConstColor);
	g.findNode(a)->p[0] = 0.95f; g.findNode(a)->p[1] = 0.42f; g.findNode(a)->p[2] = 0.18f;
	const int b    = g.addNode(MatNodeType::ConstColor);
	g.findNode(b)->p[0] = 0.10f; g.findNode(b)->p[1] = 0.35f; g.findNode(b)->p[2] = 0.85f;
	const int fres = g.addNode(MatNodeType::Fresnel);
	const int lerp = g.addNode(MatNodeType::Lerp);
	const int time = g.addNode(MatNodeType::Time);
	const int sine = g.addNode(MatNodeType::Sine);
	CHECK(g.connect(a,    0, lerp, 0));
	CHECK(g.connect(b,    0, lerp, 1));
	CHECK(g.connect(fres, 0, lerp, 2));
	CHECK(g.connect(lerp, 0, out,  0)); // BaseColor
	CHECK(g.connect(time, 0, sine, 0));
	CHECK(g.connect(sine, 0, out,  1)); // Metallic (float)
	return g;
}

TEST_CASE("MaterialGraph codegen emits the expected constructs")
{
	const MaterialGraph g = makeDemoGraph();
	const std::string glsl = HE::generateFragmentGlsl(g);

	CHECK(glsl.find("#version 450") == 0);
	CHECK(glsl.find("heLitP(") != std::string::npos);         // lit output (full-scene-lights variant)
	CHECK(glsl.find("mix(") != std::string::npos);            // Lerp
	CHECK(glsl.find("sin(") != std::string::npos);            // Sine
	CHECK(glsl.find("heLight.sunDir.w") != std::string::npos);// Time
	CHECK(glsl.find("vec2 vUV") != std::string::npos);        // UV varying declared
	CHECK(glsl.find("sampler2D") == std::string::npos);       // no texture node → no sampler

	// Unlit output drops heLit.
	MaterialGraph g2 = makeDemoGraph();
	for (auto& n : g2.nodes) if (n.type == MatNodeType::Output) n.p[0] = 0.0f;
	const std::string unlit = HE::generateFragmentGlsl(g2);
	CHECK(unlit.find("heLit(") == std::string::npos);

	// A texture node pulls in the sampler declaration.
	MaterialGraph g3 = MaterialGraph::makeDefault();
	const int texN = g3.addNode(MatNodeType::TextureSample);
	int outId = 0;
	for (auto& n : g3.nodes) if (n.type == MatNodeType::Output) outId = n.id;
	CHECK(g3.connect(texN, 0, outId, 0));
	const std::string texGlsl = HE::generateFragmentGlsl(g3);
	CHECK(texGlsl.find("uniform sampler2D heTex0") != std::string::npos);
	CHECK(texGlsl.find("texture(heTex0") != std::string::npos);
}

TEST_CASE("MaterialGraph guards: cycles, missing output, output not deletable")
{
	// Cycle: A.add → B.add → A.add again must not recurse forever.
	MaterialGraph g;
	const int out = g.addNode(MatNodeType::Output);
	const int n1  = g.addNode(MatNodeType::Add);
	const int n2  = g.addNode(MatNodeType::Add);
	CHECK(g.connect(n1, 0, n2, 0));
	CHECK(g.connect(n2, 0, n1, 0)); // cycle
	CHECK(g.connect(n2, 0, out, 0));
	const std::string glsl = HE::generateFragmentGlsl(g); // must terminate
	CHECK(glsl.find("void main()") != std::string::npos);

	// No output node → valid magenta error shader.
	MaterialGraph empty;
	const std::string err = HE::generateFragmentGlsl(empty);
	CHECK(err.find("vec4(1.0, 0.0, 1.0, 1.0)") != std::string::npos);

	// The output node cannot be removed; other nodes can (links go with them).
	MaterialGraph g4 = makeDemoGraph();
	const size_t nodesBefore = g4.nodes.size();
	int outId = 0, lerpId = 0;
	for (auto& n : g4.nodes)
	{
		if (n.type == MatNodeType::Output) outId  = n.id;
		if (n.type == MatNodeType::Lerp)   lerpId = n.id;
	}
	g4.removeNode(outId);
	CHECK(g4.nodes.size() == nodesBefore);
	g4.removeNode(lerpId);
	CHECK(g4.nodes.size() == nodesBefore - 1);
	for (const auto& l : g4.links)
	{
		CHECK(l.srcNode != lerpId);
		CHECK(l.dstNode != lerpId);
	}
}

TEST_CASE("MaterialGraph JSON round-trip preserves nodes, params and links")
{
	const MaterialGraph g = makeDemoGraph();
	const std::string json = HE::materialGraphToJson(g);

	MaterialGraph r;
	REQUIRE(HE::materialGraphFromJson(json, r));
	CHECK(r.nodes.size() == g.nodes.size());
	CHECK(r.links.size() == g.links.size());
	CHECK(r.nextId == g.nextId);
	// Codegen over the round-tripped graph is byte-identical — the real invariant.
	CHECK(HE::generateFragmentGlsl(r) == HE::generateFragmentGlsl(g));

	// Garbage / empty input is rejected without touching the output graph.
	MaterialGraph untouched = MaterialGraph::makeDefault();
	const size_t n = untouched.nodes.size();
	CHECK_FALSE(HE::materialGraphFromJson("not json {", untouched));
	CHECK_FALSE(HE::materialGraphFromJson("", untouched));
	CHECK(untouched.nodes.size() == n);
}

TEST_CASE("MaterialGraph v2 nodes: noise helpers, view-dir fresnel, named params")
{
	// Noise/FBM pull in the helper functions exactly once; Panner uses the time uniform.
	MaterialGraph g;
	const int out    = g.addNode(MatNodeType::Output);
	const int uv     = g.addNode(MatNodeType::UV);
	const int pan    = g.addNode(MatNodeType::Panner);
	const int fbm    = g.addNode(MatNodeType::Fbm);
	const int noise  = g.addNode(MatNodeType::ValueNoise);
	const int lerp   = g.addNode(MatNodeType::Lerp);
	const int colA   = g.addNode(MatNodeType::ParamColor);
	g.findNode(colA)->s = "GrassTint";
	CHECK(g.connect(uv,   0, pan,   0));
	CHECK(g.connect(pan,  0, fbm,   0));
	CHECK(g.connect(uv,   0, noise, 0));
	CHECK(g.connect(colA, 0, lerp,  0));
	CHECK(g.connect(fbm,  0, lerp,  2));
	CHECK(g.connect(lerp, 0, out,   0));
	const std::string glsl = HE::generateFragmentGlsl(g);
	CHECK(glsl.find("heValueNoise(") != std::string::npos);
	CHECK(glsl.find("heFbm(") != std::string::npos);
	// helper definitions appear exactly once
	size_t first = glsl.find("float heValueNoise(vec2 p)");
	REQUIRE(first != std::string::npos);
	CHECK(glsl.find("float heValueNoise(vec2 p)", first + 1) == std::string::npos);
	CHECK(glsl.find("param: GrassTint") != std::string::npos);
	CHECK(glsl.find("vWorldPos") != std::string::npos); // varying declared in the header

	// Fresnel + ViewDir use the real camera position, not a fixed axis.
	MaterialGraph g2 = MaterialGraph::makeDefault();
	int out2 = 0;
	for (auto& n : g2.nodes) if (n.type == MatNodeType::Output) out2 = n.id;
	const int fres = g2.addNode(MatNodeType::Fresnel);
	CHECK(g2.connect(fres, 0, out2, 1));
	const std::string fresGlsl = HE::generateFragmentGlsl(g2);
	CHECK(fresGlsl.find("heLight.camPos.xyz - vWorldPos") != std::string::npos);

	// Param name survives the JSON round-trip.
	MaterialGraph r;
	REQUIRE(HE::materialGraphFromJson(HE::materialGraphToJson(g), r));
	bool foundName = false;
	for (const auto& n : r.nodes)
		if (n.type == MatNodeType::ParamColor && n.s == "GrassTint") foundName = true;
	CHECK(foundName);
	CHECK(HE::generateFragmentGlsl(r) == glsl);
}

TEST_CASE("MaterialGraph v3: RGBA output, split/combine masks, param slots")
{
	// Opacity flows into oColor.a; texture alpha is a separate pin; split/combine round-trip.
	// Since blend modes (v9), the Opacity pin only feeds alpha in TRANSLUCENT mode.
	MaterialGraph g;
	const int out   = g.addNode(MatNodeType::Output);
	g.findNode(out)->p[1] = 2.0f; // Translucent
	const int tex   = g.addNode(MatNodeType::TextureSample);
	const int comb  = g.addNode(MatNodeType::CombineRGBA);
	const int split = g.addNode(MatNodeType::SplitRGBA);
	const int pf    = g.addNode(MatNodeType::ParamFloat);
	g.findNode(pf)->s = "Glow";
	const int pc    = g.addNode(MatNodeType::ParamColor);
	g.findNode(pc)->s = "Tint";
	CHECK(g.connect(tex,   0, comb,  0)); // RGB (coerced vec3→float .x)
	CHECK(g.connect(tex,   1, comb,  3)); // texture ALPHA pin → A
	CHECK(g.connect(comb,  0, split, 0)); // vec4 → split
	CHECK(g.connect(split, 3, out,   4)); // A → Opacity
	CHECK(g.connect(pc,    0, out,   0)); // param color → BaseColor
	CHECK(g.connect(pf,    0, out,   1)); // param float → Metallic

	const HE::MatShaderGen gen = HE::generateFragment(g);
	CHECK(gen.glsl.find(".w") != std::string::npos);                       // alpha access
	CHECK(gen.glsl.find("uniform HeParams") != std::string::npos);         // params UBO emitted
	CHECK(gen.glsl.find("heParams.v[") != std::string::npos);
	REQUIRE(gen.params.size() == 2);
	// Slot order is emission order; both named params present with their values.
	bool hasTint = false, hasGlow = false;
	for (const auto& sl : gen.params)
	{
		if (sl.name == "Tint") { hasTint = true; CHECK(sl.isColor); }
		if (sl.name == "Glow") { hasGlow = true; CHECK_FALSE(sl.isColor); }
	}
	CHECK(hasTint); CHECK(hasGlow);

	// No params → no UBO block.
	CHECK(HE::generateFragmentGlsl(MaterialGraph::makeDefault()).find("HeParams")
	      == std::string::npos);
}

TEST_CASE("MaterialGraph v3: material functions inline (and recursion is guarded)")
{
	// Function: doubles its input. Interface = FnInput → FnOutput.
	MaterialGraph fn;
	const int fin  = fn.addNode(MatNodeType::FnInput);
	fn.findNode(fin)->s = "X";
	const int two  = fn.addNode(MatNodeType::ConstFloat);
	fn.findNode(two)->p[0] = 2.0f;
	const int mul  = fn.addNode(MatNodeType::Multiply);
	const int fout = fn.addNode(MatNodeType::FnOutput);
	fn.findNode(fout)->s = "Doubled";
	CHECK(fn.connect(fin, 0, mul, 0));
	CHECK(fn.connect(two, 0, mul, 1));
	CHECK(fn.connect(mul, 0, fout, 0));

	// Interface extraction drives the call node's pins.
	std::vector<HE::MatPinDesc> ins, outs;
	HE::matFunctionPins(fn, ins, outs);
	REQUIRE(ins.size() == 1);  CHECK(std::string(ins[0].name) == "X");
	REQUIRE(outs.size() == 1); CHECK(std::string(outs[0].name) == "Doubled");

	// Material calls the function with a constant.
	MaterialGraph g;
	const int out  = g.addNode(MatNodeType::Output);
	const int c    = g.addNode(MatNodeType::ConstColor);
	const int call = g.addNode(MatNodeType::FunctionCall);
	g.findNode(call)->s = "Fns/Double.hasset";
	CHECK(g.connect(c,    0, call, 0));
	CHECK(g.connect(call, 0, out,  0));

	HE::MatFunctionLoader loader = [&](const std::string& path) -> const MaterialGraph*
	{ return path == "Fns/Double.hasset" ? &fn : nullptr; };
	const std::string glsl = HE::generateFragment(g, loader).glsl;
	CHECK(glsl.find("* ") != std::string::npos);           // the multiply was inlined
	CHECK(glsl.find("2.000000") != std::string::npos);     // with the function's constant
	CHECK(glsl.find("missing function") == std::string::npos);

	// Missing loader → magenta placeholder, still valid GLSL.
	const std::string noLoader = HE::generateFragment(g, {}).glsl;
	CHECK(noLoader.find("missing function") != std::string::npos);

	// Self-recursive function → guarded (magenta), terminates.
	MaterialGraph rec;
	const int rIn   = rec.addNode(MatNodeType::FnInput);
	const int rCall = rec.addNode(MatNodeType::FunctionCall);
	rec.findNode(rCall)->s = "Fns/Rec.hasset";
	const int rOut  = rec.addNode(MatNodeType::FnOutput);
	CHECK(rec.connect(rIn,   0, rCall, 0));
	CHECK(rec.connect(rCall, 0, rOut,  0));
	MaterialGraph g2;
	const int out2  = g2.addNode(MatNodeType::Output);
	const int call2 = g2.addNode(MatNodeType::FunctionCall);
	g2.findNode(call2)->s = "Fns/Rec.hasset";
	CHECK(g2.connect(call2, 0, out2, 0));
	HE::MatFunctionLoader recLoader = [&](const std::string& path) -> const MaterialGraph*
	{ return path == "Fns/Rec.hasset" ? &rec : nullptr; };
	const std::string recGlsl = HE::generateFragment(g2, recLoader).glsl; // must terminate
	CHECK(recGlsl.find("recursive") != std::string::npos);
}

TEST_CASE("MaterialGraph v4: extra inputs + project-texture slots")
{
	// New input nodes emit the expected expressions.
	MaterialGraph g;
	const int out = g.addNode(MatNodeType::Output);
	const int cd  = g.addNode(MatNodeType::CameraDistance);
	const int sp  = g.addNode(MatNodeType::ScreenPos);
	const int cp  = g.addNode(MatNodeType::CameraPos);
	const int v4  = g.addNode(MatNodeType::ConstVec4);
	g.findNode(v4)->p[3] = 0.5f;
	CHECK(g.connect(cp, 0, out, 0)); // BaseColor = camera pos
	CHECK(g.connect(cd, 0, out, 1)); // Metallic = distance
	CHECK(g.connect(sp, 0, out, HE::kMatOutputEmissivePin)); // Emissive from screen pos (coerced)
	CHECK(g.connect(v4, 0, out, HE::kMatOutputOpacityPin)); // Opacity from vec4.x
	const std::string glsl = HE::generateFragmentGlsl(g);
	CHECK(glsl.find("length(heLight.camPos.xyz - vWorldPos)") != std::string::npos);
	CHECK(glsl.find("gl_FragCoord.xy") != std::string::npos);
	CHECK(glsl.find("heLight.camPos.xyz") != std::string::npos);

	// Texture Sample nodes: empty path → legacy heTex0; distinct picked paths get
	// their own slots heTexP0/heTexP1; a repeated path shares a slot.
	MaterialGraph t;
	const int tout  = t.addNode(MatNodeType::Output);
	const int def   = t.addNode(MatNodeType::TextureSample);           // no path → heTex0
	const int a     = t.addNode(MatNodeType::TextureSample);
	t.findNode(a)->s = "Tex/grass.hasset";
	const int b     = t.addNode(MatNodeType::TextureSample);
	t.findNode(b)->s = "Tex/rock.hasset";
	const int b2    = t.addNode(MatNodeType::TextureSample);
	t.findNode(b2)->s = "Tex/rock.hasset";                            // same as b → shares slot
	const int comb  = t.addNode(MatNodeType::Add);
	CHECK(t.connect(def, 0, comb, 0));
	CHECK(t.connect(a,   0, comb, 1));
	CHECK(t.connect(comb,0, tout, 0));
	CHECK(t.connect(b,   0, tout, HE::kMatOutputEmissivePin));
	CHECK(t.connect(b2,  0, tout, HE::kMatOutputEmissivePin)); // replaces link but references rock again
	const HE::MatShaderGen gen = HE::generateFragment(t);
	REQUIRE(gen.textures.size() == 2);          // grass, rock (dedup)
	CHECK(gen.textures[0] == "Tex/grass.hasset");
	CHECK(gen.textures[1] == "Tex/rock.hasset");
	CHECK(gen.glsl.find("uniform sampler2D heTex0")   != std::string::npos); // legacy default used
	CHECK(gen.glsl.find("uniform sampler2D heTexP0")  != std::string::npos);
	CHECK(gen.glsl.find("uniform sampler2D heTexP1")  != std::string::npos);
	CHECK(gen.glsl.find("binding = 4)")               != std::string::npos); // first project tex
}

TEST_CASE("MaterialGraph v5: logic nodes, If, and new parameter types")
{
	// If(Cond, orange, blue) driven by Greater(param 'K' > 0.5) → BaseColor.
	MaterialGraph g;
	const int out   = g.addNode(MatNodeType::Output);
	const int k     = g.addNode(MatNodeType::ParamFloat);
	g.findNode(k)->s = "K"; g.findNode(k)->p[0] = 0.8f;
	const int half  = g.addNode(MatNodeType::ConstFloat);
	g.findNode(half)->p[0] = 0.5f;
	const int gt    = g.addNode(MatNodeType::Greater);
	const int orange= g.addNode(MatNodeType::ConstColor);
	g.findNode(orange)->p[0] = 0.9f;
	const int blue  = g.addNode(MatNodeType::ConstColor);
	g.findNode(blue)->p[2] = 0.9f;
	const int iff   = g.addNode(MatNodeType::If);
	CHECK(g.connect(k,     0, gt,  0));
	CHECK(g.connect(half,  0, gt,  1));
	CHECK(g.connect(gt,    0, iff, 0));  // Cond
	CHECK(g.connect(orange,0, iff, 1));  // True
	CHECK(g.connect(blue,  0, iff, 2));  // False
	CHECK(g.connect(iff,   0, out, 0));  // BaseColor
	const std::string glsl = HE::generateFragmentGlsl(g);
	CHECK(glsl.find(" > ") != std::string::npos);          // Greater
	CHECK(glsl.find("mix(") != std::string::npos);         // If via mix+step
	CHECK(glsl.find("step(0.5,") != std::string::npos);    // If condition threshold

	// And/Or/Not compile to boolean float expressions.
	MaterialGraph b;
	const int bout = b.addNode(MatNodeType::Output);
	const int p1   = b.addNode(MatNodeType::ConstBool);
	const int p2   = b.addNode(MatNodeType::ConstBool); b.findNode(p2)->p[0] = 0.0f;
	const int andN = b.addNode(MatNodeType::And);
	const int notN = b.addNode(MatNodeType::Not);
	CHECK(b.connect(p1, 0, andN, 0));
	CHECK(b.connect(p2, 0, andN, 1));
	CHECK(b.connect(andN, 0, notN, 0));
	CHECK(b.connect(notN, 0, bout, 1)); // Metallic
	const std::string bglsl = HE::generateFragmentGlsl(b);
	CHECK(bglsl.find("&&") != std::string::npos);          // And
	CHECK(bglsl.find("<= 0.5") != std::string::npos);      // Not

	// New parameter types get HeParams slots with the right component layout.
	MaterialGraph p;
	const int pout = p.addNode(MatNodeType::Output);
	const int pv2  = p.addNode(MatNodeType::ParamVec2);
	p.findNode(pv2)->s = "Tiling"; p.findNode(pv2)->p[0] = 4.0f; p.findNode(pv2)->p[1] = 2.0f;
	const int pv4  = p.addNode(MatNodeType::ParamVec4);
	p.findNode(pv4)->s = "Tint"; p.findNode(pv4)->p[0] = 0.3f; p.findNode(pv4)->p[3] = 1.0f;
	const int pb   = p.addNode(MatNodeType::ParamBool);
	p.findNode(pb)->s = "Toggle"; p.findNode(pb)->p[0] = 1.0f;
	CHECK(p.connect(pv4, 0, pout, 0));  // BaseColor from vec4 (coerced)
	CHECK(p.connect(pb,  0, pout, 1));  // Metallic from bool
	CHECK(p.connect(pv2, 0, pout, HE::kMatOutputEmissivePin));  // Emissive from vec2 (coerced)
	const HE::MatShaderGen gen = HE::generateFragment(p);
	REQUIRE(gen.params.size() == 3);
	// Slots in first-emit order; check names + component values survive.
	bool sawTiling = false, sawTint = false, sawToggle = false;
	for (const auto& sl : gen.params)
	{
		if (sl.name == "Tiling") { sawTiling = true; CHECK(sl.kind == HE::MatParamKind::Vec2);
			CHECK(sl.value[0] == doctest::Approx(4.0f)); CHECK(sl.value[1] == doctest::Approx(2.0f)); }
		if (sl.name == "Tint")   { sawTint = true; CHECK(sl.kind == HE::MatParamKind::Vec4);
			CHECK(sl.value[0] == doctest::Approx(0.3f)); CHECK(sl.value[3] == doctest::Approx(1.0f)); }
		if (sl.name == "Toggle") { sawToggle = true; CHECK(sl.kind == HE::MatParamKind::Bool);
			CHECK(sl.value[0] == doctest::Approx(1.0f)); }
	}
	CHECK(sawTiling); CHECK(sawTint); CHECK(sawToggle);
	CHECK(gen.glsl.find("step(0.5, heParams") != std::string::npos); // ParamBool threshold
}

TEST_CASE("Every node type has a registry entry and its emit matches its pins")
{
	// The registry (pins) drives both the editor UI and codegen; a type missing from
	// it, or an emit case reading a pin the registry doesn't declare, is a bug.
	// QualityLevel is the LAST enum value today; a node added after it
	// must move this bound, or it silently drops out of the loop (which is how
	// v10/v11 — and the v13 array nodes — went unchecked for a while).
	for (int t = 0; t <= (int)MatNodeType::QualityLevel; ++t)
	{
		const auto type = static_cast<MatNodeType>(t);
		const HE::MatNodeDesc& d = HE::matNodeDesc(type);
		CHECK_MESSAGE(d.type == type, "registry entry missing/mismatched for node ", t);
		// matNodeDescByName must round-trip the display name back to the same type.
		const HE::MatNodeDesc* byName = HE::matNodeDescByName(d.name);
		REQUIRE(byName != nullptr);
		CHECK(byName->type == type);
	}
}

TEST_CASE("Unconnected noise UV falls back to the mesh UV (vUV), not vec2(0)")
{
	// Regression: a Noise/FBM/Checker node with nothing wired to its UV pin used to
	// default to vec2(0), producing a CONSTANT value that just darkened everything.
	// It must now sample vUV so the pattern actually varies across the surface.
	struct Case { MatNodeType type; const char* expect; };
	for (Case cs : { Case{ MatNodeType::ValueNoise, "heValueNoise(vUV" },
	                 Case{ MatNodeType::Fbm,        "heFbm(vUV" },
	                 Case{ MatNodeType::Checker,    "floor(vUV" } })
	{
		MaterialGraph g;
		const int out = g.addNode(MatNodeType::Output);
		const int n   = g.addNode(cs.type);
		CHECK(g.connect(n, 0, out, 0));
		const std::string glsl = HE::generateFragment(g).glsl;
		// The noise samples the mesh UV directly — no vec2(0) constant fed into it.
		CHECK_MESSAGE(glsl.find(cs.expect) != std::string::npos,
		              "expected '", cs.expect, "' in:\n", glsl);
	}
}

TEST_CASE("Noise Texture node emits 3D world-space fbm as a vec3 (mesh-independent, drop-in)")
{
	MaterialGraph g;
	const int out = g.addNode(MatNodeType::Output);
	const int tex = g.addNode(MatNodeType::NoiseTexture); // default Scale = 6
	const int col = g.addNode(MatNodeType::ConstColor);
	const int mul = g.addNode(MatNodeType::Multiply);
	CHECK(g.connect(col, 0, mul, 0));
	CHECK(g.connect(tex, 0, mul, 1));                          // colour * noise → mottling
	CHECK(g.connect(mul, 0, out, 0));
	const std::string glsl = HE::generateFragment(g).glsl;
	// World-space 3D noise so it varies on ANY mesh (a UV-less cube has vUV=0 everywhere,
	// which would collapse UV noise to a single value → flat/black).
	// ... of the ABSOLUTE position (plus the floating origin), so the mottling stays on the mesh when the origin is rebased.
	CHECK(glsl.find("heFbm3((vWorldPos + heLight.worldOrigin.xyz)") != std::string::npos);
	CHECK(glsl.find("float heValueNoise3(vec3") != std::string::npos); // 3D helper injected
	CHECK(glsl.find("vec3(") != std::string::npos);           // grayscale RGB for a clean multiply
	CHECK(glsl.find("6.0") != std::string::npos);             // default Scale baked in
}

TEST_CASE("Reroute passes its input through unchanged (colour survives the dot)")
{
	MaterialGraph g;
	const int out = g.addNode(MatNodeType::Output);
	const int col = g.addNode(MatNodeType::ConstColor);
	g.findNode(col)->p[0] = 0.9f; g.findNode(col)->p[1] = 0.1f; g.findNode(col)->p[2] = 0.2f;
	const int rr  = g.addNode(MatNodeType::Reroute);
	CHECK(g.connect(col, 0, rr, 0));
	CHECK(g.connect(rr, 0, out, 0));
	const std::string glsl = HE::generateFragment(g).glsl;
	// The colour literal must reach the output THROUGH the reroute (vec4 round-trip).
	CHECK(glsl.find("0.900000") != std::string::npos);
	CHECK(glsl.find("0.100000") != std::string::npos);
}

TEST_CASE("Material function with several NAMED inputs/outputs: pins + inlining by index")
{
	// f(Base, Amount) → Doubled = Base*Amount, Inverted = 1-Base
	MaterialGraph fn;
	const int inA = fn.addNode(MatNodeType::FnInput);
	fn.findNode(inA)->s = "Base";   fn.findNode(inA)->p[0] = 2.0f; // vec3
	const int inB = fn.addNode(MatNodeType::FnInput);
	fn.findNode(inB)->s = "Amount"; fn.findNode(inB)->p[0] = 0.0f; // float
	const int mul = fn.addNode(MatNodeType::Multiply);
	const int inv = fn.addNode(MatNodeType::OneMinus);
	const int o1  = fn.addNode(MatNodeType::FnOutput);
	fn.findNode(o1)->s = "Doubled";  fn.findNode(o1)->p[0] = 2.0f;
	const int o2  = fn.addNode(MatNodeType::FnOutput);
	fn.findNode(o2)->s = "Inverted"; fn.findNode(o2)->p[0] = 2.0f;
	CHECK(fn.connect(inA, 0, mul, 0));
	CHECK(fn.connect(inB, 0, mul, 1));
	CHECK(fn.connect(mul, 0, o1, 0));
	CHECK(fn.connect(inA, 0, inv, 0));
	CHECK(fn.connect(inv, 0, o2, 0));

	// The call node's pins carry the GIVEN names, in id order.
	std::vector<HE::MatPinDesc> ins, outs;
	HE::matFunctionPins(fn, ins, outs);
	REQUIRE(ins.size() == 2);
	REQUIRE(outs.size() == 2);
	CHECK(std::string(ins[0].name)  == "Base");
	CHECK(std::string(ins[1].name)  == "Amount");
	CHECK(std::string(outs[0].name) == "Doubled");
	CHECK(std::string(outs[1].name) == "Inverted");

	// Material: two distinct constants into the call; BOTH outputs consumed.
	MaterialGraph g;
	const int out  = g.addNode(MatNodeType::Output);
	const int col  = g.addNode(MatNodeType::ConstColor);
	g.findNode(col)->p[0] = 0.7f; g.findNode(col)->p[1] = 0.3f; g.findNode(col)->p[2] = 0.1f;
	const int amt  = g.addNode(MatNodeType::ConstFloat);
	g.findNode(amt)->p[0] = 0.25f;
	const int call = g.addNode(MatNodeType::FunctionCall);
	g.findNode(call)->s = "fns/multi.hasset";
	CHECK(g.connect(col,  0, call, 0)); // Base
	CHECK(g.connect(amt,  0, call, 1)); // Amount
	CHECK(g.connect(call, 0, out, 0));  // Doubled  → BaseColor
	CHECK(g.connect(call, 1, out, 1));  // Inverted → Metallic

	HE::MatFunctionLoader loader = [&](const std::string& path) -> const MaterialGraph*
	{ return path == "fns/multi.hasset" ? &fn : nullptr; };
	const std::string glsl = HE::generateFragment(g, loader).glsl;
	// Both input values land in the inlined body, and the inputs resolve BY INDEX:
	// Base gets the colour, Amount the scalar.
	CHECK(glsl.find("0.700000") != std::string::npos);
	CHECK(glsl.find("0.250000") != std::string::npos);
	// Both outputs produce distinct expressions (the OneMinus branch is inlined too).
	CHECK(glsl.find("vec3(1.0) - ") != std::string::npos);
}

TEST_CASE("Static Switch: untaken branch is CULLED; override map flips the permutation")
{
	// switch(True = red const, False = blue const) → BaseColor
	MaterialGraph g;
	const int out = g.addNode(MatNodeType::Output);
	const int sw  = g.addNode(MatNodeType::StaticSwitch); // default ON
	g.findNode(sw)->s = "UseRed";
	const int red = g.addNode(MatNodeType::ConstColor);
	g.findNode(red)->p[0] = 0.91f; g.findNode(red)->p[1] = 0.0f; g.findNode(red)->p[2] = 0.0f;
	const int blu = g.addNode(MatNodeType::ConstColor);
	g.findNode(blu)->p[0] = 0.0f; g.findNode(blu)->p[1] = 0.0f; g.findNode(blu)->p[2] = 0.87f;
	CHECK(g.connect(red, 0, sw, 0));
	CHECK(g.connect(blu, 0, sw, 1));
	CHECK(g.connect(sw,  0, out, 0));

	// Default (on): ONLY the red branch is in the shader — blue is culled entirely.
	const HE::MatShaderGen onGen = HE::generateFragment(g);
	CHECK(onGen.glsl.find("0.910000") != std::string::npos);
	CHECK(onGen.glsl.find("0.870000") == std::string::npos);
	REQUIRE(onGen.switches.size() == 1);
	CHECK(onGen.switches[0].first  == "UseRed");
	CHECK(onGen.switches[0].second == true);

	// Override map → the OTHER permutation, with a different source (its own hash).
	std::map<std::string, bool> ov{ { "UseRed", false } };
	const HE::MatShaderGen offGen = HE::generateFragment(g, {}, &ov);
	CHECK(offGen.glsl.find("0.870000") != std::string::npos);
	CHECK(offGen.glsl.find("0.910000") == std::string::npos);
	CHECK(offGen.switches[0].second == false);
	CHECK(onGen.glsl != offGen.glsl);
}

TEST_CASE("Param metadata (range/group/tooltip) flows into slots and survives JSON")
{
	MaterialGraph g;
	const int out = g.addNode(MatNodeType::Output);
	const int pf  = g.addNode(MatNodeType::ParamFloat);
	HE::MatGraphNode* n = g.findNode(pf);
	n->s = "Roughness"; n->p[0] = 0.4f;
	n->p[1] = 0.0f; n->p[2] = 1.0f;         // slider range
	n->group = "Surface"; n->tooltip = "0 = mirror, 1 = chalk";
	CHECK(g.connect(pf, 0, out, HE::kMatOutputRoughnessPin));

	const HE::MatShaderGen gen = HE::generateFragment(g);
	REQUIRE(gen.params.size() == 1);
	CHECK(gen.params[0].minV == doctest::Approx(0.0f));
	CHECK(gen.params[0].maxV == doctest::Approx(1.0f));
	CHECK(gen.params[0].group   == "Surface");
	CHECK(gen.params[0].tooltip == "0 = mirror, 1 = chalk");

	MaterialGraph r;
	REQUIRE(HE::materialGraphFromJson(HE::materialGraphToJson(g), r));
	bool found = false;
	for (const auto& rn : r.nodes)
		if (rn.type == MatNodeType::ParamFloat)
		{ found = rn.group == "Surface" && rn.tooltip == "0 = mirror, 1 = chalk"; break; }
	CHECK(found);
}

TEST_CASE("Blend modes: opaque forces alpha 1, masked discards, translucent feeds alpha")
{
	auto makeG = [](float mode) {
		MaterialGraph g;
		const int out = g.addNode(MatNodeType::Output);
		g.findNode(out)->p[1] = mode;
		g.findNode(out)->p[2] = 0.33f; // mask cutoff
		const int a = g.addNode(MatNodeType::ConstFloat);
		g.findNode(a)->p[0] = 0.42f;
		g.connect(a, 0, out, HE::kMatOutputOpacityPin);
		return g;
	};
	const std::string opq = HE::generateFragment(makeG(0.0f)).glsl;
	CHECK(opq.find("discard") == std::string::npos);
	CHECK(opq.find(", 1.0);") != std::string::npos);      // alpha forced solid
	CHECK(opq.find("0.420000") == std::string::npos);     // pin 4 ignored → subtree culled

	const HE::MatShaderGen msk = HE::generateFragment(makeG(1.0f));
	CHECK(msk.glsl.find("discard") != std::string::npos);
	CHECK(msk.glsl.find("< 0.330000") != std::string::npos); // authored cutoff
	CHECK(msk.blendMode == 1);
	// The shadow map's fragment: the mask and nothing behind it.
	const std::string cut = HE::MaterialShaderLibrary::maskedDepthFragment(msk.glslGBuffer);
	CHECK(cut.find("< 0.330000) discard;") != std::string::npos);
	CHECK(cut.find("oGB") == std::string::npos);
	CHECK(cut.find(" out ") == std::string::npos);
	CHECK(cut.size() < msk.glslGBuffer.size());
	CHECK(HE::MaterialShaderLibrary::maskedDepthFragment(HE::generateFragment(makeG(0.0f)).glslGBuffer).empty());
	HE::MaterialShaderLibrary lib;
	const auto& depth = lib.fragment(0x3A5C, cut, HE::MaterialShaderLibrary::Backend::HLSL);
	CHECK_MESSAGE(depth.ok, depth.log);
	CHECK(depth.source.find("discard") != std::string::npos);
	// The camera's pre-passes: the same mask with the pass's own outputs behind it, on every backend.
	{
		using MSL = HE::MaterialShaderLibrary;
		using P = MSL::MaskedPass;
		const std::pair<P, int> passes[] = { { P::GiGBuffer, 2 }, { P::GiGBufferMat, 3 }, { P::ViewPos, 1 }, { P::ReflPrepass, 3 } };
		for (const auto& [pass, targets] : passes)
		{
			CAPTURE(static_cast<int>(pass));
			const std::string f = MSL::maskedDepthFragment(msk.glslGBuffer, pass);
			const bool halfRes = pass == P::GiGBuffer || pass == P::GiGBufferMat;   // thin blades stay in: half the cutoff
			const size_t mask = f.find(halfRes ? "< 0.330000 * 0.5) discard;" : "< 0.330000) discard;");
			REQUIRE(mask != std::string::npos);
			CHECK(f.find("oGB") == std::string::npos);
			int outs = 0;
			for (size_t at = 0; (at = f.find(") out ", at)) != std::string::npos; ++at) ++outs;
			CHECK(outs == targets);
			CHECK(f.rfind(" = vec4(") > mask);   // nothing is written in front of the mask
			// The GI passes: the normal the material shades with, not the triangle's (a card lit from above must not go black with its plane).
			const size_t heN = f.find("vec3 heN = ", mask);
			CHECK((heN != std::string::npos) == halfRes);
			if (halfRes) CHECK(f.find("oNorm = vec4(normalize(heN)", heN) != std::string::npos);
			CHECK(MSL::maskedDepthFragment(HE::generateFragment(makeG(0.0f)).glslGBuffer, pass).empty());
			for (const auto b : { MSL::Backend::HLSL, MSL::Backend::Metal, MSL::Backend::GLSL410, MSL::Backend::SpirV })
			{
				CAPTURE(static_cast<int>(b));
				const auto& c = lib.fragment(std::hash<std::string>{}(f), f, b);
				CHECK_MESSAGE(c.ok, c.log);
				if (b == MSL::Backend::Metal)   // the U block where EncodeMaskedDepth puts it
					CHECK(c.source.find("[[buffer(" + std::to_string(MSL::kMetalMaskedUBufferIndex) + ")]]") != std::string::npos);
			}
		}
	}
	// Only a Masked material goes this way, and each pass has a pipeline key of its own.
	{
		ContentManager cm;
		MaterialAsset ma; ma.type = HE::AssetType::Material; ma.name = "m";
		ma.customShaderFragGlsl = msk.glsl; ma.customShaderGBufGlsl = msk.glslGBuffer; ma.blendMode = 1;
		const HE::UUID masked = cm.registerMaterial(ma);
		ma.name = "o"; ma.blendMode = 0;
		const HE::UUID opaque = cm.registerMaterial(ma);
		std::set<uint64_t> keys;
		for (size_t p = 1; p < HE::MaterialShaderLibrary::kMaskedPassCount; ++p)
		{
			uint64_t hash = 0; std::string frag, vert;
			CHECK(lib.resolveMaskedDepthShaders(cm, masked, hash, frag, vert, static_cast<HE::MaterialShaderLibrary::MaskedPass>(p)));
			keys.insert(hash);
			frag.clear();
			CHECK_FALSE(lib.resolveMaskedDepthShaders(cm, opaque, hash, frag, vert, static_cast<HE::MaterialShaderLibrary::MaskedPass>(p)));
			CHECK(frag.empty());   // refused before its text was copied
		}
		CHECK(keys.size() == HE::MaterialShaderLibrary::kMaskedPassCount - 1);
	}

	const HE::MatShaderGen trn = HE::generateFragment(makeG(2.0f));
	CHECK(trn.glsl.find("discard") == std::string::npos);
	CHECK(trn.glsl.find("0.420000") != std::string::npos);   // opacity reaches alpha
	CHECK(trn.blendMode == 2);
}

TEST_CASE("Normal pin replaces vNormal in heLit; Normal Map emits the perturb helper")
{
	// Unconnected → the interpolated vertex normal, of the side that is seen.
	MaterialGraph g0 = MaterialGraph::makeDefault();
	CHECK(HE::generateFragmentGlsl(g0).find("vec3 heN = heFaced(normalize(vNormal), heBack);")
	      != std::string::npos);

	// Normal Map → hePerturbNormal + screen-space TBN helper, fed into heLit via heN.
	MaterialGraph g;
	const int out = g.addNode(MatNodeType::Output);
	const int nm  = g.addNode(MatNodeType::NormalMapSample);
	CHECK(g.connect(nm, 0, out, HE::kMatOutputNormalPin)); // Normal pin
	const std::string glsl = HE::generateFragment(g).glsl;
	CHECK(glsl.find("vec3 hePerturbNormal(") != std::string::npos);
	CHECK(glsl.find("dFdx(") != std::string::npos);
	CHECK(glsl.find("heLitP(") != std::string::npos);
	CHECK(glsl.find("heN") != std::string::npos);
	CHECK(glsl.find("normalize(vNormal);") == std::string::npos); // replaced by the map
}

TEST_CASE("A back face is lit with its normal turned to the viewer, unless the graph's normal is not the mesh's")
{
	using T = MatNodeType;
	// Is heN turned in the graph whose Normal pin `wire` connects? `wire` returns the node (0 = leave the pin open).
	const auto turned = [](auto&& wire, float blend = 0.0f, float domain = 0.0f, const HE::MatFunctionLoader& loader = {}) {
		MaterialGraph g;
		const int out = g.addNode(T::Output);
		g.findNode(out)->p[1] = blend; g.findNode(out)->p[3] = domain;
		if (const int n = wire(g)) CHECK(g.connect(n, 0, out, HE::kMatOutputNormalPin));
		const std::string glsl = HE::generateFragment(g, loader).glsl;
		const bool is = glsl.find("vec3 heN = heFaced(") != std::string::npos;
		CHECK((glsl.find("bool heBack = ") != std::string::npos) == is);
		CHECK((glsl.find("vec3 heFaced(") != std::string::npos) == is);
		return is;
	};
	const auto workaround = [](MaterialGraph& g) {   // the normal map times the sign of dot(Normal WS, View Direction)
		const int dot = g.addNode(T::DotProduct), mul = g.addNode(T::Multiply);
		g.connect(g.addNode(T::NormalWS), 0, dot, 0); g.connect(g.addNode(T::ViewDir), 0, dot, 1);
		g.connect(g.addNode(T::NormalMapSample), 0, mul, 0); g.connect(dot, 0, mul, 1);
		return mul;
	};
	CHECK(turned([](MaterialGraph&) { return 0; }));
	CHECK(turned([](MaterialGraph& g) { return g.addNode(T::NormalMapSample); }));
	CHECK(turned([](MaterialGraph& g) { return g.addNode(T::NormalWS); }));
	CHECK(turned([](MaterialGraph& g) { return g.addNode(T::NormalMapSample); }, float(HE::MatBlendMode::Translucent)));
	CHECK(turned(workaround));
	// A world direction the author chose; a translucent graph that looks at the view itself (the water); a widget.
	CHECK_FALSE(turned([](MaterialGraph& g) { return g.addNode(T::ConstColor); }));
	CHECK_FALSE(turned(workaround, float(HE::MatBlendMode::Translucent)));
	CHECK_FALSE(turned([](MaterialGraph&) { return 0; }, 0.0f, float(HE::MatDomain::UserInterface)));

	// Through a material function.
	MaterialGraph fn;
	const int fo = fn.addNode(T::FnOutput);
	CHECK(fn.connect(fn.addNode(T::NormalMapSample), 0, fo, 0));
	const HE::MatFunctionLoader loader = [&](const std::string& path) -> const MaterialGraph* { return path == "fn.hasset" ? &fn : nullptr; };
	CHECK(turned([](MaterialGraph& g) { const int n = g.addNode(T::FunctionCall); g.findNode(n)->s = "fn.hasset"; return n; }, 0.0f, 0.0f, loader));

	// Fresnel measures from the side that is seen; Normal (WS) stays the mesh's own, graphs compare it with the view direction.
	// The test stands ahead of the masked discard: it takes derivatives.
	MaterialGraph g;
	const int out = g.addNode(T::Output);
	g.findNode(out)->p[1] = float(HE::MatBlendMode::Masked);
	const int add = g.addNode(T::Add);
	g.connect(g.addNode(T::Fresnel), 0, add, 0); g.connect(g.addNode(T::NormalWS), 0, add, 1);
	CHECK(g.connect(add, 0, out, HE::kMatOutputBaseColorPin));
	const std::string glsl = HE::generateFragment(g).glsl;
	CHECK(glsl.find("dot(heFaced(normalize(vNormal), heBack), normalize(heLight.camPos.xyz - vWorldPos))") != std::string::npos);
	CHECK(glsl.find(" = normalize(vNormal);") != std::string::npos);
	CHECK(glsl.find("bool heBack = ") < glsl.find(") discard;"));
	// Never under an orthographic camera (clip w = 1): camPos is not where that view comes from, fronts would be turned.
	CHECK(glsl.find("bool heBack = abs(gl_FragCoord.w - 1.0) > 1e-5 && ") != std::string::npos);

	// In a displacement body (no pixels, no side) it is the plain one.
	MaterialGraph d;
	const int dOut = d.addNode(T::Output);
	CHECK(d.connect(d.addNode(T::Fresnel), 0, dOut, HE::kMatOutputDisplacementPin));
	const std::string body = HE::generateFragment(d).displacementBody;
	CHECK(body.find("dot(normalize(vNormal), ") != std::string::npos);
	CHECK(body.find("heBack") == std::string::npos);
}

TEST_CASE("WPO pin generates a vertex body; its statements leave the fragment")
{
	MaterialGraph g = MaterialGraph::makeDefault();
	int out = 0;
	for (auto& n : g.nodes) if (n.type == MatNodeType::Output) out = n.id;
	// Wind-ish offset: sin(time) into Combine3 → WPO. The 0.777 constant is a tracer.
	const int t   = g.addNode(MatNodeType::Time);
	const int sn  = g.addNode(MatNodeType::Sine);
	const int amp = g.addNode(MatNodeType::ConstFloat);
	g.findNode(amp)->p[0] = 0.777f;
	const int mul = g.addNode(MatNodeType::Multiply);
	const int cmb = g.addNode(MatNodeType::Combine3);
	CHECK(g.connect(t,   0, sn,  0));
	CHECK(g.connect(sn,  0, mul, 0));
	CHECK(g.connect(amp, 0, mul, 1));
	CHECK(g.connect(mul, 0, cmb, 0)); // offset in X
	CHECK(g.connect(cmb, 0, out, HE::kMatOutputWPOPin)); // WPO pin

	const HE::MatShaderGen gen = HE::generateFragment(g);
	REQUIRE(!gen.vertexBody.empty());
	CHECK(gen.vertexBody.find("vec3 heWpo") != std::string::npos);
	CHECK(gen.vertexBody.find("0.777000") != std::string::npos); // tracer in the VS body…
	CHECK(gen.glsl.find("0.777000") == std::string::npos);       // …and NOT in the fragment
}

// ═══ Thema 80 Schritt 3: foliage wind ═════════════════════════════════════════
TEST_CASE("Wind reads the environment wind from the spare lighting-prefix channels")
{
	MaterialGraph g;
	const int out  = g.addNode(MatNodeType::Output);
	const int wind = g.addNode(MatNodeType::Wind);
	REQUIRE(g.connect(wind, 0, out, HE::kMatOutputBaseColorPin)); // Direction
	REQUIRE(g.connect(wind, 1, out, HE::kMatOutputMetallicPin));  // Strength
	REQUIRE(g.connect(wind, 2, out, HE::kMatOutputEmissivePin));  // Vector
	const std::string glsl = HE::generateFragment(g).glsl;
	// sunColor.w / ambient.w = direction x / z, camPos.w = strength — the
	// channels HE::FillMaterialWind writes. Anything else reads a colour.
	CHECK(glsl.find("vec3(heLight.sunColor.w, 0.0, heLight.ambient.w)") != std::string::npos);
	CHECK(glsl.find("= heLight.camPos.w;") != std::string::npos);
}

TEST_CASE("Wind Sway bends with object height in the vertex stage only")
{
	MaterialGraph g;
	const int out  = g.addNode(MatNodeType::Output);
	const int vs   = g.addNode(MatNodeType::WindSway);
	const int fs   = g.addNode(MatNodeType::WindSway);
	REQUIRE(g.connect(vs, 0, out, HE::kMatOutputWPOPin));
	REQUIRE(g.connect(fs, 0, out, HE::kMatOutputEmissivePin));
	const HE::MatShaderGen gen = HE::generateFragment(g);

	REQUIRE_FALSE(gen.vertexBody.empty());
	// Vertex: object-space height mask from the template's `pos`, the wind and
	// the clock from the lighting prefix, per-position phase from world XZ.
	CHECK(gen.vertexBody.find("clamp(pos.y / ") != std::string::npos);
	CHECK(gen.vertexBody.find("heLight.camPos.w") != std::string::npos);
	CHECK(gen.vertexBody.find("heLight.sunDir.w") != std::string::npos);
	CHECK(gen.vertexBody.find("heValueNoise(vWorldPos.xz") != std::string::npos);
	// Defaults of the unconnected pins: 0.1 m per unit strength, 0.8 Hz, 1 m.
	CHECK(gen.vertexBody.find("0.100000") != std::string::npos);
	CHECK(gen.vertexBody.find("0.800000") != std::string::npos);

	// Fragment: no object position there, so no bend mask — and it needs the
	// fragment's own noise helpers, which the vertex stage brings itself.
	CHECK(gen.glsl.find("pos.y") == std::string::npos);
	CHECK(gen.glsl.find("float heValueNoise(vec2 p)") != std::string::npos);
	CHECK(gen.glsl.find("heLight.camPos.w") != std::string::npos);
}

TEST_CASE("Wind Sway inside a function called from WPO still gets the bend mask")
{
	// A function inlines as scope "vs/<call id>"; the node must still count
	// that as the vertex stage, or a shared "Grass Wind" function would lose
	// its bend and sway from the root.
	MaterialGraph fn;
	const int sway = fn.addNode(MatNodeType::WindSway);
	const int fo   = fn.addNode(MatNodeType::FnOutput);
	fn.findNode(fo)->s    = "Offset";
	fn.findNode(fo)->p[0] = 2.0f; // Vec3
	REQUIRE(fn.connect(sway, 0, fo, 0));

	MaterialGraph g;
	const int out  = g.addNode(MatNodeType::Output);
	const int call = g.addNode(MatNodeType::FunctionCall);
	g.findNode(call)->s = "Fns/GrassWind.hasset";
	REQUIRE(g.connect(call, 0, out, HE::kMatOutputWPOPin));
	HE::MatFunctionLoader loader = [&](const std::string& path) -> const MaterialGraph*
	{ return path == "Fns/GrassWind.hasset" ? &fn : nullptr; };
	const HE::MatShaderGen gen = HE::generateFragment(g, loader);
	REQUIRE_FALSE(gen.vertexBody.empty());
	CHECK(gen.vertexBody.find("clamp(pos.y / ") != std::string::npos);
	CHECK(gen.glsl.find("pos.y") == std::string::npos);
}

// ═══ Material Editor preview: does the shader on screen read the clock? ════════
// The preview redraws every frame for exactly these shaders and only on edits for
// the rest, so the question has to be answered from the text the GPU runs — and
// answered "no" for everything that does not move, or an idle editor burns a core
// re-rendering a still sphere.
TEST_CASE("matGlslUsesTime: every clock reader says yes, everything else says no")
{
	// A graph with nothing animated in it: the fresh material, a lit colour with a
	// Fresnel rim, the environment wind alone (a constant between two edits).
	{
		const HE::MatShaderGen gen = HE::generateFragment(MaterialGraph::makeDefault());
		CHECK_FALSE(HE::matGlslUsesTime(gen.glsl));
		CHECK_FALSE(HE::matGlslUsesTime(gen.vertexBody));
	}
	{
		MaterialGraph g = MaterialGraph::makeDefault();
		int out = 0;
		for (auto& n : g.nodes) if (n.type == MatNodeType::Output) out = n.id;
		const int fres = g.addNode(MatNodeType::Fresnel);
		REQUIRE(g.connect(fres, 0, out, HE::kMatOutputMetallicPin));
		CHECK_FALSE(HE::matGlslUsesTime(HE::generateFragment(g).glsl));
	}
	{
		MaterialGraph g;
		const int out  = g.addNode(MatNodeType::Output);
		const int wind = g.addNode(MatNodeType::Wind);
		REQUIRE(g.connect(wind, 1, out, HE::kMatOutputMetallicPin));
		const HE::MatShaderGen gen = HE::generateFragment(g);
		CHECK(gen.glsl.find("heLight.camPos.w") != std::string::npos); // it reads wind…
		CHECK_FALSE(HE::matGlslUsesTime(gen.glsl));                    // …not the clock
	}

	// The Time node, wherever it lands: the demo graph's sin(Time) → Metallic.
	CHECK(HE::matGlslUsesTime(HE::generateFragment(makeDemoGraph()).glsl));

	// Panner scrolls UVs by Speed * Time.
	{
		MaterialGraph g;
		const int out = g.addNode(MatNodeType::Output);
		const int uv  = g.addNode(MatNodeType::UV);
		const int pan = g.addNode(MatNodeType::Panner);
		const int nz  = g.addNode(MatNodeType::ValueNoise);
		REQUIRE(g.connect(uv,  0, pan, 0));
		REQUIRE(g.connect(pan, 0, nz,  0));
		REQUIRE(g.connect(nz,  0, out, HE::kMatOutputMetallicPin));
		CHECK(HE::matGlslUsesTime(HE::generateFragment(g).glsl));
	}

	// Wind Sway in the WPO pin lives in the VERTEX body only; the fragment text is
	// clean, so a scan of the fragment alone would call a swaying plant still.
	{
		MaterialGraph g;
		const int out  = g.addNode(MatNodeType::Output);
		const int sway = g.addNode(MatNodeType::WindSway);
		REQUIRE(g.connect(sway, 0, out, HE::kMatOutputWPOPin));
		const HE::MatShaderGen gen = HE::generateFragment(g);
		REQUIRE_FALSE(gen.vertexBody.empty());
		CHECK(HE::matGlslUsesTime(gen.vertexBody));
		CHECK_FALSE(HE::matGlslUsesTime(gen.glsl));
	}

	// A Time inside a called material function reaches the caller's text.
	{
		MaterialGraph fn;
		const int t  = fn.addNode(MatNodeType::Time);
		const int fo = fn.addNode(MatNodeType::FnOutput);
		fn.findNode(fo)->s    = "Phase";
		fn.findNode(fo)->p[0] = 0.0f; // Float
		REQUIRE(fn.connect(t, 0, fo, 0));
		MaterialGraph g;
		const int out  = g.addNode(MatNodeType::Output);
		const int call = g.addNode(MatNodeType::FunctionCall);
		g.findNode(call)->s = "Fns/Phase.hasset";
		REQUIRE(g.connect(call, 0, out, HE::kMatOutputMetallicPin));
		HE::MatFunctionLoader loader = [&](const std::string& path) -> const MaterialGraph*
		{ return path == "Fns/Phase.hasset" ? &fn : nullptr; };
		CHECK(HE::matGlslUsesTime(HE::generateFragment(g, loader).glsl));
	}

	CHECK_FALSE(HE::matGlslUsesTime(""));
}

TEST_CASE("FillMaterialWind: the cloud compass, a unit direction and the raw strength")
{
	IRenderer::EnvironmentSettings env;
	HE::MaterialShaderLibrary::Lighting lit;
	const float r = lit.sunColor[0], a = lit.ambient[0], c = lit.camPos[0];

	env.windDirection = 0.0f; env.windSpeed = 2.5f;       // 0° = toward -Z (north)
	HE::FillMaterialWind(env, lit);
	CHECK(lit.sunColor[3] == doctest::Approx(0.0f).epsilon(1e-6));
	CHECK(lit.ambient[3]  == doctest::Approx(-1.0f));
	CHECK(lit.camPos[3]   == doctest::Approx(2.5f));      // no 0.025 cloud-scroll factor

	env.windDirection = 90.0f;                            // clockwise → toward +X
	HE::FillMaterialWind(env, lit);
	CHECK(lit.sunColor[3] == doctest::Approx(1.0f));
	CHECK(std::fabs(lit.ambient[3]) < 1e-5f);

	// Grass leans the way the clouds drift, for any heading.
	env.windDirection = 237.0f; env.windSpeed = 4.0f;
	HE::FillMaterialWind(env, lit);
	const glm::vec3 cloud = glm::normalize(HE::CloudWindVector(env));
	CHECK(lit.sunColor[3] == doctest::Approx(cloud.x));
	CHECK(lit.ambient[3]  == doctest::Approx(cloud.z));

	// A negative speed from a script is calm, not a reversed wind.
	env.windSpeed = -3.0f;
	HE::FillMaterialWind(env, lit);
	CHECK(lit.camPos[3] == doctest::Approx(0.0f));

	// Only the .w channels: sun colour, ambient and camera stay untouched.
	CHECK(lit.sunColor[0] == r);
	CHECK(lit.ambient[0]  == a);
	CHECK(lit.camPos[0]   == c);
}

TEST_CASE("FillMaterialGIProbe: the built-in shaders' grid, gated on bound atlases")
{
	// One helper for every backend's graph-material fill (Thema 120: D3D12 used
	// to leave the block zeroed, so heLitP fell back to flat ambient under GI).
	HE::MaterialShaderLibrary::Lighting lit;
	const glm::vec3  origin(-12.5f, 0.25f, 3.0f);
	const glm::ivec3 counts(9, 4, 7);

	HE::FillMaterialGIProbe(lit, origin, 2.5f, counts, 32, 1.75f, /*atlasesBound=*/true);
	CHECK(lit.giGridOrigin[0] == -12.5f);
	CHECK(lit.giGridOrigin[1] == 0.25f);
	CHECK(lit.giGridOrigin[2] == 3.0f);
	CHECK(lit.giGridOrigin[3] == 2.5f);   // w = probe spacing
	CHECK(lit.giGridCounts[0] == 9.0f);
	CHECK(lit.giGridCounts[1] == 4.0f);
	CHECK(lit.giGridCounts[2] == 7.0f);
	CHECK(lit.giGridCounts[3] == 32.0f);  // w = probes per atlas row
	CHECK(lit.giProbe[0] == 1.75f);       // x = indirect intensity
	CHECK(lit.giProbe[1] == 1.0f);        // y = the heLitP gate (> 0.5)

	// No atlases on the material slots → gate down, even with a valid grid:
	// heLitP must not sample heGIIrradiance/heGIVisibility then.
	HE::FillMaterialGIProbe(lit, origin, 2.5f, counts, 32, 1.75f, /*atlasesBound=*/false);
	CHECK(lit.giProbe[1] == 0.0f);
	CHECK(lit.giGridCounts[0] == 9.0f);   // grid still written, harmless behind the gate

	// Only the three DDGI vec4s: neighbouring Lighting fields stay untouched.
	CHECK(lit.giProbe[2] == 0.0f);
	CHECK(lit.giProbe[3] == 0.0f);
	CHECK(lit.fog[3] == 0.0f);
	CHECK(lit.weather[0] == 0.0f);
}

TEST_CASE("Comment boxes round-trip through graph JSON (and old JSON still loads)")
{
	MaterialGraph g = MaterialGraph::makeDefault();
	HE::MatGraphComment cb;
	cb.id = g.nextId++;
	cb.text = "shading section";
	cb.x = -40.0f; cb.y = 12.5f; cb.w = 300.0f; cb.h = 210.0f;
	g.comments.push_back(cb);

	MaterialGraph r;
	REQUIRE(HE::materialGraphFromJson(HE::materialGraphToJson(g), r));
	REQUIRE(r.comments.size() == 1);
	CHECK(r.comments[0].text == "shading section");
	CHECK(r.comments[0].x == doctest::Approx(-40.0f));
	CHECK(r.comments[0].w == doctest::Approx(300.0f));
	CHECK(r.nextId > r.comments[0].id); // id space shared with nodes

	// A pre-comment JSON (no "comments" key) must still parse to an empty list.
	MaterialGraph old;
	REQUIRE(HE::materialGraphFromJson(HE::materialGraphToJson(MaterialGraph::makeDefault()), old));
	CHECK(old.comments.empty());
}

// The precompiled-variant lookup the D3D11/D3D12/Vulkan draw paths use: exact tag
// first, the D3D sibling as fallback (one HLSL serves both), nothing else crosses over.
TEST_CASE("MaterialShaderLibrary::precompiledFor picks the exact tag, then the D3D sibling")
{
	using RB = HE::RendererBackend;
	auto tag = [](RB b) { return static_cast<uint8_t>(b); };
	MaterialAsset ma;
	CHECK(HE::MaterialShaderLibrary::precompiledFor(nullptr, RB::D3D11) == nullptr);
	CHECK(HE::MaterialShaderLibrary::precompiledFor(&ma, RB::D3D11) == nullptr);

	MaterialShaderVariant d12; d12.backend = tag(RB::D3D12); d12.vertex = "v12"; d12.fragment = "f12";
	MaterialShaderVariant vk;  vk.backend  = tag(RB::Vulkan); vk.vertex  = "vvk"; vk.fragment = "fvk";
	ma.precompiledShaders = { vk, d12 };

	// D3D11 has no exact variant → takes the D3D12 HLSL; D3D12 takes its own.
	const MaterialShaderVariant* r11 = HE::MaterialShaderLibrary::precompiledFor(&ma, RB::D3D11);
	REQUIRE(r11 != nullptr);
	CHECK(r11->fragment == "f12");
	const MaterialShaderVariant* r12 = HE::MaterialShaderLibrary::precompiledFor(&ma, RB::D3D12);
	REQUIRE(r12 != nullptr);
	CHECK(r12->fragment == "f12");
	// Vulkan is exact; Metal/OpenGL never borrow anything.
	const MaterialShaderVariant* rvk = HE::MaterialShaderLibrary::precompiledFor(&ma, RB::Vulkan);
	REQUIRE(rvk != nullptr);
	CHECK(rvk->fragment == "fvk");
	CHECK(HE::MaterialShaderLibrary::precompiledFor(&ma, RB::Metal)  == nullptr);
	CHECK(HE::MaterialShaderLibrary::precompiledFor(&ma, RB::OpenGL) == nullptr);

	// Both D3D tags present → each backend gets its own, not the sibling.
	MaterialShaderVariant d11; d11.backend = tag(RB::D3D11); d11.vertex = "v11"; d11.fragment = "f11";
	ma.precompiledShaders.push_back(d11);
	CHECK(HE::MaterialShaderLibrary::precompiledFor(&ma, RB::D3D11)->fragment == "f11");
	CHECK(HE::MaterialShaderLibrary::precompiledFor(&ma, RB::D3D12)->fragment == "f12");
}

// The Vulkan variant's string field is the exporter's memcpy of the SPIR-V words.
TEST_CASE("MaterialShaderLibrary::spirvFromBytes round-trips words and rejects torn blobs")
{
	const std::vector<uint32_t> words = { 0x07230203u, 0x00010000u, 0xDEADBEEFu };
	std::string bytes(words.size() * sizeof(uint32_t), '\0');
	std::memcpy(bytes.data(), words.data(), bytes.size());

	std::vector<uint32_t> out;
	REQUIRE(HE::MaterialShaderLibrary::spirvFromBytes(bytes, out));
	CHECK(out == words);

	CHECK_FALSE(HE::MaterialShaderLibrary::spirvFromBytes(std::string(), out));
	CHECK(out.empty());
	CHECK_FALSE(HE::MaterialShaderLibrary::spirvFromBytes(bytes.substr(0, 7), out)); // not whole words
	CHECK(out.empty());
}

// ═══ Texture arrays (Thema 158, Schritt 3) ═══════════════════════════════════
// The auto landscape material's full texture set: Albedo / Normal / Mask arrays
// (five slices each) in heTexP0..2 and an ordinary 2D texture in heTexP3 — all
// four project slots live, three of them sampler2DArray. Lit, with every array
// on a different Output pin so no read can be optimised away.
static MaterialGraph makeTextureArrayGraph()
{
	MaterialGraph g;
	const int out   = g.addNode(MatNodeType::Output);
	const int uv    = g.addNode(MatNodeType::UV);
	g.findNode(uv)->p[0] = g.findNode(uv)->p[1] = 8.0f;
	const int slice = g.addNode(MatNodeType::ConstFloat);
	g.findNode(slice)->p[0] = 2.0f;
	const int alb = g.addNode(MatNodeType::TextureArraySample);
	g.findNode(alb)->s = "Textures/T_Albedo_Array.hasset";
	const int nrm = g.addNode(MatNodeType::NormalMapArraySample);
	g.findNode(nrm)->s = "Textures/T_Normal_Array.hasset";
	const int msk = g.addNode(MatNodeType::TextureArraySample);
	g.findNode(msk)->s = "Textures/T_Mask_Array.hasset";
	const int t2d = g.addNode(MatNodeType::TextureSample);
	g.findNode(t2d)->s = "Textures/T_Puddle.hasset";
	const int split = g.addNode(MatNodeType::SplitRGBA);
	const int mul   = g.addNode(MatNodeType::Multiply);
	for (int n : { alb, nrm, msk })
	{
		CHECK(g.connect(uv,    0, n, 0));
		CHECK(g.connect(slice, 0, n, 1));
	}
	CHECK(g.connect(uv,  0, t2d, 0));
	CHECK(g.connect(alb, 0, mul, 0));
	CHECK(g.connect(t2d, 0, mul, 1));
	CHECK(g.connect(mul, 0, out, HE::kMatOutputBaseColorPin));
	CHECK(g.connect(nrm, 0, out, HE::kMatOutputNormalPin));
	CHECK(g.connect(msk, 0, split, 0));
	CHECK(g.connect(split, 0, out, HE::kMatOutputAOPin));
	CHECK(g.connect(split, 1, out, HE::kMatOutputRoughnessPin));
	return g;
}

TEST_CASE("Texture Array Sample declares sampler2DArray slots and writes the array mask")
{
	const HE::MatShaderGen gen = HE::generateFragment(makeTextureArrayGraph());
	// Slot order = order of emission; the three arrays and the 2D texture are four
	// slots, and exactly the 2D one is not in the mask — wherever it landed.
	REQUIRE(gen.textures.size() == 4);
	uint32_t want = 0;
	for (int i = 0; i < 4; ++i)
	{
		const bool is2D = gen.textures[i] == "Textures/T_Puddle.hasset";
		if (!is2D) want |= 1u << i;
		CHECK_MESSAGE(gen.glsl.find("binding = " + std::to_string(4 + i) + ") uniform "
		                            + (is2D ? "sampler2D" : "sampler2DArray") + " heTexP"
		                            + std::to_string(i) + ";") != std::string::npos, "slot ", i);
	}
	CHECK(((want & 1) + ((want >> 1) & 1) + ((want >> 2) & 1) + ((want >> 3) & 1)) == 3u);
	CHECK(gen.textureArrayMask == want);
	// The mask sits right under #version, in BOTH variants, and reads back.
	const std::string line = "#version 450\n// heTexArrays " + std::to_string(want) + "\n";
	CHECK(gen.glsl.rfind(line, 0) == 0);
	CHECK(gen.glslGBuffer.rfind(line, 0) == 0);
	CHECK(HE::matGlslTextureArrayMask(gen.glsl) == want);
	CHECK(HE::matGlslTextureArrayMask(gen.glslGBuffer) == want);
	// The slice is rounded and clamped in the shader, not left to the API.
	CHECK(gen.glsl.find("clamp(floor(") != std::string::npos);
	CHECK(gen.glsl.find("textureSize(heTexP") != std::string::npos);
	CHECK(gen.glsl.find(", 0).z - 1") != std::string::npos);

	// A graph with no array node keeps its exact old text: no mask line at all.
	const HE::MatShaderGen plain = HE::generateFragment(makeDemoGraph());
	CHECK(plain.textureArrayMask == 0u);
	CHECK(plain.glsl.rfind("#version 450\n// GENERATED", 0) == 0);
	CHECK(HE::matGlslTextureArrayMask(plain.glsl) == 0u);
	CHECK(HE::matGlslTextureArrayMask("") == 0u);
	CHECK(HE::matGlslTextureArrayMask("#version 450\n// heTexArrays 255\n") == 0b1111u); // capped to 4 slots
}

TEST_CASE("One file read as 2D and as an array takes two slots, never one with the wrong type")
{
	MaterialGraph g;
	const int out = g.addNode(MatNodeType::Output);
	const int a   = g.addNode(MatNodeType::TextureSample);
	const int b   = g.addNode(MatNodeType::TextureArraySample);
	const int c   = g.addNode(MatNodeType::TextureArraySample);
	for (int n : { a, b, c }) g.findNode(n)->s = "Textures/Same.hasset";
	const int add = g.addNode(MatNodeType::Add);
	CHECK(g.connect(a, 0, add, 0));
	CHECK(g.connect(b, 0, add, 1));
	const int add2 = g.addNode(MatNodeType::Add);
	CHECK(g.connect(add, 0, add2, 0));
	CHECK(g.connect(c, 0, add2, 1));
	CHECK(g.connect(add2, 0, out, HE::kMatOutputBaseColorPin));
	const HE::MatShaderGen gen = HE::generateFragment(g);
	// Two array nodes on the same file share ONE slot; the 2D read has its own.
	REQUIRE(gen.textures.size() == 2);
	CHECK(gen.textures[0] == gen.textures[1]);
	REQUIRE((gen.textureArrayMask == 0b01u || gen.textureArrayMask == 0b10u));
	const int arr = gen.textureArrayMask == 0b01u ? 0 : 1;
	CHECK(gen.glsl.find("uniform sampler2DArray heTexP" + std::to_string(arr) + ";") != std::string::npos);
	CHECK(gen.glsl.find("uniform sampler2D heTexP" + std::to_string(1 - arr) + ";") != std::string::npos);

	// No texture picked → the mesh texture (2D) and a plain 2D read: no array
	// slot, no mask, and no vec3 coordinate on a sampler2D.
	MaterialGraph e;
	const int eo = e.addNode(MatNodeType::Output);
	const int en = e.addNode(MatNodeType::TextureArraySample);
	CHECK(e.connect(en, 0, eo, HE::kMatOutputBaseColorPin));
	const HE::MatShaderGen eg = HE::generateFragment(e);
	CHECK(eg.textures.empty());
	CHECK(eg.textureArrayMask == 0u);
	CHECK(eg.glsl.find("sampler2DArray") == std::string::npos);
	CHECK(eg.glsl.find("texture(heTex0, n") != std::string::npos);
	// Unconnected UV = the mesh UV, not vec2(0) (one texel for the whole surface).
	CHECK(eg.glsl.find("_uv = vUV;") != std::string::npos);
}

// ═══ Texture bombing (Thema 158, Schritt 4) ═══════════════════════════════════
// One terrain layer read the way the auto material reads it: Albedo / Normal /
// Mask arrays through the bombing nodes with the SAME uv and grid params, plus a
// 2D bombed texture with another seed. Lit, every read on its own Output pin.
static MaterialGraph makeTextureBombGraph()
{
	MaterialGraph g;
	const int out   = g.addNode(MatNodeType::Output);
	const int uv    = g.addNode(MatNodeType::UV);
	g.findNode(uv)->p[0] = g.findNode(uv)->p[1] = 8.0f;
	const int slice = g.addNode(MatNodeType::ConstFloat);
	g.findNode(slice)->p[0] = 2.0f;
	const int alb = g.addNode(MatNodeType::TextureArrayBombSample);
	g.findNode(alb)->s = "Textures/T_Albedo_Array.hasset";
	const int nrm = g.addNode(MatNodeType::NormalMapArrayBombSample);
	g.findNode(nrm)->s = "Textures/T_Normal_Array.hasset";
	const int msk = g.addNode(MatNodeType::TextureArrayBombSample);
	g.findNode(msk)->s = "Textures/T_Mask_Array.hasset";
	const int t2d = g.addNode(MatNodeType::TextureBombSample);
	g.findNode(t2d)->s = "Textures/T_Puddle.hasset";
	g.findNode(t2d)->p[2] = 5.0f; // its own seed → its own grid
	const int split = g.addNode(MatNodeType::SplitRGBA);
	const int mul   = g.addNode(MatNodeType::Multiply);
	for (int n : { alb, nrm, msk })
	{
		CHECK(g.connect(uv,    0, n, 0));
		CHECK(g.connect(slice, 0, n, 1));
	}
	CHECK(g.connect(uv,  0, t2d, 0));
	CHECK(g.connect(alb, 0, mul, 0));
	CHECK(g.connect(t2d, 0, mul, 1));
	CHECK(g.connect(mul, 0, out, HE::kMatOutputBaseColorPin));
	CHECK(g.connect(nrm, 0, out, HE::kMatOutputNormalPin));
	CHECK(g.connect(msk, 0, split, 0));
	CHECK(g.connect(split, 0, out, HE::kMatOutputAOPin));
	CHECK(g.connect(split, 1, out, HE::kMatOutputRoughnessPin));
	return g;
}

static size_t countOf(const std::string& s, const std::string& what)
{
	size_t n = 0;
	for (size_t at = s.find(what); at != std::string::npos; at = s.find(what, at + what.size())) ++n;
	return n;
}

TEST_CASE("Texture bombing: one hex grid per layer, integer hash, gradient reads")
{
	const HE::MatShaderGen gen = HE::generateFragment(makeTextureBombGraph());
	// Same slots as the plain nodes: three arrays + one 2D texture.
	REQUIRE(gen.textures.size() == 4);
	CHECK(countOf(gen.glsl, "uniform sampler2DArray heTexP") == 3u);
	CHECK(countOf(gen.glsl, "uniform sampler2D heTexP") == 1u);
	CHECK(gen.textureArrayMask != 0u);
	// The helpers once; the grid CALLED twice — the three layer reads share one
	// (same uv + params), the 2D read with seed 5 has its own.
	CHECK(countOf(gen.glsl, "void heBombGrid(") == 1u);
	CHECK(countOf(gen.glsl, "heBombGrid(n") == 2u);
	CHECK(gen.glsl.find(", 0u, n") != std::string::npos); // seed 0 → "0u"
	CHECK(gen.glsl.find(", 5u, n") != std::string::npos); // seed 5 → "5u"
	// Three hexes per read, all with explicit gradients (a hex seam must not pick
	// a different mip): 4 nodes × 3 taps.
	CHECK(countOf(gen.glsl, "textureGrad(heTexP") == 12u);
	CHECK(gen.glsl.find("= texture(heTexP") == std::string::npos);
	CHECK(gen.glsl.find("dFdx(n") != std::string::npos);
	// The randomness is an integer hash, never fract(sin(…)): a different offset on
	// one GPU would be a different texel in the backend image comparison.
	CHECK(gen.glsl.find("uvec3 heBombHash(ivec2 cell, uint seed)") != std::string::npos);
	CHECK(gen.glsl.find("uvec3(uvec2(cell), seed)") != std::string::npos);
	CHECK(gen.glsl.find("fract(sin") == std::string::npos);
	// Normals are turned back by their hex's rotation, then the usual frame.
	CHECK(countOf(gen.glsl, "= transpose(n") == 3u);
	CHECK(gen.glsl.find("hePerturbNormal(normalize(vNormal)") != std::string::npos);
	// The G-buffer variant carries the same body.
	CHECK(countOf(gen.glslGBuffer, "textureGrad(heTexP") == 12u);

	// A wired Cell is part of the grid: the same layer on another cell size is
	// another grid, the same cell source keeps one.
	{
		MaterialGraph g = makeTextureBombGraph();
		const int cell = g.addNode(MatNodeType::ConstFloat);
		g.findNode(cell)->p[0] = 1.5f;
		int wired = 0;
		for (const auto& n : g.nodes)
			if (n.type == MatNodeType::TextureArrayBombSample || n.type == MatNodeType::NormalMapArrayBombSample)
			{
				CHECK(g.connect(cell, 0, n.id, 2));
				++wired;
			}
		CHECK(wired == 3);
		const std::string glsl = HE::generateFragment(g).glsl;
		CHECK(countOf(glsl, "heBombGrid(n") == 2u);
		const int msk = [&] { for (const auto& n : g.nodes) if (n.s == "Textures/T_Mask_Array.hasset") return n.id; return 0; }();
		g.disconnectInput(msk, 2); // the mask back on the default cell → its own grid
		CHECK(countOf(HE::generateFragment(g).glsl, "heBombGrid(n") == 3u);
	}

	// Graphs without a bombing node keep their exact text: no helper at all.
	CHECK(HE::generateFragment(makeDemoGraph()).glsl.find("heBomb") == std::string::npos);
	CHECK(HE::generateFragment(makeTextureArrayGraph()).glsl.find("heBomb") == std::string::npos);
}

TEST_CASE("Texture bombing: params are sanitised, and an empty path falls back to the mesh texture")
{
	MaterialGraph g;
	const int out = g.addNode(MatNodeType::Output);
	const int n   = g.addNode(MatNodeType::TextureArrayBombSample);
	// A fresh node: full rotation, sharpness 7, seed 0 (strength 1 on the normal nodes).
	CHECK(g.findNode(n)->p[0] == doctest::Approx(1.0f));
	CHECK(g.findNode(n)->p[1] == doctest::Approx(HE::kMatBombDefaultSharpness));
	CHECK(g.findNode(n)->p[2] == doctest::Approx(0.0f));
	const int nn = g.addNode(MatNodeType::NormalMapBombSample);
	CHECK(g.findNode(nn)->p[3] == doctest::Approx(1.0f));
	// Saved values out of range: rotation clamps to 1, sharpness ≤ 0 means the
	// default, the seed is rounded (and a negative one wraps like the shader's uint).
	g.findNode(n)->p[0] = 3.0f;
	g.findNode(n)->p[1] = 0.0f;
	g.findNode(n)->p[2] = -1.4f;
	CHECK(g.connect(n, 0, out, HE::kMatOutputBaseColorPin));
	const HE::MatShaderGen gen = HE::generateFragment(g);
	// heBombGrid(uv, cell, rotation, sharpness, seed, …): the unwired Cell pin is
	// the default spacing.
	CHECK(gen.glsl.find("(vUV, 0.500000, 1.000000, 7.000000, 4294967295u, ") != std::string::npos);
	// No texture picked → the mesh texture (2D): plain 2D reads, no layer, no mask.
	CHECK(gen.textures.empty());
	CHECK(gen.textureArrayMask == 0u);
	CHECK(gen.glsl.find("sampler2DArray") == std::string::npos);
	CHECK(gen.glsl.find("textureGrad(heTex0, n") != std::string::npos);
	CHECK(gen.glsl.find("textureSize(") == std::string::npos);

	// Through JSON the node keeps its type and every param.
	MaterialGraph back;
	REQUIRE(HE::materialGraphFromJson(HE::materialGraphToJson(g), back));
	const auto* bn = back.findNode(n);
	REQUIRE(bn != nullptr);
	CHECK(bn->type == MatNodeType::TextureArrayBombSample);
	CHECK(bn->p[0] == doctest::Approx(3.0f));
	CHECK(bn->p[2] == doctest::Approx(-1.4f));
	CHECK(HE::matNodeSamplesTexture(MatNodeType::NormalMapArrayBombSample));
	CHECK_FALSE(HE::matNodeIsBombing(MatNodeType::TextureArraySample));
}

// ═══ Bombing Cells (Thema 152, Schritt 8) ═════════════════════════════════════
// The hex grid of the bombing nodes as numbers: no texture, so a PROCEDURAL
// pattern (the water's wave trains) can be bombed. One cell source feeds every
// read of the three hexes, so the node is cheap by design.
static MaterialGraph makeBombCellsGraph(float seed, bool wireCell)
{
	MaterialGraph g;
	const int out = g.addNode(MatNodeType::Output);
	const int wp  = g.addNode(MatNodeType::WorldPos);
	const int ws  = g.addNode(MatNodeType::SplitRGBA);
	const int uv  = g.addNode(MatNodeType::CombineRGBA);
	const int hex = g.addNode(MatNodeType::BombCells);
	g.findNode(hex)->p[0] = seed;
	const int split = g.addNode(MatNodeType::SplitRGBA);
	CHECK(g.connect(wp, 0, ws, 0));
	CHECK(g.connect(ws, 0, uv, 0));
	CHECK(g.connect(ws, 2, uv, 1));
	CHECK(g.connect(uv, 0, hex, 0));
	if (wireCell)
	{
		const int cell = g.addNode(MatNodeType::ConstFloat);
		g.findNode(cell)->p[0] = 24.0f;
		CHECK(g.connect(cell, 0, hex, 1));
	}
	// Weights → base colour, Random A → emissive: both must be readable.
	CHECK(g.connect(hex, 0, out, HE::kMatOutputBaseColorPin));
	CHECK(g.connect(hex, 1, split, 0));
	CHECK(g.connect(split, 0, out, HE::kMatOutputRoughnessPin));
	CHECK(g.connect(hex, 3, out, HE::kMatOutputEmissivePin));
	return g;
}

TEST_CASE("Bombing Cells: the hex grid as numbers, on the texture nodes' integer hash, no texture")
{
	const HE::MatShaderGen gen = HE::generateFragment(makeBombCellsGraph(5.0f, true));
	REQUIRE_FALSE(gen.glsl.empty());
	CHECK(gen.textures.empty());
	// One helper, called once; the seed is baked, the Cell pin is the wired constant.
	CHECK(countOf(gen.glsl, "void heBombCells(") == 1u);
	CHECK(countOf(gen.glsl, "heBombCells(") == 2u);
	CHECK(gen.glsl.find(", 5u, n") != std::string::npos);
	CHECK(gen.glsl.find("24.000000") != std::string::npos);
	// The hash is the bombing nodes' (pcg3d of the hex index), emitted once, and the
	// texture helper is NOT dragged in: nothing here reads a texture.
	CHECK(countOf(gen.glsl, "uvec3 heBombHash(ivec2 cell, uint seed)") == 1u);
	CHECK(gen.glsl.find("void heBombGrid(") == std::string::npos);
	CHECK(gen.glsl.find("fract(sin") == std::string::npos);
	// Three hexes: three hashes, and every random pin is one number per hex.
	CHECK(countOf(gen.glsl, "heBombHash(b + ivec2(") == 3u);
	CHECK(gen.glsl.find("vec3(uvec3(h0.x >> 8u, h1.x >> 8u, h2.x >> 8u))") != std::string::npos);
	// The G-buffer variant carries the same body.
	CHECK(countOf(gen.glslGBuffer, "heBombCells(") == 2u);

	// Unwired: the registry defaults (8 units, blend 7) and the mesh UV; a negative
	// seed wraps like the bombing nodes'.
	{
		MaterialGraph g;
		const int out = g.addNode(MatNodeType::Output);
		const int hex = g.addNode(MatNodeType::BombCells);
		g.findNode(hex)->p[0] = -1.4f;
		CHECK(g.connect(hex, 0, out, HE::kMatOutputBaseColorPin));
		CHECK(HE::generateFragment(g).glsl.find("heBombCells(vUV, 8.000000, 7.000000, 4294967295u, ")
		      != std::string::npos);
	}
	// Another seed is another call, not another helper; both kinds of bombing in
	// one graph share the hash and the grid math is each its own.
	{
		MaterialGraph g = makeTextureBombGraph();
		const int hex = g.addNode(MatNodeType::BombCells);
		const int out = [&] { for (const auto& n : g.nodes) if (n.type == MatNodeType::Output) return n.id; return 0; }();
		CHECK(g.connect(hex, 1, out, HE::kMatOutputEmissivePin));
		const std::string glsl = HE::generateFragment(g).glsl;
		CHECK(countOf(glsl, "uvec3 heBombHash(ivec2 cell, uint seed)") == 1u);
		CHECK(countOf(glsl, "void heBombGrid(") == 1u);
		CHECK(countOf(glsl, "void heBombCells(") == 1u);
	}
	// Graphs without the node keep their exact text.
	CHECK(HE::generateFragment(makeTextureBombGraph()).glsl.find("heBombCells") == std::string::npos);
	CHECK(HE::generateFragment(makeDemoGraph()).glsl.find("heBombHash") == std::string::npos);

	// The seed and the pins survive a save and a reload.
	{
		const MaterialGraph g = makeBombCellsGraph(7.0f, true);
		MaterialGraph back;
		REQUIRE(HE::materialGraphFromJson(HE::materialGraphToJson(g), back));
		int found = 0;
		for (const auto& n : back.nodes)
			if (n.type == MatNodeType::BombCells) { ++found; CHECK(n.p[0] == doctest::Approx(7.0f)); }
		CHECK(found == 1);
		CHECK(HE::generateFragment(back).glsl == HE::generateFragment(g).glsl);
	}
}

// ═══ Water Ripple (Thema 179, Schritt 3) ═══════════════════════════════════════
// The rings the water physics raised, read from the lighting block. Height, Slope
// and Foam come out of one helper call; unwired, the point is the fragment's own
// world XZ.
static MaterialGraph makeWaterRippleGraph(bool wirePosition)
{
	MaterialGraph g;
	const int out = g.addNode(MatNodeType::Output);
	const int rip = g.addNode(MatNodeType::WaterRipple);
	const int sp  = g.addNode(MatNodeType::SplitRGBA);
	if (wirePosition)
	{
		const int wp = g.addNode(MatNodeType::WorldPos);
		const int ws = g.addNode(MatNodeType::SplitRGBA);
		const int uv = g.addNode(MatNodeType::CombineRGBA);
		CHECK(g.connect(wp, 0, ws, 0));
		CHECK(g.connect(ws, 0, uv, 0));
		CHECK(g.connect(ws, 2, uv, 1));
		CHECK(g.connect(uv, 0, rip, 0));
	}
	CHECK(g.connect(rip, 0, out, HE::kMatOutputRoughnessPin));      // Height
	CHECK(g.connect(rip, 1, sp, 0));                                // Slope (vec2 → .xy)
	CHECK(g.connect(sp, 0, out, HE::kMatOutputMetallicPin));
	CHECK(g.connect(rip, 2, out, HE::kMatOutputEmissivePin));       // Foam
	return g;
}

TEST_CASE("Water Ripple: one helper over the lighting block's rings, three outputs, no texture")
{
	const HE::MatShaderGen gen = HE::generateFragment(makeWaterRippleGraph(false));
	REQUIRE_FALSE(gen.glsl.empty());
	CHECK(gen.textures.empty());
	// One helper, called once, reading the block the engine fills (count, speed, decay,
	// then the two arrays), looping over its 16 entries and leaving early.
	CHECK(countOf(gen.glsl, "void heWaterRipple(") == 1u);
	CHECK(countOf(gen.glsl, "heWaterRipple(") == 2u);
	CHECK(gen.glsl.find("heLight.waterRipples.x") != std::string::npos);
	CHECK(gen.glsl.find("heLight.waterRipples.y") != std::string::npos);
	CHECK(gen.glsl.find("heLight.waterRipples.z") != std::string::npos);
	CHECK(gen.glsl.find("heLight.waterRippleA[i]") != std::string::npos);
	CHECK(gen.glsl.find("heLight.waterRippleB[i]") != std::string::npos);
	CHECK(gen.glsl.find("i < 16") != std::string::npos);
	CHECK(gen.glsl.find("if (i >= n) break;") != std::string::npos);
	// Unwired, the point is this fragment's world XZ; wired, it is the wire.
	CHECK(gen.glsl.find("heWaterRipple(vWorldPos.xz, ") != std::string::npos);
	CHECK(HE::generateFragment(makeWaterRippleGraph(true)).glsl.find("heWaterRipple(vWorldPos.xz, ")
	      == std::string::npos);
	// The G-buffer variant carries the same body.
	CHECK(countOf(gen.glslGBuffer, "heWaterRipple(") == 2u);

	// A graph without the node keeps its exact text: no helper, no block read.
	CHECK(HE::generateFragment(makeDemoGraph()).glsl.find("heWaterRipple") == std::string::npos);
	CHECK(HE::generateFragment(makeDemoGraph()).glsl.find("waterRipple") == std::string::npos);

	// In a World Position Offset body (the vertex stage) the node is zeros: that stage declares
	// no ripple helper, and the rings only lean a normal and whiten a crest.
	{
		MaterialGraph g;
		const int out = g.addNode(MatNodeType::Output);
		const int rip = g.addNode(MatNodeType::WaterRipple);
		REQUIRE(g.connect(rip, 0, out, HE::kMatOutputWPOPin));          // Height → WPO
		const HE::MatShaderGen wpo = HE::generateFragment(g);
		REQUIRE_FALSE(wpo.vertexBody.empty());
		CHECK(wpo.vertexBody.find("heWaterRipple") == std::string::npos);
		CHECK(wpo.vertexBody.find("= vec2(0.0);") != std::string::npos);
		CHECK(wpo.glsl.find("heWaterRipple") == std::string::npos);     // nothing for the fragment to call either
	}

	// The pins survive a save and a reload, and the text is the same afterwards.
	{
		const MaterialGraph g = makeWaterRippleGraph(true);
		MaterialGraph back;
		REQUIRE(HE::materialGraphFromJson(HE::materialGraphToJson(g), back));
		int found = 0;
		for (const auto& n : back.nodes)
			if (n.type == MatNodeType::WaterRipple) ++found;
		CHECK(found == 1);
		CHECK(HE::generateFragment(back).glsl == HE::generateFragment(g).glsl);
	}
}

// ═══ Sun (Thema 205, Schritt 3) ════════════════════════════════════════════════
// The dominant directional light from the lighting prefix: no helper, no texture,
// the same two channels in the fragment and the World Position Offset stage.
TEST_CASE("Sun: direction and colour straight from the lighting block, both stages")
{
	MaterialGraph g;
	const int out = g.addNode(MatNodeType::Output);
	const int sun = g.addNode(MatNodeType::Sun);
	REQUIRE(g.connect(sun, 1, out, HE::kMatOutputEmissivePin));         // Color
	REQUIRE(g.connect(sun, 0, out, HE::kMatOutputNormalPin));           // Direction
	const HE::MatShaderGen gen = HE::generateFragment(g);
	REQUIRE_FALSE(gen.glsl.empty());
	CHECK(gen.textures.empty());
	CHECK(gen.glsl.find("= heLight.sunDir.xyz;") != std::string::npos);
	CHECK(gen.glsl.find("= heLight.sunColor.rgb;") != std::string::npos);
	CHECK(countOf(gen.glslGBuffer, "heLight.sunColor.rgb") == 1u);
	// A graph without the node reads neither.
	CHECK(HE::generateFragment(makeDemoGraph()).glsl.find("heLight.sunColor") == std::string::npos);

	// The vertex stage reads the same prefix (Time and Wind already do).
	{
		MaterialGraph w;
		const int o = w.addNode(MatNodeType::Output);
		const int s = w.addNode(MatNodeType::Sun);
		REQUIRE(w.connect(s, 0, o, HE::kMatOutputWPOPin));
		const HE::MatShaderGen wpo = HE::generateFragment(w);
		CHECK(wpo.vertexBody.find("heLight.sunDir.xyz") != std::string::npos);
	}

	// The node survives a save and a reload.
	MaterialGraph back;
	REQUIRE(HE::materialGraphFromJson(HE::materialGraphToJson(g), back));
	int found = 0;
	for (const auto& n : back.nodes)
		if (n.type == MatNodeType::Sun) ++found;
	CHECK(found == 1);
	CHECK(HE::generateFragment(back).glsl == HE::generateFragment(g).glsl);
}

#if defined(HE_TESTS_HAVE_SHADERC)
TEST_CASE("Every standard node cross-compiles with all inputs wired")
{
	// Wire each node's inputs from a source and its output into the material Output,
	// then cross-compile. A pin/emit mismatch produces malformed GLSL that fails here.
	using B = HE::MaterialShaderLibrary::Backend;
	HE::MaterialShaderLibrary lib;
	for (const HE::MatNodeDesc& d : HE::matNodeRegistry())
	{
		// Output is the sink; the function-interface + call nodes need a function graph.
		if (d.type == MatNodeType::Output || d.type == MatNodeType::FnInput ||
		    d.type == MatNodeType::FnOutput || d.type == MatNodeType::FunctionCall)
			continue;

		MaterialGraph g;
		const int out = g.addNode(MatNodeType::Output);
		const int n   = g.addNode(d.type);
		// Feed every input pin from a fresh source node (ConstColor → coerces to any type).
		for (size_t i = 0; i < d.inputs.size(); ++i)
		{
			const int src = g.addNode(MatNodeType::ConstColor);
			CHECK(g.connect(src, 0, n, (int)i));
		}
		// Route the node's first output into BaseColor (or Metallic for a sink-less node).
		if (!d.outputs.empty())
			CHECK(g.connect(n, 0, out, 0));

		const std::string glsl = HE::generateFragment(g).glsl;
		const uint64_t hash = std::hash<std::string>{}(glsl) ^ (uint64_t)d.type;
		const auto& msl = lib.fragment(hash, glsl, B::Metal);
		CHECK_MESSAGE(msl.ok, "MSL compile failed for node '", d.name, "': ", msl.log);
		const auto& gl = lib.fragment(hash, glsl, B::GLSL410);
		CHECK_MESSAGE(gl.ok, "GLSL compile failed for node '", d.name, "': ", gl.log);
	}
}

TEST_CASE("Decal shaders cross-compile for every backend")
{
	// docs/decals-cross-backend-plan.md §7 gate 2. The vertex stage is backend-
	// agnostic; the SAMPLED fragment is what the GL/Vulkan/D3D ports use, so it
	// has to survive all four emitters. The framebuffer-fetch fragment is Metal-
	// only by construction (subpassInput → [[color(3)]]).
	using B = HE::MaterialShaderLibrary::Backend;
	HE::MaterialShaderLibrary lib;
	for (B b : { B::Metal, B::GLSL410, B::HLSL, B::SpirV })
	{
		const auto& v = lib.decalVertex(b);
		CHECK_MESSAGE(v.ok, "decal vertex failed for backend ", (int)b, ": ", v.log);
		const auto& f = lib.decalFragmentSampled(b);
		CHECK_MESSAGE(f.ok, "sampled decal fragment failed for backend ", (int)b, ": ", f.log);
		// The forward variant is what Vulkan/D3D11/D3D12 draw with; it carries
		// ddx/ddy and faceforward, which not every emitter spells the same way.
		const auto& fw = lib.decalFragmentForward(b);
		CHECK_MESSAGE(fw.ok, "forward decal fragment failed for backend ", (int)b, ": ", fw.log);
	}
	const auto& fetch = lib.decalFragment(B::Metal);
	CHECK_MESSAGE(fetch.ok, fetch.log);

	// The cache key must separate the fragment variants (it used to be
	// backend*2 + stage, which collided the moment a second fragment appeared).
	CHECK(&lib.decalFragment(B::Metal) != &lib.decalFragmentSampled(B::Metal));
	CHECK(lib.decalFragment(B::Metal).source != lib.decalFragmentSampled(B::Metal).source);
	CHECK(lib.decalFragmentForward(B::Metal).source != lib.decalFragmentSampled(B::Metal).source);

	// The forward variant must contain NO discard: its normal comes from
	// derivatives, which are undefined in non-uniform control flow. Coverage is
	// folded into the alpha instead. Checked on the GLSL emitter, which keeps
	// the keyword verbatim.
	const std::string fwGlsl = lib.decalFragmentForward(B::GLSL410).source;
	CHECK(fwGlsl.find("discard") == std::string::npos);
	CHECK(lib.decalFragmentSampled(B::GLSL410).source.find("discard") != std::string::npos);

	// Both stages declare the SAME HeDecal block — a member mismatch is a LINK
	// error on GL, which no test without a context can catch. Compare the block
	// text the emitter produced for each stage.
	auto block = [](const std::string& src) -> std::string {
		const size_t b = src.find("HeDecal");
		if (b == std::string::npos) return {};
		const size_t e = src.find('}', b);
		if (e == std::string::npos) return {};
		return src.substr(b, e - b);
	};
	const std::string vBlock = block(lib.decalVertex(B::GLSL410).source);
	CHECK_FALSE(vBlock.empty());
	CHECK(vBlock == block(lib.decalFragmentSampled(B::GLSL410).source));
	CHECK(vBlock == block(fwGlsl));
}

TEST_CASE("SSR shaders cross-compile for every backend")
{
	// docs/ssr-cross-backend-plan.md §8 gate 1. Before this case there was not a
	// single automatic test under SSR (§2.4 there): the four accessors ran only
	// on Metal, and their generic `else` branch — the one every non-Metal port
	// will take — had never been executed outside a hand-check.
	//
	// ssrComposite is deliberately in the list even though §2.2 puts it out of
	// reach for the G-buffer-less backends: it splices the shared lighting
	// preamble, so it is the one SSR shader that breaks when the preamble grows
	// something an emitter cannot spell.
	using B = HE::MaterialShaderLibrary::Backend;
	HE::MaterialShaderLibrary lib;
	for (B b : { B::Metal, B::GLSL410, B::HLSL, B::SpirV })
	{
		const auto& trace = lib.ssrTrace(b);
		CHECK_MESSAGE(trace.ok, "ssrTrace failed for backend ", (int)b, ": ", trace.log);
		const auto& comp = lib.ssrComposite(b);
		CHECK_MESSAGE(comp.ok, "ssrComposite failed for backend ", (int)b, ": ", comp.log);
		const auto& blur = lib.ssrBlur(b);
		CHECK_MESSAGE(blur.ok, "ssrBlur failed for backend ", (int)b, ": ", blur.log);
		const auto& mix = lib.ssrRoughMix(b);
		CHECK_MESSAGE(mix.ok, "ssrRoughMix failed for backend ", (int)b, ": ", mix.log);
	}

	// Four shaders share one cache map keyed backend*4 + variant. A key collision
	// would hand a caller someone else's shader and still report ok — exactly the
	// bug the decal cache had (backend*2 + stage) the moment a second fragment
	// appeared. Compare the emitted text, not just the addresses.
	const std::string t = lib.ssrTrace(B::GLSL410).source;
	const std::string c = lib.ssrComposite(B::GLSL410).source;
	const std::string bl = lib.ssrBlur(B::GLSL410).source;
	const std::string m = lib.ssrRoughMix(B::GLSL410).source;
	CHECK(t != c); CHECK(t != bl); CHECK(t != m);
	CHECK(c != bl); CHECK(c != m); CHECK(bl != m);

	// Two contract details a cross-compile alone would not notice. The trace
	// writes TWO attachments (radiance + receiver position) — a port that
	// attaches only one gets undefined content in the history buffer — and the
	// composite is the only one carrying the lighting preamble's UBO.
	CHECK(t.find("oHistPos") != std::string::npos);
	CHECK(c.find("HeLighting") != std::string::npos);
	CHECK(t.find("HeLighting") == std::string::npos);
}

TEST_CASE("The reflection pre-pass is one shader for all backends")
{
	// docs/ssr-cross-backend-plan.md §3.2 way (a). The pre-pass that feeds the
	// SSR trace on the forward path used to be hand-written MSL inside
	// MetalRenderer.mm; every backend that ports SSR needs the same three
	// outputs, so it lives in the library now and each backend gets its own
	// emitter output from ONE source.
	using B = HE::MaterialShaderLibrary::Backend;
	HE::MaterialShaderLibrary lib;
	for (B b : { B::Metal, B::GLSL410, B::HLSL, B::SpirV })
	{
		const auto& v = lib.reflPrepassVertex(b);
		CHECK_MESSAGE(v.ok, "refl pre-pass vertex failed for backend ", (int)b, ": ", v.log);
		const auto& f = lib.reflPrepassFragment(b);
		CHECK_MESSAGE(f.ok, "refl pre-pass fragment failed for backend ", (int)b, ": ", f.log);
	}

	// Metal pulls its vertices out of an SSBO (the mesh buffer bound at index 0),
	// every other backend uses vertex attributes — the same split standardVertex
	// makes, and for the same reason (macOS-GL 4.1 has no SSBO).
	CHECK(lib.reflPrepassVertex(B::Metal).source != lib.reflPrepassVertex(B::GLSL410).source);
	CHECK(lib.reflPrepassVertex(B::GLSL410).source.find("aPos") != std::string::npos);

	// Three attachments, in the order the Metal MRT pre-pass writes them:
	// view position, oct normal + roughness, NDC depth. A port that drops the
	// third one silently feeds the trace a depth of zero.
	const std::string fs = lib.reflPrepassFragment(B::GLSL410).source;
	CHECK(fs.find("location = 0") != std::string::npos);
	CHECK(fs.find("location = 1") != std::string::npos);
	CHECK(fs.find("location = 2") != std::string::npos);

	// The oct encoder must be the preamble's, character for character — the SSR
	// trace decodes GB1 with heOctDecode, and a second, subtly different encoder
	// is a bug that only shows up as reflections pointing the wrong way.
	CHECK(HE::MaterialShaderLibrary::reflPrepassFragmentGlsl().find(
		"vec2 p = n.xy * (1.0 / (abs(n.x) + abs(n.y) + abs(n.z)));") != std::string::npos);
}

TEST_CASE("The instanced reflection pre-pass vertex compiles and keeps the backend split")
{
	// docs/gpu-instancing-cross-backend-plan.md §6.2: one instanced draw for a
	// GeometryPass batch of the MRT pre-pass. Same fragment, same varyings; the
	// model matrix comes per instance and the uniform block shrinks to the
	// camera pair. There is no GPU under ctest, so this is the net under both
	// renderers' pipeline builds.
	using B = HE::MaterialShaderLibrary::Backend;
	HE::MaterialShaderLibrary lib;
	for (B b : { B::Metal, B::GLSL410, B::HLSL, B::SpirV })
	{
		const auto& v = lib.reflPrepassVertexInstanced(b);
		CHECK_MESSAGE(v.ok, "instanced refl pre-pass vertex failed for backend ", (int)b, ": ", v.log);
	}
	// Distinct cache slot: asking for the instanced variant must not hand back
	// the plain one (or the next backend's plain one).
	CHECK(lib.reflPrepassVertexInstanced(B::GLSL410).source != lib.reflPrepassVertex(B::GLSL410).source);
	CHECK(lib.reflPrepassVertexInstanced(B::Metal).source   != lib.reflPrepassVertex(B::Metal).source);

	// GL: the model rides in as four vec4 attributes at locations 4–7 — the
	// divisor-1 binding every mesh VAO carries for the scene pass's instanced
	// program — and the block the renderer looks up is "UI". No SSBO, no
	// gl_InstanceIndex: GL 4.1 has neither, the divisor does the indexing.
	const std::string gl = lib.reflPrepassVertexInstanced(B::GLSL410).source;
	CHECK(gl.find("#version 410") != std::string::npos);
	for (int loc = 4; loc <= 7; ++loc)
		CHECK_MESSAGE(gl.find("layout(location = " + std::to_string(loc) + ") in") != std::string::npos,
		              "GL instanced pre-pass lost attribute location ", loc);
	CHECK(gl.find("uniform UI") != std::string::npos);
	CHECK(gl.find("gl_InstanceIndex") == std::string::npos);
	CHECK(gl.find("binding =") == std::string::npos);

	// Metal: SSBO pull for the mesh (buffer 0), camera pair at buffer 1 and the
	// instance array pinned to buffer 5 — the slot every instanced Metal
	// pipeline of this engine binds — indexed by the instance id.
	const std::string msl = lib.reflPrepassVertexInstanced(B::Metal).source;
	CHECK(msl.find("[[buffer(0)]]") != std::string::npos);
	CHECK(msl.find("[[buffer(1)]]") != std::string::npos);
	CHECK(msl.find("[[buffer(5)]]") != std::string::npos);
	CHECK(msl.find("[[instance_id]]") != std::string::npos);
}

TEST_CASE("GL binds the SSR shaders by name, so the names must survive emission")
{
	// docs/ssr-cross-backend-plan.md checkpoint A. The cross-compiler runs with
	// 420pack OFF for GLSL 410 (macOS GL is 4.1 and cannot spell layout(binding)
	// on a uniform block or a sampler), so OpenGLRenderer resolves EVERY SSR
	// resource through glGetUniformLocation / glGetUniformBlockIndex on the
	// canonical name. A rename in the shader text — or an emitter that decides to
	// mangle one — leaves the renderer binding nothing: the trace then samples
	// unit 0 for all five inputs and the mirror goes black, with no error
	// anywhere. There is no GL display on the build machine, so this string
	// contract is the only automatic net under the GL wiring.
	using B = HE::MaterialShaderLibrary::Backend;
	HE::MaterialShaderLibrary lib;

	const std::string trace = lib.ssrTrace(B::GLSL410).source;
	for (const char* name : { "heSceneColor", "heGB1", "heGBDepth",
	                          "heSSRHistRad", "heSSRHistPos", "HeSSRTrace" })
		CHECK_MESSAGE(trace.find(name) != std::string::npos,
		              "ssrTrace(GLSL410) lost the name ", name);
	// No binding qualifiers: one would be a syntax error on a 4.1 driver, which
	// is a compile failure the renderer only discovers at runtime.
	CHECK(trace.find("binding =") == std::string::npos);
	CHECK(trace.find("#version 410") != std::string::npos);

	const std::string blur = lib.ssrBlur(B::GLSL410).source;
	CHECK(blur.find("heSSRIn")   != std::string::npos);
	CHECK(blur.find("HeSSRBlur") != std::string::npos);
	CHECK(blur.find("binding =") == std::string::npos);

	// The pre-pass is a GEOMETRY pass on GL: attributes, not an SSBO pull, and
	// the uniform block the renderer looks up as "U". Position at location 0 and
	// normal at location 1 are the mesh VAO's layout — swapped, the pre-pass
	// would encode positions as normals and every reflection would aim wrong.
	const std::string pvs = lib.reflPrepassVertex(B::GLSL410).source;
	CHECK(pvs.find("layout(location = 0) in") != std::string::npos);
	CHECK(pvs.find("layout(location = 1) in") != std::string::npos);
	CHECK(pvs.find("gl_VertexIndex") == std::string::npos); // Metal-only SSBO pull
	CHECK(pvs.find("uniform U")      != std::string::npos);
}

TEST_CASE("SSR HLSL registers stay inside D3D11's bindable range")
{
	// docs/ssr-cross-backend-plan.md C3, the decal register test's twin one
	// feature over. The canonical SSR bindings are 19..25; emitted one-for-one
	// they become register(b23)/register(s19..s25), and D3D11 caps a stage at 14
	// constant buffers and 16 samplers — those shaders could not be bound at all.
	// There is no D3D11 header and no fxc on the build machine, so this check on
	// the emitted text is the ONLY automatic net under the D3D11 SSR pass, and
	// the numbers are the contract checkpoint D inherits.
	using B = HE::MaterialShaderLibrary::Backend;
	HE::MaterialShaderLibrary lib;

	const std::string trace = lib.ssrTrace(B::HLSL).source;
	CHECK(trace.find("register(b12)") != std::string::npos); // HeSSRTrace  (23)
	CHECK(trace.find("register(t8)")  != std::string::npos); // heSceneColor(19)
	CHECK(trace.find("register(s8)")  != std::string::npos);
	CHECK(trace.find("register(t9)")  != std::string::npos); // heGB1       (20)
	CHECK(trace.find("register(s9)")  != std::string::npos);
	CHECK(trace.find("register(t11)") != std::string::npos); // heGBDepth   (22)
	CHECK(trace.find("register(s11)") != std::string::npos);
	CHECK(trace.find("register(t12)") != std::string::npos); // heSSRHistRad(24)
	CHECK(trace.find("register(s12)") != std::string::npos);
	CHECK(trace.find("register(t13)") != std::string::npos); // heSSRHistPos(25)
	CHECK(trace.find("register(s13)") != std::string::npos);

	const std::string blur = lib.ssrBlur(B::HLSL).source;
	CHECK(blur.find("register(b12)") != std::string::npos);
	CHECK(blur.find("register(t8)")  != std::string::npos);
	CHECK(blur.find("register(s8)")  != std::string::npos);

	// Not drawn on D3D11 today, pinned so a later wide stage cannot invent its
	// own numbers. heAttr (21) is the only binding that appears here and nowhere
	// else, and it must be the same t10/s10 the shared list assigns.
	const std::string mix = lib.ssrRoughMix(B::HLSL).source;
	CHECK(mix.find("register(b12)") != std::string::npos);
	CHECK(mix.find("register(t10)") != std::string::npos);
	CHECK(mix.find("register(s10)") != std::string::npos);

	// The canonical numbers must be GONE, not merely joined by the pinned ones —
	// and every sampler has to be under 16, which is the whole point.
	for (const std::string& ps : { trace, blur, mix })
	{
		CHECK(ps.find("register(b23)") == std::string::npos);
		for (const char* dead : { "register(s19)", "register(s20)", "register(s21)",
		                          "register(s22)", "register(s24)", "register(s25)",
		                          "register(s16)", "register(s17)" })
			CHECK_MESSAGE(ps.find(dead) == std::string::npos,
			              "an SSR sampler landed outside D3D11's 16 slots: ", dead);
	}

	// Pinning must not change what the shader computes: the trace still writes
	// both attachments, and the rough mix still lerps narrow against wide.
	CHECK(trace.find("SV_Target0") != std::string::npos);
	CHECK(trace.find("SV_Target1") != std::string::npos);
	CHECK(mix.find("lerp(") != std::string::npos);
}

TEST_CASE("Decal HLSL registers stay inside D3D11's bindable range")
{
	// docs/decals-cross-backend-plan.md §6b. SPIRV-Cross turns layout(binding = N)
	// into register(bN/tN/sN) one-for-one, and the canonical decal bindings are
	// 19/22/23 — past D3D11's hard limits of 14 constant-buffer and 16 sampler
	// slots per stage. A shader emitted that way cannot be bound at all, and no
	// D3D11 header exists on the build machine to catch it, so the pins are
	// checked here on the emitted text. This is the ONLY automatic net under the
	// D3D11 decal pass; the numbers are the contract D3D12 inherits.
	using B = HE::MaterialShaderLibrary::Backend;
	HE::MaterialShaderLibrary lib;

	const std::string vs = lib.decalVertex(B::HLSL).source;
	CHECK(vs.find("register(b13)") != std::string::npos);
	CHECK(vs.find("register(b23)") == std::string::npos);
	CHECK(vs.find("SV_VertexID")   != std::string::npos); // bufferless cube, no VB

	for (const std::string& ps : { lib.decalFragmentSampled(B::HLSL).source,
	                               lib.decalFragmentForward(B::HLSL).source })
	{
		CHECK(ps.find("register(b13)") != std::string::npos); // HeDecal
		CHECK(ps.find("register(t14)") != std::string::npos); // heDecalTex
		CHECK(ps.find("register(s14)") != std::string::npos);
		CHECK(ps.find("register(t15)") != std::string::npos); // heGBDepth
		CHECK(ps.find("register(s15)") != std::string::npos);
		// The canonical numbers must be gone, not merely joined by the pinned ones.
		CHECK(ps.find("register(b23)") == std::string::npos);
		CHECK(ps.find("register(s19)") == std::string::npos);
		CHECK(ps.find("register(s22)") == std::string::npos);
	}

	// Pinning must not change what the shader computes: the GLSL emitter is the
	// unpinned reference, and both still carry the same box clip and the same
	// coverage rule.
	CHECK(lib.decalFragmentForward(B::HLSL).source.find("discard") == std::string::npos);
	CHECK(lib.decalFragmentSampled(B::HLSL).source.find("discard") != std::string::npos);
}

TEST_CASE("v5 graph (logic + If + new params) cross-compiles for Metal and GL")
{
	MaterialGraph g;
	const int out = g.addNode(MatNodeType::Output);
	const int pv2 = g.addNode(MatNodeType::ParamVec2); g.findNode(pv2)->s = "Tiling";
	const int pv4 = g.addNode(MatNodeType::ParamVec4); g.findNode(pv4)->s = "Tint";
	const int pb  = g.addNode(MatNodeType::ParamBool);  g.findNode(pb)->s = "Toggle";
	const int cb  = g.addNode(MatNodeType::ConstBool);
	const int orr = g.addNode(MatNodeType::Or);
	const int ge  = g.addNode(MatNodeType::GreaterEqual);
	const int eq  = g.addNode(MatNodeType::Equal);
	const int iff = g.addNode(MatNodeType::If);
	const int blue= g.addNode(MatNodeType::ConstColor); g.findNode(blue)->p[2] = 1.0f;
	g.connect(pv2, 0, ge, 0);          // vec2 coerced to float for compare
	g.connect(cb,  0, ge, 1);
	g.connect(pb,  0, orr, 0);
	g.connect(ge,  0, orr, 1);
	g.connect(orr, 0, iff, 0);         // Cond
	g.connect(pv4, 0, iff, 1);         // True (vec4 → vec3)
	g.connect(blue,0, iff, 2);         // False
	g.connect(iff, 0, out, 0);         // BaseColor
	g.connect(eq,  0, out, HE::kMatOutputOpacityPin); // Opacity from Equal (unconnected inputs → defaults)
	const std::string glsl = HE::generateFragment(g).glsl;
	const uint64_t hash = std::hash<std::string>{}(glsl);
	HE::MaterialShaderLibrary lib;
	using B = HE::MaterialShaderLibrary::Backend;
	const auto& msl = lib.fragment(hash, glsl, B::Metal);
	CHECK_MESSAGE(msl.ok, msl.log);
	const auto& gl = lib.fragment(hash, glsl, B::GLSL410);
	CHECK_MESSAGE(gl.ok, gl.log);
}

TEST_CASE("v4 graph (project textures + new inputs) cross-compiles for Metal and GL")
{
	MaterialGraph g;
	const int out = g.addNode(MatNodeType::Output);
	const int ts  = g.addNode(MatNodeType::TextureSample);
	g.findNode(ts)->s = "Tex/a.hasset";
	const int uv  = g.addNode(MatNodeType::UV);
	const int cd  = g.addNode(MatNodeType::CameraDistance);
	CHECK(g.connect(uv, 0, ts,  0));
	CHECK(g.connect(ts, 0, out, 0));
	CHECK(g.connect(cd, 0, out, 1));
	const std::string glsl = HE::generateFragment(g).glsl;
	const uint64_t hash = std::hash<std::string>{}(glsl);
	HE::MaterialShaderLibrary lib;
	using B = HE::MaterialShaderLibrary::Backend;
	const auto& msl = lib.fragment(hash, glsl, B::Metal);
	CHECK_MESSAGE(msl.ok, msl.log);
	const auto& gl = lib.fragment(hash, glsl, B::GLSL410);
	CHECK_MESSAGE(gl.ok, gl.log);
}

TEST_CASE("v3 graph (params + function call + alpha) cross-compiles for Metal and GL")
{
	MaterialGraph fn;
	const int fin  = fn.addNode(MatNodeType::FnInput);
	const int fout = fn.addNode(MatNodeType::FnOutput);
	CHECK(fn.connect(fin, 0, fout, 0));

	MaterialGraph g;
	const int out  = g.addNode(MatNodeType::Output);
	const int pc   = g.addNode(MatNodeType::ParamColor);
	g.findNode(pc)->s = "Base";
	const int call = g.addNode(MatNodeType::FunctionCall);
	g.findNode(call)->s = "F.hasset";
	const int half = g.addNode(MatNodeType::ConstFloat);
	g.findNode(half)->p[0] = 0.5f;
	CHECK(g.connect(pc,   0, call, 0));
	CHECK(g.connect(call, 0, out,  0));
	CHECK(g.connect(half, 0, out,  4)); // opacity

	HE::MatFunctionLoader loader = [&](const std::string&) -> const MaterialGraph* { return &fn; };
	const std::string glsl = HE::generateFragment(g, loader).glsl;
	const uint64_t hash = std::hash<std::string>{}(glsl);
	HE::MaterialShaderLibrary lib;
	using B = HE::MaterialShaderLibrary::Backend;
	const auto& msl = lib.fragment(hash, glsl, B::Metal);
	CHECK_MESSAGE(msl.ok, msl.log);
	const auto& gl = lib.fragment(hash, glsl, B::GLSL410);
	CHECK_MESSAGE(gl.ok, gl.log);
	CHECK(gl.source.find("readonly buffer") == std::string::npos);
}

TEST_CASE("v2 graph GLSL (noise + fresnel + panner) cross-compiles for Metal and GL")
{
	MaterialGraph g;
	const int out   = g.addNode(MatNodeType::Output);
	const int uv    = g.addNode(MatNodeType::UV);
	const int pan   = g.addNode(MatNodeType::Panner);
	const int fbm   = g.addNode(MatNodeType::Fbm);
	const int fres  = g.addNode(MatNodeType::Fresnel);
	const int comb  = g.addNode(MatNodeType::Combine3);
	CHECK(g.connect(uv,   0, pan,  0));
	CHECK(g.connect(pan,  0, fbm,  0));
	CHECK(g.connect(fbm,  0, comb, 0));
	CHECK(g.connect(fres, 0, comb, 1));
	CHECK(g.connect(comb, 0, out,  0));
	const std::string glsl = HE::generateFragmentGlsl(g);
	const uint64_t hash = std::hash<std::string>{}(glsl);

	HE::MaterialShaderLibrary lib;
	using B = HE::MaterialShaderLibrary::Backend;
	const auto& msl = lib.fragment(hash, glsl, B::Metal);
	CHECK_MESSAGE(msl.ok, msl.log);
	const auto& gl = lib.fragment(hash, glsl, B::GLSL410);
	CHECK_MESSAGE(gl.ok, gl.log);
	CHECK(gl.source.find("readonly buffer") == std::string::npos);
	// The extended standard vertices (vWorldPos) still compile.
	CHECK(lib.standardVertex(B::Metal).ok);
	CHECK(lib.standardVertex(B::GLSL410).ok);
}

TEST_CASE("Generated graph GLSL cross-compiles through the real material pipeline")
{
	const MaterialGraph g = makeDemoGraph();
	const std::string glsl = HE::generateFragmentGlsl(g);
	const uint64_t hash = std::hash<std::string>{}(glsl);

	HE::MaterialShaderLibrary lib;
	using B = HE::MaterialShaderLibrary::Backend;
	// Fragment (with the lighting preamble injected) for Metal + desktop GL.
	const auto& msl = lib.fragment(hash, glsl, B::Metal);
	CHECK_MESSAGE(msl.ok, msl.log);
	CHECK(msl.source.find("fragment ") != std::string::npos); // MSL entry point emitted
	const auto& gl = lib.fragment(hash, glsl, B::GLSL410);
	CHECK_MESSAGE(gl.ok, gl.log);
	CHECK(gl.source.find("#version 410") == 0);
	CHECK(gl.source.find("readonly buffer") == std::string::npos); // GL-4.1 safe (no SSBO)
	// The standard vertices still compile after the vUV extension.
	CHECK(lib.standardVertex(B::Metal).ok);
	CHECK(lib.standardVertex(B::GLSL410).ok);
}
#endif

// ── Precompiled-shader (PSHD) byte layout ───────────────────────────────────
// encode/decode is the single source of truth shared by the exporter and the
// runtime; a roundtrip must preserve backend + both (possibly binary) sources.
#include <ContentManager/Assets.h>
#include <ContentManager/HAsset.h> // hand-built v2 blob

TEST_CASE("PSHD encode/decode roundtrip preserves variants")
{
	std::vector<MaterialShaderVariant> in;
	{
		MaterialShaderVariant m;
		m.backend  = static_cast<uint8_t>(HE::RendererBackend::Metal);
		m.vertex   = "vertex float4 v_main() { return 0; }";
		m.fragment = "fragment float4 f_main() { return 1; }";
		in.push_back(m);
	}
	{
		// SpirV path: fragment carries raw bytes, including embedded NULs.
		MaterialShaderVariant v;
		v.backend  = static_cast<uint8_t>(HE::RendererBackend::Vulkan);
		v.vertex   = std::string("\x03\x02\x23\x07\x00\x00\x01\x00", 8);
		v.fragment = std::string("\x00\xDE\xAD\x00\xBE\xEF\x00", 7);
		in.push_back(v);
	}

	// Clustered twin (Thema 123): set on the Vulkan record only, with NULs — the
	// Metal record's empty pair must come back empty, not shifted from a neighbour.
	in[1].fragmentClustered = std::string("\x00\xC1\x00\x57", 4);
	in[1].vertexClustered   = std::string("\x07\x00", 2);

	const std::vector<uint8_t> bytes = HE::encodeMaterialShaderVariants(in);
	CHECK(!bytes.empty());

	const std::vector<MaterialShaderVariant> out = HE::decodeMaterialShaderVariants(bytes);
	REQUIRE(out.size() == in.size());
	for (size_t i = 0; i < in.size(); ++i)
	{
		CHECK(out[i].backend  == in[i].backend);
		CHECK(out[i].vertex   == in[i].vertex);   // std::string ==, NUL-safe
		CHECK(out[i].fragment == in[i].fragment);
		CHECK(out[i].fragmentClustered == in[i].fragmentClustered);
		CHECK(out[i].vertexClustered   == in[i].vertexClustered);
	}

	// A torn tail (pak cut short) still yields every record, the clustered pairs
	// it could not read stay empty — the renderer then draws the plain fragment.
	{
		// The v4 and v5 tails (G-buffer + instanced twins, skinned twins: five empty strings per
		// record, a 4-byte length each) come after the clustered one, so cut them whole and one
		// byte more.
		std::vector<uint8_t> torn(bytes.begin(), bytes.end() - 2 * 5 * sizeof(uint32_t) - 1);
		const auto t = HE::decodeMaterialShaderVariants(torn);
		REQUIRE(t.size() == in.size());
		CHECK(t[1].fragment == in[1].fragment);
		CHECK(t[1].vertexClustered.empty());
	}

	// A v2 pak (uiVertex per record, no clustered tail) decodes with empty pairs.
	{
		std::vector<uint8_t> v2;
		HAsset::Writer::appendPOD(v2, uint8_t{0}); // version mark
		HAsset::Writer::appendPOD(v2, uint8_t{2}); // version
		HAsset::Writer::appendPOD(v2, uint8_t{1}); // count
		HAsset::Writer::appendPOD(v2, uint8_t{static_cast<uint8_t>(HE::RendererBackend::Metal)});
		HAsset::Writer::appendString(v2, "v");
		HAsset::Writer::appendString(v2, "f");
		HAsset::Writer::appendString(v2, "ui");
		const auto o2 = HE::decodeMaterialShaderVariants(v2);
		REQUIRE(o2.size() == 1);
		CHECK(o2[0].fragment == "f");
		CHECK(o2[0].uiVertex == "ui");
		CHECK(o2[0].fragmentClustered.empty());
		CHECK(o2[0].vertexClustered.empty());
	}

	// Empty input → empty blob → empty decode (exporter treats this as "no chunk").
	CHECK(HE::encodeMaterialShaderVariants({}).empty());
	CHECK(HE::decodeMaterialShaderVariants({}).empty());
}

#if defined(HE_TESTS_HAVE_SHADERC)
TEST_CASE("tile landscape variant on D3D: the HLSL of the patch vertex and of the Auto Landscape fragment keeps every register inside "
          "Shader Model 5.0 and puts the landscape's data where the header says")
{
	using B = HE::MaterialShaderLibrary::Backend;
	using L = HE::MaterialShaderLibrary;
	HE::MaterialShaderLibrary lib;
	// Every `register(xN)` of a shader: SM 5.0 has b0..b13 and s0..s15 (t goes to 127); FXC refuses anything beyond (X4509).
	const auto registers = [](const std::string& s) {
		std::map<std::string, std::string> byName;   // resource name -> register
		size_t at = 0;
		while ((at = s.find("register(", at)) != std::string::npos)
		{
			const size_t close = s.find(')', at), lineStart = s.rfind('\n', at) + 1;
			const std::string reg = s.substr(at + 9, close - at - 9);
			std::string decl = s.substr(lineStart, at - lineStart);            // "cbuffer LsGlobals : " or "Texture2D<uint4> uSlotTable : "
			decl.erase(decl.find_last_not_of(" :") + 1);
			byName[decl.substr(decl.find_last_of(' ') + 1)] = reg;
			const int n = std::atoi(reg.c_str() + 1);
			if (reg[0] == 'b') CHECK_MESSAGE(n <= 13, decl, " ", reg);
			if (reg[0] == 's') CHECK_MESSAGE(n <= 15, decl, " ", reg);
			if (reg[0] == 't') CHECK_MESSAGE(n <= 127, decl, " ", reg);
			at = close;
		}
		return byName;
	};
	const auto t = [](uint32_t n) { return "t" + std::to_string(n); };

	const auto& v = lib.landscapeVertex(B::HLSL);
	REQUIRE_MESSAGE(v.ok, "landscapeVertex (HLSL) failed: ", v.log);
	const auto vr = registers(v.source);
	CHECK(vr.at("LsGlobals") == "b" + std::to_string(L::kHlslLandscapeGlobalsReg));
	CHECK(vr.at("LsPatch") == "b" + std::to_string(L::kHlslLandscapeGlobalsReg + 1));
	CHECK(vr.at("uTileHeights") == t(L::kHlslLandscapeFirstSrv));
	CHECK(vr.at("uSlotTable") == t(L::kHlslLandscapeFirstSrv + 1));
	CHECK(vr.at("uCoarseHeights") == t(L::kHlslLandscapeFirstSrv + 2));

	HE_TEST::RvtOffScope rvtOff;
	const HE::MatShaderGen gen = HE::generateFragment(HE::buildAutoLandscapeGraph().graph, HE::weatherFunctionLoader());
	for (const bool clustered : { false, true })
	{
		const auto& f = lib.landscapeFragment(0x327, gen.glsl, B::HLSL, clustered);
		REQUIRE_MESSAGE(f.ok, "landscapeFragment (HLSL) failed: ", f.log);
		const auto fr = registers(f.source);
		CHECK(fr.at("LsGlobals") == "b" + std::to_string(L::kHlslLandscapeGlobalsReg));
		CHECK(fr.at("heLsSlotTable") == t(L::kHlslLandscapeFirstSrv + 1));
		for (int p = 0; p < 3; ++p)
		{
			CHECK(fr.at("heLsTileWeights" + std::to_string(p)) == t(L::kHlslLandscapeFirstSrv + 3 + static_cast<uint32_t>(p)));
			CHECK(fr.at("heLsCoarseWeights" + std::to_string(p)) == t(L::kHlslLandscapeFirstSrv + 6 + static_cast<uint32_t>(p)));
		}
		// the landscape's images are read without a filter: no live sampler of theirs, the dead ones on s0
		CHECK(fr.at("_heLsSlotTable_sampler") == "s0");
		CHECK(fr.at("_heLsTileWeights0_sampler") == "s0");
		// the baked far image (HE_LS_FAR) behind them, filtered: the one live sampler on s0 (heLandscapeWeights, s0's live user
		// elsewhere, is gone in this variant); D3D12's landscape table covers t47..t56 (kLandscapeSrvCount)
		CHECK(fr.at("heLsFarImage") == t(L::kHlslLandscapeFirstSrv + 9));
		CHECK(fr.at("_heLsFarImage_sampler") == "s0");
		CHECK(f.source.find("_heLandscapeWeights_sampler") == std::string::npos);
		// nothing of the landscape's lands on a register a material binds (its own rows end at t46)
		for (const auto& [name, reg] : fr)
			if (name.rfind("heLs", 0) == 0) CHECK_MESSAGE(std::atoi(reg.c_str() + 1) >= static_cast<int>(L::kHlslLandscapeFirstSrv), name, " ", reg);
		if (const char* dir = std::getenv("HE_DUMP_LS_HLSL"); dir && *dir && !clustered)
		{
			std::ofstream(std::string(dir) + "/landscape_vs.hlsl") << v.source;
			std::ofstream(std::string(dir) + "/landscape_ps.hlsl") << f.source;
		}
	}
}

TEST_CASE("tile landscape variant: the patch vertex and the Auto Landscape fragment with its weights from the tile atlas cross-compile, on Metal inside the slots that are free")
{
	using B = HE::MaterialShaderLibrary::Backend;
	HE::MaterialShaderLibrary lib;

	for (const B b : { B::Metal, B::SpirV })
	{
		const auto& v = lib.landscapeVertex(b);
		CHECK_MESSAGE(v.ok, "landscapeVertex failed: ", v.log);
	}
	// the four varyings of every material fragment, written by the landscape's own position code
	const std::string vs = HE::MaterialShaderLibrary::landscapeVertexSource();
	for (const char* s : { "location = 0) out vec3 vNormal", "location = 1) out vec3 vColor", "location = 2) out vec2 vUV", "location = 3) out vec3 vWorldPos",
	                       "float heightOfTile(", "uCameraRel.w * uCameraRel.w" })
		CHECK_MESSAGE(vs.find(s) != std::string::npos, s);
	const std::string& vmsl = lib.landscapeVertex(B::Metal).source;
	CHECK(vmsl.find("[[buffer(20)]]") != std::string::npos);
	CHECK(vmsl.find("[[buffer(21)]]") != std::string::npos);
	CHECK(vmsl.find("[[texture(22)]]") != std::string::npos);
	CHECK(vmsl.find("[[sampler(") == std::string::npos);

	HE_TEST::RvtOffScope rvtOff;
	const HE::MatShaderGen gen = HE::generateFragment(HE::buildAutoLandscapeGraph().graph, HE::weatherFunctionLoader());
	REQUIRE(gen.glsl.find("heLandscapeWeights") != std::string::npos);
	const std::string before = gen.glsl;
	const std::string ls = HE::MaterialShaderLibrary::landscapeFragmentSource(gen.glsl);
	REQUIRE(!ls.empty());
	CHECK(gen.glsl == before);                                   // the material's own text is what it was (it is what an asset bakes)
	CHECK(ls.find("heLandscapeWeights") == std::string::npos);   // every read goes through the atlas
	CHECK(ls.find("heLsWeightLod(") != std::string::npos);
	// the single-page read (its value is never used with three pages) reads nothing: it was the costliest read of the fragment
	CHECK(ls.find("heLsWeightOnePage(") != std::string::npos);
	CHECK(ls.find("vec4 heLsWeightOnePage(vec2 uv) { return vec4(0.0); }") != std::string::npos);
	// no discard at the world's edge (a material fragment that can discard loses hidden-surface removal): the vertex stage clamps
	CHECK(ls.find("discard;") == gen.glsl.find("discard;"));
	CHECK(vs.find("clamp(xz + uOrigin.xz, vec2(0.0), uWorld.xy)") != std::string::npos);
	// the SPIR-V form: images without a sampler, the patch as a push constant; the Metal form reads the pages filtered
	const std::string spvFs = HE::MaterialShaderLibrary::landscapeFragmentSource(gen.glsl, /*separateImages=*/true);
	CHECK(spvFs.find("uniform utexture2D") != std::string::npos);
	CHECK(spvFs.find("uniform usampler2D     heLsSlotTable") == std::string::npos);
	CHECK(spvFs.find("GL_EXT_samplerless_texture_functions") != std::string::npos);
	CHECK(HE::MaterialShaderLibrary::landscapeVertexSource(true).find("layout(push_constant) uniform LsPatch") != std::string::npos);
	CHECK(HE::MaterialShaderLibrary::landscapeFragmentSource(gen.glsl, false, /*filtered=*/true).find("#define HE_LS_FILTERED 1") != std::string::npos);
	// a read in a form the rewrite does not know is refused, not passed on half rewritten
	CHECK(HE::MaterialShaderLibrary::landscapeFragmentSource(gen.glsl + "\n// texelFetch(heLandscapeWeights, ivec2(0), 0)\n").empty());

	for (const bool clustered : { false, true })
	{
		const auto& f = lib.landscapeFragment(0x326, gen.glsl, B::Metal, clustered);
		REQUIRE_MESSAGE(f.ok, "landscapeFragment (Metal) failed: ", f.log);
		CHECK(f.source.find("[[buffer(20)]]") != std::string::npos);
		for (const int t : { 13, 25, 26, 27, 28, 29, 30 })
			CHECK_MESSAGE(f.source.find("[[texture(" + std::to_string(t) + ")]]") != std::string::npos, t);
		for (int s = 16; s < 31; ++s)   // Metal has sixteen samplers a stage
			CHECK_MESSAGE(f.source.find("[[sampler(" + std::to_string(s) + ")]]") == std::string::npos, s);
		// the plain variant of the same text is another shader with the weightmap where it was
		const auto& plain = clustered ? lib.fragmentClustered(0x326, gen.glsl, B::Metal) : lib.fragment(0x326, gen.glsl, B::Metal);
		REQUIRE(plain.ok);
		CHECK(plain.source != f.source);
		CHECK(plain.source.find("heLsWeight") == std::string::npos);
	}
	const auto& spv = lib.landscapeFragment(0x326, gen.glsl, B::SpirV, false);
	CHECK_MESSAGE(spv.ok, "landscapeFragment (SPIR-V) failed: ", spv.log);
	// Vulkan's far image (HE_LS_FAR) has no sampler, like the nine before it: the fragment stage is at sixteen samplers on
	// MoltenVK already. The variant filters it by hand and never asks for a sampler read of it.
	const std::string spvFar = HE::MaterialShaderLibrary::landscapeFragmentSource(gen.glsl, /*separateImages=*/true, false, /*farImage=*/true);
	CHECK(spvFar.find("#define HE_LS_FAR_FETCH 1") != std::string::npos);
	CHECK(spvFar.find("binding = 62) uniform texture2D heLsFarImage;") != std::string::npos);
	CHECK(HE::MaterialShaderLibrary::landscapeFragmentSource(gen.glsl, false, /*filtered=*/true, /*farImage=*/true).find("HE_LS_FAR_FETCH 1") == std::string::npos);
}

TEST_CASE("UI quad vertex cross-compiles for Metal and GL")
{
	// The screen-space vertex that pairs material fragments with in-game UI
	// quads (MaterialShaderLibrary::uiVertex). A varying/binding mismatch or
	// gl_VertexIndex misuse would fail cross-compilation here.
	using B = HE::MaterialShaderLibrary::Backend;
	HE::MaterialShaderLibrary lib;

	const auto& msl = lib.uiVertex(B::Metal);
	CHECK_MESSAGE(msl.ok, "uiVertex MSL compile failed: ", msl.log);
	CHECK(!msl.source.empty());

	const auto& gl = lib.uiVertex(B::GLSL410);
	CHECK_MESSAGE(gl.ok, "uiVertex GLSL410 compile failed: ", gl.log);
	CHECK(!gl.source.empty());

	// A material fragment still cross-compiles alongside it (shared varyings).
	MaterialGraph g;
	const int out = g.addNode(MatNodeType::Output);
	const int c   = g.addNode(MatNodeType::ConstColor);
	CHECK(g.connect(c, 0, out, 0));
	const std::string glsl = HE::generateFragment(g).glsl;
	const auto& frag = lib.fragment(std::hash<std::string>{}(glsl), glsl, B::Metal);
	CHECK_MESSAGE(frag.ok, "companion fragment failed: ", frag.log);
}
#endif

// ── UV tiling / offset ────────────────────────────────────────────────────────
// The UV node was a bare `vUV` passthrough: a texture could only ever stretch
// once across a mesh, never tile.
TEST_CASE("UV node emits tiling and offset")
{
    HE::MaterialGraph g;
    const int out = g.addNode(HE::MatNodeType::Output);
    const int uv  = g.addNode(HE::MatNodeType::UV);

    // A fresh UV node is the identity, and emits the bare varying (so existing
    // generated shaders stay byte-identical).
    CHECK(g.findNode(uv)->p[0] == doctest::Approx(1.0f));
    CHECK(g.findNode(uv)->p[1] == doctest::Approx(1.0f));
    const int tex = g.addNode(HE::MatNodeType::TextureSample);
    g.connect(uv, 0, tex, 0);
    g.connect(tex, 0, out, 0);
    {
        const std::string src = HE::generateFragmentGlsl(g);
        CHECK(src.find("= vUV;") != std::string::npos);
        CHECK(src.find("vUV * vec2(") == std::string::npos);
    }

    // Tiling/offset are baked into the generated expression.
    g.findNode(uv)->p[0] = 4.0f; g.findNode(uv)->p[1] = 8.0f;
    g.findNode(uv)->p[2] = 0.5f; g.findNode(uv)->p[3] = 0.25f;
    {
        const std::string src = HE::generateFragmentGlsl(g);
        CHECK(src.find("vUV * vec2(4.000000, 8.000000)") != std::string::npos);
        CHECK(src.find("vec2(0.500000, 0.250000)") != std::string::npos);
    }
}

TEST_CASE("legacy UV nodes load as the identity, not as zero tiling")
{
    // Graphs authored before the UV node had params stored p = {0,0,0,0}.
    // Reading that literally would multiply every UV by zero.
    const std::string legacy =
        R"({"nextId":3,"nodes":[{"id":1,"type":"UV","p":[0,0,0,0],"x":0,"y":0}],"links":[]})";
    HE::MaterialGraph g;
    REQUIRE(HE::materialGraphFromJson(legacy, g));
    REQUIRE(g.nodes.size() == 1);
    CHECK(g.nodes[0].p[0] == doctest::Approx(1.0f));
    CHECK(g.nodes[0].p[1] == doctest::Approx(1.0f));
    CHECK(g.nodes[0].p[2] == doctest::Approx(0.0f));
    CHECK(g.nodes[0].p[3] == doctest::Approx(0.0f));
}

// ── Output-pin layout v1 → v2 ─────────────────────────────────────────────────
// v2 inserted Specular at pin 2 and Ambient Occlusion at pin 7. Links are stored
// by pin INDEX, so a v1 graph read as-is would rewire Roughness→Specular,
// Emissive→Roughness, Opacity→Emissive … — every saved material would change.
TEST_CASE("v1 material graphs remap their Output links to the v2 pin layout")
{
	// v1 Output pins: 0 BaseColor, 1 Metallic, 2 Roughness, 3 Emissive,
	//                 4 Opacity, 5 Normal, 6 WPO.
	// R"JSON(...)JSON": the payload contains "Normal (WS)" — a plain R"(...)"
	// would end at that closing paren.
	const std::string v1 = R"JSON({
      "version": 1, "nextId": 9,
      "nodes": [
        { "id": 1, "type": "Output", "p": [1,2,0.5,0], "x": 0, "y": 0 },
        { "id": 2, "type": "Float",  "p": [0.25,0,0,0], "x": -200, "y": 0 },
        { "id": 3, "type": "Float",  "p": [0.75,0,0,0], "x": -200, "y": 60 },
        { "id": 4, "type": "Color",  "p": [1,0,0,0],    "x": -200, "y": 120 },
        { "id": 5, "type": "Float",  "p": [0.4,0,0,0],  "x": -200, "y": 180 },
        { "id": 6, "type": "Normal (WS)", "p": [0,0,0,0], "x": -200, "y": 240 },
        { "id": 7, "type": "World Position", "p": [0,0,0,0], "x": -200, "y": 300 }
      ],
      "links": [
        { "sn": 2, "sp": 0, "dn": 1, "dp": 2 },
        { "sn": 3, "sp": 0, "dn": 1, "dp": 1 },
        { "sn": 4, "sp": 0, "dn": 1, "dp": 3 },
        { "sn": 5, "sp": 0, "dn": 1, "dp": 4 },
        { "sn": 6, "sp": 0, "dn": 1, "dp": 5 },
        { "sn": 7, "sp": 0, "dn": 1, "dp": 6 }
      ]})JSON";

	HE::MaterialGraph g;
	REQUIRE(HE::materialGraphFromJson(v1, g));
	auto dstPinOf = [&](int srcNode) {
		for (const auto& l : g.links) if (l.srcNode == srcNode) return l.dstPin;
		return -1;
	};
	CHECK(dstPinOf(2) == HE::kMatOutputRoughnessPin); // was 2
	CHECK(dstPinOf(3) == HE::kMatOutputMetallicPin);  // was 1 (unchanged)
	CHECK(dstPinOf(4) == HE::kMatOutputEmissivePin);  // was 3
	CHECK(dstPinOf(5) == HE::kMatOutputOpacityPin);   // was 4
	CHECK(dstPinOf(6) == HE::kMatOutputNormalPin);    // was 5
	CHECK(dstPinOf(7) == HE::kMatOutputWPOPin);       // was 6
	// Nothing landed on the two NEW pins.
	for (const auto& l : g.links)
	{
		CHECK(l.dstPin != HE::kMatOutputSpecularPin);
		CHECK(l.dstPin != HE::kMatOutputAOPin);
	}

	// Re-saving stamps v2, and a v2 round-trip must be a no-op.
	const std::string v2 = HE::materialGraphToJson(g);
	CHECK(v2.find("\"version\":2") != std::string::npos);
	HE::MaterialGraph g2;
	REQUIRE(HE::materialGraphFromJson(v2, g2));
	REQUIRE(g2.links.size() == g.links.size());
	for (size_t i = 0; i < g.links.size(); ++i)
	{
		CHECK(g2.links[i].dstPin  == g.links[i].dstPin);
		CHECK(g2.links[i].srcNode == g.links[i].srcNode);
	}
}


// Argument list of the first `heLitP(` call, with nested parentheses respected
// (BaseColor is often a `vec3(...)` expression, so "up to the next )" is wrong).
static std::string heLitPArgs(const std::string& glsl)
{
	const size_t call = glsl.find("heLitP(");
	if (call == std::string::npos) return {};
	size_t i = call + 7;
	int depth = 1;
	for (; i < glsl.size() && depth > 0; ++i)
	{
		if (glsl[i] == '(') ++depth;
		else if (glsl[i] == ')') --depth;
	}
	return glsl.substr(call + 7, (i - 1) - (call + 7));
}

// Commas at the TOP level of an argument list (nested calls have their own).
static int topLevelCommas(const std::string& args)
{
	int depth = 0, n = 0;
	for (char c : args)
	{
		if (c == '(') ++depth;
		else if (c == ')') --depth;
		else if (c == ',' && depth == 0) ++n;
	}
	return n;
}

TEST_CASE("Specular and Ambient Occlusion reach the lit shading call")
{
	HE::MaterialGraph g;
	const int out = g.addNode(HE::MatNodeType::Output);
	const int spec = g.addNode(HE::MatNodeType::ConstFloat);
	g.findNode(spec)->p[0] = 0.9f;
	const int ao = g.addNode(HE::MatNodeType::ConstFloat);
	g.findNode(ao)->p[0] = 0.3f;
	CHECK(g.connect(spec, 0, out, HE::kMatOutputSpecularPin));
	CHECK(g.connect(ao,   0, out, HE::kMatOutputAOPin));

	const std::string glsl = HE::generateFragmentGlsl(g);
	// Constants become locals, so assert on the CALL SHAPE: heLitP now takes 7
	// arguments and the last two carry the Specular / AO expressions.
	const std::string args = heLitPArgs(glsl);
	REQUIRE_FALSE(args.empty());
	CHECK(topLevelCommas(args) == 6); // 7 arguments
	// Both constants were emitted, and the values reached the shader.
	CHECK(glsl.find("= 0.900000;") != std::string::npos);
	CHECK(glsl.find("= 0.300000;") != std::string::npos);

	// Unconnected → the defaults that reproduce the previous behaviour exactly.
	HE::MaterialGraph plain;
	plain.addNode(HE::MatNodeType::Output);
	const std::string base = HE::generateFragmentGlsl(plain);
	const std::string a2 = heLitPArgs(base);
	REQUIRE_FALSE(a2.empty());
	CHECK(topLevelCommas(a2) == 6);
	CHECK(a2.find("0.500000") != std::string::npos); // Specular default
	CHECK(a2.find("1.000000") != std::string::npos); // AO default
}

// ── Landscape layer blend ─────────────────────────────────────────────────────
TEST_CASE("matLandscapeLayerNames splits, trims and caps the layer list")
{
	CHECK(HE::matLandscapeLayerNames("Grass\nRock") == std::vector<std::string>{ "Grass", "Rock" });
	CHECK(HE::matLandscapeLayerNames("  Grass \n\n\t Rock  ")
	      == std::vector<std::string>{ "Grass", "Rock" });
	// Never empty — a node with no names still has one pin.
	CHECK(HE::matLandscapeLayerNames("").size() == 1);
	// Three RGBA weightmap pages = twelve channels, so the list is capped there.
	CHECK(HE::kMatMaxLandscapeLayers == 12);
	CHECK(HE::matLandscapeLayerNames("a\nb\nc\nd\ne\nf\ng\nh\ni\nj\nk\nl\nm\nn").size()
	      == static_cast<size_t>(HE::kMatMaxLandscapeLayers));
	CHECK(HE::matLandscapeLayerNames("a\nb\nc\nd\ne\nf\ng\nh\ni\nj").size() == 10);
	CHECK(HE::matLandscapeLayerNames("a\nb\nc\nd\ne").size() == 5);
}

TEST_CASE("Landscape Layer Blend emits a normalised weightmap blend")
{
	HE::MaterialGraph g;
	const int out = g.addNode(HE::MatNodeType::Output);
	const int lb  = g.addNode(HE::MatNodeType::LandscapeLayerBlend);
	g.findNode(lb)->s = "Grass\nRock\nSand";
	const int c0 = g.addNode(HE::MatNodeType::ConstColor);
	g.findNode(c0)->p[0] = 0.1f; g.findNode(c0)->p[1] = 0.6f; g.findNode(c0)->p[2] = 0.2f;
	CHECK(g.connect(c0, 0, lb, 0));
	CHECK(g.connect(lb, 0, out, HE::kMatOutputBaseColorPin));
	// A pin beyond the declared layers must be rejected (dynamic pin count).
	CHECK_FALSE(g.connect(c0, 0, lb, 3));

	const HE::MatShaderGen gen = HE::generateFragment(g);
	// The sampler is declared at the reserved binding and sampled at the RAW UV
	// (the weightmap spans the whole terrain; detail tiling is per layer).
	CHECK(gen.glsl.find("binding = 14) uniform sampler2D heLandscapeWeights") != std::string::npos);
	CHECK(gen.glsl.find("_wuv);") != std::string::npos);     // the smoothed coordinate, see emitLayerBlendNode
	// Normalised by the weight sum, so a partly painted texel doesn't darken…
	CHECK(gen.glsl.find("1e-4") != std::string::npos);
	// …and a texel with NO weight at all falls back to layer 0 instead of
	// dividing zero by the floor and coming out black (which is what a region
	// painted with a since-removed layer used to do).
	const size_t tern = gen.glsl.find("> 1e-4 ? (");
	REQUIRE(tern != std::string::npos);
	const size_t colon = gen.glsl.find(" : ", tern);
	REQUIRE(colon != std::string::npos);
	const std::string elseExpr =
		gen.glsl.substr(colon + 3, gen.glsl.find(';', colon) - colon - 3);
	// …and that fallback is exactly what layer 0 contributes to the blend.
	CHECK(gen.glsl.find("(" + elseExpr + " * ") != std::string::npos);
	// Exactly the three declared layers are advertised to the landscape tool.
	REQUIRE(gen.layerNames.size() == 3);
	CHECK(gen.layerNames[0] == "Grass");
	CHECK(gen.layerNames[1] == "Rock");
	CHECK(gen.layerNames[2] == "Sand");

	// An ordinary material declares no layers and no weightmap sampler.
	HE::MaterialGraph plain;
	plain.addNode(HE::MatNodeType::Output);
	const HE::MatShaderGen pg = HE::generateFragment(plain);
	CHECK(pg.layerNames.empty());
	CHECK(pg.glsl.find("heLandscapeWeights") == std::string::npos);
}

TEST_CASE("Landscape Layer Blend reads layers 4..7 from the right half of the same weightmap")
{
	// Eight layers, ONE sampler: the blend takes the page count from the
	// texture's own size (2:1 = two pages) and never declares a second
	// weightmap, binding or uniform — on every backend the same single
	// heLandscapeWeights the four-layer blend used.
	auto blend = [](int layers) {
		HE::MaterialGraph g;
		const int out = g.addNode(HE::MatNodeType::Output);
		const int lb  = g.addNode(HE::MatNodeType::LandscapeLayerBlend);
		std::string names;
		for (int i = 0; i < layers; ++i) names += (i ? "\n" : "") + std::string("L") + std::to_string(i);
		g.findNode(lb)->s = names;
		for (int i = 0; i < layers; ++i)
		{
			const int c = g.addNode(HE::MatNodeType::ConstColor);
			g.findNode(c)->p[0] = static_cast<float>(i + 1) / 8.0f;
			REQUIRE(g.connect(c, 0, lb, i));
		}
		REQUIRE(g.connect(lb, 0, out, HE::kMatOutputBaseColorPin));
		return HE::generateFragment(g);
	};
	auto count = [](const std::string& hay, const std::string& needle) {
		size_t n = 0;
		for (size_t at = hay.find(needle); at != std::string::npos; at = hay.find(needle, at + 1)) ++n;
		return n;
	};

	const HE::MatShaderGen five = blend(5), eight = blend(8), three = blend(3);
	REQUIRE(eight.layerNames.size() == 8);
	REQUIRE(five.layerNames.size() == 5);
	for (const HE::MatShaderGen* g : { &three, &five, &eight })
	{
		// Exactly one weightmap declaration, at the binding it always had.
		CHECK(count(g->glsl, "uniform sampler2D heLandscapeWeights") == 1);
		CHECK(g->glsl.find("binding = 14) uniform sampler2D heLandscapeWeights") != std::string::npos);
		CHECK(g->glsl.find("sampler2DArray heLandscapeWeights") == std::string::npos);
		// Page-aware: the size test and the clamped, mip-0 page-0 read …
		CHECK(g->glsl.find("textureSize(heLandscapeWeights, 0)") != std::string::npos);
		CHECK(g->glsl.find("textureLod(heLandscapeWeights") != std::string::npos);
		// … beside the untouched square-map read the blend always made.
		CHECK(g->glsl.find("texture(heLandscapeWeights, ") != std::string::npos);
	}
	// Only a blend with a fifth layer reads the second page at all.
	CHECK(count(three.glsl, "textureLod(heLandscapeWeights") == 1);
	CHECK(count(eight.glsl, "textureLod(heLandscapeWeights") == 2);
	CHECK(three.glsl.find("_w2.") == std::string::npos);
	CHECK(eight.glsl.find("_wu + 1.0 / ") != std::string::npos);
	// Layers 4..7 are the second page's channels, in order.
	for (const char* ch : { "_w2.x", "_w2.y", "_w2.z", "_w2.w" })
		CHECK(eight.glsl.find(ch) != std::string::npos);
	CHECK(five.glsl.find("_w2.x") != std::string::npos);
	CHECK(five.glsl.find("_w2.y") == std::string::npos);
	// Eight layers or fewer never touch a third page.
	CHECK(eight.glsl.find("_w3") == std::string::npos);
	CHECK(eight.glsl.find("_wr3") == std::string::npos);
	// The approximate surface keeps one colour per layer in memory; the asset
	// format still persists four (kMatApproxLayerColors).
	HE::MaterialGraph g8;
	{
		const int out = g8.addNode(HE::MatNodeType::Output);
		const int lb  = g8.addNode(HE::MatNodeType::LandscapeLayerBlend);
		g8.findNode(lb)->s = "a\nb\nc\nd\ne\nf";
		for (int i = 0; i < 6; ++i)
		{
			const int c = g8.addNode(HE::MatNodeType::ConstColor);
			g8.findNode(c)->p[0] = 0.1f * static_cast<float>(i + 1);
			REQUIRE(g8.connect(c, 0, lb, i));
		}
		REQUIRE(g8.connect(lb, 0, out, HE::kMatOutputBaseColorPin));
	}
	const HE::MatApproxSurface ap = HE::matGraphApproxSurface(g8);
	CHECK(ap.layerCount == 6);
	CHECK(ap.layerColor[5][0] == doctest::Approx(0.6f));
	CHECK(HE::kMatApproxLayerColors == 4);
}

TEST_CASE("Landscape Layer Blend reads layers 8..11 from the last third of the same weightmap")
{
	// Twelve layers, still ONE sampler: the blend's page count N is the texture's own
	// width / height (1, 2 or 3), every page offset is a multiple of 1 / N, and the
	// third page is only read by a blend that names a ninth layer.
	auto blend = [](int layers) {
		HE::MaterialGraph g;
		const int out = g.addNode(HE::MatNodeType::Output);
		const int lb  = g.addNode(HE::MatNodeType::LandscapeLayerBlend);
		std::string names;
		for (int i = 0; i < layers; ++i) names += (i ? "\n" : "") + std::string("L") + std::to_string(i);
		g.findNode(lb)->s = names;
		for (int i = 0; i < layers; ++i)
		{
			const int c = g.addNode(HE::MatNodeType::ConstColor);
			g.findNode(c)->p[0] = static_cast<float>(i + 1) / 12.0f;
			REQUIRE(g.connect(c, 0, lb, i));
		}
		REQUIRE(g.connect(lb, 0, out, HE::kMatOutputBaseColorPin));
		return HE::generateFragment(g);
	};
	auto count = [](const std::string& hay, const std::string& needle) {
		size_t n = 0;
		for (size_t at = hay.find(needle); at != std::string::npos; at = hay.find(needle, at + 1)) ++n;
		return n;
	};

	const HE::MatShaderGen nine = blend(9), twelve = blend(12), eight = blend(8);
	REQUIRE(twelve.layerNames.size() == 12);
	REQUIRE(nine.layerNames.size() == 9);
	for (const HE::MatShaderGen* g : { &eight, &nine, &twelve })
	{
		CHECK(count(g->glsl, "uniform sampler2D heLandscapeWeights") == 1);   // never a second map
		// The page count comes from the size, not from a "2:1" test any more.
		CHECK(g->glsl.find("_np = max(floor(") != std::string::npos);
		CHECK(g->glsl.find("> 1.5 *") == std::string::npos);
	}
	// 1 + 1 + 1 reads of the atlas page by page, plus the square-map read.
	CHECK(count(twelve.glsl, "textureLod(heLandscapeWeights") == 3);
	CHECK(count(nine.glsl,   "textureLod(heLandscapeWeights") == 3);
	CHECK(count(eight.glsl,  "textureLod(heLandscapeWeights") == 2);
	CHECK(twelve.glsl.find("_wu + 1.0 / ") != std::string::npos);   // page 1 at 1/N
	CHECK(twelve.glsl.find("_wu + 2.0 / ") != std::string::npos);   // page 2 at 2/N
	// Selected by the page count, so a 2:1 map reads nothing there.
	CHECK(twelve.glsl.find("_np > 2.5 ? ") != std::string::npos);
	// Layers 8..11 are the third page's channels, in order; a ninth layer is its first.
	for (const char* ch : { "_w3.x", "_w3.y", "_w3.z", "_w3.w" })
		CHECK(twelve.glsl.find(ch) != std::string::npos);
	CHECK(nine.glsl.find("_w3.x") != std::string::npos);
	CHECK(nine.glsl.find("_w3.y") == std::string::npos);
	// The weight sum covers the channels of all three pages.
	for (const char* ch : { "_w.x", "_w.w", "_w2.x", "_w2.w", "_w3.x", "_w3.w" })
		CHECK(twelve.glsl.find(ch) != std::string::npos);
}

#if defined(HE_TESTS_HAVE_SHADERC)
TEST_CASE("A wired Landscape Layer Blend cross-compiles for Metal and GL")
{
	// The registry sweep above builds this node with NO layer wired; the
	// zero-weight fallback only takes its real shape (layer 0's expression in the
	// ternary's else branch) once a layer is connected. Both backends compile the
	// same canonical GLSL through glslang, so this is what proves the OpenGL
	// variant of the blend as well.
	HE::MaterialGraph g;
	const int out = g.addNode(HE::MatNodeType::Output);
	const int lb  = g.addNode(HE::MatNodeType::LandscapeLayerBlend);
	g.findNode(lb)->s = "Grass\nRock\nSand";
	for (int i = 0; i < 3; ++i)
	{
		const int c = g.addNode(HE::MatNodeType::ConstColor);
		g.findNode(c)->p[i] = 1.0f;
		CHECK(g.connect(c, 0, lb, i));
	}
	CHECK(g.connect(lb, 0, out, HE::kMatOutputBaseColorPin));

	using B = HE::MaterialShaderLibrary::Backend;
	HE::MaterialShaderLibrary lib;
	const std::string glsl = HE::generateFragment(g).glsl;
	const uint64_t    hash = std::hash<std::string>{}(glsl);
	const auto& msl = lib.fragment(hash, glsl, B::Metal);
	CHECK_MESSAGE(msl.ok, "MSL compile failed: ", msl.log);
	const auto& gl = lib.fragment(hash, glsl, B::GLSL410);
	CHECK_MESSAGE(gl.ok, "GLSL compile failed: ", gl.log);
}

TEST_CASE("A five-, eight-, nine- and twelve-layer Landscape Layer Blend cross-compile for all five backends")
{
	// The second page is read through textureSize + textureLod on the SAME
	// sampler, the third (nine layers and up, Thema 329) through a second textureLod
	// at 2 / np. Every backend's compiler has to take that: MSL (Metal — no
	// hardware here, this compile is its evidence), GLSL 4.10 / ES 3.00 / 4.30
	// (OpenGL), HLSL (D3D11/D3D12; FXC is the Windows-only case further down)
	// and SPIR-V (Vulkan).
	using B = HE::MaterialShaderLibrary::Backend;
	HE::MaterialShaderLibrary lib;
	for (int layers : { 5, 8, 9, 12 })
	{
		HE::MaterialGraph g;
		const int out = g.addNode(HE::MatNodeType::Output);
		const int lb  = g.addNode(HE::MatNodeType::LandscapeLayerBlend);
		std::string names;
		for (int i = 0; i < layers; ++i) names += (i ? "\n" : "") + std::string("Layer") + std::to_string(i);
		g.findNode(lb)->s = names;
		for (int i = 0; i < layers; ++i)
		{
			const int c = g.addNode(HE::MatNodeType::ConstColor);
			g.findNode(c)->p[i % 3] = 1.0f;
			g.findNode(c)->p[(i + 1) % 3] = static_cast<float>(i) / 8.0f;
			CHECK(g.connect(c, 0, lb, i));
		}
		CHECK(g.connect(lb, 0, out, HE::kMatOutputBaseColorPin));
		const std::string glsl = HE::generateFragment(g).glsl;
		const uint64_t    hash = std::hash<std::string>{}(glsl);
		for (B b : { B::Metal, B::GLSL410, B::GLSLES300, B::GLSL430, B::HLSL, B::SpirV })
		{
			const auto& r = lib.fragment(hash, glsl, b);
			CHECK_MESSAGE(r.ok, layers, " layers, backend ", static_cast<int>(b), ": ", r.log);
		}
		const auto& clustered = lib.fragmentClustered(hash, glsl, B::HLSL);
		CHECK_MESSAGE(clustered.ok, layers, " layers, clustered HLSL: ", clustered.log);
		// The Metal source reads the one weightmap texture at its one slot.
		const std::string msl = lib.fragment(hash, glsl, B::Metal).source;
		CHECK(msl.find("heLandscapeWeights.get_width") != std::string::npos);

		// Metal has no hardware here, so its sampler budget is proven on the
		// source: the eight-layer fragment declares EXACTLY the [[sampler(N)]]
		// slots the three-layer one does — the second page costs no slot —
		// and stays inside the 16 a Metal fragment stage allows.
		auto samplerSlots = [](const std::string& src) {
			std::vector<int> v;
			const std::string tag = "[[sampler(";
			for (size_t at = src.find(tag); at != std::string::npos; at = src.find(tag, at + tag.size()))
				v.push_back(std::atoi(src.c_str() + at + tag.size()));
			std::sort(v.begin(), v.end());
			v.erase(std::unique(v.begin(), v.end()), v.end());
			return v;
		};
		HE::MaterialGraph g3;
		{
			const int o3 = g3.addNode(HE::MatNodeType::Output);
			const int b3 = g3.addNode(HE::MatNodeType::LandscapeLayerBlend);
			g3.findNode(b3)->s = "Grass\nRock\nSand";
			for (int i = 0; i < 3; ++i)
			{
				const int c = g3.addNode(HE::MatNodeType::ConstColor);
				g3.findNode(c)->p[i] = 1.0f;
				CHECK(g3.connect(c, 0, b3, i));
			}
			CHECK(g3.connect(b3, 0, o3, HE::kMatOutputBaseColorPin));
		}
		const std::string glsl3 = HE::generateFragment(g3).glsl;
		for (const bool clustered : { false, true })
		{
			CAPTURE(clustered);
			const uint64_t h3 = std::hash<std::string>{}(glsl3);
			const std::string m3 = clustered ? lib.fragmentClustered(h3, glsl3, B::Metal).source
			                                 : lib.fragment(h3, glsl3, B::Metal).source;
			const std::string mN = clustered ? lib.fragmentClustered(hash, glsl, B::Metal).source
			                                 : msl;
			const std::vector<int> s3 = samplerSlots(m3), sN = samplerSlots(mN);
			REQUIRE(!s3.empty());
			CHECK(sN == s3);
			CHECK(sN.size() <= 16);
			CHECK(sN.back() <= 15);
		}
	}
}

TEST_CASE("Three texture arrays + a 2D texture cross-compile for all five backends on the SAME slots")
{
	// What each backend is handed for the auto landscape material's texture set.
	// Metal has no hardware here: its evidence is this compile plus the slot
	// check — the array graph declares EXACTLY the [[sampler(N)]] / [[texture(N)]]
	// slots a graph with four plain 2D textures does, so arrays cost no slot.
	using B = HE::MaterialShaderLibrary::Backend;
	HE::MaterialShaderLibrary lib;
	const HE::MatShaderGen gen = HE::generateFragment(makeTextureArrayGraph());
	const std::string glsl = gen.glsl;
	const uint64_t    hash = std::hash<std::string>{}(glsl);
	for (B b : { B::Metal, B::GLSL410, B::GLSLES300, B::GLSL430, B::HLSL, B::SpirV })
	{
		const auto& r = lib.fragment(hash, glsl, b);
		CHECK_MESSAGE(r.ok, "backend ", static_cast<int>(b), ": ", r.log);
	}
	for (B b : { B::Metal, B::HLSL, B::GLSL430 })
	{
		const auto& r = lib.fragmentClustered(hash, glsl, b);
		CHECK_MESSAGE(r.ok, "clustered backend ", static_cast<int>(b), ": ", r.log);
	}
	const std::string msl  = lib.fragment(hash, glsl, B::Metal).source;
	const std::string hlsl = lib.fragment(hash, glsl, B::HLSL).source;
	REQUIRE(gen.textures.size() == 4);
	for (int k = 0; k < 4; ++k)
	{
		const bool arr = (gen.textureArrayMask >> k) & 1u;
		const std::string name = " heTexP" + std::to_string(k);
		CHECK_MESSAGE(msl.find((arr ? "texture2d_array<float>" : "texture2d<float>") + name) != std::string::npos,
		              "MSL slot ", k, "\n", msl);
		CHECK_MESSAGE(hlsl.find((arr ? "Texture2DArray<float4>" : "Texture2D<float4>") + name) != std::string::npos,
		              "HLSL slot ", k, "\n", hlsl);
	}

	// The same graph with four 2D textures: the reference slot set.
	MaterialGraph ref;
	{
		const int out = ref.addNode(MatNodeType::Output);
		int prev = -1;
		for (int i = 0; i < 4; ++i)
		{
			const int t = ref.addNode(MatNodeType::TextureSample);
			ref.findNode(t)->s = "Textures/T" + std::to_string(i) + ".hasset";
			if (prev < 0) { prev = t; continue; }
			const int add = ref.addNode(MatNodeType::Add);
			CHECK(ref.connect(prev, 0, add, 0));
			CHECK(ref.connect(t, 0, add, 1));
			prev = add;
		}
		CHECK(ref.connect(prev, 0, out, HE::kMatOutputBaseColorPin));
	}
	const std::string refGlsl = HE::generateFragment(ref).glsl;
	auto slots = [](const std::string& src, const std::string& tag) {
		std::vector<int> v;
		for (size_t at = src.find(tag); at != std::string::npos; at = src.find(tag, at + tag.size()))
			v.push_back(std::atoi(src.c_str() + at + tag.size()));
		std::sort(v.begin(), v.end());
		v.erase(std::unique(v.begin(), v.end()), v.end());
		return v;
	};
	for (const bool clustered : { false, true })
	{
		CAPTURE(clustered);
		const uint64_t rh = std::hash<std::string>{}(refGlsl);
		const std::string mRef = clustered ? lib.fragmentClustered(rh, refGlsl, B::Metal).source
		                                   : lib.fragment(rh, refGlsl, B::Metal).source;
		const std::string mArr = clustered ? lib.fragmentClustered(hash, glsl, B::Metal).source : msl;
		for (const char* tag : { "[[sampler(", "[[texture(" })
		{
			CAPTURE(tag);
			const std::vector<int> a = slots(mArr, tag), r = slots(mRef, tag);
			REQUIRE(!r.empty());
			CHECK(a == r);
		}
		CHECK(slots(mArr, "[[sampler(").size() <= 16);
	}
}

TEST_CASE("A bombed texture layer cross-compiles for all five backends, with gradient reads")
{
	// The bombing nodes add only shader TEXT (integer hash, out-params, mat2,
	// gradient reads on 2D and array samplers), no binding. What each backend
	// gets — and that the gradients survive the translation, i.e. no backend
	// silently falls back to an implicit-LOD read that would mip-jump at seams.
	using B = HE::MaterialShaderLibrary::Backend;
	HE::MaterialShaderLibrary lib;
	const HE::MatShaderGen gen = HE::generateFragment(makeTextureBombGraph());
	const uint64_t hash = std::hash<std::string>{}(gen.glsl);
	for (B b : { B::Metal, B::GLSL410, B::GLSLES300, B::GLSL430, B::HLSL, B::SpirV })
	{
		const auto& r = lib.fragment(hash, gen.glsl, b);
		CHECK_MESSAGE(r.ok, "backend ", static_cast<int>(b), ": ", r.log);
	}
	for (B b : { B::Metal, B::HLSL, B::GLSL430 })
	{
		const auto& r = lib.fragmentClustered(hash, gen.glsl, b);
		CHECK_MESSAGE(r.ok, "clustered backend ", static_cast<int>(b), ": ", r.log);
	}
	const uint64_t gh = std::hash<std::string>{}(gen.glslGBuffer);
	for (B b : { B::Metal, B::GLSL410, B::HLSL, B::SpirV })
	{
		const auto& r = lib.fragment(gh, gen.glslGBuffer, b);
		CHECK_MESSAGE(r.ok, "G-buffer backend ", static_cast<int>(b), ": ", r.log);
	}
	const std::string hlsl = lib.fragment(hash, gen.glsl, B::HLSL).source;
	const std::string msl  = lib.fragment(hash, gen.glsl, B::Metal).source;
	const std::string gl   = lib.fragment(hash, gen.glsl, B::GLSL410).source;
	CHECK_MESSAGE(countOf(hlsl, ".SampleGrad(") >= 12u, hlsl);
	CHECK_MESSAGE(countOf(msl, "gradient2d(") >= 12u, msl);
	CHECK_MESSAGE(countOf(gl, "textureGrad(") >= 12u, gl);
}

TEST_CASE("The auto landscape material cross-compiles for all five backends, in every view and permutation")
{
	// The biggest graph the engine ships: four layers × three array reads, three
	// hex grids, two noise fields, thirteen parameters. All of it is shader TEXT
	// in existing slots — what has to hold is that every backend's translator
	// takes it, the clustered and G-buffer variants included, and that the
	// bombing-off permutation and the unlit mask views (the witness) do too.
	using B = HE::MaterialShaderLibrary::Backend;
	HE::MaterialShaderLibrary lib;
	const std::map<std::string, bool> noBomb{ { HE::kAutoLandscapeSwitchBombing, false } };
	struct Variant { const char* name; HE::MatShaderGen gen; };
	// "lit" and "nobomb" are the whole material in one shader (RVT off: the Write/Read pair is inlined, RVT 2.0); with RVT on
	// the Lit view is a pages-then-live pair, and "rvt" (the material, RVT on) and "live" (the consumer the page driver draws)
	// must cross-compile too.
	std::vector<Variant> variants;
	{
		HE_TEST::RvtOffScope rvtOff;
		variants.push_back({ "lit",    HE::generateFragment(HE::buildAutoLandscapeGraph().graph, HE::weatherFunctionLoader()) });
		variants.push_back({ "nobomb", HE::generateFragment(HE::buildAutoLandscapeGraph().graph, HE::weatherFunctionLoader(), &noBomb) });
	}
	variants.push_back({ "masks",  HE::generateFragment(HE::buildAutoLandscapeGraph(HE::AutoLandscapeView::MasksRockSnowWater).graph, HE::weatherFunctionLoader()) });
	variants.push_back({ "ground", HE::generateFragment(HE::buildAutoLandscapeGraph(HE::AutoLandscapeView::MasksDirtWet).graph, HE::weatherFunctionLoader()) });
	variants.push_back({ "rvt",    HE::generateFragment(HE::buildAutoLandscapeGraph().graph, HE::weatherFunctionLoader()) });
	variants.push_back({ "live",   HE::generateFragment(HE::matSplitRvt(HE::buildAutoLandscapeGraph().graph).live, HE::weatherFunctionLoader()) });
	for (const Variant& v : variants)
	{
		INFO("variant ", v.name);
		const uint64_t hash = std::hash<std::string>{}(v.gen.glsl);
		for (B b : { B::Metal, B::GLSL410, B::GLSLES300, B::GLSL430, B::HLSL, B::SpirV })
		{
			const auto& r = lib.fragment(hash, v.gen.glsl, b);
			CHECK_MESSAGE(r.ok, "backend ", static_cast<int>(b), ": ", r.log);
		}
		for (B b : { B::Metal, B::HLSL, B::GLSL430 })
		{
			const auto& r = lib.fragmentClustered(hash, v.gen.glsl, b);
			CHECK_MESSAGE(r.ok, "clustered backend ", static_cast<int>(b), ": ", r.log);
		}
		if (v.gen.glslGBuffer.empty()) continue; // the unlit views have none
		const uint64_t gh = std::hash<std::string>{}(v.gen.glslGBuffer);
		for (B b : { B::Metal, B::GLSL410, B::HLSL, B::SpirV })
		{
			const auto& r = lib.fragment(gh, v.gen.glslGBuffer, b);
			CHECK_MESSAGE(r.ok, "G-buffer backend ", static_cast<int>(b), ": ", r.log);
		}
	}
	// Three bombed layers × three maps × three taps, as gradient reads on every
	// backend; the plain permutation has none.
	const uint64_t h = std::hash<std::string>{}(variants[0].gen.glsl);
	CHECK(countOf(lib.fragment(h, variants[0].gen.glsl, B::Metal).source, "gradient2d(") >= 27u);
	CHECK(countOf(lib.fragment(h, variants[0].gen.glsl, B::HLSL).source, ".SampleGrad(") >= 27u);
	const uint64_t hp = std::hash<std::string>{}(variants[1].gen.glsl);
	CHECK(countOf(lib.fragment(hp, variants[1].gen.glsl, B::Metal).source, "gradient2d(") == 0u);
	// Metal's 16 fragment samplers: the three arrays cost no more than any other
	// four-slot graph material (the budget lesson of docs §2.1).
	const std::string msl = lib.fragment(h, variants[0].gen.glsl, B::Metal).source;
	CHECK(countOf(msl, "texture2d_array<float>") >= 3u);
}

TEST_CASE("Metal: every sampler a material fragment declares is on kMetalPreambleSamplerSlots or the material window")
{
	// Thema 124 A7: the material preview encoder bound no preamble samplers and
	// MTL_DEBUG_LAYER rejected every preview draw (missing samplers 5-12/14).
	// MetalRenderer::BindMaterialPreambleSlots now binds the sampler on every
	// slot of kMetalPreambleSamplerSlots, for the scene passes AND the preview —
	// so the contract that must not drift is: the emitted MSL declares no
	// sampler outside that list and the material-texture window 0..4.
	HE::MaterialGraph g = makeDemoGraph();
	// A Landscape Layer Blend adds the one per-draw preamble sampler (weightmap).
	const int out = [&] { for (const auto& n : g.nodes) if (n.type == HE::MatNodeType::Output) return n.id; return -1; }();
	REQUIRE(out >= 0);
	const int lb = g.addNode(HE::MatNodeType::LandscapeLayerBlend);
	g.findNode(lb)->s = "Grass\nRock";
	const int c = g.addNode(HE::MatNodeType::ConstColor);
	REQUIRE(g.connect(c, 0, lb, 0));
	REQUIRE(g.connect(lb, 0, out, HE::kMatOutputEmissivePin));

	const std::string glsl = HE::generateFragment(g).glsl;
	const uint64_t    hash = std::hash<std::string>{}(glsl);
	using B   = HE::MaterialShaderLibrary::Backend;
	using MSL = HE::MaterialShaderLibrary;
	HE::MaterialShaderLibrary lib;

	auto samplersOf = [](const std::string& src) {
		std::set<int> s;
		const std::string tag = "[[sampler(";
		for (size_t p = src.find(tag); p != std::string::npos; p = src.find(tag, p + tag.size()))
			s.insert(std::atoi(src.c_str() + p + tag.size()));
		return s;
	};
	const std::set<int> listed(std::begin(MSL::kMetalPreambleSamplerSlots),
	                           std::end(MSL::kMetalPreambleSamplerSlots));
	for (const bool clustered : { false, true })
	{
		CAPTURE(clustered);
		const auto& msl = clustered ? lib.fragmentClustered(hash, glsl, B::Metal)
		                            : lib.fragment(hash, glsl, B::Metal);
		REQUIRE_MESSAGE(msl.ok, msl.log);
		const std::set<int> used = samplersOf(msl.source);
		// Positive control: the preamble's lit path really declares the slots
		// the validation layer named, so an empty parse cannot pass vacuously.
		for (const int slot : { 5, 6, 7, 8, 9, 10, 11, 12, 13, 14 })
		{
			CAPTURE(slot);
			CHECK(used.count(slot) == 1);
		}
		for (const int slot : used)
		{
			CAPTURE(slot);
			CHECK(((slot >= 0 && slot <= HE::kMatMaxGraphTextures) || listed.count(slot) == 1));
		}
		CHECK(used.size() <= 16); // Metal's fragment sampler cap
	}
}
#endif

// ═══ Auto landscape material (Thema 158, Schritt 5) ═══════════════════════════

TEST_CASE("Auto landscape material: three arrays, thirteen parameters, one hex grid per bombed layer")
{
	HE_TEST::RvtOffScope rvtOff;   // the whole material in one shader (RVT on: pages + live part, see test_rvt_auto_landscape.cpp)
	const HE::AutoLandscapeGraph a = HE::buildAutoLandscapeGraph();
	const HE::MatShaderGen gen = HE::generateFragment(a.graph, HE::weatherFunctionLoader());
	REQUIRE_FALSE(gen.glsl.empty());
	CHECK(gen.glsl.find("vec3(1.0, 0.0, 1.0)") == std::string::npos); // no cycle / missing-output magenta

	// The three engine arrays and nothing else — heTexP3 stays free, no read
	// falls back to the mesh texture. Slot order is emission order, so compare
	// as a set.
	std::vector<std::string> tex = gen.textures;
	std::sort(tex.begin(), tex.end());
	// The three arrays and, since Thema 328 step 5b, the trail clipmap (a plain 2D texture, kTrailTexturePath).
	std::vector<std::string> want = { HE::kAutoLandscapeAlbedoArray, HE::kAutoLandscapeNormalArray,
	                                  HE::kAutoLandscapeMaskArray, HE::kTrailTexturePath };
	std::sort(want.begin(), want.end());
	CHECK(tex == want);
	// The array slots are every slot but the trail's, wherever the emission order put it.
	uint32_t arrays = 0;
	for (size_t i = 0; i < gen.textures.size(); ++i)
		if (gen.textures[i] != HE::kTrailTexturePath) arrays |= 1u << i;
	CHECK(gen.textureArrayMask == arrays);
	CHECK(HE::matGlslTextureArrayMask(gen.glsl) == arrays);
	CHECK(gen.glsl.find("texture(heTex0") == std::string::npos);

	// Every parameter is a real HeParams slot (none baked for being over budget).
	REQUIRE(gen.params.size() == static_cast<size_t>(HE::autoLandscapeParamCount(HE::autoLandscapeGroup(HE::AutoLandscapeGroupId::Mountains))));
	CHECK(gen.params.size() <= static_cast<size_t>(HE::kMatMaxParams));
	for (const char* name : { HE::kAutoLandscapeParamGroundTile, HE::kAutoLandscapeParamRockTile,
	                          HE::kAutoLandscapeParamBombCell, HE::kAutoLandscapeParamRockSlope,
	                          HE::kAutoLandscapeParamRockBlend, HE::kAutoLandscapeParamHeightBlend,
	                          HE::kAutoLandscapeParamDirtAmount, HE::kAutoLandscapeParamDirtSize,
	                          HE::kAutoLandscapeParamSnowHeight, HE::kAutoLandscapeParamSnowBlend,
	                          HE::kAutoLandscapeParamSnowMaxSlope, HE::kAutoLandscapeParamPuddleAmount,
	                          HE::kAutoLandscapeParamPuddleMaxSlope, HE::kAutoLandscapeParamSnowColor,
	                          HE::kAutoLandscapeParamSnowLook })
	{
		const bool found = std::any_of(gen.params.begin(), gen.params.end(),
		                               [&](const HE::MatParamSlot& s) { return s.name == name; });
		CHECK_MESSAGE(found, name);
	}
	// The paint layers on top of the automatic rules: Auto first — an unpainted
	// terrain binds the (1,0,0,0) default weightmap and must resolve to it — then
	// the five textures. Six Landscape Layer Blend nodes read the weightmap (three
	// extract the weights: page 1, page 2 for snow / puddles / path, the Water channel;
	// three mix albedo / normal / mask), all with the same names.
	{
		const std::vector<std::string> names = HE::matLandscapeLayerNames(HE::kAutoLandscapePaintLayerNames);
		REQUIRE(names.size() == static_cast<size_t>(HE::kAutoLandscapePaintLayerCount));
		CHECK(names[static_cast<size_t>(HE::AutoLandscapePaintLayer::Auto)] == "Auto");
		CHECK(names[static_cast<size_t>(HE::AutoLandscapePaintLayer::Puddles)] == "Puddles");
		CHECK(gen.layerNames == names);
		CHECK(gen.glsl.find("texture(heLandscapeWeights, ") != std::string::npos);
		size_t blends = 0;
		for (const HE::MatGraphNode& n : a.graph.nodes)
			if (n.type == HE::MatNodeType::LandscapeLayerBlend) { ++blends; CHECK(n.s == HE::kAutoLandscapePaintLayerNames); }
		CHECK(blends == 6u);
	}
	// The mask views are the AUTOMATIC masks and need no weightmap — the witness
	// renders them on an unpainted terrain.
	for (HE::AutoLandscapeView v : { HE::AutoLandscapeView::MasksRockSnowWater, HE::AutoLandscapeView::MasksDirtWet })
	{
		const HE::MatShaderGen mg = HE::generateFragment(HE::buildAutoLandscapeGraph(v).graph, HE::weatherFunctionLoader());
		CHECK(mg.layerNames.empty());
		CHECK(mg.glsl.find("heLandscapeWeights") == std::string::npos);
	}

	// Puddles are an OVERLAY on the ground below, not a layer: they never read slice 4 of the arrays
	// (WetGround). Since the Thema 329 merge only the Water layer's pebbles read it: one read set,
	// 3 maps x (plain + bombed) = 6 reads. Every array read takes its slice from a constant below it.
	// Snow is MF_ProceduralSnow (Thema 329 step 2), so slice 3 is not read; positive control: slice 2 (Rock) IS.
	{
		using NT = HE::MatNodeType;
		const int wetSlice = static_cast<int>(HE::AutoLandscapeLayer::WetGround);
		int reads = 0, wetReads = 0;
		bool sawRock = false;
		for (const HE::MatGraphNode& n : a.graph.nodes)
		{
			if (n.type != NT::TextureArraySample && n.type != NT::NormalMapArraySample &&
			    n.type != NT::TextureArrayBombSample && n.type != NT::NormalMapArrayBombSample)
				continue;
			for (const HE::MatGraphLink& l : a.graph.links)
			{
				if (l.dstNode != n.id || l.dstPin != 1) continue; // pin 1 = Slice
				const HE::MatGraphNode* s = a.graph.findNode(l.srcNode);
				REQUIRE(s);
				REQUIRE(s->type == NT::ConstFloat);
				++reads;
				if (static_cast<int>(s->p[0]) == wetSlice) ++wetReads;
				CHECK(static_cast<int>(s->p[0]) != static_cast<int>(HE::AutoLandscapeLayer::Snow));
				sawRock = sawRock || static_cast<int>(s->p[0]) == static_cast<int>(HE::AutoLandscapeLayer::Rock);
			}
		}
		CHECK(wetReads == 6); // the pebbles only
		// 11 read sets (Grass, Dirt x3 variants, Rock x3 sizes, Path, Pebbles) x 3 maps x (plain + bombed) = 66
		CHECK(reads == 66);
		CHECK(sawRock);
	}

	// Grass, Dirt and Rock each read albedo + normal + mask on ONE grid (three
	// grids in total; Snow is procedural now). The uv here is a coerced
	// expression ("(nK).xy"), so count calls = all occurrences minus the definition.
	// Thema 180 Schritt 3: the layers read through the variant grid (Groups wired), which
	// is heBombGrid plus the variant numbers; the plain heBombGrid is not emitted at all.
	CHECK(countOf(gen.glsl, "void heBombGridV(") == 1u);
	// One call per seed: grass, dirt, the three rock sizes, path and pebbles = 7.
	CHECK(countOf(gen.glsl, "heBombGridV(") - countOf(gen.glsl, "void heBombGridV(") == 7u);
	CHECK(gen.glsl.find("heBombGrid(") == std::string::npos);
	REQUIRE(gen.switches.size() == 1u);
	CHECK(gen.switches[0].first == HE::kAutoLandscapeSwitchBombing);
	CHECK(gen.switches[0].second);

	// The bombing-off permutation: no grid at all, the same three slots.
	const std::map<std::string, bool> off{ { HE::kAutoLandscapeSwitchBombing, false } };
	const HE::MatShaderGen plain = HE::generateFragment(a.graph, HE::weatherFunctionLoader(), &off);
	CHECK(plain.glsl.find("heBomb") == std::string::npos);
	CHECK(plain.textureArrayMask == arrays);
	CHECK(plain.textures.size() == 4u);
	CHECK(plain.glsl != gen.glsl);

	// Lit by default; the mask views are unlit, read the same masks and need no
	// G-buffer pass.
	CHECK_FALSE(gen.glslGBuffer.empty());
	for (HE::AutoLandscapeView v : { HE::AutoLandscapeView::MasksRockSnowWater, HE::AutoLandscapeView::MasksDirtWet })
	{
		const HE::AutoLandscapeGraph m = HE::buildAutoLandscapeGraph(v);
		REQUIRE(m.graph.findNode(m.output));
		CHECK(m.graph.findNode(m.output)->p[0] == 0.0f);
		for (int id : { m.slope, m.dirtMask, m.rockMask, m.snowMask, m.flatMask, m.wetMask, m.waterMask })
			CHECK(m.graph.findNode(id) != nullptr);
		const HE::MatShaderGen mg = HE::generateFragment(m.graph, HE::weatherFunctionLoader());
		CHECK_FALSE(mg.glsl.empty());
		CHECK(mg.params.size() == static_cast<size_t>(HE::autoLandscapeParamCount(HE::autoLandscapeGroup(HE::AutoLandscapeGroupId::Mountains))));
	}

	// The graph survives its JSON (what the .hasset stores) byte for byte.
	MaterialGraph back;
	REQUIRE(HE::materialGraphFromJson(HE::materialGraphToJson(a.graph), back));
	CHECK(HE::generateFragment(back, HE::weatherFunctionLoader()).glsl == gen.glsl);
}

TEST_CASE("World Position reaches a texture and a noise in two parts, and anything else as their sum (Thema 357)")
{
	// 8 km from the world origin a float position is rounded to a millimetre, which a tiled texture next to the
	// camera shows as grain. So the position travels as (relative to a point near the camera, that point) through
	// split / combine / divide, and only the texture and the lattice noise put the two together.
	MaterialGraph g;
	const int out   = g.addNode(MatNodeType::Output);
	const int wp    = g.addNode(MatNodeType::WorldPos);
	const int split = g.addNode(MatNodeType::SplitRGBA);
	const int xz    = g.addNode(MatNodeType::CombineRGBA);
	const int tile  = g.addNode(MatNodeType::ConstFloat);
	g.findNode(tile)->p[0] = 2.0f;
	const int uv    = g.addNode(MatNodeType::Divide);
	const int tex   = g.addNode(MatNodeType::TextureSample);
	const int fbm   = g.addNode(MatNodeType::Fbm);
	g.findNode(fbm)->p[0] = 1.0f;
	CHECK(g.connect(wp, 0, split, 0));
	CHECK(g.connect(split, 0, xz, 0));
	CHECK(g.connect(split, 2, xz, 1));
	CHECK(g.connect(xz, 0, uv, 0));
	CHECK(g.connect(tile, 0, uv, 1));
	CHECK(g.connect(uv, 0, tex, 0));
	CHECK(g.connect(uv, 0, fbm, 0));
	CHECK(g.connect(tex, 0, out, 0));   // BaseColor
	CHECK(g.connect(fbm, 0, out, 3));   // Roughness
	CHECK(g.connect(wp, 0, out, 4));    // Emissive: a consumer that wants the position itself
	const std::string glsl = HE::generateFragmentGlsl(g);
	CHECK(glsl.find("vec3 heRel = vWorldLo + (vWorldHi - heOrgS);") != std::string::npos);
	CHECK(glsl.find("vec3 heOrg = heOrgS + heLight.worldOrigin.xyz;") != std::string::npos);
	CHECK(glsl.find(" + fract(") != std::string::npos);            // the texture: the origin's fraction of a tile
	CHECK(glsl.find("_k = floor(") != std::string::npos);          // the noise: the origin's whole cells to the hash
	CHECK(glsl.find(" + heOrg)") != std::string::npos);            // the plain consumer: the sum, as before
	CHECK(glsl.find("vWorldPos + heLight.worldOrigin") == std::string::npos);

	// A graph without the node pays nothing in main(); the two varyings are in every header (D3D links by register).
	MaterialGraph plain;
	const int pout = plain.addNode(MatNodeType::Output);
	const int ptex = plain.addNode(MatNodeType::TextureSample);
	CHECK(plain.connect(ptex, 0, pout, 0));
	const std::string pg = HE::generateFragmentGlsl(plain);
	CHECK(pg.find("heOrgS") == std::string::npos);
	CHECK(pg.find("layout(location = 5) flat in vec3 vWorldHi;") != std::string::npos);
}

TEST_CASE("Fract, Checker and Sine take a World Position in two parts; without one their text is unchanged (Thema 357)")
{
	// The three were left reading the rounded sum: a checker or a stripe pattern laid over the world grained
	// next to the camera 45 km out, like the textures did. Whole squares / periods of the large part fall away.
	MaterialGraph g;
	const int out   = g.addNode(MatNodeType::Output);
	const int wp    = g.addNode(MatNodeType::WorldPos);
	const int split = g.addNode(MatNodeType::SplitRGBA);
	const int xz    = g.addNode(MatNodeType::CombineRGBA);
	const int tile  = g.addNode(MatNodeType::ConstFloat);
	g.findNode(tile)->p[0] = 2.0f;
	const int uv    = g.addNode(MatNodeType::Divide);
	const int fr    = g.addNode(MatNodeType::Fract);
	const int chk   = g.addNode(MatNodeType::Checker);
	const int sn    = g.addNode(MatNodeType::Sine);
	CHECK(g.connect(wp, 0, split, 0));
	CHECK(g.connect(split, 0, xz, 0));
	CHECK(g.connect(split, 2, xz, 1));
	CHECK(g.connect(xz, 0, uv, 0));
	CHECK(g.connect(tile, 0, uv, 1));
	CHECK(g.connect(uv, 0, fr, 0));
	CHECK(g.connect(uv, 0, chk, 0));
	CHECK(g.connect(uv, 0, sn, 0));
	CHECK(g.connect(fr, 0, out, 0));    // BaseColor
	CHECK(g.connect(chk, 0, out, 3));   // Roughness
	CHECK(g.connect(sn, 0, out, 4));    // Emissive
	const std::string glsl = HE::generateFragmentGlsl(g);
	CHECK(glsl.find(" = fract(n") != std::string::npos);           // Fract: the small part ...
	CHECK(glsl.find(" + fract(((") != std::string::npos);          // ... plus the origin's fraction only
	CHECK(glsl.find(" + mod((") != std::string::npos);             // Sine: the origin's rest of a period ...
	CHECK(glsl.find(", 6.283185307));") != std::string::npos);     // ... of 2 pi
	CHECK(glsl.find(".x)) + floor(") != std::string::npos);        // Checker: the origin's fraction of a square ...
	CHECK(glsl.find(".y), 2.0);") != std::string::npos);           // ... and its whole squares counted on their own
	CHECK(glsl.find(" + heOrg)") == std::string::npos);            // nobody here reads the rounded sum

	// The same three without a position: the text every baked material has.
	MaterialGraph plain;
	const int pout = plain.addNode(MatNodeType::Output);
	const int pfr  = plain.addNode(MatNodeType::Fract);
	const int pchk = plain.addNode(MatNodeType::Checker);
	const int psn  = plain.addNode(MatNodeType::Sine);
	const int puv  = plain.addNode(MatNodeType::UV);
	CHECK(plain.connect(puv, 0, pfr, 0));
	CHECK(plain.connect(puv, 0, psn, 0));
	CHECK(plain.connect(pfr, 0, pout, 0));
	CHECK(plain.connect(pchk, 0, pout, 3));
	CHECK(plain.connect(psn, 0, pout, 4));
	const std::string pg = HE::generateFragmentGlsl(plain);
	CHECK(pg.find("mod(floor(vUV.x * ") != std::string::npos);
	CHECK(pg.find(" + fract(") == std::string::npos);
	CHECK(pg.find(" + mod(") == std::string::npos);
	CHECK(pg.find("heOrgS") == std::string::npos);

#if defined(HE_TESTS_HAVE_SHADERC)
	// The two-part forms are valid on every shading language the backends take.
	using B = HE::MaterialShaderLibrary::Backend;
	HE::MaterialShaderLibrary lib;
	const std::string full = HE::generateFragment(g).glsl;
	const uint64_t hash = std::hash<std::string>{}(full);
	for (B be : { B::Metal, B::HLSL, B::GLSL410 })
	{
		const auto& r = lib.fragment(hash ^ static_cast<uint64_t>(be), full, be);
		CHECK_MESSAGE(r.ok, "backend ", static_cast<int>(be), ": ", r.log);
	}
#endif
}

TEST_CASE("Fbm p[0] = 1 hashes on integers; the default keeps the float hash")
{
	// Thema 158 Schritt 8: heHash21 loses its fraction bits at world-space
	// lattice indices, and D3D12/Vulkan drew the auto material's dirt and puddle
	// fields blocky against D3D11/GL. The integer variant is opt-in per node so
	// every existing noise material keeps its shader text.
	auto fbmGlsl = [](float flag) {
		MaterialGraph g;
		const int out = g.addNode(MatNodeType::Output);
		const int uv  = g.addNode(MatNodeType::UV);
		const int fbm = g.addNode(MatNodeType::Fbm);
		g.findNode(fbm)->p[0] = flag;
		CHECK(g.connect(uv,  0, fbm, 0));
		CHECK(g.connect(fbm, 0, out, 0));
		return std::make_pair(g, HE::generateFragmentGlsl(g));
	};
	const auto [plainG, plain]   = fbmGlsl(0.0f);
	const auto [robustG, robust] = fbmGlsl(1.0f);
	CHECK(plain.find("heFbm(") != std::string::npos);
	CHECK(plain.find("heHash21") != std::string::npos);
	CHECK(plain.find("heFbmI") == std::string::npos);
	CHECK(plain.find("heHashI2") == std::string::npos);
	CHECK(robust.find("heFbmI(") != std::string::npos);
	CHECK(robust.find("float heHashI2(ivec2 i)") != std::string::npos);
	CHECK(robust.find("heHash21") == std::string::npos);
	CHECK(robust.find("heFbm(") == std::string::npos);
	// It is filtered by the pixel's footprint (puddles seen from far away drew as grain), the float one is not.
	CHECK(robust.find("_p, ivec2(0), min(length(dFdx(") != std::string::npos);
	CHECK(plain.find("min(length(dFdx(") == std::string::npos);

	// The flag lives in p[], which the JSON keeps although Fbm shows no widget.
	MaterialGraph back;
	REQUIRE(HE::materialGraphFromJson(HE::materialGraphToJson(robustG), back));
	CHECK(HE::generateFragmentGlsl(back) == robust);

	// Every auto-material view uses the integer hash only.
	using V = HE::AutoLandscapeView;
	for (V view : { V::Lit, V::MasksRockSnowWater, V::MasksDirtWet, V::Normal, V::Surface })
	{
		const std::string glsl = HE::generateFragment(HE::buildAutoLandscapeGraph(view).graph, HE::weatherFunctionLoader()).glsl;
		CHECK(glsl.find("heFbmI(") != std::string::npos);
		CHECK(glsl.find("heHash21") == std::string::npos);
		CHECK(glsl.find("heFbm(") == std::string::npos);
	}
}

TEST_CASE("FBM Noise Gradient: the integer fbm and its exact slope in one call")
{
	// Thema 235: the engine water took each chop layer's slope by finite differences, three
	// fbm calls; this node gives the value and the gradient from one.
	MaterialGraph g;
	const int out  = g.addNode(MatNodeType::Output);
	const int uv   = g.addNode(MatNodeType::UV);
	const int fg   = g.addNode(MatNodeType::FbmGrad);
	const int comb = g.addNode(MatNodeType::Combine3);
	CHECK(g.connect(uv, 0, fg, 0));
	CHECK(g.connect(fg, 0, comb, 0));
	CHECK(g.connect(fg, 1, comb, 1));
	CHECK(g.connect(fg, 2, comb, 2));
	CHECK(g.connect(comb, 0, out, 0));
	const std::string glsl = HE::generateFragmentGlsl(g);
	CHECK(glsl.find("heFbmIGrad(") != std::string::npos);
	CHECK(glsl.find("vec3 heValueNoiseIGrad(vec2 p, ivec2 ib)") != std::string::npos);
	CHECK(glsl.find("float heHashI2(ivec2 i)") != std::string::npos);
	CHECK(glsl.find(".x, ") != std::string::npos);   // the three pins read .x .y .z of one call
	MaterialGraph back;
	REQUIRE(HE::materialGraphFromJson(HE::materialGraphToJson(g), back));
	CHECK(HE::generateFragmentGlsl(back) == glsl);

	// The formula the GLSL carries, in C++: its gradient is the limit of the finite
	// difference the water used (step 0.04 cells), not an approximation of it.
	auto hash = [](int x, int y) {
		uint32_t vx = uint32_t(x) * 1664525u + 1013904223u, vy = uint32_t(y) * 1664525u + 1013904223u;
		vx += vy * 1664525u; vy += vx * 1664525u; vx ^= vx >> 16u; vy ^= vy >> 16u;
		vx += vy * 1664525u; vy += vx * 1664525u; vx ^= vx >> 16u; vy ^= vy >> 16u;
		return float(vx >> 8u) * (1.0f / 16777216.0f);
	};
	auto noiseGrad = [&](double px, double py, double& dx, double& dy) {
		const double fx0 = std::floor(px), fy0 = std::floor(py);
		const int ix = int(fx0), iy = int(fy0);
		const double fx = px - fx0, fy = py - fy0;
		const double ux = fx * fx * (3 - 2 * fx), uy = fy * fy * (3 - 2 * fy);
		const double dux = 6 * fx * (1 - fx), duy = 6 * fy * (1 - fy);
		const double a = hash(ix, iy), b = hash(ix + 1, iy), c = hash(ix, iy + 1), d = hash(ix + 1, iy + 1);
		dx = dux * ((b - a) + (a - b - c + d) * uy);
		dy = duy * ((c - a) + (a - b - c + d) * ux);
		return a + (b - a) * ux + (c - a) * uy + (a - b - c + d) * ux * uy;
	};
	auto fbm = [&](double px, double py, double& gx, double& gy) {
		double v = 0, amp = 0.5, s = 1;
		gx = gy = 0;
		for (int k = 0; k < 4; ++k)
		{
			double dx, dy;
			v += amp * noiseGrad(px, py, dx, dy);
			gx += amp * s * dx; gy += amp * s * dy;
			px *= 2; py *= 2; amp *= 0.5; s *= 2;
		}
		return v;
	};
	int checked = 0;
	for (int i = 0; i < 200; ++i)
	{
		const double x = 0.137 * i + 3.3, y = 0.071 * i - 7.9, h = 1e-5;
		double gx, gy, t1, t2;
		const double v0 = fbm(x, y, gx, gy);
		const double fdx = (fbm(x + h, y, t1, t2) - v0) / h, fdy = (fbm(x, y + h, t1, t2) - v0) / h;
		CHECK(gx == doctest::Approx(fdx).epsilon(1e-3).scale(1.0));
		CHECK(gy == doctest::Approx(fdy).epsilon(1e-3).scale(1.0));
		++checked;
	}
	CHECK(checked == 200);
}

// ═══ Container semantics shared with the other graph systems ═════════════════

TEST_CASE("MaterialGraph::connect REPLACES an existing link on the same input pin")
{
	// An input pin holds at most one link — the rule every graph system in the
	// engine follows (see GraphCommon/GraphModel.h). Wiring an occupied input
	// must not leave two wires racing for the same pin.
	MaterialGraph g;
	const int out = g.addNode(MatNodeType::Output);
	const int a   = g.addNode(MatNodeType::ConstColor);
	const int b   = g.addNode(MatNodeType::ConstColor);

	CHECK(g.connect(a, 0, out, HE::kMatOutputBaseColorPin));
	CHECK(g.links.size() == 1);
	CHECK(g.connect(b, 0, out, HE::kMatOutputBaseColorPin));
	REQUIRE(g.links.size() == 1);
	CHECK(g.links[0].srcNode == b);

	// The OUTPUT side is free to fan out to many inputs.
	CHECK(g.connect(b, 0, out, HE::kMatOutputEmissivePin));
	CHECK(g.links.size() == 2);
}

TEST_CASE("MaterialGraph::removeNode drops every link touching the node")
{
	MaterialGraph g;
	const int out  = g.addNode(MatNodeType::Output);
	const int col  = g.addNode(MatNodeType::ConstColor);
	const int lerp = g.addNode(MatNodeType::Lerp);
	CHECK(g.connect(col,  0, lerp, 0));
	CHECK(g.connect(lerp, 0, out,  HE::kMatOutputBaseColorPin));
	REQUIRE(g.links.size() == 2);

	g.removeNode(lerp);                 // links on BOTH sides go with it
	CHECK(g.findNode(lerp) == nullptr);
	CHECK(g.links.empty());
}

TEST_CASE("MaterialGraph never reuses a node id after removeNode")
{
	MaterialGraph g;
	const int a = g.addNode(MatNodeType::ConstFloat);
	const int b = g.addNode(MatNodeType::ConstFloat);
	g.removeNode(a);
	g.removeNode(b);
	const int c = g.addNode(MatNodeType::ConstFloat);
	CHECK(c != a);
	CHECK(c != b);
	CHECK(c > b);
}

// ═══ Parameter budget ════════════════════════════════════════════════════════

TEST_CASE("More than kMatMaxParams parameters never index past the HeParams array")
{
	// REGRESSION: the layout used to be clamped only AFTER the shader text was
	// built, so an over-budget graph emitted heParams.v[kMatMaxParams] (and up) against a
	// `vec4 v[kMatMaxParams]` declaration — an out-of-bounds read in the generated shader.
	// The budget is now enforced before emission: surplus params bake their
	// authored default as a literal instead.
	// kMatMaxParams + 4 distinct named float params, chained through Adds so every one of them
	// is actually reached (and therefore slotted) during emission.
	MaterialGraph g;
	const int out = g.addNode(MatNodeType::Output);
	int acc = -1;
	for (int i = 0; i < HE::kMatMaxParams + 4; ++i)
	{
		const int p = g.addNode(MatNodeType::ParamFloat);
		g.findNode(p)->s    = "P" + std::to_string(i);
		g.findNode(p)->p[0] = 0.25f + (float)i; // authored default, baked when over budget
		if (acc < 0) { acc = p; continue; }
		const int a = g.addNode(MatNodeType::Add);
		CHECK(g.connect(acc, 0, a, 0));
		CHECK(g.connect(p,   0, a, 1));
		acc = a;
	}
	CHECK(g.connect(acc, 0, out, HE::kMatOutputBaseColorPin));

	const HE::MatShaderGen gen = HE::generateFragment(g);
	CHECK((int)gen.params.size() == HE::kMatMaxParams);

	// No slot index at or beyond the array length appears in the emitted GLSL.
	for (int i = HE::kMatMaxParams; i < HE::kMatMaxParams + 8; ++i)
	{
		const std::string oob = "heParams.v[" + std::to_string(i) + "]";
		CHECK(gen.glsl.find(oob) == std::string::npos);
	}
	// The last in-budget slot IS used, so the test is actually exercising the cap.
	CHECK(gen.glsl.find("heParams.v[" + std::to_string(HE::kMatMaxParams - 1) + "]")
	      != std::string::npos);
	// And the declared array is exactly kMatMaxParams long.
	CHECK(gen.glsl.find("vec4 v[" + std::to_string(HE::kMatMaxParams) + "]")
	      != std::string::npos);
	// Surplus params are baked: their node comment survives without a UBO read.
	CHECK(gen.glsl.find("// param: P" + std::to_string(HE::kMatMaxParams + 3)) != std::string::npos);
}

TEST_CASE("Exactly kMatMaxParams parameters still all get real UBO slots")
{
	MaterialGraph g;
	const int out = g.addNode(MatNodeType::Output);
	int acc = -1;
	for (int i = 0; i < HE::kMatMaxParams; ++i)
	{
		const int p = g.addNode(MatNodeType::ParamFloat);
		g.findNode(p)->s = "Q" + std::to_string(i);
		if (acc < 0) { acc = p; continue; }
		const int a = g.addNode(MatNodeType::Add);
		CHECK(g.connect(acc, 0, a, 0));
		CHECK(g.connect(p,   0, a, 1));
		acc = a;
	}
	CHECK(g.connect(acc, 0, out, HE::kMatOutputBaseColorPin));

	const HE::MatShaderGen gen = HE::generateFragment(g);
	CHECK((int)gen.params.size() == HE::kMatMaxParams);
	for (int i = 0; i < HE::kMatMaxParams; ++i)
		CHECK(gen.glsl.find("heParams.v[" + std::to_string(i) + "]") != std::string::npos);
}

// ═══ On-disk format ══════════════════════════════════════════════════════════

TEST_CASE("materialGraphFromJson loads a hand-written OLD-format document")
{
	// The shape the shipped editor writes: compact dump, node type by NAME, links
	// as OBJECTS {sn,sp,dn,dp}, optional s/g/tt keys, no "comments" array at all.
	// Kept as a literal so refactoring the writer can never quietly redefine what
	// still loads.
	const std::string old =
		R"J({"version":2,"nextId":4,)J"
		R"J("nodes":[{"id":1,"type":"Output","p":[1.0,0.0,0.5,0.0],"x":380.0,"y":120.0},)J"
		R"J({"id":2,"type":"Color","p":[0.8,0.4,0.2,0.0],"x":80.0,"y":120.0},)J"
		R"J({"id":3,"type":"Param (Float)","p":[0.5,0.0,1.0,0.0],"x":80.0,"y":260.0,)J"
		R"J("s":"Gloss","g":"Surface","tt":"how shiny"}],)J"
		R"J("links":[{"sn":2,"sp":0,"dn":1,"dp":0},{"sn":3,"sp":0,"dn":1,"dp":3}]})J";

	MaterialGraph g;
	REQUIRE(HE::materialGraphFromJson(old, g));
	REQUIRE(g.nodes.size() == 3);
	CHECK(g.nodes[0].type == MatNodeType::Output);
	CHECK(g.nodes[2].s       == "Gloss");
	CHECK(g.nodes[2].group   == "Surface");
	CHECK(g.nodes[2].tooltip == "how shiny");
	REQUIRE(g.links.size() == 2);
	CHECK(g.links[0].dstPin == HE::kMatOutputBaseColorPin);
	CHECK(g.links[1].dstPin == HE::kMatOutputRoughnessPin);
	CHECK(g.comments.empty());
	CHECK(g.nextId == 4);

	const HE::MatShaderGen gen = HE::generateFragment(g);
	REQUIRE(gen.params.size() == 1);
	CHECK(gen.params[0].name == "Gloss");
}

TEST_CASE("materialGraphFromJson repairs nextId when a saved id is >= it")
{
	const std::string json =
		R"({"version":2,"nextId":1,"nodes":[{"id":9,"type":"Output","p":[1.0,0.0,0.5,0.0]}],"links":[]})";
	MaterialGraph g;
	REQUIRE(HE::materialGraphFromJson(json, g));
	CHECK(g.nextId == 10);
	CHECK(g.addNode(MatNodeType::ConstFloat) == 10);
}

// ─── matGraphApproxSurface: StaticSwitch permutations ────────────────────────
// The GI-hit approx fold must take the SAME branch codegen takes: the override
// map beats the node default, and only the taken input contributes. A switch
// instance whose permutation swaps the BaseColor path must reflect its own
// colour, not the parent default's.
TEST_CASE("matGraphApproxSurface folds the taken StaticSwitch branch")
{
	HE::MaterialGraph g = HE::MaterialGraph::makeDefault(); // Output + ConstColor→BaseColor
	int outId = 0, redId = 0;
	for (auto& n : g.nodes)
	{
		if (n.type == HE::MatNodeType::Output)     outId = n.id;
		if (n.type == HE::MatNodeType::ConstColor) redId = n.id;
	}
	// Default ConstColor becomes the FALSE branch (red).
	HE::MatGraphNode* red = g.findNode(redId);
	REQUIRE(red != nullptr);
	red->p[0] = 1.0f; red->p[1] = 0.0f; red->p[2] = 0.0f;
	g.disconnectInput(outId, HE::kMatOutputBaseColorPin);

	const int swId = g.addNode(HE::MatNodeType::StaticSwitch);
	HE::MatGraphNode* sw = g.findNode(swId);
	REQUIRE(sw != nullptr);
	sw->s    = "ColorSwitch";
	sw->p[0] = 0.0f; // default OFF → False branch
	const int blueId = g.addNode(HE::MatNodeType::ConstColor);
	HE::MatGraphNode* blue = g.findNode(blueId);
	REQUIRE(blue != nullptr);
	blue->p[0] = 0.0f; blue->p[1] = 0.0f; blue->p[2] = 1.0f;

	REQUIRE(g.connect(blueId, 0, swId, 0)); // True  → blue
	REQUIRE(g.connect(redId,  0, swId, 1)); // False → red
	REQUIRE(g.connect(swId, 0, outId, HE::kMatOutputBaseColorPin));

	// Node default (OFF) → red.
	const HE::MatApproxSurface def = HE::matGraphApproxSurface(g);
	CHECK(def.baseColor[0] == doctest::Approx(1.0f));
	CHECK(def.baseColor[2] == doctest::Approx(0.0f));

	// Instance permutation ON → blue.
	std::map<std::string, bool> ov{ { "ColorSwitch", true } };
	const HE::MatApproxSurface on = HE::matGraphApproxSurface(g, &ov);
	CHECK(on.baseColor[0] == doctest::Approx(0.0f));
	CHECK(on.baseColor[2] == doctest::Approx(1.0f));

	// Explicit OFF override behaves like the default.
	ov["ColorSwitch"] = false;
	const HE::MatApproxSurface off = HE::matGraphApproxSurface(g, &ov);
	CHECK(off.baseColor[0] == doctest::Approx(1.0f));
}

// ─── matGraphApproxSurface: procedural chains + landscape layers ──────────────
// The fold is what colours a GI ray hit (there is no material evaluation at a
// BVH/TLAS hit — see HE::giInstanceSurface). Anything it cannot fold reflects
// plain white, so a generator in the chain used to whiten the WHOLE pin.

TEST_CASE("matGraphApproxSurface folds the procedural generators to their mean")
{
	auto pinnedTo = [](HE::MatNodeType gen)
	{
		MaterialGraph g;
		const int outId = g.addNode(MatNodeType::Output);
		const int genId = g.addNode(gen);
		REQUIRE(g.connect(genId, 0, outId, HE::kMatOutputBaseColorPin));
		return HE::matGraphApproxSurface(g).baseColor[0];
	};
	// heValueNoise: uniform hash → 0.5. heFbm/heFbm3: four octaves with
	// amplitudes 0.5+0.25+0.125+0.0625 = 0.9375, so 0.9375 × 0.5. Checker: 0/1.
	CHECK(pinnedTo(MatNodeType::ValueNoise)   == doctest::Approx(0.5f));
	CHECK(pinnedTo(MatNodeType::Fbm)          == doctest::Approx(0.46875f));
	CHECK(pinnedTo(MatNodeType::NoiseTexture) == doctest::Approx(0.46875f));
	CHECK(pinnedTo(MatNodeType::Checker)      == doctest::Approx(0.5f));

	// The real point: `Colour × Noise` keeps the COLOUR. Before, one unfoldable
	// generator made the whole pin fall back to white.
	MaterialGraph g;
	const int outId = g.addNode(MatNodeType::Output);
	const int col   = g.addNode(MatNodeType::ConstColor);
	g.findNode(col)->p[0] = 0.2f; g.findNode(col)->p[1] = 0.8f; g.findNode(col)->p[2] = 0.4f;
	const int fbm = g.addNode(MatNodeType::Fbm);
	const int mul = g.addNode(MatNodeType::Multiply);
	REQUIRE(g.connect(col, 0, mul, 0));
	REQUIRE(g.connect(fbm, 0, mul, 1));
	REQUIRE(g.connect(mul, 0, outId, HE::kMatOutputBaseColorPin));
	const HE::MatApproxSurface ap = HE::matGraphApproxSurface(g);
	CHECK(ap.baseColor[0] == doctest::Approx(0.2f * 0.46875f));
	CHECK(ap.baseColor[1] == doctest::Approx(0.8f * 0.46875f));
	CHECK(ap.baseColor[2] == doctest::Approx(0.4f * 0.46875f));
}

TEST_CASE("matGraphApproxSurface splits a Landscape Layer Blend into its layers")
{
	// The shape of a real landscape material: layer 1 = green × fbm mottling,
	// layer 2 = flat red, blended by the terrain's painted weightmap.
	MaterialGraph g;
	const int outId = g.addNode(MatNodeType::Output);
	const int blend = g.addNode(MatNodeType::LandscapeLayerBlend);
	g.findNode(blend)->s = "Layer 1\nLayer 2";
	const int green = g.addNode(MatNodeType::ConstColor);
	g.findNode(green)->p[0] = 0.0f; g.findNode(green)->p[1] = 1.0f; g.findNode(green)->p[2] = 0.0f;
	const int fbm = g.addNode(MatNodeType::Fbm);
	const int mul = g.addNode(MatNodeType::Multiply);
	const int red = g.addNode(MatNodeType::ConstColor);
	g.findNode(red)->p[0] = 1.0f; g.findNode(red)->p[1] = 0.0f; g.findNode(red)->p[2] = 0.0f;
	REQUIRE(g.connect(green, 0, mul,   0));
	REQUIRE(g.connect(fbm,   0, mul,   1));
	REQUIRE(g.connect(mul,   0, blend, 0)); // Layer 1
	REQUIRE(g.connect(red,   0, blend, 1)); // Layer 2
	REQUIRE(g.connect(blend, 0, outId, HE::kMatOutputBaseColorPin));

	const HE::MatApproxSurface ap = HE::matGraphApproxSurface(g);
	REQUIRE(ap.layerCount == 2);
	// Per-layer folds survive separately, so a consumer holding the terrain's
	// paint can reproduce THAT terrain's colour.
	CHECK(ap.layerColor[0][1] == doctest::Approx(0.46875f)); // green × fbm mean
	CHECK(ap.layerColor[0][0] == doctest::Approx(0.0f));
	CHECK(ap.layerColor[1][0] == doctest::Approx(1.0f));     // flat red
	CHECK(ap.layerColor[1][1] == doctest::Approx(0.0f));
	// baseColor is the paint-agnostic fallback: the average over the layers —
	// and crucially NOT white, which is what it used to be.
	CHECK(ap.baseColor[0] == doctest::Approx(0.5f));
	CHECK(ap.baseColor[1] == doctest::Approx(0.46875f * 0.5f));
	CHECK(ap.baseColor[2] == doctest::Approx(0.0f));
}

TEST_CASE("Landscape layer split ignores unconnected layers, and needs one that folds")
{
	MaterialGraph g;
	const int outId = g.addNode(MatNodeType::Output);
	const int blend = g.addNode(MatNodeType::LandscapeLayerBlend);
	g.findNode(blend)->s = "A\nB\nC";
	const int blue = g.addNode(MatNodeType::ConstColor);
	g.findNode(blue)->p[0] = 0.0f; g.findNode(blue)->p[1] = 0.0f; g.findNode(blue)->p[2] = 1.0f;
	REQUIRE(g.connect(blue,  0, blend, 1)); // only layer B authored
	REQUIRE(g.connect(blend, 0, outId, HE::kMatOutputBaseColorPin));

	const HE::MatApproxSurface ap = HE::matGraphApproxSurface(g);
	REQUIRE(ap.layerCount == 3);
	CHECK(ap.layerColor[1][2] == doctest::Approx(1.0f));
	// The average skips the unauthored layers instead of dragging in black…
	CHECK(ap.baseColor[2] == doctest::Approx(1.0f));
	// …and the unauthored ones stand in with that average, never white.
	CHECK(ap.layerColor[0][2] == doctest::Approx(1.0f));
	CHECK(ap.layerColor[2][2] == doctest::Approx(1.0f));

	// A layer the fold genuinely cannot evaluate (a texture) leaves no split at
	// all — the caller keeps its own default rather than inventing a colour.
	MaterialGraph t;
	const int tOut   = t.addNode(MatNodeType::Output);
	const int tBlend = t.addNode(MatNodeType::LandscapeLayerBlend);
	t.findNode(tBlend)->s = "Only";
	const int tex = t.addNode(MatNodeType::TextureSample);
	REQUIRE(t.connect(tex,    0, tBlend, 0));
	REQUIRE(t.connect(tBlend, 0, tOut,   HE::kMatOutputBaseColorPin));
	const HE::MatApproxSurface tap = HE::matGraphApproxSurface(t);
	CHECK(tap.layerCount == 0);
	CHECK(tap.baseColor[0] == doctest::Approx(1.0f)); // unchanged default
}

// ═══ Material domain ═════════════════════════════════════════════════════════
// A UI material is drawn in screen space after the scene: there is no light to
// shade it with, no world position to fog it against and no G-buffer to write.
// The domain is what says so — before it, a lit material on a widget was shaded
// by a stand-in sun and fogged as if the pixel it sits on were that many world
// units from the camera.

TEST_CASE("Material domain: the UI domain generates an unlit, G-buffer-less shader")
{
	MaterialGraph g;
	const int outId = g.addNode(MatNodeType::Output);
	const int col   = g.addNode(MatNodeType::ConstColor);
	g.findNode(col)->p[0] = 1.0f;
	REQUIRE(g.connect(col, 0, outId, HE::kMatOutputBaseColorPin));

	// Surface (the default) is unchanged: lit, fogged, with a G-buffer variant.
	g.findNode(outId)->p[0] = 1.0f;   // Lit
	HE::MatShaderGen surf = HE::generateFragment(g);
	CHECK(surf.domain == static_cast<uint8_t>(HE::MatDomain::Surface));
	CHECK(surf.glsl.find("heLitP") != std::string::npos);
	CHECK(surf.glsl.find("heApplyFog") != std::string::npos);
	CHECK_FALSE(surf.glslGBuffer.empty());

	// The same graph in the UI domain: no lighting call, no fog, no G-buffer —
	// and the Lit toggle cannot bring them back.
	g.findNode(outId)->p[3] = static_cast<float>(HE::MatDomain::UserInterface);
	HE::MatShaderGen ui = HE::generateFragment(g);
	CHECK(ui.domain == static_cast<uint8_t>(HE::MatDomain::UserInterface));
	CHECK(ui.glsl.find("heLitP") == std::string::npos);
	CHECK(ui.glsl.find("heApplyFog") == std::string::npos);
	CHECK(ui.glslGBuffer.empty());
	CHECK_FALSE(ui.glsl.empty());
	// It still computes the graph: the colour is the pixel.
	CHECK(ui.glsl.find("oColor") != std::string::npos);

	// Nonsense in p[3] is the Surface domain, not an enum that does not exist.
	g.findNode(outId)->p[3] = 42.0f;
	CHECK(HE::generateFragment(g).domain == static_cast<uint8_t>(HE::MatDomain::Surface));

	CHECK(std::string(HE::matDomainName(HE::MatDomain::UserInterface)) == "User Interface");
	CHECK(std::string(HE::matDomainName(HE::MatDomain::Surface)) == "Surface");
}

TEST_CASE("Material domain: it survives the graph's JSON, old graphs stay Surface")
{
	MaterialGraph g;
	const int outId = g.addNode(MatNodeType::Output);
	g.findNode(outId)->p[3] = static_cast<float>(HE::MatDomain::UserInterface);

	MaterialGraph r;
	REQUIRE(HE::materialGraphFromJson(HE::materialGraphToJson(g), r));
	REQUIRE(r.findNode(outId) != nullptr);
	CHECK(r.findNode(outId)->p[3] == doctest::Approx(1.0f));
	CHECK(HE::generateFragment(r).domain == static_cast<uint8_t>(HE::MatDomain::UserInterface));

	// A document written before domains existed has no p[3] to read: it loads as
	// Surface, which is what it was.
	MaterialGraph old;
	REQUIRE(HE::materialGraphFromJson(
		R"J({"nextId":2,"nodes":[{"id":1,"type":"Output","p":[1.0,0.0,0.5],"x":0.0,"y":0.0}],"links":[]})J",
		old));
	REQUIRE(old.findNode(1) != nullptr);
	CHECK(HE::generateFragment(old).domain == static_cast<uint8_t>(HE::MatDomain::Surface));
}

#if defined(HE_TESTS_HAVE_SHADERC)
TEST_CASE("A UI-domain material cross-compiles for Metal and GL")
{
	MaterialGraph g;
	const int outId = g.addNode(MatNodeType::Output);
	g.findNode(outId)->p[3] = static_cast<float>(HE::MatDomain::UserInterface);
	const int uv   = g.addNode(MatNodeType::UV);
	const int fbm  = g.addNode(MatNodeType::Fbm);
	REQUIRE(g.connect(uv,  0, fbm,   0));
	REQUIRE(g.connect(fbm, 0, outId, HE::kMatOutputBaseColorPin));

	const HE::MatShaderGen gen = HE::generateFragment(g);
	REQUIRE_FALSE(gen.glsl.empty());

	HE::MaterialShaderLibrary lib;
	using B = HE::MaterialShaderLibrary::Backend;
	const auto& mtl = lib.fragment(1234u, gen.glsl, B::Metal);
	INFO(mtl.log);
	CHECK(mtl.ok);
	const auto& gl = lib.fragment(1234u, gen.glsl, B::GLSL410);
	INFO(gl.log);
	CHECK(gl.ok);
	// The UI vertex stub it pairs with on both backends.
	CHECK(lib.uiVertex(B::Metal).ok);
	CHECK(lib.uiVertex(B::GLSL410).ok);
}
#endif

// ═══ Backdrop: what is behind the element (D5 Schicht 1) ══════════════════════
TEST_CASE("Backdrop samples the snapshot in the UI domain and nothing outside it")
{
	auto build = [](HE::MatDomain domain)
	{
		MaterialGraph g;
		const int outId = g.addNode(MatNodeType::Output);
		g.findNode(outId)->p[3] = static_cast<float>(domain);
		const int bd = g.addNode(MatNodeType::Backdrop);
		g.findNode(bd)->p[0] = 12.0f;
		REQUIRE(g.connect(bd, 0, outId, HE::kMatOutputBaseColorPin));
		return HE::generateFragment(g).glsl;
	};

	const std::string ui = build(HE::MatDomain::UserInterface);
	CHECK(ui.find("uniform sampler2D heBackdrop") != std::string::npos);
	CHECK(ui.find("heBackdropBlur(") != std::string::npos);
	// It reads its place from the ELEMENT, never from gl_FragCoord: that one's
	// origin differs between GLSL and MSL, and a mirrored backdrop is the bug
	// nobody sees in a screenshot of a symmetric window.
	CHECK(ui.find("heUI.rect.zw + vUV") != std::string::npos);
	// The block grew a fourth row for it — and the non-UI CONSTANT has to grow
	// with it, or every Surface graph with an Element node stops compiling.
	CHECK(ui.find("vec4 screen;") != std::string::npos);

	const std::string surf = build(HE::MatDomain::Surface);
	CHECK(surf.find("heBackdrop") == std::string::npos);

	// The constant stand-in outside the UI domain has to carry the new row too,
	// or every Surface graph with an Element node stops compiling. Backdrop
	// alone does not ask for the block there (it answers black), so this needs
	// a node that does.
	MaterialGraph s;
	const int sOut = s.addNode(MatNodeType::Output);
	const int size = s.addNode(MatNodeType::ElementSize);
	REQUIRE(s.connect(size, 0, sOut, HE::kMatOutputBaseColorPin));
	CHECK(HE::generateFragment(s).glsl.find(
		"struct HeUIBlock { vec4 rect; vec4 radius; vec4 state; vec4 screen; };")
	      != std::string::npos);
}

#if defined(HE_TESTS_HAVE_SHADERC)
TEST_CASE("A Backdrop material cross-compiles for Metal and GL")
{
	MaterialGraph g;
	const int outId = g.addNode(MatNodeType::Output);
	g.findNode(outId)->p[3] = static_cast<float>(HE::MatDomain::UserInterface);
	const int bd  = g.addNode(MatNodeType::Backdrop);
	const int st  = g.addNode(MatNodeType::ElementState);
	const int sdf = g.addNode(MatNodeType::RoundedRectSDF);
	const int mul = g.addNode(MatNodeType::Multiply);
	// Frosted glass that brightens on hover: the two halves of Schicht 1 wired
	// into one graph, which is the combination the shipped Glass function is.
	REQUIRE(g.connect(bd,  0, mul,   0));
	REQUIRE(g.connect(st,  0, mul,   1));
	REQUIRE(g.connect(mul, 0, outId, HE::kMatOutputBaseColorPin));
	REQUIRE(g.connect(sdf, 1, outId, HE::kMatOutputOpacityPin));

	const HE::MatShaderGen gen = HE::generateFragment(g);
	REQUIRE_FALSE(gen.glsl.empty());
	HE::MaterialShaderLibrary lib;
	using B = HE::MaterialShaderLibrary::Backend;
	const auto& mtl = lib.fragment(0xBD01u, gen.glsl, B::Metal);
	INFO(mtl.log);
	CHECK(mtl.ok);
	const auto& gl = lib.fragment(0xBD01u, gen.glsl, B::GLSL410);
	INFO(gl.log);
	CHECK(gl.ok);
}
#endif

// ═══ The shipped UI effect library (D5 Schicht 1, docs/he-apps-plan.md) ══════
// EditorDeps/EngineContent/MaterialFunctions is generated by matfn_gen and
// COMMITTED, so nothing rebuilds it on the way to this test — which is exactly
// why it needs one. Every project inherits these nine, and a function whose
// input has no default, or which no longer compiles for a backend, is silent
// until someone drops it into a graph.

#ifdef HE_EDITOR_DEPS_DIR
namespace
{
// Load the whole library once: name → its graph. Deliberately not a per-test
// helper that reloads — ContentManager hands out pointers into a dense vector,
// and the NEXT loadAsset invalidates every one of them (asset-pointer lifetime).
// So: load everything, then read everything, then let the manager go.
std::map<std::string, MaterialGraph> loadEngineEffects(std::vector<std::string>& namesOut)
{
	const std::filesystem::path dir =
		std::filesystem::path(HE_EDITOR_DEPS_DIR) / "EngineContent" / "MaterialFunctions";
	REQUIRE(std::filesystem::is_directory(dir));

	namesOut.clear();
	for (const auto& entry : std::filesystem::directory_iterator(dir))
		if (entry.path().extension() == ".hasset")
			namesOut.push_back(entry.path().filename().string());
	std::sort(namesOut.begin(), namesOut.end());

	ContentManager cm(dir.string());
	std::vector<HE::UUID> ids;
	for (const std::string& file : namesOut)
	{
		const HE::UUID id = cm.loadAsset(file);
		REQUIRE(id != HE::UUID{});
		ids.push_back(id);
	}

	std::map<std::string, MaterialGraph> out;
	for (size_t i = 0; i < ids.size(); ++i)
	{
		const MaterialFunctionAsset* fn = cm.getMaterialFunction(ids[i]);
		REQUIRE(fn);
		MaterialGraph g;
		REQUIRE(HE::materialGraphFromJson(fn->nodeGraphJson, g));
		out.emplace(namesOut[i], std::move(g));
	}
	return out;
}

// A material that does nothing but call one of them, with no pin wired — the
// state an effect is in the second after it is dropped onto a widget.
MaterialGraph callerFor(const std::string& fnPath, HE::MatDomain domain)
{
	MaterialGraph g;
	const int out = g.addNode(MatNodeType::Output);
	g.findNode(out)->p[3] = static_cast<float>(domain);
	const int call = g.addNode(MatNodeType::FunctionCall);
	g.findNode(call)->s = fnPath;
	CHECK(g.connect(call, 0, out, HE::kMatOutputBaseColorPin));
	return g;
}
} // namespace

TEST_CASE("Engine UI effects: every shipped function has an interface a caller can use")
{
	std::vector<std::string> names;
	const std::map<std::string, MaterialGraph> fns = loadEngineEffects(names);
	// The plan's nine. A tenth is welcome and has to be looked at: this number
	// is the prompt to check it against the list, not a cap.
	CHECK(names.size() == 9);

	for (const auto& [name, fn] : fns)
	{
		CAPTURE(name);
		std::vector<HE::MatPinDesc> ins, outs;
		HE::matFunctionPins(fn, ins, outs);
		// No outputs = a call node that can only emit magenta.
		CHECK_FALSE(outs.empty());
		CHECK_FALSE(ins.empty());

		for (const HE::MatGraphNode& n : fn.nodes)
		{
			CAPTURE(n.s);
			// An input without an authored default falls back to the blanket
			// 0.5, i.e. "blur by half a pixel" — the generator warns, this
			// fails. That contract is the whole reason the library is usable
			// before anything is wired.
			if (n.type == MatNodeType::FnInput)
				CHECK(n.p[2] >= 0.5f);
			// The library is FLAT (matfn_gen's rule 2): a nested call would
			// have to name its target by content-relative path, which is a
			// second resolution path nothing here tests.
			CHECK(n.type != MatNodeType::FunctionCall);
		}
		// Every interface pin is named — the name IS the documentation on the
		// call node, and an empty one shows up as a blank pin.
		for (const HE::MatPinDesc& p : ins)  CHECK(std::string(p.name).size() > 0);
		for (const HE::MatPinDesc& p : outs) CHECK(std::string(p.name).size() > 0);
	}
}

TEST_CASE("Engine UI effects: an unwired call emits real code, not the magenta placeholder")
{
	std::vector<std::string> names;
	const std::map<std::string, MaterialGraph> fns = loadEngineEffects(names);
	HE::MatFunctionLoader loader = [&](const std::string& path) -> const MaterialGraph*
	{
		const auto it = fns.find(path);
		return it == fns.end() ? nullptr : &it->second;
	};

	for (const std::string& name : names)
	{
		CAPTURE(name);
		const MaterialGraph g = callerFor(name, HE::MatDomain::UserInterface);
		const HE::MatShaderGen gen = HE::generateFragment(g, loader);
		REQUIRE_FALSE(gen.glsl.empty());
		CHECK(gen.glsl.find("// missing function") == std::string::npos);
		CHECK(gen.glsl.find("// recursive") == std::string::npos);
		CHECK(gen.glsl.find("function has no output") == std::string::npos);
		CHECK(gen.domain == static_cast<uint8_t>(HE::MatDomain::UserInterface));
		// A shipped effect exposes its knobs as function INPUTS, never as Param
		// nodes: those would land in the calling material's parameter panel under
		// a fixed name, collide when the effect is used twice, and eat the
		// 16-slot budget for a value the caller cannot even see is there.
		CHECK(gen.params.empty());
	}

	// The defaults are actually in the code: Frosted Glass blurs by its
	// authored 14 px with nothing wired, not by the blanket 0.5.
	const MaterialGraph g = callerFor("FrostedGlass.hasset", HE::MatDomain::UserInterface);
	const std::string glsl = HE::generateFragment(g, loader).glsl;
	CHECK(glsl.find("14.000000") != std::string::npos);
	CHECK(glsl.find("heBackdropBlur") != std::string::npos);
}

TEST_CASE("A Function Input's default reaches an unwired caller pin, and only when authored")
{
	// The mechanism the library rests on, on a graph small enough to read.
	MaterialGraph fn;
	const int in   = fn.addNode(MatNodeType::FnInput);
	fn.findNode(in)->s = "Amount";
	fn.findNode(in)->p[0] = 0.0f;   // Float
	const int fout = fn.addNode(MatNodeType::FnOutput);
	fn.findNode(fout)->s = "Out";
	fn.findNode(fout)->p[0] = 0.0f;
	CHECK(fn.connect(in, 0, fout, 0));

	HE::MatFunctionLoader loader = [&](const std::string&) -> const MaterialGraph* { return &fn; };
	const MaterialGraph caller = callerFor("Fn.hasset", HE::MatDomain::Surface);

	// No default authored (p[2] == 0): the old blanket 0.5 stands, so graphs
	// written before defaults existed keep the shader they always had.
	std::vector<HE::MatPinDesc> ins, outs;
	HE::matFunctionPins(fn, ins, outs);
	REQUIRE(ins.size() == 1);
	CHECK(ins[0].def == HE::kMatFnInputLegacyDefault);
	CHECK(HE::generateFragment(caller, loader).glsl.find("0.500000") != std::string::npos);

	// Authored: the number the function asked for.
	fn.findNode(in)->p[1] = 12.0f;
	fn.findNode(in)->p[2] = 1.0f;
	HE::matFunctionPins(fn, ins, outs);
	CHECK(ins[0].def == 12.0f);
	CHECK(HE::generateFragment(caller, loader).glsl.find("12.000000") != std::string::npos);

	// A WIRED pin still wins over the default — the default is a fallback, not
	// an override.
	MaterialGraph wired = caller;
	const int k = wired.addNode(MatNodeType::ConstFloat);
	wired.findNode(k)->p[0] = 3.0f;
	int callId = 0;
	for (const HE::MatGraphNode& n : wired.nodes)
		if (n.type == MatNodeType::FunctionCall) callId = n.id;
	CHECK(wired.connect(k, 0, callId, 0));
	const std::string glsl = HE::generateFragment(wired, loader).glsl;
	CHECK(glsl.find("3.000000") != std::string::npos);
	CHECK(glsl.find("12.000000") == std::string::npos);
}

#if defined(HE_TESTS_HAVE_SHADERC)
TEST_CASE("Engine UI effects: every shipped function cross-compiles for Metal and GL")
{
	std::vector<std::string> names;
	const std::map<std::string, MaterialGraph> fns = loadEngineEffects(names);
	HE::MatFunctionLoader loader = [&](const std::string& path) -> const MaterialGraph*
	{
		const auto it = fns.find(path);
		return it == fns.end() ? nullptr : &it->second;
	};

	HE::MaterialShaderLibrary lib;
	using B = HE::MaterialShaderLibrary::Backend;
	// BOTH domains: Backdrop is the one node whose emitted text depends on the
	// domain (a sampler inside the UI pass, black outside it), so a library that
	// only compiled as UI would break the day someone dropped Frosted Glass on a
	// mesh — which the node explicitly permits.
	for (const HE::MatDomain domain : { HE::MatDomain::UserInterface, HE::MatDomain::Surface })
	{
		for (const std::string& name : names)
		{
			CAPTURE(name);
			CAPTURE(static_cast<int>(domain));
			const MaterialGraph g = callerFor(name, domain);
			const std::string glsl = HE::generateFragment(g, loader).glsl;
			REQUIRE_FALSE(glsl.empty());
			const uint64_t hash = std::hash<std::string>{}(glsl);
			const auto& mtl = lib.fragment(hash, glsl, B::Metal);
			CHECK_MESSAGE(mtl.ok, "MSL compile failed: ", mtl.log);
			const auto& gl = lib.fragment(hash, glsl, B::GLSL410);
			CHECK_MESSAGE(gl.ok, "GLSL compile failed: ", gl.log);
		}
	}
}

// The ready-made UI materials (Thema 342) are picked from a slot by people who
// never open the material editor, so nobody would see the compile error: each
// goes through the real cross-compiler for every backend that has one.
TEST_CASE("UI effect materials: every one cross-compiles for Metal, GL, D3D and Vulkan")
{
	HE::MaterialShaderLibrary lib;
	using B = HE::MaterialShaderLibrary::Backend;
	for (int i = 0; i < static_cast<int>(HE::UIEffectMaterial::COUNT); ++i)
	{
		const auto kind = static_cast<HE::UIEffectMaterial>(i);
		CAPTURE(std::string(HE::uiEffectMaterialName(kind)));
		const std::string glsl = HE::generateFragment(HE::buildUIEffectMaterial(kind)).glsl;
		REQUIRE_FALSE(glsl.empty());
		const uint64_t hash = std::hash<std::string>{}(glsl);
		for (const B backend : { B::Metal, B::GLSL410, B::HLSL, B::SpirV })
		{
			CAPTURE(static_cast<int>(backend));
			const auto& out = lib.fragment(hash, glsl, backend);
			CHECK_MESSAGE(out.ok, "cross-compile failed: ", out.log);
		}
	}
}

// …and the one the engine builds by itself from an element's state effects,
// which nobody ever sees as a graph at all: every effect, on every state.
TEST_CASE("UI state effect material: all effects on all states cross-compile for Metal, GL, D3D and Vulkan")
{
	HE::UIStateEffect fx[static_cast<int>(HE::UIEffectState::COUNT)];
	for (HE::UIStateEffect& e : fx)
	{ e.glow = { 0.4f, 0.7f, 1.0f, 0.8f }; e.sheen = 0.5f; e.desaturate = 0.5f; }
	const std::string glsl = HE::generateFragment(HE::buildUIStateEffectMaterial(fx)).glsl;
	REQUIRE_FALSE(glsl.empty());
	HE::MaterialShaderLibrary lib;
	using B = HE::MaterialShaderLibrary::Backend;
	for (const B backend : { B::Metal, B::GLSL410, B::HLSL, B::SpirV })
	{
		CAPTURE(static_cast<int>(backend));
		const auto& out = lib.fragment(std::hash<std::string>{}(glsl), glsl, backend);
		CHECK_MESSAGE(out.ok, "cross-compile failed: ", out.log);
	}
}
#endif

TEST_CASE("The shipped UI effect materials are exactly what the builders make")
{
	// Generated (mat_gen) and committed, like the auto landscape below: a change
	// to UIEffectMaterials.cpp without re-running the generator would ship the
	// old graph. Also pins the UUID a widget's Material slot resolves to and
	// that the file carries its shader (the packer ships the baked text).
	const std::filesystem::path dir =
		std::filesystem::path(HE_EDITOR_DEPS_DIR) / "EngineContent" / "Materials";
	ContentManager cm(dir.string());
	for (int i = 0; i < static_cast<int>(HE::UIEffectMaterial::COUNT); ++i)
	{
		const auto kind = static_cast<HE::UIEffectMaterial>(i);
		const std::string file = std::string(HE::uiEffectMaterialName(kind)) + ".hasset";
		CAPTURE(file);
		REQUIRE(std::filesystem::exists(dir / file));
		const HE::UUID id = cm.loadAsset(file);
		// mat_gen's block is 0x600, and these follow its four materials.
		CHECK(id == HE::UUID{ 0x0000000000000604ULL + static_cast<uint64_t>(i), 1 });
		const MaterialAsset* m = cm.getMaterial(id);
		REQUIRE(m);
		CHECK_MESSAGE(m->nodeGraphJson == HE::materialGraphToJson(HE::buildUIEffectMaterial(kind)),
		              "re-run mat_gen and commit EditorDeps/EngineContent/Materials/" << file);
		CHECK(m->domain == static_cast<uint8_t>(HE::MatDomain::UserInterface));
		CHECK_FALSE(m->customShaderFragGlsl.empty());
		CHECK(m->graphParamNames.size() == HE::uiEffectMaterialParams(kind).size());
	}
}

TEST_CASE("The shipped M_AutoLandscape.hasset is exactly what the builder makes")
{
	// The asset is GENERATED (landscape_tex_gen --material) and committed. A
	// change to HE::buildAutoLandscapeGraph without re-running the generator would
	// ship the old graph silently — this is the tripwire. Also pins the fixed
	// UUID that materials and scenes reference it by.
	const std::filesystem::path dir =
		std::filesystem::path(HE_EDITOR_DEPS_DIR) / "EngineContent" / "Materials";
	REQUIRE(std::filesystem::exists(dir / "M_AutoLandscape.hasset"));
	ContentManager cm(dir.string());
	// A load regenerates the GLSL from the graph, and the graph calls the weather functions by
	// their "Engine/…" path: with the engine root set they resolve to the shipped assets.
	cm.setEngineContentRoot(dir.parent_path().string());
	const HE::UUID id = cm.loadAsset("M_AutoLandscape.hasset");
	CHECK(id == HE::kAutoLandscapeMaterialId);
	const MaterialAsset* m = cm.getMaterial(id);
	REQUIRE(m);
	// Shipped with seasons (Thema 330): the Mountains arrays hold the season blocks, so the material reads V = depth / blocks.
	CHECK_MESSAGE(m->nodeGraphJson == HE::materialGraphToJson(HE::buildAutoLandscapeGraph(HE::AutoLandscapeView::Lit,
	                                     HE::AutoLandscapeGroupId::Mountains, false, false, /*seasons=*/true).graph),
	              "re-run: landscape_tex_gen EditorDeps/EngineContent/Materials --material --seasons");
	CHECK(m->graphTexturePaths.size() == 4u);   // three arrays + the trail clipmap
	// + the RVT Read node's two volume vectors (RVT on: the shipped asset keeps every page-side parameter too)
	CHECK(m->graphParamNames.size() == static_cast<size_t>(HE::autoLandscapeParamCount(HE::autoLandscapeGroup(HE::AutoLandscapeGroupId::Mountains))) + 2);
	// The Landscape tool lists these as the paintable layers — Auto first, so an
	// unpainted terrain reads the automatic distribution.
	CHECK(m->graphLayerNames == HE::matLandscapeLayerNames(HE::kAutoLandscapePaintLayerNames));
	CHECK(m->parentMaterialPath.empty());
}

TEST_CASE("The baked GLSL in the shipped M_AutoLandscape.hasset is what the codegen makes today")
{
	// The packer (HpakWriter) ships the fragment text stored IN the file and never
	// regenerates it; only an editor load does. So a codegen change (Thema 237: the
	// V == 1 branch of heBombGridV) that is not followed by a re-run of the generator
	// reaches the editor but not an exported game. The tripwire above pins the graph
	// only. A load always regenerates, so the stored text is read from the file bytes: the
	// strings of a .hasset chunk are stored verbatim, the fresh text must be inside it.
	const std::filesystem::path file = std::filesystem::path(HE_EDITOR_DEPS_DIR) /
		"EngineContent" / "Materials" / "M_AutoLandscape.hasset";
	REQUIRE(std::filesystem::exists(file));
	std::ifstream in(file, std::ios::binary);
	const std::string bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
	const std::filesystem::path dir = file.parent_path();
	ContentManager fresh(dir.string());
	fresh.setEngineContentRoot(dir.parent_path().string());
	const MaterialAsset* f = fresh.getMaterial(fresh.loadAsset("M_AutoLandscape.hasset"));
	REQUIRE(f);
	REQUIRE(!f->customShaderFragGlsl.empty());
	CHECK_MESSAGE(bytes.find(f->customShaderFragGlsl) != std::string::npos,
	              "re-run: landscape_tex_gen EditorDeps/EngineContent/Materials --material --seasons");

	// What the exporter does with that text (ExportDialogPanel): one variant per backend.
	// No GPU involved; D3D11/D3D12/Vulkan only get this cross-compile on a Mac.
	HE::MaterialShaderLibrary lib;
	for (uint8_t v = 0; v <= static_cast<uint8_t>(HE::RendererBackend::Metal); ++v)
	{
		MaterialShaderVariant var;
		std::string error;
		std::vector<std::string> warnings;
		CHECK_MESSAGE(HE::bakeMaterialShaderVariant(lib, static_cast<HE::RendererBackend>(v),
		                                            f->customShaderFragGlsl, "", var, error, warnings),
		              "backend ", static_cast<int>(v), ": ", error);
	}
}

TEST_CASE("The shipped weather and surface functions are exactly what the builders make, and the landscape material resolves them")
{
	// Generated by matfn_gen (Weather/ and Surface/ sub-folders) and committed — the tripwire for a
	// change to HE::buildWeather*Function / HE::buildProcedural*Function that did not re-run the generator.
	const std::filesystem::path root = std::filesystem::path(HE_EDITOR_DEPS_DIR) / "EngineContent";
	struct Want { const char* dir; const char* file; HE::UUID id; HE::MaterialGraph g; };
	const std::vector<Want> want = {
		{ "Weather", "MF_WeatherPuddles.hasset", HE::kWeatherPuddlesFunctionId, HE::buildWeatherPuddlesFunction() },
		{ "Weather", "MF_WeatherSnow.hasset",    HE::kWeatherSnowFunctionId,    HE::buildWeatherSnowFunction() },
		{ "Surface", "MF_ProceduralSnow.hasset", HE::kProceduralSnowFunctionId, HE::buildProceduralSnowFunction() },
		{ "Surface", "MF_ProceduralSand.hasset", HE::kProceduralSandFunctionId, HE::buildProceduralSandFunction() },
		{ "Season",  "MF_Season.hasset",         HE::kSeasonFunctionId,         HE::buildSeasonFunction() } };
	for (const Want& w : want)
	{
		CAPTURE(w.file);
		const std::filesystem::path dir = root / "MaterialFunctions" / w.dir;
		REQUIRE(std::filesystem::exists(dir / w.file));
		ContentManager cm(dir.string());
		const HE::UUID id = cm.loadAsset(w.file);
		CHECK(id == w.id);
		const MaterialFunctionAsset* f = cm.getMaterialFunction(id);
		REQUIRE(f);
		CHECK_MESSAGE(f->nodeGraphJson == HE::materialGraphToJson(w.g),
		              "re-run: matfn_gen EditorDeps/EngineContent/MaterialFunctions");
	}

	// The landscape materials, loaded with the engine root, found all four functions by their Engine/
	// path and compiled real code around them.
	ContentManager mats((root / "Materials").string());
	mats.setEngineContentRoot(root.string());
	for (const char* file : { "M_AutoLandscape.hasset", "M_AutoLandscape_Desert.hasset" })
	{
		CAPTURE(file);
		const MaterialAsset* m = mats.getMaterial(mats.loadAsset(file));
		REQUIRE(m);
		CHECK(m->customShaderFragGlsl.find("missing function") == std::string::npos);
		CHECK(m->customShaderFragGlsl.find("vec3(1.0, 0.0, 1.0)") == std::string::npos);
		CHECK(m->customShaderFragGlsl.find("heLight.weather") != std::string::npos);
		CHECK(m->customShaderFragGlsl.find("heFbmIGrad(") != std::string::npos);   // the procedural surfaces
	}
}
#endif // HE_EDITOR_DEPS_DIR

// ── The Weather node and the weather material functions ─────────────────────

TEST_CASE("Weather node: four floats from heLight.weather, one per pin")
{
	MaterialGraph g = MaterialGraph::makeDefault();
	int out = 0;
	for (auto& n : g.nodes) if (n.type == MatNodeType::Output) out = n.id;
	const int w = g.addNode(MatNodeType::Weather);
	REQUIRE(HE::matNodeDesc(MatNodeType::Weather).outputs.size() == 5u);   // + Puddle Size (metres)
	REQUIRE(g.connect(w, 2, out, HE::kMatOutputRoughnessPin));   // Puddles
	REQUIRE(g.connect(w, 3, out, HE::kMatOutputMetallicPin));    // Snow Cover
	const std::string glsl = HE::generateFragment(g).glsl;
	CHECK(glsl.find("clamp(heLight.weather, 0.0, 1.0)") != std::string::npos);
	CHECK(glsl.find(".z") != std::string::npos);
	CHECK(glsl.find(".w") != std::string::npos);
	// Puddle Size (pin 4) is metres from the second weather vec4, never below half a metre — a
	// zero-filled lighting block must not divide a noise scale by zero.
	{
		MaterialGraph g2 = MaterialGraph::makeDefault();
		int out2 = 0;
		for (auto& n : g2.nodes) if (n.type == MatNodeType::Output) out2 = n.id;
		const int w2 = g2.addNode(MatNodeType::Weather);
		REQUIRE(g2.connect(w2, 4, out2, HE::kMatOutputRoughnessPin));
		CHECK(HE::generateFragment(g2).glsl.find("max(heLight.weather2.x, 0.5)") != std::string::npos);
	}

	// By name through JSON, like every node.
	MaterialGraph back;
	REQUIRE(HE::materialGraphFromJson(HE::materialGraphToJson(g), back));
	CHECK(HE::generateFragment(back).glsl == glsl);
}

TEST_CASE("Season node: the cyclic season from heLight.weather2.y, summer when nobody filled it")
{
	MaterialGraph g = MaterialGraph::makeDefault();
	int out = 0;
	for (auto& n : g.nodes) if (n.type == MatNodeType::Output) out = n.id;
	const int s = g.addNode(MatNodeType::Season);
	REQUIRE(HE::matNodeDesc(MatNodeType::Season).outputs.size() == 8u);
	REQUIRE(g.connect(s, 2, out, HE::kMatOutputRoughnessPin));   // B
	REQUIRE(g.connect(s, 7, out, HE::kMatOutputMetallicPin));    // Winter
	const std::string glsl = HE::generateFragment(g).glsl;
	// Stored + 1 so a zero-filled block is summer; folded in the shader so 4.2 and -0.5 are valid.
	CHECK(glsl.find("heLight.weather2.y > 0.0 ? mod(heLight.weather2.y - 1.0, 4.0) : 1.0") != std::string::npos);
	// B wraps: winter's neighbour is spring.
	CHECK(glsl.find("+ 1.0, 4.0)") != std::string::npos);
	CHECK(glsl.find("w.w") != std::string::npos);

	MaterialGraph back;
	REQUIRE(HE::materialGraphFromJson(HE::materialGraphToJson(g), back));
	CHECK(HE::generateFragment(back).glsl == glsl);
}

TEST_CASE("Season function: named pins, flat, defaults authored, summer is the identity colour")
{
	const MaterialGraph fn = HE::buildSeasonFunction();
	std::vector<HE::MatPinDesc> ins, outs;
	HE::matFunctionPins(fn, ins, outs);
	const auto names = [](const std::vector<HE::MatPinDesc>& v)
	{
		std::vector<std::string> r;
		for (const HE::MatPinDesc& p : v) r.emplace_back(p.name);
		return r;
	};
	CHECK(names(ins) == std::vector<std::string>{ "Tint Strength", "Winter Leaves" });
	// The names other topics wire by (Thema 363: Season Tint, Leaf Density); appended ones go last.
	CHECK(names(outs) == std::vector<std::string>{ "Season", "Season A", "Season B", "Blend", "Spring", "Summer",
		"Autumn", "Winter", "Season Tint", "Leaf Density" });
	int colours = 0;
	bool summerWhite = false;
	for (const HE::MatGraphNode& n : fn.nodes)
	{
		if (n.type == MatNodeType::FnInput) CHECK(n.p[2] >= 0.5f);
		CHECK(n.type != MatNodeType::FunctionCall);
		CHECK(n.type != MatNodeType::ParamFloat);
		CHECK(n.type != MatNodeType::ParamColor);
		CHECK_FALSE(HE::matNodeSamplesTexture(n.type));
		if (n.type != MatNodeType::ConstColor) continue;
		++colours;
		summerWhite = summerWhite || (n.p[0] == 1.0f && n.p[1] == 1.0f && n.p[2] == 1.0f);
	}
	CHECK(colours == 4);
	CHECK(summerWhite);
	CHECK(HE::weatherFunctionLoader()(HE::kSeasonFunctionPath) != nullptr);
}

TEST_CASE("Weather functions: a usable interface, flat, defaults authored, no Param nodes")
{
	const std::vector<std::pair<const char*, MaterialGraph>> fns = {
		{ HE::kWeatherPuddlesFunctionPath, HE::buildWeatherPuddlesFunction() },
		{ HE::kWeatherSnowFunctionPath,    HE::buildWeatherSnowFunction() } };
	for (const auto& [path, fn] : fns)
	{
		CAPTURE(path);
		std::vector<HE::MatPinDesc> ins, outs;
		HE::matFunctionPins(fn, ins, outs);
		CHECK_FALSE(ins.empty());
		CHECK_FALSE(outs.empty());
		for (const HE::MatPinDesc& p : ins)  CHECK(std::string(p.name).size() > 0);
		for (const HE::MatPinDesc& p : outs) CHECK(std::string(p.name).size() > 0);
		for (const HE::MatGraphNode& n : fn.nodes)
		{
			if (n.type == MatNodeType::FnInput) CHECK(n.p[2] >= 0.5f);
			CHECK(n.type != MatNodeType::FunctionCall);
			// Knobs are function INPUTS: a Param node would land in the caller's parameter panel
			// under a fixed name and collide when the function is used twice.
			CHECK(n.type != MatNodeType::ParamFloat);
		}
	}
	// Pin NAMES point into the graph's node strings (see matFunctionPins), so the graphs are
	// named locals here: a temporary would be gone before the names are read.
	const MaterialGraph puddlesFn = HE::buildWeatherPuddlesFunction();
	const MaterialGraph snowFn    = HE::buildWeatherSnowFunction();
	std::vector<HE::MatPinDesc> ins, outs;
	HE::matFunctionPins(puddlesFn, ins, outs);
	REQUIRE(ins.size() == 1u);
	CHECK(std::string(ins[0].name) == "Max Water Level");
	REQUIRE(outs.size() == 4u);
	CHECK(std::string(outs[0].name) == "Water Level");
	CHECK(std::string(outs[3].name) == "Size");   // appended last: the pins wired before keep their index
	HE::matFunctionPins(snowFn, ins, outs);
	REQUIRE(ins.size() == 3u);
	CHECK(std::string(ins[0].name) == "Slope");
	CHECK(std::string(ins[1].name) == "Max Slope");
	CHECK(std::string(ins[2].name) == "Height Bias");
	CHECK(std::string(outs.at(0).name) == "Snow");
}

TEST_CASE("Weather functions: an unwired call emits real code that reads the weather")
{
	for (const char* path : { HE::kWeatherPuddlesFunctionPath, HE::kWeatherSnowFunctionPath })
	{
		CAPTURE(path);
		MaterialGraph g = MaterialGraph::makeDefault();
		int out = 0;
		for (auto& n : g.nodes) if (n.type == MatNodeType::Output) out = n.id;
		const int call = g.addNode(MatNodeType::FunctionCall);
		g.findNode(call)->s = path;
		REQUIRE(g.connect(call, 0, out, HE::kMatOutputRoughnessPin));
		const HE::MatShaderGen gen = HE::generateFragment(g, HE::weatherFunctionLoader());
		CHECK(gen.glsl.find("missing function") == std::string::npos);
		CHECK(gen.glsl.find("vec3(1.0, 0.0, 1.0)") == std::string::npos);
		CHECK(gen.glsl.find("heLight.weather") != std::string::npos);
		CHECK(gen.params.empty());
	}
	// Without a loader the call is the magenta placeholder — what the landscape graph would be
	// if its two functions did not resolve, which is why every compile of it passes the loader.
	MaterialGraph g = MaterialGraph::makeDefault();
	int out = 0;
	for (auto& n : g.nodes) if (n.type == MatNodeType::Output) out = n.id;
	const int call = g.addNode(MatNodeType::FunctionCall);
	g.findNode(call)->s = HE::kWeatherSnowFunctionPath;
	REQUIRE(g.connect(call, 0, out, HE::kMatOutputRoughnessPin));
	CHECK(HE::generateFragment(g).glsl.find("missing function") != std::string::npos);
}

// ── The procedural surface functions (Thema 329, step 2) ─────────────────────

namespace
{
// The names of the FnInput nodes that output `outName` of a function graph depends on.
std::set<std::string> fnInputsReaching(const MaterialGraph& fn, const char* outName)
{
	int outId = -1;
	for (const HE::MatGraphNode& n : fn.nodes)
		if (n.type == MatNodeType::FnOutput && n.s == outName) outId = n.id;
	REQUIRE(outId >= 0);
	std::set<int> seen;
	std::vector<int> todo{ outId };
	std::set<std::string> names;
	while (!todo.empty())
	{
		const int id = todo.back(); todo.pop_back();
		if (!seen.insert(id).second) continue;
		const HE::MatGraphNode* n = fn.findNode(id);
		REQUIRE(n);
		if (n->type == MatNodeType::FnInput) names.insert(n->s);
		for (const HE::MatGraphLink& l : fn.links)
			if (l.dstNode == id) todo.push_back(l.srcNode);
	}
	return names;
}

std::vector<std::string> pinNames(const std::vector<HE::MatPinDesc>& pins)
{
	std::vector<std::string> v;
	for (const HE::MatPinDesc& p : pins) v.push_back(p.name);
	return v;
}
} // namespace

TEST_CASE("Procedural surface functions: the interface callers wire by, flat, defaults authored, ids free")
{
	const MaterialGraph snowFn = HE::buildProceduralSnowFunction();
	const MaterialGraph sandFn = HE::buildProceduralSandFunction();
	std::vector<HE::MatPinDesc> ins, outs;

	HE::matFunctionPins(snowFn, ins, outs);
	CHECK(pinNames(ins) == std::vector<std::string>{ "Position", "Cover", "Color", "Grain", "Drift",
		"Wind Direction", "Glitter", "Softness", "Melt", "Disturbance", "Disturbance Slope", "Disturbance Heap" });
	REQUIRE(ins.size() == static_cast<size_t>(HE::kSnowInCount));
	CHECK(std::string(ins[HE::kSnowInCover].name) == "Cover");
	CHECK(std::string(ins[HE::kSnowInMelt].name) == "Melt");
	CHECK(std::string(ins[HE::kSnowInDisturbance].name) == "Disturbance");
	CHECK(std::string(ins[HE::kSnowInDisturbanceSlope].name) == "Disturbance Slope");
	CHECK(pinNames(outs) == std::vector<std::string>{ "Albedo", "Normal", "Roughness", "AO", "Height" });
	REQUIRE(outs.size() == static_cast<size_t>(HE::kSurfaceOutCount));
	CHECK(std::string(outs[HE::kSurfaceOutHeight].name) == "Height");

	HE::matFunctionPins(sandFn, ins, outs);
	CHECK(pinNames(ins) == std::vector<std::string>{ "Position", "Color", "Grain Size", "Ripple", "Ripple Size",
		"Wind Direction", "Glitter", "Wetness", "Disturbance", "Disturbance Slope", "Disturbance Heap" });
	REQUIRE(ins.size() == static_cast<size_t>(HE::kSandInCount));
	CHECK(std::string(ins[HE::kSandInWetness].name) == "Wetness");
	CHECK(pinNames(outs) == std::vector<std::string>{ "Albedo", "Normal", "Roughness", "AO", "Height" });

	// Flat, every input declares its default, no Param node (a knob is a function INPUT, or the
	// call would put a fixed name into the caller's parameter panel), no texture, and no Weather
	// node: the weather is wired by the caller.
	for (const MaterialGraph* fn : { &snowFn, &sandFn })
		for (const HE::MatGraphNode& n : fn->nodes)
		{
			if (n.type == MatNodeType::FnInput) CHECK(n.p[2] >= 0.5f);
			CHECK(n.type != MatNodeType::FunctionCall);
			CHECK(n.type != MatNodeType::ParamFloat);
			CHECK(n.type != MatNodeType::ParamColor);
			CHECK_FALSE(HE::matNodeSamplesTexture(n.type));
			CHECK(n.type != MatNodeType::Weather);
		}

	// The trail inputs shape albedo, normal, roughness and AO (a print is darker, glossier, shaded and
	// leaves a rim) but never Height: the layer-blend masks built from it must not depend on gameplay state.
	for (const MaterialGraph* fn : { &snowFn, &sandFn })
		for (const char* in : { "Disturbance", "Disturbance Slope" })
		{
			CAPTURE(in);
			CHECK(fnInputsReaching(*fn, "Height").count(in) == 0u);
			CHECK(fnInputsReaching(*fn, "Albedo").count(in) == (std::string(in) == "Disturbance" ? 1u : 0u));
			// The rim lean is in both normals; the depth itself flattens the sand's ripples only.
			CHECK(fnInputsReaching(*fn, "Normal").count(in)
			      == ((std::string(in) == "Disturbance Slope" || fn == &sandFn) ? 1u : 0u));
			CHECK(fnInputsReaching(*fn, "Roughness").count(in) == (std::string(in) == "Disturbance" ? 1u : 0u));
			CHECK(fnInputsReaching(*fn, "AO").count(in) == (std::string(in) == "Disturbance" ? 1u : 0u));
		}
	// The heap input only lightens and loosens: albedo and roughness, never the normal, AO or Height.
	for (const MaterialGraph* fn : { &snowFn, &sandFn })
	{
		CHECK(fnInputsReaching(*fn, "Albedo").count("Disturbance Heap") == 1u);
		CHECK(fnInputsReaching(*fn, "Roughness").count("Disturbance Heap") == 1u);
		for (const char* out : { "Normal", "AO", "Height" })
			CHECK(fnInputsReaching(*fn, out).count("Disturbance Heap") == 0u);
	}
	// Both interfaces only GREW: every earlier pin keeps its index (callers wire by index).
	CHECK(HE::kSnowInDisturbance == 9);
	CHECK(HE::kSandInDisturbance == 8);

	// Height is the STRUCTURE of the surface: it feeds a height blend and the landscape's height-snow
	// mask, so it must not move with the weather (Cover, Softness, Melt, Wetness) or with the colour.
	const std::set<std::string> snowH = fnInputsReaching(snowFn, "Height");
	CHECK(snowH == std::set<std::string>{ "Position", "Grain", "Drift", "Wind Direction" });
	const std::set<std::string> sandH = fnInputsReaching(sandFn, "Height");
	CHECK(sandH == std::set<std::string>{ "Position", "Grain Size", "Ripple", "Ripple Size", "Wind Direction" });
	// Positive controls: the knobs do something.
	CHECK(fnInputsReaching(snowFn, "Normal").count("Cover") == 1u);
	CHECK(fnInputsReaching(snowFn, "Albedo").count("Melt") == 1u);
	CHECK(fnInputsReaching(snowFn, "Roughness").count("Softness") == 1u);
	CHECK(fnInputsReaching(snowFn, "Albedo").count("Glitter") == 1u);
	CHECK(fnInputsReaching(sandFn, "Albedo").count("Wetness") == 1u);
	CHECK(fnInputsReaching(sandFn, "Albedo").count("Color") == 1u);
	CHECK(fnInputsReaching(sandFn, "Normal").count("Ripple") == 1u);

	// One id, one asset: the ContentManager keeps a single entry per UUID.
	CHECK(HE::kProceduralSnowFunctionId.hi != HE::kProceduralSandFunctionId.hi);
	CHECK(HE::kProceduralSnowFunctionId.hi != HE::kWeatherPuddlesFunctionId.hi);
	CHECK(HE::kProceduralSandFunctionId.hi != HE::kWeatherSnowFunctionId.hi);
}

TEST_CASE("Procedural surface functions: an unwired call emits real code, reads no weather and no texture")
{
	for (const char* path : { HE::kProceduralSnowFunctionPath, HE::kProceduralSandFunctionPath })
	{
		CAPTURE(path);
		MaterialGraph g = MaterialGraph::makeDefault();
		int out = 0;
		for (auto& n : g.nodes) if (n.type == MatNodeType::Output) out = n.id;
		const int call = g.addNode(MatNodeType::FunctionCall);
		g.findNode(call)->s = path;
		REQUIRE(g.connect(call, HE::kSurfaceOutAlbedo,    out, HE::kMatOutputBaseColorPin));
		REQUIRE(g.connect(call, HE::kSurfaceOutNormal,    out, HE::kMatOutputNormalPin));
		REQUIRE(g.connect(call, HE::kSurfaceOutRoughness, out, HE::kMatOutputRoughnessPin));
		REQUIRE(g.connect(call, HE::kSurfaceOutAO,        out, HE::kMatOutputAOPin));
		REQUIRE(g.connect(call, HE::kSurfaceOutHeight,    out, HE::kMatOutputMetallicPin));
		const HE::MatShaderGen gen = HE::generateFragment(g, HE::weatherFunctionLoader());
		CHECK(gen.glsl.find("missing function") == std::string::npos);
		CHECK(gen.glsl.find("vec3(1.0, 0.0, 1.0)") == std::string::npos);
		CHECK(gen.glsl.find("heFbmIGrad(") != std::string::npos);          // the integer-hash noise
		CHECK(gen.glsl.find("heFbm(") == std::string::npos);               // never the float hash
		CHECK(gen.glsl.find("heLight.weather") == std::string::npos);      // the caller wires the weather
		CHECK(gen.glsl.find("normalize(") != std::string::npos);
		CHECK(gen.params.empty());
		CHECK(gen.textures.empty());
	}
	// Without a loader the call is the magenta placeholder.
	MaterialGraph g = MaterialGraph::makeDefault();
	int out = 0;
	for (auto& n : g.nodes) if (n.type == MatNodeType::Output) out = n.id;
	const int call = g.addNode(MatNodeType::FunctionCall);
	g.findNode(call)->s = HE::kProceduralSnowFunctionPath;
	REQUIRE(g.connect(call, 0, out, HE::kMatOutputBaseColorPin));
	CHECK(HE::generateFragment(g).glsl.find("missing function") != std::string::npos);
}

TEST_CASE("Auto landscape: puddles and ground snow come from the weather functions, the masks stay weather-free")
{
	HE_TEST::RvtOffScope rvtOff;   // the whole material in one shader
	const HE::AutoLandscapeGraph a = HE::buildAutoLandscapeGraph();
	auto callsOf = [](const HE::AutoLandscapeGraph& g, const char* path) {
		int n = 0;
		for (const HE::MatGraphNode& node : g.graph.nodes)
			n += node.type == MatNodeType::FunctionCall && node.s == path;
		return n;
	};
	CHECK(callsOf(a, HE::kWeatherPuddlesFunctionPath) == 1);
	CHECK(callsOf(a, HE::kWeatherSnowFunctionPath) == 1);
	// Snow is MF_ProceduralSnow in every group, the sand only in the Desert (Thema 329, step 2).
	CHECK(callsOf(a, HE::kProceduralSnowFunctionPath) == 1);
	CHECK(callsOf(a, HE::kProceduralSandFunctionPath) == 0);
	for (const HE::AutoLandscapeGroup& grp : HE::kAutoLandscapeGroups)
	{
		CAPTURE(grp.name);
		const HE::AutoLandscapeGraph gg = HE::buildAutoLandscapeGraph(HE::AutoLandscapeView::Lit, grp.id);
		CHECK(callsOf(gg, HE::kProceduralSnowFunctionPath) == 1);
		CHECK(callsOf(gg, HE::kProceduralSandFunctionPath) == (grp.proceduralSand ? 1 : 0));
	}
	// "Puddle Amount" is now the level AT slider 1, and "Puddle Size" is gone — the size is the
	// Weather panel's slider (the function's Size output), not a per-material parameter.
	for (const HE::MatParamSlot& s : HE::generateFragment(a.graph, HE::weatherFunctionLoader()).params)
		CHECK(s.name != "Puddle Size");
	const HE::MatShaderGen gen = HE::generateFragment(a.graph, HE::weatherFunctionLoader());
	CHECK(gen.params.size() == static_cast<size_t>(HE::autoLandscapeParamCount(HE::autoLandscapeGroup(HE::AutoLandscapeGroupId::Mountains))));
	CHECK(gen.glsl.find("heLight.weather") != std::string::npos);
	CHECK(gen.glsl.find("missing function") == std::string::npos);

	// The snow mask the views and the witness read is the HEIGHT snow alone: no weather node and no
	// weather function sits in its cone, so it cannot move with the scene's Snow Cover slider. The one
	// function in it is MF_ProceduralSnow, whose Height output reads no weather input — so of the
	// call's input pins only those Height depends on count.
	const MaterialGraph snowFn = HE::buildProceduralSnowFunction();
	std::vector<HE::MatPinDesc> fnIns, fnOuts;
	HE::matFunctionPins(snowFn, fnIns, fnOuts);
	std::set<int> heightPins;
	const std::set<std::string> heightNames = fnInputsReaching(snowFn, "Height");
	for (size_t i = 0; i < fnIns.size(); ++i)
		if (heightNames.count(fnIns[i].name)) heightPins.insert(static_cast<int>(i));
	CHECK(heightPins.size() == 4u);
	std::set<int> cone;
	std::vector<int> todo{ a.snowMask };
	bool sawSnowFunction = false;
	while (!todo.empty())
	{
		const int id = todo.back(); todo.pop_back();
		if (!cone.insert(id).second) continue;
		const HE::MatGraphNode* node = a.graph.findNode(id);
		REQUIRE(node);
		const bool snowCall = node->type == MatNodeType::FunctionCall && node->s == HE::kProceduralSnowFunctionPath;
		sawSnowFunction = sawSnowFunction || snowCall;
		for (const HE::MatGraphLink& l : a.graph.links)
			if (l.dstNode == id && (!snowCall || heightPins.count(l.dstPin))) todo.push_back(l.srcNode);
	}
	CHECK(sawSnowFunction);   // positive control: the snow's height is in the mask
	for (int id : cone)
	{
		const HE::MatGraphNode* node = a.graph.findNode(id);
		CHECK(node->type != MatNodeType::Weather);
		if (node->type == MatNodeType::FunctionCall) CHECK(node->s == HE::kProceduralSnowFunctionPath);
	}
}

// Thema 180, Schritt 8: a puddle that runs into a bank. The slope used to MULTIPLY the water
// away (water x flatMask), so every puddle ended on a slope contour, a clean arc wherever the
// ground tilted. Now the slope only LOWERS THE WATER LEVEL in the noise field (the puddle shrinks
// into the deepest part of its hollow and ends on a noise contour), the damp film around it
// fades over twice the slope band, and the water is level (its normal points straight up).
// The mask views read the same nodes, so the witness (HE_DUMP_AUTOLAND=masks, with
// HE_DUMP_AUTOLANDHEIGHT / HE_DUMP_AUTOLANDRAMP for a gentle hillside) sees the same thing.
TEST_CASE("Auto landscape: the slope lowers the puddle's water level, the damp film reaches further, the water is level")
{
	const HE::AutoLandscapeGraph a = HE::buildAutoLandscapeGraph();
	auto coneOf = [&](int root)
	{
		std::set<int> cone;
		std::vector<int> todo{ root };
		while (!todo.empty())
		{
			const int id = todo.back(); todo.pop_back();
			if (!cone.insert(id).second) continue;
			for (const HE::MatGraphLink& l : a.graph.links)
				if (l.dstNode == id) todo.push_back(l.srcNode);
		}
		return cone;
	};
	auto inputOf = [&](int node, int pin) -> int
	{
		for (const HE::MatGraphLink& l : a.graph.links)
			if (l.dstNode == node && l.dstPin == pin) return l.srcNode;
		return 0;
	};

	// The water mask reads the slope, but through the level, not as a factor: the flat mask
	// (1 - slope step, the GI kernels' reference) is NOT part of it any more.
	const std::set<int> water = coneOf(a.waterMask);
	CHECK(water.count(a.slope) == 1);
	CHECK(water.count(a.flatMask) == 0);
	// The wet rim fades over a wider band than the water, so it does not end with it.
	const std::set<int> wet = coneOf(a.wetMask);
	CHECK(wet.count(a.slope) == 1);
	CHECK(wet.count(a.flatMask) == 0);
	int slopeParam = 0;
	for (const HE::MatGraphNode& n : a.graph.nodes)
		if (n.type == MatNodeType::ParamFloat && n.s == HE::kAutoLandscapeParamPuddleMaxSlope) slopeParam = n.id;
	REQUIRE(slopeParam != 0);
	int twiceLimit = 0;   // Multiply(Puddle Max Slope, 2): the damp band's far end
	for (int id : wet)
	{
		const HE::MatGraphNode* n = a.graph.findNode(id);
		if (n->type != MatNodeType::Multiply || inputOf(id, 0) != slopeParam) continue;
		const HE::MatGraphNode* k = a.graph.findNode(inputOf(id, 1));
		if (k && k->type == MatNodeType::ConstFloat && k->p[0] == 2.0f) twiceLimit = id;
	}
	CHECK(twiceLimit != 0);

	// The lit normal of standing water is the constant up vector: output normal <- Normalize3
	// <- Lerp(ground normal, up, water). Not the geometric normal of the bank under it.
	const int normalize = inputOf(a.output, HE::kMatOutputNormalPin);
	REQUIRE(a.graph.findNode(normalize) != nullptr);
	REQUIRE(a.graph.findNode(normalize)->type == MatNodeType::Normalize3);
	const int lerp = inputOf(normalize, 0);
	REQUIRE(a.graph.findNode(lerp) != nullptr);
	REQUIRE(a.graph.findNode(lerp)->type == MatNodeType::Lerp);
	const HE::MatGraphNode* up = a.graph.findNode(inputOf(lerp, 1));
	REQUIRE(up != nullptr);
	CHECK(up->type == MatNodeType::ConstColor);
	CHECK(up->p[0] == 0.0f);
	CHECK(up->p[1] == 1.0f);
	CHECK(up->p[2] == 0.0f);
}

// ── Thema 51, Schritt 2: instances + overrides never cost a second compile ────
// What the D3D11/D3D12/Vulkan draw loops key their shader/PSO/pipeline caches on is
// the (hash, source) pair MaterialShaderLibrary::resolveShaders hands them, and the
// baked variant they feed FXC / vkCreateShaderModule is precompiledFor(). So the
// backend-neutral proof that a material INSTANCE shares its master's pipeline — and
// that editing a parameter value on either never recompiles — is: same hash, same
// baked bytes, for every param edit; only a static-switch permutation changes the key.
TEST_CASE("Material instance resolves to the master's shader hash + baked variants on D3D11/D3D12/Vulkan")
{
	using RB = HE::RendererBackend;
	ContentManager cm;

	// Master: a colour param feeding BaseColor + Emissive, and a static switch so
	// the negative control below has something to permute.
	HE::MaterialGraph g;
	const int out = g.addNode(HE::MatNodeType::Output);
	const int pc  = g.addNode(HE::MatNodeType::ParamColor);
	g.findNode(pc)->s = "Tint";
	g.findNode(pc)->p[0] = 0.5f; g.findNode(pc)->p[1] = 0.5f; g.findNode(pc)->p[2] = 0.5f;
	const int sw  = g.addNode(HE::MatNodeType::StaticSwitch);
	g.findNode(sw)->s = "Fancy";
	const int red = g.addNode(HE::MatNodeType::ConstColor);
	g.findNode(red)->p[0] = 0.93f;
	REQUIRE(g.connect(red, 0, sw, 0));
	REQUIRE(g.connect(pc,  0, sw, 1));
	REQUIRE(g.connect(sw,  0, out, 0));
	REQUIRE(g.connect(pc,  0, out, 3));

	MaterialAsset master;
	master.type = HE::AssetType::Material;
	master.name = "Master";
	master.path = "mats/master.hasset";
	master.nodeGraphJson = HE::materialGraphToJson(g);
	const HE::MatShaderGen gen = HE::generateFragment(g);
	master.customShaderFragGlsl = gen.glsl;
	for (const auto& slot : gen.params)
	{
		master.shaderParamData.insert(master.shaderParamData.end(), slot.value, slot.value + 4);
		master.graphParamNames.push_back(slot.name);
		master.graphParamTypes.push_back(static_cast<uint8_t>(slot.kind));
	}
	// Baked variants as a packaged build ships them (one per target backend; the
	// bytes only need to be distinguishable here, not compilable).
	for (RB b : { RB::D3D11, RB::D3D12, RB::Vulkan })
	{
		MaterialShaderVariant v;
		v.backend  = static_cast<uint8_t>(b);
		v.vertex   = "vs-" + std::to_string(static_cast<int>(b));
		v.fragment = "ps-" + std::to_string(static_cast<int>(b));
		master.precompiledShaders.push_back(std::move(v));
	}
	const HE::UUID masterId = cm.registerMaterial(std::move(master));

	MaterialAsset inst;
	inst.type = HE::AssetType::Material;
	inst.name = "Inst";
	inst.path = "mats/inst.hasset";
	inst.parentMaterialPath = "mats/master.hasset";
	const HE::UUID instId = cm.registerMaterial(std::move(inst));
	cm.syncMaterialInstance(instId);

	HE::MaterialShaderLibrary lib;
	auto keyOf = [&](const HE::UUID& id, uint64_t& hash) {
		std::string frag, vert;
		return lib.resolveShaders(cm, id, hash, frag, vert);
	};
	auto sameBaked = [&](const HE::UUID& a, const HE::UUID& b) {
		for (RB rb : { RB::D3D11, RB::D3D12, RB::Vulkan })
		{
			const MaterialShaderVariant* va = HE::MaterialShaderLibrary::precompiledFor(cm.getMaterial(a), rb);
			const MaterialShaderVariant* vb = HE::MaterialShaderLibrary::precompiledFor(cm.getMaterial(b), rb);
			if (!va || !vb) return false;
			if (va->vertex != vb->vertex || va->fragment != vb->fragment) return false;
		}
		return true;
	};

	uint64_t hMaster = 0, hInst = 0;
	REQUIRE(keyOf(masterId, hMaster));
	REQUIRE(keyOf(instId, hInst));
	CHECK(hInst == hMaster);            // one cache entry for both
	CHECK(sameBaked(masterId, instId)); // and the same FXC / SPIR-V input

	// Overriding a parameter VALUE on the instance (what the Details panel and
	// setMaterialParam do) changes the HeParams block, not the key.
	{
		MaterialAsset* ia = cm.getMaterialMutable(instId);
		REQUIRE(ia != nullptr);
		REQUIRE(ia->graphParamNames.size() == 1);
		ia->instanceOverriddenParams.push_back("Tint");
		ia->shaderParamData[0] = 0.11f; ia->shaderParamData[1] = 0.22f; ia->shaderParamData[2] = 0.33f;
		cm.syncMaterialInstance(instId);
		ia = cm.getMaterialMutable(instId);
		CHECK(ia->shaderParamData[0] == doctest::Approx(0.11f));
		CHECK(ia->shaderParamData[0] != doctest::Approx(cm.getMaterial(masterId)->shaderParamData[0]));
		uint64_t h = 0;
		REQUIRE(keyOf(instId, h));
		CHECK(h == hMaster);
		CHECK(sameBaked(masterId, instId));
	}
	// Same for the master itself: a live edit of its default never re-keys.
	{
		MaterialAsset* mm = cm.getMaterialMutable(masterId);
		mm->shaderParamData[0] = 0.77f;
		uint64_t h = 0;
		REQUIRE(keyOf(masterId, h));
		CHECK(h == hMaster);
	}

	// Negative control: a static-switch override IS a different permutation → its
	// own key, and the parent's baked variants no longer apply to it.
	MaterialAsset instSw;
	instSw.type = HE::AssetType::Material;
	instSw.name = "InstSw";
	instSw.path = "mats/instSw.hasset";
	instSw.parentMaterialPath = "mats/master.hasset";
	instSw.instanceSwitchNames.push_back("Fancy");
	instSw.instanceSwitchValues.push_back(0);
	const HE::UUID instSwId = cm.registerMaterial(std::move(instSw));
	cm.syncMaterialInstance(instSwId);
	uint64_t hSw = 0;
	REQUIRE(keyOf(instSwId, hSw));
	CHECK(hSw != hMaster);
	for (RB rb : { RB::D3D11, RB::D3D12, RB::Vulkan })
		CHECK(HE::MaterialShaderLibrary::precompiledFor(cm.getMaterial(instSwId), rb) == nullptr);
}

// ═══ Thema 51 Schritt 3: every node against D3D11 / D3D12 / Vulkan ═══════════
// The loop at "Every standard node cross-compiles with all inputs wired" only
// asks Metal and GL. D3D11 and D3D12 feed MaterialShaderLibrary::fragment(HLSL)
// into D3DCompile (vs_5_0 / ps_5_0, entry "main"), Vulkan hands fragment(SpirV)
// to vkCreateShaderModule. Three layers, because each catches a different lie:
//   1. emission — SPIRV-Cross produced HLSL / glslang produced SPIR-V at all;
//   2. registers — the emitted HLSL stays inside SM 5.0's s0..s15 / b0..b13.
//      Result::ok says nothing about this (5e52d64e on backend-parity-p1 found
//      every lit graph material failing with X4509 in D3DCompile, one step
//      AFTER a green cross-compile), and this is the only net on macOS/Linux;
//   3. FXC — on Windows the real D3DCompile, the same call both D3D renderers
//      make, with a negative control so a silently missing compiler cannot pass.
// Vulkan gets layer 1 only: the tree builds glslang without SPIRV-Tools
// (ENABLE_OPT=OFF), so there is no spirv-val here and no device in CI.
#if defined(HE_TESTS_HAVE_SHADERC)
#include <regex>
#include <iterator>
#include <set>
#include <tuple>
#include <spirv_cross.hpp>                         // Vulkan reflection (Thema 117)
#include <glslang/Public/ShaderLang.h>             // GL 4.3 front-end judge (Thema 117)
#include <glslang/Public/ResourceLimits.h>
#include <ShaderCompiler.h>                        // he::shaderc (reflection negative control)
#include <Backends/Vulkan/VulkanMaterialLayout.h>  // the renderer's material set 0
#if defined(_WIN32)
// windows.h FIRST, so ID3D12InfoQueue::GetMessage is declared and called under
// the same macro state (winuser.h renames GetMessage to GetMessageW).
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <d3dcompiler.h>
#include <d3d11.h>
#include <d3d11sdklayers.h>
#include <d3d12.h>
#include <d3d12sdklayers.h>
#include <d3d12shader.h>
#include <dxgi1_4.h>
#include <wrl/client.h>
#include <Backends/D3D12/D3D12MaterialRootSignature.h>
#include <Backends/D3D11/D3D11MaterialBindings.h>
#include <HorizonRendering/SkyEnvBake.h>    // SkyEnvFaceDirection (cube orientation case)
#include <glm/gtc/packing.hpp>              // packHalf1x16 (the renderer's half upload)
#endif

namespace
{
// One shader a backend would build: the fragment GLSL and, for a WPO graph,
// the custom vertex body (empty → standard vertex).
struct NodeShaderCase
{
	std::string name;
	std::string glsl;
	std::string vertBody;
};

// The UI-domain nodes only emit real code inside MatDomain::UserInterface;
// outside it they collapse to constants (a 1x1 element, no state), which
// would prove nothing about the node.
bool isUiDomainNode(MatNodeType t)
{
	switch (t)
	{
		case MatNodeType::ElementSize: case MatNodeType::ElementUV:
		case MatNodeType::RoundedRectSDF: case MatNodeType::BorderDistance:
		case MatNodeType::ElementState: case MatNodeType::Backdrop:
			return true;
		default:
			return false;
	}
}

// Wire every input pin of `type` from a ConstColor (coerces to any pin type) and
// its first output into BaseColor of a LIT Output — lit, because heLit() is what
// references the whole sampler preamble and an unlit graph would dodge the
// register wall.
MaterialGraph graphForNode(MatNodeType type, HE::MatDomain domain)
{
	MaterialGraph g;
	const int out = g.addNode(MatNodeType::Output);
	g.findNode(out)->p[3] = static_cast<float>(domain);
	const int n = g.addNode(type);
	const HE::MatNodeDesc& d = HE::matNodeDesc(type);
	for (size_t i = 0; i < d.inputs.size(); ++i)
	{
		const int src = g.addNode(MatNodeType::ConstColor);
		REQUIRE(g.connect(src, 0, n, static_cast<int>(i)));
	}
	if (!d.outputs.empty())
		REQUIRE(g.connect(n, 0, out, HE::kMatOutputBaseColorPin));
	return g;
}

// Every graph the three backends have to swallow: one per registry node (the
// UI nodes twice, once per domain), the function trio through a real function
// call, and a WPO graph for the custom vertex path.
std::vector<NodeShaderCase> allNodeShaderCases()
{
	std::vector<NodeShaderCase> cases;
	for (const HE::MatNodeDesc& d : HE::matNodeRegistry())
	{
		if (d.type == MatNodeType::Output || d.type == MatNodeType::FnInput ||
		    d.type == MatNodeType::FnOutput || d.type == MatNodeType::FunctionCall)
			continue;
		{
			const MaterialGraph g = graphForNode(d.type, HE::MatDomain::Surface);
			cases.push_back({ d.name, HE::generateFragment(g).glsl, {} });
		}
		if (isUiDomainNode(d.type))
		{
			const MaterialGraph g = graphForNode(d.type, HE::MatDomain::UserInterface);
			cases.push_back({ std::string(d.name) + " (UI domain)", HE::generateFragment(g).glsl, {} });
		}
	}

	// Function Input / Function Output / Function Call: a function that doubles
	// its input, called from a lit material.
	{
		MaterialGraph fn;
		const int fin  = fn.addNode(MatNodeType::FnInput);
		fn.findNode(fin)->s = "X";
		const int two  = fn.addNode(MatNodeType::ConstFloat);
		fn.findNode(two)->p[0] = 2.0f;
		const int mul  = fn.addNode(MatNodeType::Multiply);
		const int fout = fn.addNode(MatNodeType::FnOutput);
		fn.findNode(fout)->s = "Doubled";
		REQUIRE(fn.connect(fin, 0, mul, 0));
		REQUIRE(fn.connect(two, 0, mul, 1));
		REQUIRE(fn.connect(mul, 0, fout, 0));
		MaterialGraph g;
		const int out  = g.addNode(MatNodeType::Output);
		const int c    = g.addNode(MatNodeType::ConstColor);
		const int call = g.addNode(MatNodeType::FunctionCall);
		g.findNode(call)->s = "Fns/Double.hasset";
		REQUIRE(g.connect(c,    0, call, 0));
		REQUIRE(g.connect(call, 0, out,  HE::kMatOutputBaseColorPin));
		HE::MatFunctionLoader loader = [&](const std::string& path) -> const MaterialGraph*
		{ return path == "Fns/Double.hasset" ? &fn : nullptr; };
		const HE::MatShaderGen gen = HE::generateFragment(g, loader);
		REQUIRE(gen.glsl.find("missing function") == std::string::npos);
		cases.push_back({ "Function Input/Output/Call", gen.glsl, {} });
	}

	// World Position Offset: the only pin that produces a VERTEX body, so the
	// custom vertex path gets exercised too.
	{
		MaterialGraph g = MaterialGraph::makeDefault();
		int out = 0;
		for (auto& n : g.nodes) if (n.type == MatNodeType::Output) out = n.id;
		const int t   = g.addNode(MatNodeType::Time);
		const int sn  = g.addNode(MatNodeType::Sine);
		const int cmb = g.addNode(MatNodeType::Combine3);
		REQUIRE(g.connect(t,   0, sn,  0));
		REQUIRE(g.connect(sn,  0, cmb, 0));
		REQUIRE(g.connect(cmb, 0, out, HE::kMatOutputWPOPin));
		const HE::MatShaderGen gen = HE::generateFragment(g);
		REQUIRE_FALSE(gen.vertexBody.empty());
		cases.push_back({ "World Position Offset (custom vertex)", gen.glsl, gen.vertexBody });
	}
	// Wind Sway on WPO: the vertex branch of the node (object-space `pos`, the
	// vertex copy of the noise helpers, the wind channels of the vertex HeLighting) is
	// text the fragment-only sweep above never produces.
	{
		MaterialGraph g = MaterialGraph::makeDefault();
		int out = 0;
		for (auto& n : g.nodes) if (n.type == MatNodeType::Output) out = n.id;
		const int sway = g.addNode(MatNodeType::WindSway);
		REQUIRE(g.connect(sway, 0, out, HE::kMatOutputWPOPin));
		const HE::MatShaderGen gen = HE::generateFragment(g);
		REQUIRE(gen.vertexBody.find("pos.y") != std::string::npos);
		cases.push_back({ "Wind Sway on WPO (custom vertex)", gen.glsl, gen.vertexBody });
	}
	// Texture arrays: the registry sweep above samples heTex0 (no file picked),
	// so the sampler2DArray declarations only reach the HLSL/FXC/SPIR-V/GL-link
	// sweeps through this graph.
	cases.push_back({ "Texture arrays (3 arrays + 1 2D)", HE::generateFragment(makeTextureArrayGraph()).glsl, {} });
	// Texture bombing with real slots: SampleGrad on Texture2DArray and the uint
	// hash through FXC, the D3D12 root signature and the GL link.
	cases.push_back({ "Texture bombing (3 arrays + 1 2D)", HE::generateFragment(makeTextureBombGraph()).glsl, {} });
	// The auto landscape material (Thema 158 Schritt 5) is a graph, not a node
	// type, so the registry loop never builds it: 33 array taps, two fBm fields
	// and 14 HeParams slots through FXC, the D3D12 root signature and the GL link.
	cases.push_back({ "Auto landscape material", HE::generateFragment(HE::buildAutoLandscapeGraph().graph, HE::weatherFunctionLoader()).glsl, {} });
	// Thema 233: the texture groups are the same skeleton over their own arrays — the same sweeps.
	cases.push_back({ "Auto landscape material (Forest)", HE::generateFragment(HE::buildAutoLandscapeGraph(HE::AutoLandscapeView::Lit, HE::AutoLandscapeGroupId::Forest).graph, HE::weatherFunctionLoader()).glsl, {} });
	cases.push_back({ "Auto landscape material (Grassland)", HE::generateFragment(HE::buildAutoLandscapeGraph(HE::AutoLandscapeView::Lit, HE::AutoLandscapeGroupId::Grassland).graph, HE::weatherFunctionLoader()).glsl, {} });
	// Thema 329 step 2: the Desert's ground is MF_ProceduralSand, and every group's snow MF_ProceduralSnow.
	cases.push_back({ "Auto landscape material (Desert)", HE::generateFragment(HE::buildAutoLandscapeGraph(HE::AutoLandscapeView::Lit, HE::AutoLandscapeGroupId::Desert).graph, HE::weatherFunctionLoader()).glsl, {} });
	// A material that has nothing to do with the landscape calls both functions the way a user would:
	// world XZ in, the weather's Snow Cover and Wetness wired, every other pin left at its default.
	{
		MaterialGraph g = MaterialGraph::makeDefault();
		int out = 0;
		for (auto& n : g.nodes) if (n.type == MatNodeType::Output) out = n.id;
		const int wp   = g.addNode(MatNodeType::WorldPos);
		const int sp   = g.addNode(MatNodeType::SplitRGBA);
		const int xz   = g.addNode(MatNodeType::CombineRGBA);
		const int wx   = g.addNode(MatNodeType::Weather);
		const int snow = g.addNode(MatNodeType::FunctionCall);
		const int sand = g.addNode(MatNodeType::FunctionCall);
		const int mix  = g.addNode(MatNodeType::Lerp);
		g.findNode(snow)->s = HE::kProceduralSnowFunctionPath;
		g.findNode(sand)->s = HE::kProceduralSandFunctionPath;
		REQUIRE(g.connect(wp, 0, sp, 0));
		REQUIRE(g.connect(sp, 0, xz, 0));
		REQUIRE(g.connect(sp, 2, xz, 1));
		REQUIRE(g.connect(xz, 0, snow, HE::kSnowInPosition));
		REQUIRE(g.connect(wx, 3, snow, HE::kSnowInCover));
		REQUIRE(g.connect(wx, 0, snow, HE::kSnowInMelt));
		REQUIRE(g.connect(xz, 0, sand, HE::kSandInPosition));
		REQUIRE(g.connect(wx, 0, sand, HE::kSandInWetness));
		REQUIRE(g.connect(sand, HE::kSurfaceOutAlbedo, mix, 0));
		REQUIRE(g.connect(snow, HE::kSurfaceOutAlbedo, mix, 1));
		REQUIRE(g.connect(wx, 3, mix, 2));
		REQUIRE(g.connect(mix,  0, out, HE::kMatOutputBaseColorPin));
		REQUIRE(g.connect(snow, HE::kSurfaceOutNormal,    out, HE::kMatOutputNormalPin));
		REQUIRE(g.connect(sand, HE::kSurfaceOutRoughness, out, HE::kMatOutputRoughnessPin));
		REQUIRE(g.connect(snow, HE::kSurfaceOutAO,        out, HE::kMatOutputAOPin));
		REQUIRE(g.connect(sand, HE::kSurfaceOutHeight,    out, HE::kMatOutputMetallicPin));
		const HE::MatShaderGen gen = HE::generateFragment(g, HE::weatherFunctionLoader());
		REQUIRE(gen.glsl.find("missing function") == std::string::npos);
		cases.push_back({ "Procedural snow and sand (hand-built graph)", gen.glsl, {} });
	}
	// Thema 330: a material calls MF_Season the way a leaf would — its colour times Season Tint,
	// Leaf Density and a weight on the scalar pins — and reads the Season node directly as well.
	{
		MaterialGraph g = MaterialGraph::makeDefault();
		int out = 0;
		for (auto& n : g.nodes) if (n.type == MatNodeType::Output) out = n.id;
		const int col    = g.addNode(MatNodeType::ConstColor);
		const int season = g.addNode(MatNodeType::FunctionCall);
		const int node   = g.addNode(MatNodeType::Season);
		const int mul    = g.addNode(MatNodeType::Multiply);
		g.findNode(season)->s = HE::kSeasonFunctionPath;
		REQUIRE(g.connect(col, 0, mul, 0));
		REQUIRE(g.connect(season, 8, mul, 1));                               // Season Tint
		REQUIRE(g.connect(mul, 0, out, HE::kMatOutputBaseColorPin));
		REQUIRE(g.connect(season, 9, out, HE::kMatOutputRoughnessPin));      // Leaf Density
		REQUIRE(g.connect(season, 2, out, HE::kMatOutputMetallicPin));       // Season B
		REQUIRE(g.connect(node, 3, out, HE::kMatOutputAOPin));               // Blend
		const HE::MatShaderGen gen = HE::generateFragment(g, HE::weatherFunctionLoader());
		REQUIRE(gen.glsl.find("missing function") == std::string::npos);
		REQUIRE(gen.glsl.find("heLight.weather2.y") != std::string::npos);
		cases.push_back({ "Season function and node (hand-built graph)", gen.glsl, {} });
	}
	return cases;
}

// Cache key per case: the source hash mixed with a per-case salt so two
// nodes that happen to emit identical GLSL still get their own entry.
uint64_t caseHash(const NodeShaderCase& c)
{
	return std::hash<std::string>{}(c.glsl) ^ (std::hash<std::string>{}(c.name) << 1);
}

// Every register index of one kind ('s', 't', 'b') in an HLSL source, in order
// of appearance (duplicates kept — two resources on one register are X4500).
std::vector<int> registersOf(const std::string& hlsl, char kind)
{
	const std::regex re(std::string("register\\(") + kind + "([0-9]+)\\)");
	std::vector<int> regs;
	for (auto it = std::sregex_iterator(hlsl.begin(), hlsl.end(), re); it != std::sregex_iterator(); ++it)
		regs.push_back(std::stoi((*it)[1].str()));
	return regs;
}
int maxRegister(const std::string& hlsl, char kind)
{
	const std::vector<int> regs = registersOf(hlsl, kind);
	return regs.empty() ? -1 : *std::max_element(regs.begin(), regs.end());
}
bool hasDuplicateRegister(const std::string& hlsl, char kind)
{
	std::vector<int> regs = registersOf(hlsl, kind);
	std::sort(regs.begin(), regs.end());
	return std::adjacent_find(regs.begin(), regs.end()) != regs.end();
}

// FXC's actual rule for shared sampler registers (X4500 "overlapping register
// semantics"): two SamplerState DECLARATIONS on one register are fine as long
// as at most one of them is USED — measured on Windows CI (run 35177900601,
// 17.09.2026: the sweep's unwired Landscape Layer Blend, dead weightmap sampler
// on the live s14, accepted) against run 35217490668 (the wired blend, both
// live, rejected). The material preamble leans on that: heAO is read with
// texelFetch, so its SamplerState is declared and dead, and heLandscapeWeights'
// live sampler shares its register s0 (MaterialShaderLibrary kHlslMaterialPins).
// So the check is not "no duplicate s register" but "no register with two LIVE
// samplers" — every SamplerState whose name appears anywhere past its own
// declaration counts as live.
std::vector<int> liveSamplerRegisters(const std::string& hlsl)
{
	const std::regex decl("SamplerState\\s+(\\w+)\\s*:\\s*register\\(s([0-9]+)\\)\\s*;");
	std::vector<int> live;
	for (auto it = std::sregex_iterator(hlsl.begin(), hlsl.end(), decl); it != std::sregex_iterator(); ++it)
	{
		const std::string name = (*it)[1].str();
		const std::regex use("\\b" + name + "\\b");
		size_t uses = 0;
		for (auto u = std::sregex_iterator(hlsl.begin(), hlsl.end(), use); u != std::sregex_iterator(); ++u)
			++uses;
		if (uses > 1) live.push_back(std::stoi((*it)[2].str())); // one hit is the declaration itself
	}
	return live;
}
bool twoLiveSamplersShareRegister(const std::string& hlsl)
{
	std::vector<int> live = liveSamplerRegisters(hlsl);
	std::sort(live.begin(), live.end());
	return std::adjacent_find(live.begin(), live.end()) != live.end();
}

// A lit graph with a WIRED Landscape Layer Blend: three named layers with real
// inputs, so the weightmap sample survives and heLandscapeWeights (t14, the
// live sampler on s0) is in the shader. The registry sweep's unwired blend
// folds it away, which is why the sweep alone never saw the X4500.
// `layers` > 4 reads the weightmap's second page through the same sampler.
MaterialGraph landscapeGraph(int layers = 3)
{
	MaterialGraph g;
	const int out = g.addNode(MatNodeType::Output);
	const int lb  = g.addNode(MatNodeType::LandscapeLayerBlend);
	std::string names = "Grass\nRock\nSand";
	for (int i = 3; i < layers; ++i) names += "\nLayer" + std::to_string(i);
	g.findNode(lb)->s = names;
	for (int i = 0; i < layers; ++i)
	{
		const int c = g.addNode(MatNodeType::ConstColor);
		g.findNode(c)->p[i % 3] = 1.0f;
		if (i >= 3) g.findNode(c)->p[(i + 1) % 3] = 0.5f;
		REQUIRE(g.connect(c, 0, lb, i));
	}
	REQUIRE(g.connect(lb, 0, out, HE::kMatOutputBaseColorPin));
	return g;
}

// A UI-domain graph with a WIRED Backdrop — the shipped Glass shape (frosted
// backdrop times hover state, rounded-rect coverage into Opacity), so
// heBackdrop (t9, sampler s9) is a live SampleLevel. s9 is ALSO the pinned
// register of the preamble's heGIReflFwd sampler (kHlslMaterialPins); the two
// only coexist because a UI-domain shader never calls heLitP, so glslang drops
// the function and heGIReflFwd's sampler is declared but dead — the same
// dead-beside-live shape FXC accepts for heAO/heLandscapeWeights on s0.
MaterialGraph backdropGraph()
{
	MaterialGraph g;
	const int out = g.addNode(MatNodeType::Output);
	g.findNode(out)->p[3] = static_cast<float>(HE::MatDomain::UserInterface);
	const int bd  = g.addNode(MatNodeType::Backdrop);
	const int st  = g.addNode(MatNodeType::ElementState);
	const int sdf = g.addNode(MatNodeType::RoundedRectSDF);
	const int mul = g.addNode(MatNodeType::Multiply);
	REQUIRE(g.connect(bd,  0, mul, 0));
	REQUIRE(g.connect(st,  0, mul, 1));
	REQUIRE(g.connect(mul, 0, out, HE::kMatOutputBaseColorPin));
	REQUIRE(g.connect(sdf, 1, out, HE::kMatOutputOpacityPin));
	return g;
}
} // namespace

TEST_CASE("Texture reads carry the upscaler's mip bias into HLSL: SampleBias on giParams.w, scaled gradients when bombed")
{
	// HE_TEX_BIAS (MaterialGraph texBias / texGradScale): kLightingPreamble defines it as heLight.giParams.w, which a
	// backend sets while FSR renders below the display size and leaves 0 otherwise. A surface material's reads take it,
	// a UI material's do not.
	using B = HE::MaterialShaderLibrary::Backend;
	HE::MaterialShaderLibrary lib;
	auto hlslOf = [&](MatNodeType t, HE::MatDomain dom) {
		const std::string glsl = HE::generateFragment(graphForNode(t, dom)).glsl;
		const auto& r = lib.fragment(std::hash<std::string>{}(glsl), glsl, B::HLSL);
		REQUIRE_MESSAGE(r.ok, r.log);
		return r.source;
	};
	const std::string plain = hlslOf(MatNodeType::TextureSample, HE::MatDomain::Surface);
	CHECK(plain.find("SampleBias") != std::string::npos);
	CHECK(plain.find("giParams.w") != std::string::npos);
	const std::string bombed = hlslOf(MatNodeType::TextureArrayBombSample, HE::MatDomain::Surface);
	CHECK(bombed.find("SampleGrad") != std::string::npos);
	CHECK(bombed.find("exp2(heLight_giParams.w)") != std::string::npos);
	// The UI domain reads at the window's own size: no bias argument.
	const std::string ui = HE::generateFragment(graphForNode(MatNodeType::TextureSample, HE::MatDomain::UserInterface)).glsl;
	CHECK(ui.find(", HE_TEX_BIAS") == std::string::npos);
}

TEST_CASE("Every node emits HLSL and SPIR-V (what D3D11/D3D12 and Vulkan are handed)")
{
	using B = HE::MaterialShaderLibrary::Backend;
	HE::MaterialShaderLibrary lib;
	const std::vector<NodeShaderCase> cases = allNodeShaderCases();
	REQUIRE(cases.size() > 40);

	// The vertex stages both backends pair every fragment with.
	for (B b : { B::HLSL, B::SpirV })
	{
		const auto& v = lib.standardVertex(b);
		CHECK_MESSAGE(v.ok, "standard vertex failed for backend ", (int)b, ": ", v.log);
	}
	CHECK(lib.standardVertex(B::SpirV).spirv.size() > 5);

	int okHlsl = 0, okSpirv = 0;
	for (const NodeShaderCase& c : cases)
	{
		const uint64_t h = caseHash(c);
		const auto& hl = lib.fragment(h, c.glsl, B::HLSL);
		CHECK_MESSAGE(hl.ok, "HLSL emission failed for '", c.name, "': ", hl.log);
		CHECK_FALSE(hl.source.empty());
		okHlsl += hl.ok ? 1 : 0;

		const auto& sv = lib.fragment(h, c.glsl, B::SpirV);
		CHECK_MESSAGE(sv.ok, "SPIR-V emission failed for '", c.name, "': ", sv.log);
		// SPIR-V magic + a header; SPIRV-Cross already parsed these words for
		// the HLSL above, which is the closest thing to a validator in this tree.
		REQUIRE(sv.spirv.size() > 5);
		CHECK(sv.spirv[0] == 0x07230203u);
		okSpirv += sv.ok ? 1 : 0;

		if (!c.vertBody.empty())
		{
			const uint64_t vh = std::hash<std::string>{}(c.vertBody);
			for (B b : { B::HLSL, B::SpirV })
			{
				const auto& cv = lib.customVertex(vh, c.vertBody, b);
				CHECK_MESSAGE(cv.ok, "custom vertex failed for '", c.name, "' backend ", (int)b, ": ", cv.log);
			}
		}
	}
	MESSAGE("node shaders emitted: HLSL ", okHlsl, "/", cases.size(), ", SPIR-V ", okSpirv, "/", cases.size());
}

TEST_CASE("Every node's HLSL stays inside SM 5.0's register range (D3D11/D3D12 bindable)")
{
	// SPIRV-Cross maps `binding = N` straight onto register(sN/tN/bN); shader
	// model 5.0 has s0..s15, b0..b13, t0..t127. Anything above is X4509 / X4567
	// inside D3DCompile — which no macOS/Linux build ever runs, so the emitted
	// text is the only automatic check there (the SSR/decal tests' twin).
	using B = HE::MaterialShaderLibrary::Backend;
	HE::MaterialShaderLibrary lib;
	for (const NodeShaderCase& c : allNodeShaderCases())
	{
		const std::string& ps = lib.fragment(caseHash(c), c.glsl, B::HLSL).source;
		REQUIRE_FALSE(ps.empty());
		const int s = maxRegister(ps, 's'), b = maxRegister(ps, 'b'), t = maxRegister(ps, 't');
		CHECK_MESSAGE(s <= 15,  "'", c.name, "': sampler register s", s, " is beyond SM 5.0's s15 (X4509)");
		CHECK_MESSAGE(b <= 13,  "'", c.name, "': cbuffer register b", b, " is beyond SM 5.0's b13 (X4567)");
		CHECK_MESSAGE(t <= 127, "'", c.name, "': SRV register t", t, " is beyond SM 5.0's t127");
		// One resource per register, or FXC stops with X4500. The pinned table
		// keeps SRVs at their binding numbers, so t/b never collide; samplers
		// can — and may, as long as only one of the two is used (see
		// liveSamplerRegisters). A material that samples heAO through its
		// sampler again would trip this for every lit node.
		CHECK_MESSAGE(!hasDuplicateRegister(ps, 't'), "'", c.name, "': two SRVs share a t register");
		CHECK_MESSAGE(!hasDuplicateRegister(ps, 'b'), "'", c.name, "': two cbuffers share a b register");
		CHECK_MESSAGE(!twoLiveSamplersShareRegister(ps), "'", c.name, "': two LIVE samplers share an s register (X4500)");
	}
	// The rule is only worth anything if it can tell dead from live: the lit
	// preamble's heAO sampler must be the dead one on s0 (texelFetch), and a
	// wired Landscape Layer Blend the live one.
	{
		const std::string lit = lib.fragment(std::hash<std::string>{}("liveprobe-lit"),
		                                     HE::generateFragment(makeDemoGraph()).glsl, B::HLSL).source;
		CHECK(lit.find("register(s0)") != std::string::npos);        // declared …
		const std::vector<int> litRegs = registersOf(lit, 's');
		CHECK(std::count(litRegs.begin(), litRegs.end(), 0) == 1);
		const std::vector<int> litLive = liveSamplerRegisters(lit);
		CHECK(std::find(litLive.begin(), litLive.end(), 0) == litLive.end()); // … but dead
		CHECK(lit.find("heAO.Load(") != std::string::npos);
		CHECK(lit.find("heAO.Sample(") == std::string::npos);

		const std::string lsc = lib.fragment(std::hash<std::string>{}("liveprobe-landscape"),
		                                     HE::generateFragment(landscapeGraph()).glsl, B::HLSL).source;
		const std::vector<int> lscRegs = registersOf(lsc, 's');
		CHECK(std::count(lscRegs.begin(), lscRegs.end(), 0) == 2);   // both declared on s0 …
		const std::vector<int> lscLive = liveSamplerRegisters(lsc);
		CHECK(std::count(lscLive.begin(), lscLive.end(), 0) == 1);   // exactly one live user of s0
		CHECK(lsc.find("heLandscapeWeights.Sample(_heLandscapeWeights_sampler") != std::string::npos);
		CHECK_FALSE(twoLiveSamplersShareRegister(lsc));

		// Eight layers: the second page is the same SamplerState on the same
		// s0 — still one live sampler there, no new register anywhere.
		const std::string l8 = lib.fragment(std::hash<std::string>{}("liveprobe-landscape8"),
		                                    HE::generateFragment(landscapeGraph(8)).glsl, B::HLSL).source;
		CHECK(registersOf(l8, 's') == lscRegs);
		CHECK(registersOf(l8, 't') == registersOf(lsc, 't'));
		const std::vector<int> l8Live = liveSamplerRegisters(l8);
		CHECK(std::count(l8Live.begin(), l8Live.end(), 0) == 1);
		CHECK(l8.find("heLandscapeWeights.SampleLevel(_heLandscapeWeights_sampler") != std::string::npos);
		CHECK(l8.find("GetDimensions") != std::string::npos);
		CHECK_FALSE(twoLiveSamplersShareRegister(l8));

		// Thema 57: the UI domain's twin of that share. A wired Backdrop samples
		// heBackdrop through s9, the register heGIReflFwd's sampler is pinned
		// to; the shader has no heLitP, so that sampler is declared once and
		// never used. Both on s9, exactly one live — the shape FXC accepts. If
		// the UI domain ever grows a heLitP call, this is where it shows first.
		const std::string bd = lib.fragment(std::hash<std::string>{}("liveprobe-backdrop"),
		                                    HE::generateFragment(backdropGraph()).glsl, B::HLSL).source;
		const std::vector<int> bdRegs = registersOf(bd, 's');
		CHECK(std::count(bdRegs.begin(), bdRegs.end(), 9) == 2);      // heBackdrop + heGIReflFwd declared on s9 …
		const std::vector<int> bdLive = liveSamplerRegisters(bd);
		CHECK(std::count(bdLive.begin(), bdLive.end(), 9) == 1);      // … exactly one of them live
		CHECK(bd.find("heBackdrop.SampleLevel(_heBackdrop_sampler") != std::string::npos);
		CHECK(bd.find("heGIReflFwd.Sample(") == std::string::npos);
		CHECK(bd.find("heLitP(") == std::string::npos);
		CHECK_FALSE(twoLiveSamplersShareRegister(bd));
	}
	const std::string& vs = lib.standardVertex(B::HLSL).source;
	CHECK(maxRegister(vs, 'b') <= 13);
	CHECK(maxRegister(vs, 's') <= 15);
}

TEST_CASE("Clustered heLitP variant: three buffers, no sampler, refused without SSBOs (Thema 117)")
{
	// fragmentClustered is the forward clustered-lighting twin of fragment():
	// the bind contract the per-backend steps build against is asserted here,
	// on the emitted text, because no backend binds it yet.
	using B = HE::MaterialShaderLibrary::Backend;
	HE::MaterialShaderLibrary lib;
	const std::string glsl = HE::generateFragment(makeDemoGraph()).glsl;
	const uint64_t h = std::hash<std::string>{}("clustered-demo");

	SUBCASE("HLSL: ByteAddressBuffers on t24..t26, the sampler table unchanged")
	{
		const auto& plain = lib.fragment(h, glsl, B::HLSL);
		const auto& cl    = lib.fragmentClustered(h, glsl, B::HLSL);
		REQUIRE(plain.ok);
		REQUIRE_MESSAGE(cl.ok, cl.log);
		CHECK(cl.source != plain.source);                       // own cache slot
		for (const char* reg : { "24", "25", "26" })
		{
			// ByteAddressBuffer, NOT StructuredBuffer: D3D11 must bind raw views.
			const std::regex re(std::string("ByteAddressBuffer\\s+\\w+\\s*:\\s*register\\(t") + reg + "\\)");
			CHECK_MESSAGE(std::regex_search(cl.source, re), "no ByteAddressBuffer on t", reg);
			CHECK(plain.source.find(std::string("register(t") + reg + ")") == std::string::npos);
		}
		CHECK(cl.source.find("StructuredBuffer") == std::string::npos);
		CHECK(plain.source.find("ByteAddressBuffer") == std::string::npos);
		// Buffers cost no sampler: the s registers are the plain shader's (as a
		// set — SPIRV-Cross declares in first-use order, and the cluster loop
		// touches heGILocal earlier than the window loop does).
		auto sortedRegs = [](const std::string& s) {
			std::vector<int> r = registersOf(s, 's');
			std::sort(r.begin(), r.end());
			return r;
		};
		CHECK(sortedRegs(cl.source) == sortedRegs(plain.source));
		CHECK(maxRegister(cl.source, 's') <= 15);
		CHECK(maxRegister(cl.source, 'b') <= 13);
		CHECK_FALSE(hasDuplicateRegister(cl.source, 't'));
		CHECK_FALSE(twoLiveSamplersShareRegister(cl.source));
		// The cluster loop samples without gradients (FXC, per-pixel trip count).
		CHECK(cl.source.find("heLocalShadow.SampleLevel(") != std::string::npos);
		CHECK(cl.source.find("heGILocal.SampleLevel(") != std::string::npos);
		CHECK(plain.source.find("heLocalShadow.SampleLevel(") == std::string::npos);
		// The gate lives in the shared block, so BOTH variants declare it.
		CHECK(plain.source.find("clusterParams") != std::string::npos);
		CHECK(cl.source.find("clusterParams") != std::string::npos);
	}
	SUBCASE("SPIR-V and Metal compile; Metal pins the lists to fragment buffers 4/5/6")
	{
		const auto& sv = lib.fragmentClustered(h, glsl, B::SpirV);
		REQUIRE_MESSAGE(sv.ok, sv.log);
		REQUIRE(sv.spirv.size() > 5);
		CHECK(sv.spirv[0] == 0x07230203u);
		CHECK(sv.spirv != lib.fragment(h, glsl, B::SpirV).spirv);

		const auto& msl   = lib.fragmentClustered(h, glsl, B::Metal);
		const auto& plain = lib.fragment(h, glsl, B::Metal);
		REQUIRE_MESSAGE(msl.ok, msl.log);
		REQUIRE(plain.ok);
		using L = HE::MaterialShaderLibrary;
		for (int slot : { L::kMetalClusterLightsBufferIndex, L::kMetalClusterGridBufferIndex,
		                  L::kMetalClusterIndexBufferIndex })
		{
			const std::string attr = "[[buffer(" + std::to_string(slot) + ")]]";
			CHECK_MESSAGE(msl.source.find(attr) != std::string::npos, "missing ", attr);
			CHECK(plain.source.find(attr) == std::string::npos);
		}
		// Still the lighting block on buffer 1, and no new sampler argument.
		CHECK(msl.source.find("[[buffer(1)]]") != std::string::npos);
		const std::regex samp("\\[\\[sampler\\((\\d+)\\)\\]\\]");
		auto samplers = [&](const std::string& s) {
			std::vector<std::string> v;
			for (auto it = std::sregex_iterator(s.begin(), s.end(), samp); it != std::sregex_iterator(); ++it)
				v.push_back((*it)[1].str());
			return v;
		};
		CHECK(samplers(msl.source) == samplers(plain.source));
	}
	SUBCASE("GLSL 4.10 / ES 3.0 refuse instead of handing back the window variant")
	{
		for (B b : { B::GLSL410, B::GLSLES300 })
		{
			const auto& r = lib.fragmentClustered(h, glsl, b);
			CHECK_FALSE(r.ok);
			CHECK(r.source.empty());
			CHECK(r.log.find("SSBO") != std::string::npos);
			CHECK(lib.fragment(h, glsl, b).ok);                 // the plain variant is unaffected
		}
	}
	SUBCASE("the WPO vertex stage declares the grown lighting block too")
	{
		// wpoLightingBlock cuts HeLighting out of the preamble text; GL links
		// both stages into one program and rejects a block declared differently
		// in each — the gate fields must sit in the block unconditionally.
		MaterialGraph g = MaterialGraph::makeDefault();
		int out = 0;
		for (auto& n : g.nodes) if (n.type == MatNodeType::Output) out = n.id;
		const int t   = g.addNode(MatNodeType::Time);
		const int cmb = g.addNode(MatNodeType::Combine3);
		REQUIRE(g.connect(t, 0, cmb, 0));
		REQUIRE(g.connect(cmb, 0, out, HE::kMatOutputWPOPin));
		const HE::MatShaderGen gen = HE::generateFragment(g);
		REQUIRE_FALSE(gen.vertexBody.empty());
		const auto& v = lib.customVertex(std::hash<std::string>{}(gen.vertexBody), gen.vertexBody, B::GLSL410);
		REQUIRE_MESSAGE(v.ok, v.log);
		CHECK(v.source.find("clusterParams") != std::string::npos);
		CHECK(v.source.find("clusterCamFwd") != std::string::npos);
	}
}

// ═══ Thema 117 Schritt 5: Vulkan binds the clustered variant ═════════════════
// VulkanRenderer builds every graph-material pipeline against ONE set layout
// (HE::vkmat::kBindings) and, with the cluster SSBOs up, from
// fragmentClustered(SpirV). CI has no Vulkan device, so neither "the layout
// covers what the shader uses" nor "the pool counts every kind" can be watched
// at runtime. What can: SPIRV-Cross reflection of the STATICALLY used
// descriptors (get_active_interface_variables), held against the same table
// the renderer turns into its layout and pool.
namespace
{
struct VkUse
{
	uint32_t set     = 0;
	uint32_t binding = 0;
	int      kind    = -1; // HE::vkmat::DescKind, or -1 for a kind the material set never has
	bool operator<(const VkUse& o) const { return std::tie(set, binding, kind) < std::tie(o.set, o.binding, o.kind); }
	bool operator==(const VkUse& o) const { return set == o.set && binding == o.binding && kind == o.kind; }
};

std::vector<VkUse> activeVkDescriptors(const std::vector<uint32_t>& spirv, std::string& err)
{
	std::vector<VkUse> out;
	try
	{
		spirv_cross::Compiler comp(spirv);
		const spirv_cross::ShaderResources r =
			comp.get_shader_resources(comp.get_active_interface_variables());
		auto add = [&](const spirv_cross::SmallVector<spirv_cross::Resource>& list, int kind) {
			for (const spirv_cross::Resource& res : list)
				out.push_back({ comp.get_decoration(res.id, spv::DecorationDescriptorSet),
				                comp.get_decoration(res.id, spv::DecorationBinding), kind });
		};
		using K = HE::vkmat::DescKind;
		add(r.uniform_buffers, static_cast<int>(K::UniformBuffer));
		add(r.sampled_images,  static_cast<int>(K::CombinedImageSampler));
		add(r.storage_buffers, static_cast<int>(K::StorageBuffer));
		add(r.separate_images,   static_cast<int>(K::SampledImage));
		add(r.separate_samplers, static_cast<int>(K::Sampler));
		add(r.storage_images,    -1);
	}
	catch (const std::exception& e)
	{
		err = e.what();
	}
	std::sort(out.begin(), out.end());
	return out;
}

// The uses the first `rows` rows of the material table do not cover (set 0,
// same binding, same kind), as "binding:kind" text — empty when all bind.
std::string uncoveredVk(const std::vector<VkUse>& uses, uint32_t rows)
{
	std::string miss;
	for (const VkUse& u : uses)
	{
		bool ok = false;
		for (uint32_t i = 0; i < rows && !ok; ++i)
			ok = u.set == 0 && HE::vkmat::kBindings[i].binding == u.binding
			  && static_cast<int>(HE::vkmat::kBindings[i].kind) == u.kind;
		if (!ok)
			miss += " " + std::to_string(u.set) + "/" + std::to_string(u.binding) + ":" + std::to_string(u.kind);
	}
	return miss;
}

// The same for uses in a FRAGMENT shader, held to the stage bits too (a row
// that exists but is vertex-only does not serve the fragment stage), with the
// row for `skipBinding` taken out of the table — the negative control for a
// row that is not the last one. ~0u skips nothing.
std::string uncoveredVkFragment(const std::vector<VkUse>& uses, uint32_t skipBinding = ~0u)
{
	std::string miss;
	for (const VkUse& u : uses)
	{
		bool ok = false;
		for (uint32_t i = 0; i < HE::vkmat::kBindingCount && !ok; ++i)
		{
			const HE::vkmat::Binding& row = HE::vkmat::kBindings[i];
			ok = row.binding != skipBinding && u.set == 0 && row.binding == u.binding
			  && static_cast<int>(row.kind) == u.kind && (row.stages & HE::vkmat::kStageFragment);
		}
		if (!ok)
			miss += " " + std::to_string(u.set) + "/" + std::to_string(u.binding) + ":" + std::to_string(u.kind);
	}
	return miss;
}
} // namespace

TEST_CASE("Vulkan: a Masked material's pre-pass fragments use nothing the material layout keeps from the fragment stage")
{
	using MSL = HE::MaterialShaderLibrary;
	MaterialGraph g;
	const int out = g.addNode(MatNodeType::Output);
	g.findNode(out)->p[1] = 1.0f;
	const int tex = g.addNode(MatNodeType::TextureSample);
	REQUIRE(g.connect(tex, 1, out, HE::kMatOutputOpacityPin));
	const std::string gb = HE::generateFragment(g).glslGBuffer;
	MSL lib;
	const VkUse u{ 0, 1, static_cast<int>(HE::vkmat::DescKind::UniformBuffer) };
	for (const auto pass : { MSL::MaskedPass::Shadow, MSL::MaskedPass::GiGBuffer, MSL::MaskedPass::ViewPos, MSL::MaskedPass::ReflPrepass })
	{
		CAPTURE(static_cast<int>(pass));
		const std::string f = MSL::maskedDepthFragment(gb, pass);
		const auto& c = lib.fragment(std::hash<std::string>{}(f), f, MSL::Backend::SpirV);
		REQUIRE_MESSAGE(c.ok, c.log);
		std::string err;
		const std::vector<VkUse> uses = activeVkDescriptors(c.spirv, err);
		REQUIRE_MESSAGE(err.empty(), err);
		CHECK_MESSAGE(uncoveredVkFragment(uses).empty(), uncoveredVkFragment(uses));
		CHECK((std::find(uses.begin(), uses.end(), u) != uses.end()) == (pass != MSL::MaskedPass::Shadow));   // the U block
	}
}

TEST_CASE("Vulkan: the clustered variant adds exactly set 0 SSBOs 24..26, all in the material layout (Thema 117)")
{
	using B = HE::MaterialShaderLibrary::Backend;
	using HE::vkmat::DescKind;
	HE::MaterialShaderLibrary lib;

	// The table itself: what the renderer's pool is sized from.
	static_assert(HE::vkmat::countOf(DescKind::StorageBuffer) == 3);
	CHECK(HE::vkmat::kBindings[HE::vkmat::kPreClusterBindingCount + 0].binding == HE::vkmat::kClusterLightsBinding);
	CHECK(HE::vkmat::kBindings[HE::vkmat::kPreClusterBindingCount + 1].binding == HE::vkmat::kClusterGridBinding);
	CHECK(HE::vkmat::kBindings[HE::vkmat::kPreClusterBindingCount + 2].binding == HE::vkmat::kClusterIdxBinding);
	for (uint32_t i = 0; i < HE::vkmat::kBindingCount; ++i)
		for (uint32_t j = i + 1; j < HE::vkmat::kBindingCount; ++j)
			CHECK_MESSAGE(HE::vkmat::kBindings[i].binding != HE::vkmat::kBindings[j].binding,
			              "duplicate binding ", HE::vkmat::kBindings[i].binding);

	const std::vector<VkUse> clusterLists = {
		{ 0, HE::vkmat::kClusterLightsBinding, static_cast<int>(DescKind::StorageBuffer) },
		{ 0, HE::vkmat::kClusterGridBinding,   static_cast<int>(DescKind::StorageBuffer) },
		{ 0, HE::vkmat::kClusterIdxBinding,    static_cast<int>(DescKind::StorageBuffer) },
	};

	// Negative control for the reflection: a shader that really reads an SSBO
	// at binding 40 must report it, and the table must refuse it.
	{
		const std::string probe =
			"#version 450\n"
			"layout(std430, set = 0, binding = 40) readonly buffer P { vec4 p[]; };\n"
			"layout(set = 0, binding = 41) uniform sampler2D unusedTex;\n"
			"layout(location = 0) out vec4 o;\n"
			"void main() { o = p[0]; }\n";
		const he::shaderc::Result pr = he::shaderc::compile(probe, he::shaderc::Stage::Fragment,
		                                                    he::shaderc::Target::SpirvBinary);
		REQUIRE_MESSAGE(pr.ok, pr.log);
		std::string err;
		const std::vector<VkUse> u = activeVkDescriptors(pr.spirv, err);
		REQUIRE_MESSAGE(err.empty(), err);
		REQUIRE(u.size() == 1); // the declared-but-unread sampler is NOT active
		CHECK(u[0] == VkUse{ 0, 40, static_cast<int>(DescKind::StorageBuffer) });
		CHECK_FALSE(uncoveredVk(u, HE::vkmat::kBindingCount).empty());
	}

	const std::vector<NodeShaderCase> cases = allNodeShaderCases();
	REQUIRE(cases.size() > 40);
	int withLists = 0;
	std::set<VkUse> plainGap; // pre-existing: plain uses the table never covered
	for (const NodeShaderCase& c : cases)
	{
		const uint64_t h = caseHash(c);
		const auto& plain = lib.fragment(h, c.glsl, B::SpirV);
		const auto& cl    = lib.fragmentClustered(h, c.glsl, B::SpirV);
		REQUIRE_MESSAGE(plain.ok, c.name, ": ", plain.log);
		REQUIRE_MESSAGE(cl.ok, c.name, ": ", cl.log);
		std::string err;
		const std::vector<VkUse> up = activeVkDescriptors(plain.spirv, err);
		REQUIRE_MESSAGE(err.empty(), c.name, ": ", err);
		const std::vector<VkUse> uc = activeVkDescriptors(cl.spirv, err);
		REQUIRE_MESSAGE(err.empty(), c.name, ": ", err);

		// What the clustered twin uses beyond the plain shader: the three
		// lists, all or none (an unlit domain never reaches heLitP).
		std::vector<VkUse> added, dropped;
		std::set_difference(uc.begin(), uc.end(), up.begin(), up.end(), std::back_inserter(added));
		std::set_difference(up.begin(), up.end(), uc.begin(), uc.end(), std::back_inserter(dropped));
		CHECK_MESSAGE((added.empty() || added == clusterLists), c.name, ": clustered adds" , uncoveredVk(added, 0));
		CHECK_MESSAGE(dropped.empty(), c.name, ": clustered drops", uncoveredVk(dropped, 0));
		if (added == clusterLists)
		{
			++withLists;
			// The renderer's layout binds them; the layout before Thema 117 did not.
			CHECK_MESSAGE(uncoveredVk(added, HE::vkmat::kBindingCount).empty(), c.name);
			CHECK_MESSAGE(uncoveredVk(added, HE::vkmat::kPreClusterBindingCount) == uncoveredVk(added, 0), c.name);
		}
		// The plain shader never touches the lists (baked blobs = plain).
		for (const VkUse& u : up)
			CHECK_MESSAGE((u.binding < 24 || u.binding > 26), c.name, ": plain uses binding ", u.binding);
		for (const VkUse& u : up)
			if (!uncoveredVk({ u }, HE::vkmat::kBindingCount).empty()) plainGap.insert(u);
	}
	// Most cases are lit surface graphs: the lists must show up in them, or the
	// variant silently stopped shading clusters.
	CHECK(withLists * 2 > static_cast<int>(cases.size()));
	// Thema 120: the preamble's sky/AO/DDGI/GI-refl/cloud samplers (15..18,
	// 32, 33) are layout rows now — the DDGI atlases are written to 17/18 —
	// so none of them may fall back into the gap. Thema 143: nor may 14
	// (heLandscapeWeights, the painted terrain lavapipe crashed on).
	for (const VkUse& u : plainGap)
		for (uint32_t b : { 14u, 15u, 16u, 17u, 18u, 32u, 33u })
			CHECK_MESSAGE(u.binding != b, "plain uses binding ", b, " outside the material layout");
	MESSAGE("clustered SPIR-V with set 0 SSBOs 24..26: ", withLists, "/", cases.size(),
	        "; plain uses outside the layout (pre-existing):",
	        uncoveredVk(std::vector<VkUse>(plainGap.begin(), plainGap.end()), 0));
}

// ═══ Thema 143: heLandscapeWeights is a Vulkan material layout row ══════════
// A Landscape Layer Blend graph samples its weightmap at set 0 binding 14. The
// layout lacked that row: NVIDIA answered with VUID-…-layout-07988 and an
// "invalid" descriptor per draw (and drew the terrain unpainted), lavapipe with
// SIGSEGV in the first draw. Held here the same way as the Thema 117/120 rows:
// reflection of the statically used descriptors against HE::vkmat::kBindings.
TEST_CASE("Vulkan: heLandscapeWeights (binding 14) is in the material layout, and the rest of the gap is UI-only (Thema 143)")
{
	using B = HE::MaterialShaderLibrary::Backend;
	using HE::vkmat::DescKind;
	HE::MaterialShaderLibrary lib;
	const VkUse weights{ 0, HE::vkmat::kLandscapeWeightsBinding, static_cast<int>(DescKind::CombinedImageSampler) };

	// The row itself, fragment stage (plus the Displacement pin's tessellation
	// stages, Thema 207 — never the vertex stage), ahead of the cluster lists.
	bool row = false;
	for (uint32_t i = 0; i < HE::vkmat::kPreClusterBindingCount; ++i)
		row = row || (HE::vkmat::kBindings[i].binding == 14
		              && HE::vkmat::kBindings[i].kind == DescKind::CombinedImageSampler
		              && (HE::vkmat::kBindings[i].stages & ~HE::vkmat::kStageTess) == HE::vkmat::kStageFragment);
	CHECK(row);

	// The device limits. The fixed textures are plain sampled images read through TWO shared
	// samplers (Unreal's "Shared: Clamp"), so the fragment stage holds 8 SAMPLERS (heTex0,
	// heTexP0..3, heLandscapeWeights, the two shared ones) whatever the optional rows do, and
	// 18 images with both of them (the weightmap and, Thema 225 step 5, the fog volume at 34,
	// a texelFetch-only SampledImage), 17 without the fog row, 16 (the spec minimum, which every
	// device meets) without either - the renderer's fallbacks. As combined descriptors it was 17
	// samplers: over MoltenVK's hard limit of 16, where a Mac lost the row and every layer-blend
	// terrain drew white.
	CHECK(HE::vkmat::fragmentSamplerCount(true, true) == 8);
	CHECK(HE::vkmat::fragmentSamplerCount(false, false) == 7);
	CHECK(HE::vkmat::fragmentImageCount(true, true) == 18);
	CHECK(HE::vkmat::fragmentImageCount(true, false) == 17);
	CHECK(HE::vkmat::fragmentImageCount(false, false) == 16);
	CHECK(HE::vkmat::landscapeWeightsFit(16, 256));          // MoltenVK
	CHECK_FALSE(HE::vkmat::landscapeWeightsFit(16, 16, false)); // a device at the image minimum: fallback
	CHECK(HE::vkmat::landscapeWeightsFit(8, 17, false));
	CHECK_FALSE(HE::vkmat::landscapeWeightsFit(7, 256));
	CHECK_FALSE(HE::vkmat::landscapeWeightsFit(1u << 20, 16, false));
	CHECK_FALSE(HE::vkmat::fogVolumeFit(16, 17));
	CHECK(HE::vkmat::fogVolumeFit(16, 18));
	CHECK_FALSE(HE::vkmat::fogVolumeFit(7, 256));
	CHECK(HE::vkmat::fogVolumeFit(1u << 20, 1u << 20)); // NVIDIA / lavapipe class
	CHECK(HE::vkmat::landscapeWeightsFit(1u << 20, 1u << 20));
	// The SPIR-V flavour reads the fixed textures through the shared samplers and no combined
	// sampler stands in for them: the reflection loop below fails on a shader that declares one.
	for (uint32_t i = 0; i < HE::vkmat::kBindingCount; ++i)
	{
		const auto& r = HE::vkmat::kBindings[i];
		if (r.binding == 10 || r.binding == 11 || r.binding == 12 || r.binding == 13 || r.binding == 15
		    || r.binding == 16 || r.binding == 17 || r.binding == 18 || (r.binding >= 31 && r.binding <= 34))
			CHECK(r.kind == DescKind::SampledImage);
	}
	// The RVT rows (Thema 333) are combined samplers on top of whatever heLandscapeWeights/heFogVolume decided: 12 samplers
	// and 22 images with both, 11 and 20 with neither (the shared samplers keep RVT under MoltenVK's 16); a device that
	// fits neither keeps the layout it had (no RVT).
	CHECK(HE::vkmat::fragmentSamplerCount(true, true, true) == 12);
	CHECK(HE::vkmat::fragmentImageCount(true, true, true) == 22);
	CHECK(HE::vkmat::fragmentSamplerCount(false, false, true) == 11);
	CHECK(HE::vkmat::fragmentImageCount(false, false, true) == 20);
	CHECK(HE::vkmat::rvtFit(12, 22, true, true));
	CHECK_FALSE(HE::vkmat::rvtFit(11, 22, true, true));
	CHECK_FALSE(HE::vkmat::rvtFit(12, 21, true, true));
	CHECK(HE::vkmat::rvtFit(11, 20, false, false));
	CHECK_FALSE(HE::vkmat::rvtFit(10, 20, false, false));
	CHECK(HE::vkmat::rvtFit(16, 128, true, true));   // MoltenVK
	CHECK(HE::vkmat::rvtFit(1u << 20, 1u << 20, true, true));

	int landscapeCases = 0;
	std::set<VkUse> rvtUses;           // the RVT node's (Thema 333) own bindings, 40..43: layout rows since the Vulkan port
	std::set<VkUse> fragGap;           // stage-aware: what no fragment row serves
	std::set<std::string> fragGapCases;
	for (const NodeShaderCase& c : allNodeShaderCases())
	{
		const uint64_t h = caseHash(c);
		for (const bool clustered : { false, true })
		{
			const auto& sv = clustered ? lib.fragmentClustered(h, c.glsl, B::SpirV) : lib.fragment(h, c.glsl, B::SpirV);
			REQUIRE_MESSAGE(sv.ok, c.name, ": ", sv.log);
			std::string err;
			const std::vector<VkUse> uses = activeVkDescriptors(sv.spirv, err);
			REQUIRE_MESSAGE(err.empty(), c.name, ": ", err);
			// The Runtime Virtual Texture read (Thema 333) binds 40..43: the last four rows of the layout, which the renderer
			// leaves out on a device that cannot hold them (rvtFit) and then reports no RVT. Everything the node uses is
			// served, and the layout WITHOUT row 40 is its negative control.
			if (c.name.find("RVT Sample") == 0)
			{
				CHECK_MESSAGE(uncoveredVkFragment(uses).empty(), c.name, ": uses beyond the layout:", uncoveredVkFragment(uses));
				CHECK_MESSAGE(!uncoveredVkFragment(uses, HE::vkmat::kRvtFirstBinding).empty(), c.name, ": row 40 is what serves the table");
				for (const VkUse& u : uses)
					if (HE::vkmat::isRvtBinding(u.binding)) rvtUses.insert(u);
				continue;
			}
			const bool usesWeights = std::find(uses.begin(), uses.end(), weights) != uses.end();
			const bool declares    = c.glsl.find("heLandscapeWeights") != std::string::npos;
			// Only a layer-blend graph reaches binding 14 — what lets the renderer
			// gate its fallback on the GLSL text alone.
			CHECK_MESSAGE(usesWeights == declares, std::string(c.name));
			if (usesWeights)
			{
				++landscapeCases;
				// Positive: the full table serves it in the fragment stage.
				CHECK_MESSAGE(uncoveredVkFragment({ weights }).empty(), std::string(c.name));
				// Negative control: the same table without row 14 leaves exactly
				// that use uncovered — the state before this fix.
				CHECK_MESSAGE(uncoveredVkFragment(uses, 14) == " 0/14:1", std::string(c.name));
			}
			for (const VkUse& u : uses)
				if (!uncoveredVkFragment({ u }).empty())
				{
					fragGap.insert(u);
					fragGapCases.insert(c.name);
				}
		}
	}
	// The sweep did reach the Landscape Layer Blend node (plain + clustered).
	CHECK(landscapeCases >= 2);
	// The RVT node was swept, and its own bindings are the table and pool rows (set 0, 40..43).
	CHECK_FALSE(rvtUses.empty());
	for (const VkUse& u : rvtUses)
		CHECK_MESSAGE((u.binding >= 40 && u.binding <= 43), "the RVT node uses binding ", u.binding, " beyond 40..43");

	// What is left is the UI domain alone, and it is two uses no layout row can
	// fix: HeUI (binding 8) is a FRAGMENT uniform block where the layout has the
	// WPO vertex HeLighting, and heBackdrop (binding 9) is a combined sampler
	// where the layout has the WPO vertex HeParams UBO. Vulkan has no UI-material
	// pass (only GL/Metal draw UI-domain graphs), so the mesh path is the only
	// way in. Listed exactly, so the gap cannot grow silently.
	const std::set<VkUse> uiOnly = { { 0, 8, static_cast<int>(DescKind::UniformBuffer) },
	                                 { 0, 9, static_cast<int>(DescKind::CombinedImageSampler) } };
	CHECK_MESSAGE(fragGap == uiOnly, "fragment uses outside the layout:",
	              uncoveredVk(std::vector<VkUse>(fragGap.begin(), fragGap.end()), 0));
	for (const std::string& name : fragGapCases)
		CHECK_MESSAGE(name.find("(UI domain)") != std::string::npos, name, " uses a binding outside the layout");
}

// ═══ Thema 150 Schritt 4: the Vulkan deferred resolve's own set layout ═══════
// VulkanRenderer builds m_resolveSetLayout from HE::vkmat::kResolveBindings and
// runs deferredResolve[Clustered](SpirV) against it; the G-buffer tails of the
// graph materials run against the material layout (kBindings) in the G-buffer
// pass. A binding the layout lacks makes the pipeline invalid (NVIDIA draws
// garbage with one validation line, lavapipe crashes in the draw), and CI has
// no Vulkan device to show it. Same method as above: reflection of the
// statically used descriptors, held against the tables — set, binding, kind
// AND the fragment stage.
namespace
{
std::string uncoveredVkResolve(const std::vector<VkUse>& uses, uint32_t skipBinding = ~0u)
{
	std::string miss;
	for (const VkUse& u : uses)
	{
		bool ok = false;
		for (uint32_t i = 0; i < HE::vkmat::kResolveBindingCount && !ok; ++i)
		{
			const HE::vkmat::Binding& row = HE::vkmat::kResolveBindings[i];
			ok = row.binding != skipBinding && u.set == 0 && row.binding == u.binding
			  && static_cast<int>(row.kind) == u.kind && (row.stages & HE::vkmat::kStageFragment);
		}
		if (!ok)
			miss += " " + std::to_string(u.set) + "/" + std::to_string(u.binding) + ":" + std::to_string(u.kind);
	}
	return miss;
}
} // namespace

TEST_CASE("Vulkan: the deferred resolve's set layout covers both resolve variants, and the G-buffer tails fit the material layout (Thema 150)")
{
	using B = HE::MaterialShaderLibrary::Backend;
	using HE::vkmat::DescKind;
	namespace vm = HE::vkmat;
	HE::MaterialShaderLibrary lib;

	// The table: no duplicate binding, the cluster lists last, and few enough
	// fragment samplers for the spec minimum of 16 — no device needs a fallback.
	for (uint32_t i = 0; i < vm::kResolveBindingCount; ++i)
		for (uint32_t j = i + 1; j < vm::kResolveBindingCount; ++j)
			CHECK_MESSAGE(vm::kResolveBindings[i].binding != vm::kResolveBindings[j].binding,
			              "duplicate resolve binding ", vm::kResolveBindings[i].binding);
	CHECK(vm::kResolveBindings[vm::kResolvePreClusterBindingCount + 0].binding == vm::kClusterLightsBinding);
	CHECK(vm::kResolveBindings[vm::kResolvePreClusterBindingCount + 1].binding == vm::kClusterGridBinding);
	CHECK(vm::kResolveBindings[vm::kResolvePreClusterBindingCount + 2].binding == vm::kClusterIdxBinding);
	uint32_t fragSamplers = 0;
	for (uint32_t i = 0; i < vm::kResolveBindingCount; ++i)
		if (vm::kResolveBindings[i].kind == DescKind::CombinedImageSampler
		    && (vm::kResolveBindings[i].stages & vm::kStageFragment))
			++fragSamplers;
	CHECK(fragSamplers == 4);   // the G-buffer; the fixed textures are images behind two shared samplers
	CHECK(vm::resolveCountOf(DescKind::Sampler) + fragSamplers <= 16);
	CHECK(fragSamplers + vm::resolveCountOf(DescKind::SampledImage) <= 16); // images: inside the spec minimum too

	// Both variants, reflected.
	const auto& plain = lib.deferredResolve(B::SpirV);
	const auto& clus  = lib.deferredResolveClustered(B::SpirV);
	REQUIRE_MESSAGE(plain.ok, plain.log);
	REQUIRE_MESSAGE(clus.ok, clus.log);
	std::string err;
	const std::vector<VkUse> up = activeVkDescriptors(plain.spirv, err);
	REQUIRE_MESSAGE(err.empty(), err);
	const std::vector<VkUse> uc = activeVkDescriptors(clus.spirv, err);
	REQUIRE_MESSAGE(err.empty(), err);

	// Positive: every statically used descriptor has its row.
	CHECK_MESSAGE(uncoveredVkResolve(up).empty(), "8-light resolve outside the layout:", uncoveredVkResolve(up));
	CHECK_MESSAGE(uncoveredVkResolve(uc).empty(), "clustered resolve outside the layout:", uncoveredVkResolve(uc));

	// The resolve's own inputs are really read: G-buffer 19..22 (sampled) and
	// HeResolve 23 — a resolve that silently stopped reading GB3 would pass the
	// coverage check above and draw nothing.
	const int kCis = static_cast<int>(DescKind::CombinedImageSampler);
	const int kUbo = static_cast<int>(DescKind::UniformBuffer);
	const int kSsbo = static_cast<int>(DescKind::StorageBuffer);
	for (const VkUse& want : { VkUse{ 0, vm::kResolveGB0Binding, kCis }, VkUse{ 0, vm::kResolveGB1Binding, kCis },
	                           VkUse{ 0, vm::kResolveGB2Binding, kCis }, VkUse{ 0, vm::kResolveDepthBinding, kCis },
	                           VkUse{ 0, vm::kResolveUboBinding, kUbo }, VkUse{ 0, 0, kUbo } })
	{
		CHECK_MESSAGE(std::find(up.begin(), up.end(), want) != up.end(), "8-light resolve does not use ", want.binding);
		CHECK_MESSAGE(std::find(uc.begin(), uc.end(), want) != uc.end(), "clustered resolve does not use ", want.binding);
	}

	// Clustered = the 8-light resolve + exactly the three lists.
	const std::vector<VkUse> lists = { { 0, vm::kClusterLightsBinding, kSsbo },
	                                   { 0, vm::kClusterGridBinding,   kSsbo },
	                                   { 0, vm::kClusterIdxBinding,    kSsbo } };
	std::vector<VkUse> added, dropped;
	std::set_difference(uc.begin(), uc.end(), up.begin(), up.end(), std::back_inserter(added));
	std::set_difference(up.begin(), up.end(), uc.begin(), uc.end(), std::back_inserter(dropped));
	CHECK_MESSAGE(added == lists, "clustered adds", uncoveredVk(added, 0));
	CHECK_MESSAGE(dropped.empty(), "clustered drops", uncoveredVk(dropped, 0));

	// Negative controls: the table without the GB3 row leaves exactly that use
	// uncovered, and the MATERIAL layout (which the resolve must not borrow)
	// lacks the whole G-buffer + HeResolve.
	CHECK(uncoveredVkResolve(up, vm::kResolveDepthBinding) == " 0/22:1");
	CHECK(uncoveredVkFragment(up) == " 0/19:1 0/20:1 0/21:1 0/22:1 0/23:0");

	// G-buffer tails (MaterialGraph's glslGBuffer) of every surface node graph:
	// they run in the G-buffer pass on the MATERIAL layout, so every use must
	// have a fragment row there — heLandscapeWeights (14) included.
	int tails = 0;
	std::set<VkUse> gbGap;
	for (const HE::MatNodeDesc& d : HE::matNodeRegistry())
	{
		if (d.type == MatNodeType::Output || d.type == MatNodeType::FnInput ||
		    d.type == MatNodeType::FnOutput || d.type == MatNodeType::FunctionCall)
			continue;
		const HE::MatShaderGen gen = HE::generateFragment(graphForNode(d.type, HE::MatDomain::Surface));
		if (gen.glslGBuffer.empty()) continue; // unlit graphs have none
		const auto& sv = lib.fragment(std::hash<std::string>{}(gen.glslGBuffer), gen.glslGBuffer, B::SpirV);
		REQUIRE_MESSAGE(sv.ok, d.name, ": ", sv.log);
		const std::vector<VkUse> uses = activeVkDescriptors(sv.spirv, err);
		REQUIRE_MESSAGE(err.empty(), d.name, ": ", err);
		++tails;
		for (const VkUse& u : uses)
			if (!uncoveredVkFragment({ u }).empty()) gbGap.insert(u);
	}
	CHECK(tails > 40);
	CHECK_MESSAGE(gbGap.empty(), "G-buffer tail uses outside the material layout:",
	              uncoveredVk(std::vector<VkUse>(gbGap.begin(), gbGap.end()), 0));
}

// ═══ Thema 117 Schritt 6: OpenGL 4.3 binds the clustered variant ═════════════
// OpenGLRenderer links forward graph materials from standardVertex /
// customVertex(GLSL430) + fragmentClustered(GLSL430) and binds the lists on
// SSBO 4/5/6; uniform blocks and samplers stay bound by NAME. There is no
// GL 4.3 context anywhere this runs (macOS GL is 4.1, CI has no display), so
// the judge is glslang in plain OpenGL mode (no SPIR-V/Vulkan rules): the
// GLSL 4.30 front end a driver would run, plus TProgram::link, which holds the
// two stages against each other (same-named blocks must match).
namespace
{
bool glslGlLink(const std::string& vs, const std::string& fs, std::string& err)
{
	glslang::InitializeProcess();
	bool ok = true;
	{
		glslang::TShader v(EShLangVertex), f(EShLangFragment);
		const char* vp = vs.c_str();
		const char* fp = fs.c_str();
		v.setStrings(&vp, 1);
		f.setStrings(&fp, 1);
		const TBuiltInResource* res = GetDefaultResources();
		if (!v.parse(res, 100, false, EShMsgDefault)) { ok = false; err += std::string("vertex: ") + v.getInfoLog(); }
		if (!f.parse(res, 100, false, EShMsgDefault)) { ok = false; err += std::string("fragment: ") + f.getInfoLog(); }
		if (ok)
		{
			glslang::TProgram p;
			p.addShader(&v);
			p.addShader(&f);
			if (!p.link(EShMsgDefault)) { ok = false; err += std::string("link: ") + p.getInfoLog(); }
		}
	}
	glslang::FinalizeProcess();
	return ok;
}

// Every `layout(... binding = N ...)` of an emitted GLSL source: on a shader
// storage block → `buffers`, on anything else → `other` (the declaration text).
struct GlBindings
{
	std::set<int>            buffers;
	std::vector<std::string> other;
};
GlBindings glBindingsOf(const std::string& src)
{
	GlBindings out;
	static const std::regex decl(R"(layout\(([^)]*)\)([^;{]*))");
	static const std::regex bind(R"(binding\s*=\s*(\d+))");
	for (auto it = std::sregex_iterator(src.begin(), src.end(), decl); it != std::sregex_iterator(); ++it)
	{
		const std::string q = (*it)[1].str(), rest = (*it)[2].str();
		std::smatch m;
		if (!std::regex_search(q, m, bind)) continue;
		if (std::regex_search(rest, std::regex(R"(\bbuffer\b)")))
			out.buffers.insert(std::stoi(m[1].str()));
		else
			out.other.push_back(q + rest);
	}
	return out;
}
} // namespace

TEST_CASE("OpenGL 4.3: the clustered variant is GLSL 4.30 with SSBOs 4..6 only and links with its vertex (Thema 117)")
{
	using B = HE::MaterialShaderLibrary::Backend;
	using L = HE::MaterialShaderLibrary;
	static_assert(L::kGlClusterLightsSsboBinding > 3, "the GI compute passes own SSBO bindings 0..3");
	static_assert(L::kGlClusterIndexSsboBinding < 8, "GL 4.3 guarantees only 8 SSBO bindings");
	const std::set<int> lists = { L::kGlClusterLightsSsboBinding, L::kGlClusterGridSsboBinding,
	                              L::kGlClusterIndexSsboBinding };
	HE::MaterialShaderLibrary lib;

	SUBCASE("the judge rejects a cross-stage block mismatch (negative control)")
	{
		const std::string vs =
			"#version 430\nlayout(std140) uniform B { vec4 a; } ub;\nvoid main() { gl_Position = ub.a; }\n";
		const std::string fsGood =
			"#version 430\nlayout(std140) uniform B { vec4 a; } ub;\nout vec4 o;\nvoid main() { o = ub.a; }\n";
		const std::string fsBad =
			"#version 430\nlayout(std140) uniform B { vec2 a; } ub;\nout vec4 o;\nvoid main() { o = vec4(ub.a, 0.0, 1.0); }\n";
		std::string err;
		CHECK_MESSAGE(glslGlLink(vs, fsGood, err), err);
		std::string errBad;
		CHECK_FALSE(glslGlLink(vs, fsBad, errBad));
		MESSAGE("negative control rejected with: ", errBad);
	}
	SUBCASE("Glsl430 drops uniform/sampler bindings, keeps SSBOs, pins move them")
	{
		const std::string probe =
			"#version 450\n"
			"layout(std140, set = 0, binding = 3) uniform U { vec4 u; };\n"
			"layout(set = 0, binding = 5) uniform sampler2D tex;\n"
			"layout(std430, set = 0, binding = 40) readonly buffer P { vec4 p[]; };\n"
			"layout(location = 0) out vec4 o;\n"
			"void main() { o = u + p[0] + texture(tex, vec2(0.5)); }\n";
		using namespace he::shaderc;
		const Result plain = compile(probe, Stage::Fragment, Target::Glsl430);
		REQUIRE_MESSAGE(plain.ok, plain.log);
		const GlBindings pb = glBindingsOf(plain.source);
		CHECK(pb.buffers == std::set<int>{ 40 });
		CHECK_MESSAGE(pb.other.empty(), (pb.other.empty() ? std::string() : pb.other.front()));
		const Result pinned = compileGlslPinned(probe, Stage::Fragment, { { Stage::Fragment, 0, 40, 2 } });
		REQUIRE_MESSAGE(pinned.ok, pinned.log);
		CHECK(glBindingsOf(pinned.source).buffers == std::set<int>{ 2 });
		CHECK(glBindingsOf(pinned.source).other.empty());
		// A pin for the other stage leaves it alone.
		const Result vsPin = compileGlslPinned(probe, Stage::Fragment, { { Stage::Vertex, 0, 40, 2 } });
		REQUIRE(vsPin.ok);
		CHECK(glBindingsOf(vsPin.source).buffers == std::set<int>{ 40 });
	}
	SUBCASE("every node shader: 4.30, lists on 4/5/6 or nothing, links with its vertex")
	{
		const std::vector<NodeShaderCase> cases = allNodeShaderCases();
		REQUIRE(cases.size() > 40);
		int withLists = 0;
		for (const NodeShaderCase& c : cases)
		{
			const uint64_t h = caseHash(c);
			const auto& f = lib.fragmentClustered(h, c.glsl, B::GLSL430);
			REQUIRE_MESSAGE(f.ok, c.name, ": ", f.log);
			const auto& v = c.vertBody.empty()
				? lib.standardVertex(B::GLSL430)
				: lib.customVertex(std::hash<std::string>{}(c.vertBody), c.vertBody, B::GLSL430);
			REQUIRE_MESSAGE(v.ok, c.name, ": ", v.log);
			CHECK_MESSAGE(f.source.rfind("#version 430", 0) == 0, c.name);
			CHECK_MESSAGE(v.source.rfind("#version 430", 0) == 0, c.name);

			const GlBindings fb = glBindingsOf(f.source);
			CHECK_MESSAGE((fb.buffers.empty() || fb.buffers == lists), c.name, ": unexpected SSBO bindings");
			CHECK_MESSAGE(fb.other.empty(), c.name, ": bound by layout: ", (fb.other.empty() ? std::string() : fb.other.front()));
			if (fb.buffers == lists) ++withLists;
			const GlBindings vb = glBindingsOf(v.source);
			CHECK_MESSAGE((vb.buffers.empty() && vb.other.empty()), c.name, ": vertex carries a binding");

			std::string err;
			CHECK_MESSAGE(glslGlLink(v.source, f.source, err), c.name, ": ", err);
			// The plain GLSL 4.10 program the renderer falls back to has no
			// storage blocks at all (macOS GL 4.1 compiles it).
			CHECK_MESSAGE(lib.fragment(h, c.glsl, B::GLSL410).source.find(" buffer ") == std::string::npos, c.name);
		}
		CHECK(withLists * 2 > static_cast<int>(cases.size()));
		MESSAGE("GLSL 4.30 clustered fragments with SSBOs 4/5/6: ", withLists, "/", cases.size());
	}
}

// The exporter (and the HE_DUMP_MATPRECOMPILE witness) bake through
// HE::bakeMaterialShaderVariant. Thema 123: every backend's variant now carries
// the clustered twin next to the plain pair, and GL's is a GLSL 4.30 PAIR —
// GL clusters only with both stages at 4.30, so a 4.30 fragment next to the
// 4.10 `vertex` would never link. Same glslang judge as above (no GL 4.3
// context runs anywhere this does); the baked text must also be byte-identical
// to what the renderer cross-compiles, or the runtime witness proves nothing.
TEST_CASE("Export bake: every backend carries the clustered twin, GL as a linking GLSL 4.30 pair (Thema 123)")
{
	using B = HE::MaterialShaderLibrary::Backend;
	using RB = HE::RendererBackend;
	HE::MaterialShaderLibrary lib;
	const std::vector<NodeShaderCase> cases = allNodeShaderCases();
	REQUIRE(cases.size() > 40);

	SUBCASE("GL: every node shader bakes a 4.30 pair that links and matches the runtime")
	{
		int wpo = 0;
		for (const NodeShaderCase& c : cases)
		{
			MaterialShaderVariant var;
			std::string error;
			std::vector<std::string> warnings;
			REQUIRE_MESSAGE(HE::bakeMaterialShaderVariant(lib, RB::OpenGL, c.glsl, c.vertBody, var, error, warnings),
			                c.name, ": ", error);
			CHECK_MESSAGE(warnings.empty(), c.name, ": ", (warnings.empty() ? std::string() : warnings.front()));
			CHECK(var.backend == static_cast<uint8_t>(RB::OpenGL));
			CHECK_MESSAGE(var.vertex.rfind("#version 410", 0) == 0, c.name);
			CHECK_MESSAGE(var.fragment.rfind("#version 410", 0) == 0, c.name);
			REQUIRE_MESSAGE(!var.fragmentClustered.empty(), c.name);
			REQUIRE_MESSAGE(!var.vertexClustered.empty(), c.name);
			CHECK_MESSAGE(var.vertexClustered.rfind("#version 430", 0) == 0, c.name);
			CHECK_MESSAGE(var.fragmentClustered.rfind("#version 430", 0) == 0, c.name);
			std::string err;
			CHECK_MESSAGE(glslGlLink(var.vertexClustered, var.fragmentClustered, err), c.name, ": ", err);

			const uint64_t h = std::hash<std::string>{}(c.glsl);
			CHECK_MESSAGE(var.fragmentClustered == lib.fragmentClustered(h, c.glsl, B::GLSL430).source, c.name);
			const auto& v430 = c.vertBody.empty()
				? lib.standardVertex(B::GLSL430)
				: lib.customVertex(std::hash<std::string>{}(c.vertBody), c.vertBody, B::GLSL430);
			CHECK_MESSAGE(var.vertexClustered == v430.source, c.name);
			if (!c.vertBody.empty()) ++wpo;
		}
		MESSAGE("GL baked clustered pairs linked: ", cases.size(), " (", wpo, " with a WPO vertex)");
	}
	SUBCASE("Metal / HLSL / SPIR-V: the clustered fragment pairs with the plain vertex")
	{
		// A lit case — heLitP is what the clustered twin changes.
		const NodeShaderCase* lit = nullptr;
		for (const NodeShaderCase& c : cases)
			if (c.vertBody.empty() && c.glsl.find("heLitP") != std::string::npos) { lit = &c; break; }
		REQUIRE(lit != nullptr);
		for (RB rb : { RB::Metal, RB::D3D11, RB::D3D12, RB::Vulkan })
		{
			CAPTURE(static_cast<int>(rb));
			MaterialShaderVariant var;
			std::string error;
			std::vector<std::string> warnings;
			REQUIRE_MESSAGE(HE::bakeMaterialShaderVariant(lib, rb, lit->glsl, lit->vertBody, var, error, warnings), error);
			CHECK(warnings.empty());
			CHECK(var.backend == static_cast<uint8_t>(rb));
			CHECK(!var.uiVertex.empty());
			REQUIRE(!var.fragmentClustered.empty());
			CHECK(var.vertexClustered.empty());
			CHECK(var.fragmentClustered != var.fragment);
			if (rb == RB::Vulkan)
			{
				std::vector<uint32_t> words;
				CHECK(HE::MaterialShaderLibrary::spirvFromBytes(var.fragmentClustered, words));
				CHECK(!words.empty());
			}
		}
	}
	SUBCASE("the baked twin survives the PSHD roundtrip")
	{
		std::vector<MaterialShaderVariant> vars(2);
		std::string error;
		std::vector<std::string> warnings;
		REQUIRE(HE::bakeMaterialShaderVariant(lib, RB::OpenGL, cases.front().glsl, cases.front().vertBody,
		                                      vars[0], error, warnings));
		REQUIRE(HE::bakeMaterialShaderVariant(lib, RB::Vulkan, cases.front().glsl, cases.front().vertBody,
		                                      vars[1], error, warnings));
		const auto out = HE::decodeMaterialShaderVariants(HE::encodeMaterialShaderVariants(vars));
		REQUIRE(out.size() == 2);
		for (size_t i = 0; i < 2; ++i)
		{
			CHECK(out[i].fragmentClustered == vars[i].fragmentClustered);
			CHECK(out[i].vertexClustered   == vars[i].vertexClustered);
			CHECK(out[i].uiVertex          == vars[i].uiVertex);
		}
	}
	SUBCASE("a plain-only failure is an error, not a variant")
	{
		MaterialShaderVariant var;
		var.backend = 0xEE;
		std::string error;
		std::vector<std::string> warnings;
		CHECK_FALSE(HE::bakeMaterialShaderVariant(lib, RB::Metal, "this is not glsl", "", var, error, warnings));
		CHECK(!error.empty());
		CHECK(var.backend == 0xEE); // untouched
	}
}

TEST_CASE("Deferred resolve HLSL registers stay inside SM 5.0's bindable range (Thema 150)")
{
	// docs/deferred-renderer-plan.md §10.4. Unpinned, SPIRV-Cross put the
	// G-buffer on s19..s22, the preamble's 16..18/31..33 samplers on s16+ and
	// HeResolve on b23 — FXC rejects that (X4509) and D3D11/D3D12 would silently
	// stay forward. This is the net on the emitted text for macOS/Linux; the FXC
	// and WARP cases below are the proof on Windows.
	using B   = HE::MaterialShaderLibrary::Backend;
	using MSL = HE::MaterialShaderLibrary;
	MSL lib;
	const MSL::Compiled& plain = lib.deferredResolve(B::HLSL);
	const MSL::Compiled& clus  = lib.deferredResolveClustered(B::HLSL);
	REQUIRE_MESSAGE(plain.ok, plain.log);
	REQUIRE_MESSAGE(clus.ok, clus.log);
	auto reg = [](char k, int n) { return "register(" + std::string(1, k) + std::to_string(n) + ")"; };
	for (const std::string* ps : { &plain.source, &clus.source })
	{
		CHECK(ps->find(reg('b', MSL::kHlslResolveUboReg)) != std::string::npos);  // HeResolve
		CHECK(ps->find(reg('b', 0)) != std::string::npos);                         // HeLighting
		CHECK(ps->find(reg('t', MSL::kHlslResolveGB0Reg))   != std::string::npos);
		CHECK(ps->find(reg('s', MSL::kHlslResolveGB0Sampler)) != std::string::npos);
		CHECK(ps->find(reg('t', MSL::kHlslResolveGB1Reg))   != std::string::npos);
		CHECK(ps->find(reg('s', MSL::kHlslResolveGB1Sampler)) != std::string::npos);
		CHECK(ps->find(reg('t', MSL::kHlslResolveGB2Reg))   != std::string::npos);
		CHECK(ps->find(reg('s', MSL::kHlslResolveGB2Sampler)) != std::string::npos);
		CHECK(ps->find(reg('t', MSL::kHlslResolveDepthReg)) != std::string::npos);
		CHECK(ps->find(reg('s', MSL::kHlslResolveDepthSampler)) != std::string::npos);
		// The canonical numbers are gone, every sampler and cbuffer register exists.
		CHECK(ps->find("register(b23)") == std::string::npos);
		CHECK_MESSAGE(maxRegister(*ps, 's') <= 15, "a resolve sampler past s15: s", maxRegister(*ps, 's'));
		CHECK_MESSAGE(maxRegister(*ps, 'b') <= 13, "a resolve cbuffer past b13: b", maxRegister(*ps, 'b'));
		CHECK_FALSE_MESSAGE(twoLiveSamplersShareRegister(*ps), "two live samplers on one register (FXC X4500)");
		// The G-buffer keeps clear of the built-in scene shader's structured
		// cluster lists (t18..t20) — a view left there would be read as a grid.
		for (int t : { 19, 20, 21, 22 })
			CHECK_MESSAGE(ps->find(reg('t', t)) == std::string::npos, "the resolve binds t", t);
	}
	// The cluster lists only in the clustered variant, as raw buffers on t24..t26.
	for (int t : { 24, 25, 26 })
	{
		CHECK(clus.source.find(reg('t', t)) != std::string::npos);
		CHECK(plain.source.find(reg('t', t)) == std::string::npos);
	}
	CHECK(clus.source.find("ByteAddressBuffer") != std::string::npos);

	// The variant gates: tile is Metal-only, GL 4.1 has no SSBO for the
	// clustered one, Vulkan gets it with the canonical bindings (step 4).
	CHECK_FALSE(lib.deferredResolveTile(B::HLSL).ok);
	CHECK_FALSE(lib.deferredResolveClustered(B::GLSL410).ok);
	CHECK(lib.deferredResolve(B::GLSL410).ok);
	const MSL::Compiled& vkClus = lib.deferredResolveClustered(B::SpirV);
	CHECK_MESSAGE(vkClus.ok, vkClus.log);
	CHECK(lib.fullscreenVertex(B::HLSL).ok);
}

#if defined(_WIN32)
TEST_CASE("Every node's HLSL compiles under FXC exactly as D3D11/D3D12 compile it")
{
	// The real thing: D3DCompile with the profiles, entry point and flags both
	// renderers' GetOrBuildMaterialShaders use (D3D11Renderer.cpp / D3D12Renderer.cpp,
	// "main", vs_5_0 / ps_5_0, no flags in Release).
	using Microsoft::WRL::ComPtr;
	using B = HE::MaterialShaderLibrary::Backend;
	auto fxc = [](const std::string& src, const char* name, const char* profile, std::string& err) -> bool {
		ComPtr<ID3DBlob> blob, cerr;
		const HRESULT hr = D3DCompile(src.c_str(), src.size(), name, nullptr, nullptr,
		                              "main", profile, 0, 0, &blob, &cerr);
		if (cerr) err.assign(static_cast<const char*>(cerr->GetBufferPointer()), cerr->GetBufferSize());
		return SUCCEEDED(hr) && blob && blob->GetBufferSize() > 0;
	};

	// Negative control first: a compiler that accepts garbage (or a stub that
	// never runs) must not be able to turn the loop below green.
	{
		std::string err;
		REQUIRE_FALSE(fxc("float4 main() : SV_Target { return nonsense; }", "neg", "ps_5_0", err));
		REQUIRE_FALSE(err.empty());
	}

	HE::MaterialShaderLibrary lib;
	{
		std::string err;
		CHECK_MESSAGE(fxc(lib.standardVertex(B::HLSL).source, "matVS", "vs_5_0", err), "standard vertex: ", err);
	}
	// The rule the sampler pins lean on (liveSamplerRegisters), measured on the
	// real compiler with three synthetic shaders rather than inferred from the
	// material sweep: (a) a dead SamplerState declared BEFORE a live one on the
	// same register — the exact shape of s0 (heLandscapeWeights is pinned ahead
	// of heAO in declaration order); (b) the reverse order; (c) a dead
	// SamplerState alone on s16, past the SM 5.0 range. Only (a) is what the
	// preamble depends on, so only (a) is asserted; (b)/(c) are logged so the
	// next person who has to move a pin knows what FXC will say without a run.
	{
		auto probe = [&](const char* body, const char* what) -> bool {
			std::string e;
			const bool ok = fxc(body, what, "ps_5_0", e);
			const std::string verdict = ok ? std::string("accepted") : ("rejected: " + e);
			MESSAGE("FXC probe [", what, "]: ", verdict);
			return ok;
		};
		const bool deadThenLive = probe(
			"Texture2D<float4> a : register(t0); SamplerState sa : register(s0);\n"
			"Texture2D<float4> b : register(t1); SamplerState sb : register(s0);\n"
			"float4 main(float2 uv : TEXCOORD0) : SV_Target { return a.Load(int3(0,0,0)) + b.Sample(sb, uv); }",
			"dead SamplerState before a live one on s0");
		CHECK_MESSAGE(deadThenLive, "FXC no longer accepts a dead SamplerState beside a live one — "
		                            "the heAO/heLandscapeWeights share of s0 is broken");
		probe("Texture2D<float4> a : register(t0); SamplerState sa : register(s0);\n"
		      "Texture2D<float4> b : register(t1); SamplerState sb : register(s0);\n"
		      "float4 main(float2 uv : TEXCOORD0) : SV_Target { return a.Sample(sa, uv) + b.Load(int3(0,0,0)); }",
		      "live SamplerState before a dead one on s0");
		probe("Texture2D<float4> a : register(t0); SamplerState sa : register(s16);\n"
		      "float4 main(float2 uv : TEXCOORD0) : SV_Target { return a.Load(int3(0,0,0)); }",
		      "dead SamplerState alone on s16");
		// And the negative that gives the probe its teeth: two LIVE users.
		std::string e;
		const bool bothLive = fxc(
			"Texture2D<float4> a : register(t0); SamplerState sa : register(s0);\n"
			"Texture2D<float4> b : register(t1); SamplerState sb : register(s0);\n"
			"float4 main(float2 uv : TEXCOORD0) : SV_Target { return a.Sample(sa, uv) + b.Sample(sb, uv); }",
			"two live on s0", "ps_5_0", e);
		CHECK_FALSE_MESSAGE(bothLive, "FXC accepted two live samplers on one register — X4500 is gone?");
		CHECK(e.find("X4500") != std::string::npos);
	}
	// No exclusions: every node shader, the wired Landscape Layer Blend included
	// (it is in the sweep only unwired; the WARP case below builds the wired one).
	int okPs = 0, total = 0;
	for (const NodeShaderCase& c : allNodeShaderCases())
	{
		++total;
		std::string err;
		const bool ok = fxc(lib.fragment(caseHash(c), c.glsl, B::HLSL).source, "matPS", "ps_5_0", err);
		CHECK_MESSAGE(ok, "FXC rejected the pixel shader for '", c.name, "': ", err);
		okPs += ok ? 1 : 0;
		if (!c.vertBody.empty())
		{
			std::string verr;
			const auto& cv = lib.customVertex(std::hash<std::string>{}(c.vertBody), c.vertBody, B::HLSL);
			CHECK_MESSAGE(fxc(cv.source, "matVS", "vs_5_0", verr), "FXC rejected the custom vertex for '", c.name, "': ", verr);
		}
	}
	MESSAGE("FXC accepted ", okPs, "/", total, " node pixel shaders (ps_5_0)");

	// Thema 117: the clustered heLitP variant (fragmentClustered) — three
	// ByteAddressBuffers on t24..t26 and a per-pixel-length light loop. Same
	// sweep, same profile, so a D3D backend can switch to it without a surprise.
	int okCl = 0;
	for (const NodeShaderCase& c : allNodeShaderCases())
	{
		std::string err;
		const bool ok = fxc(lib.fragmentClustered(caseHash(c), c.glsl, B::HLSL).source, "matPSCl", "ps_5_0", err);
		CHECK_MESSAGE(ok, "FXC rejected the CLUSTERED pixel shader for '", c.name, "': ", err);
		okCl += ok ? 1 : 0;
	}
	MESSAGE("FXC accepted ", okCl, "/", total, " clustered node pixel shaders (ps_5_0)");
	// Why the cluster loop samples with SampleLevel: logged, not asserted — the
	// next person who wants texture() back sees FXC's verdict without a run.
	{
		std::string e;
		const bool ok = fxc(
			"ByteAddressBuffer n : register(t1);\n"
			"Texture2D<float4> a : register(t0); SamplerState sa : register(s0);\n"
			"float4 main(float4 pos : SV_Position) : SV_Target {\n"
			"  float4 r = 0; uint c = n.Load(uint(pos.x) * 4);\n"
			"  for (uint k = 0; k < c; ++k) r += a.Sample(sa, pos.xy * k);\n"
			"  return r; }",
			"gradient in per-pixel loop", "ps_5_0", e);
		MESSAGE("FXC probe [Sample inside a per-pixel-length loop]: ", ok ? std::string("accepted") : ("rejected: " + e));
	}
}

// ═══ Thema 56: the D3D12 material root signature against a real device ═══════
// FXC accepting the pixel shader is only half of what D3D12 asks. The other half
// is CreateGraphicsPipelineState, which checks every register the bytecode binds
// against the root signature and refuses the PSO (E_INVALIDARG) when one is
// uncovered. The shared lighting preamble binds t14..t18 / t31..t33 and the
// moved samplers s0/s1/s3/s8/s9/s14/s15 STATICALLY — their gates are runtime
// uniforms FXC cannot fold — so a signature that only covers the "material"
// registers t2/t4..t7/t10..t13 fails every lit graph material on real hardware
// and the draw silently falls back to built-in PBR. A WARP device reproduces
// that verdict on a runner without a GPU: the description in
// D3D12MaterialRootSignature.h (the one the renderer serialises) has to be
// accepted, the pre-fix one (kLegacyRangeCount / kLegacySamplerCount) has to
// be rejected, or the premise of the fix is wrong. Nothing here draws: a draw
// with a gate set (cloud shadow, AO, sky IBL …) needs the D3D12 fill to bind
// the real targets, which is the D3D11-parity job, not this one.
namespace
{
struct WarpDevice
{
	Microsoft::WRL::ComPtr<IDXGIFactory4>  factory;
	Microsoft::WRL::ComPtr<IDXGIAdapter>   adapter;
	Microsoft::WRL::ComPtr<ID3D12Device>   device;
	Microsoft::WRL::ComPtr<ID3D12InfoQueue> infoQueue; // null without the SDK layers (CI runners)
	std::string log;
};

// Always WARP, never the box's GPU: the verdict must not depend on the driver
// the runner happens to have. The debug layer is optional — Graphics Tools is
// not installed on a stock runner — but when it is there its messages are the
// best diagnostic a failing CHECK can carry, so they are collected.
bool createWarpDevice(WarpDevice& w)
{
	using Microsoft::WRL::ComPtr;
	{
		ComPtr<ID3D12Debug> dbg;
		if (SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(&dbg)))) dbg->EnableDebugLayer();
	}
	HRESULT hr = CreateDXGIFactory2(0, IID_PPV_ARGS(&w.factory));
	if (FAILED(hr)) { w.log = "CreateDXGIFactory2 failed: " + std::to_string(hr); return false; }
	hr = w.factory->EnumWarpAdapter(IID_PPV_ARGS(&w.adapter));
	if (FAILED(hr)) { w.log = "EnumWarpAdapter failed: " + std::to_string(hr); return false; }
	hr = D3D12CreateDevice(w.adapter.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&w.device));
	if (FAILED(hr)) { w.log = "D3D12CreateDevice(WARP) failed: " + std::to_string(hr); return false; }
	w.device.As(&w.infoQueue); // stays null without the debug layer
	return true;
}

// Everything the info queue collected since the last call, as one string.
std::string drainInfoQueue(WarpDevice& w)
{
	if (!w.infoQueue) return {};
	std::string out;
	const UINT64 n = w.infoQueue->GetNumStoredMessages();
	for (UINT64 i = 0; i < n; ++i)
	{
		SIZE_T len = 0;
		w.infoQueue->GetMessage(i, nullptr, &len);
		std::vector<char> buf(len);
		auto* msg = reinterpret_cast<D3D12_MESSAGE*>(buf.data());
		if (SUCCEEDED(w.infoQueue->GetMessage(i, msg, &len)) && msg->pDescription)
			out += std::string(msg->pDescription, msg->DescriptionByteLength) + "\n";
	}
	w.infoQueue->ClearStoredMessages();
	return out;
}

HRESULT makeRootSignature(ID3D12Device* dev, const D3D12_ROOT_SIGNATURE_DESC& desc,
                          Microsoft::WRL::ComPtr<ID3D12RootSignature>& out, std::string& err)
{
	using Microsoft::WRL::ComPtr;
	ComPtr<ID3DBlob> sig, blob;
	HRESULT hr = D3D12SerializeRootSignature(&desc, D3D_ROOT_SIGNATURE_VERSION_1, &sig, &blob);
	if (blob) err.assign(static_cast<const char*>(blob->GetBufferPointer()), blob->GetBufferSize());
	if (FAILED(hr)) return hr;
	return dev->CreateRootSignature(0, sig->GetBufferPointer(), sig->GetBufferSize(), IID_PPV_ARGS(&out));
}

// The PSO description D3D12Renderer::GetOrBuildMaterialPSO builds (LDR, opaque):
// same input layout, formats and state, so the ONLY thing that differs between
// the positive and the negative case below is the root signature.
HRESULT makeMaterialPso(ID3D12Device* dev, ID3D12RootSignature* rs, ID3DBlob* vs, ID3DBlob* ps,
                        Microsoft::WRL::ComPtr<ID3D12PipelineState>& out)
{
	static const D3D12_INPUT_ELEMENT_DESC layout[] = {
		{ "TEXCOORD", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0,  0, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
		{ "TEXCOORD", 1, DXGI_FORMAT_R32G32B32_FLOAT, 0, 12, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
		{ "TEXCOORD", 2, DXGI_FORMAT_R32G32_FLOAT,    0, 24, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
	};
	D3D12_GRAPHICS_PIPELINE_STATE_DESC pd{};
	pd.pRootSignature        = rs;
	pd.VS                    = { vs->GetBufferPointer(), vs->GetBufferSize() };
	pd.PS                    = { ps->GetBufferPointer(), ps->GetBufferSize() };
	pd.InputLayout           = { layout, 3 };
	pd.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
	pd.NumRenderTargets      = 1;
	pd.RTVFormats[0]         = DXGI_FORMAT_R8G8B8A8_UNORM;
	pd.DSVFormat             = DXGI_FORMAT_D32_FLOAT;
	pd.SampleDesc.Count      = 1;
	pd.SampleMask            = UINT_MAX;
	pd.RasterizerState.FillMode        = D3D12_FILL_MODE_SOLID;
	pd.RasterizerState.CullMode        = D3D12_CULL_MODE_NONE;
	pd.RasterizerState.DepthClipEnable = TRUE;
	pd.DepthStencilState.DepthEnable    = TRUE;
	pd.DepthStencilState.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ALL;
	pd.DepthStencilState.DepthFunc      = D3D12_COMPARISON_FUNC_LESS;
	pd.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
	return dev->CreateGraphicsPipelineState(&pd, IID_PPV_ARGS(&out));
}

// The RVT node's table/pool (t40..t43) and cold (BC7) pages (t44..t46, step 9) are the last two ranges of the D3D12
// material root signature, cold being the very last one. The signature WITHOUT that last range is the negative control:
// it must leave only RVT registers uncovered — which ones depends on whether the test graph's own output wiring left a
// dead-code-eliminated reference to a given cold texture (HE_RVT_COLD defaults on), so this accepts any subset of them.
bool onlyRvtBindings(std::string miss)
{
	for (const char* n : { "heRvtTable(2:40)", "heRvtAlbedo(2:41)", "heRvtNormal(2:42)", "heRvtSurface(2:43)",
	                        "heRvtAlbedoC(2:44)", "heRvtNormalC(2:45)", "heRvtSurfaceC(2:46)" })
		for (size_t at; (at = miss.find(n)) != std::string::npos;) miss.erase(at, std::strlen(n));
	return miss.find_first_not_of(", ") == std::string::npos;
}

Microsoft::WRL::ComPtr<ID3DBlob> fxcBlob(const std::string& src, const char* profile, std::string& err)
{
	Microsoft::WRL::ComPtr<ID3DBlob> blob, cerr;
	const HRESULT hr = D3DCompile(src.c_str(), src.size(), "mat", nullptr, nullptr,
	                              "main", profile, 0, 0, &blob, &cerr);
	if (cerr) err.assign(static_cast<const char*>(cerr->GetBufferPointer()), cerr->GetBufferSize());
	return SUCCEEDED(hr) ? blob : nullptr;
}

// One resource binding the compiled bytecode keeps (D3DReflect): its kind and
// register. Anything FXC dead-stripped is absent — which is what makes this
// evidence that the preamble's samples are IN the shader, not merely declared.
struct Binding { D3D_SHADER_INPUT_TYPE type; UINT reg; std::string name; };
std::vector<Binding> reflectBindings(ID3DBlob* bytecode)
{
	using Microsoft::WRL::ComPtr;
	std::vector<Binding> out;
	ComPtr<ID3D12ShaderReflection> refl;
	if (FAILED(D3DReflect(bytecode->GetBufferPointer(), bytecode->GetBufferSize(), IID_PPV_ARGS(&refl))))
		return out;
	D3D12_SHADER_DESC sd{};
	refl->GetDesc(&sd);
	for (UINT i = 0; i < sd.BoundResources; ++i)
	{
		D3D12_SHADER_INPUT_BIND_DESC b{};
		if (SUCCEEDED(refl->GetResourceBindingDesc(i, &b)))
			out.push_back({ b.Type, b.BindPoint, b.Name ? b.Name : "" });
	}
	return out;
}
bool binds(const std::vector<Binding>& v, D3D_SHADER_INPUT_TYPE t, UINT reg)
{
	return std::any_of(v.begin(), v.end(), [&](const Binding& b) { return b.type == t && b.reg == reg; });
}

// Does the (possibly truncated) description cover this binding? Textures must
// fall inside one of the table's ranges, samplers must be one of the static
// samplers, cbuffers one of the root CBVs, raw / structured buffers (the
// clustered variant's t24..t26) one of the root SRVs. The description's own
// counts are the truth here, not a second hand-written list.
bool coveredBy(const HE::d3d12mat::MaterialRootSignature& rs, UINT rangeCount, UINT samplerCount,
               const Binding& b, UINT paramCount = HE::d3d12mat::kParamCount)
{
	switch (b.type)
	{
		case D3D_SIT_TEXTURE:
			for (UINT r = 0; r < rangeCount; ++r)
				if (b.reg >= rs.ranges[r].BaseShaderRegister &&
				    b.reg <  rs.ranges[r].BaseShaderRegister + rs.ranges[r].NumDescriptors)
					return true;
			return false;
		case D3D_SIT_SAMPLER:
			for (UINT i = 0; i < samplerCount; ++i)
				if (rs.samplers[i].ShaderRegister == b.reg) return true;
			return false;
		case D3D_SIT_CBUFFER:
			for (UINT i = 0; i < paramCount; ++i)
				if (rs.params[i].ParameterType == D3D12_ROOT_PARAMETER_TYPE_CBV &&
				    rs.params[i].Descriptor.ShaderRegister == b.reg)
					return true;
			return false;
		case D3D_SIT_BYTEADDRESS:
		case D3D_SIT_STRUCTURED:
			for (UINT i = 0; i < paramCount; ++i)
				if (rs.params[i].ParameterType == D3D12_ROOT_PARAMETER_TYPE_SRV &&
				    rs.params[i].Descriptor.ShaderRegister == b.reg)
					return true;
			return false;
		default:
			return false; // a UAV would be news
	}
}
} // namespace

TEST_CASE("D3D12: a lit graph material's PSO needs the FULL material root signature (WARP)")
{
	using Microsoft::WRL::ComPtr;
	using B = HE::MaterialShaderLibrary::Backend;
	WarpDevice w;
	const bool haveWarp = createWarpDevice(w);
	REQUIRE_MESSAGE(haveWarp, w.log);
	if (!w.infoQueue) MESSAGE("no D3D12 debug layer on this machine (runtime verdicts only)");

	HE::MaterialShaderLibrary lib;
	std::string err;
	ComPtr<ID3DBlob> vs = fxcBlob(lib.standardVertex(B::HLSL).source, "vs_5_0", err);
	REQUIRE_MESSAGE(vs.Get() != nullptr, "standard vertex: ", err);

	// The demo graph is LIT (BaseColor + Metallic into a Surface Output): its
	// heLitP call is what drags the whole preamble in. The reflection proves
	// the bytecode still binds the sky cube, the AO buffer, both DDGI atlases,
	// the forward reflection results and the cloud-shadow map — FXC kept every
	// one of them, so the PSO genuinely depends on the fix.
	const std::string glsl = HE::generateFragment(makeDemoGraph()).glsl;
	const auto& hl = lib.fragment(std::hash<std::string>{}(glsl), glsl, B::HLSL);
	REQUIRE_MESSAGE(hl.ok, hl.log);
	ComPtr<ID3DBlob> ps = fxcBlob(hl.source, "ps_5_0", err);
	REQUIRE_MESSAGE(ps.Get() != nullptr, "demo graph pixel shader: ", err);
	{
		const std::vector<Binding> b = reflectBindings(ps.Get());
		REQUIRE(!b.empty());
		for (UINT t : { 15u, 16u, 17u, 18u, 31u, 32u, 33u })
			CHECK_MESSAGE(binds(b, D3D_SIT_TEXTURE, t), "the lit PS no longer binds t", t,
			              " — the preamble changed, re-check D3D12MaterialRootSignature.h");
		for (UINT sreg : { 1u, 3u, 8u, 9u, 14u, 15u })
			CHECK_MESSAGE(binds(b, D3D_SIT_SAMPLER, sreg), "the lit PS no longer binds s", sreg);
		// s0 is heAO's DEAD sampler (texelFetch → Load): declared in the HLSL,
		// absent from the bytecode. That absence is what makes room for
		// heLandscapeWeights below.
		CHECK_MESSAGE(!binds(b, D3D_SIT_SAMPLER, 0), "the lit PS binds s0 — heAO is sampled through a sampler again, "
		                                             "and heLandscapeWeights has no register left");
		CHECK(binds(b, D3D_SIT_CBUFFER, 0)); // HeLighting (HeParams b3 is dead-stripped: the demo graph has no parameters)
	}

	// Positive: the description the renderer serialises → root signature + PSO.
	HE::d3d12mat::MaterialRootSignature full;
	HE::d3d12mat::DescribeMaterialRootSignature(full);
	ComPtr<ID3D12RootSignature> fullRs;
	{
		const HRESULT hr = makeRootSignature(w.device.Get(), full.desc, fullRs, err);
		const std::string why = drainInfoQueue(w);
		REQUIRE_MESSAGE(SUCCEEDED(hr), "full root signature: ", err, why);
	}
	{
		ComPtr<ID3D12PipelineState> pso;
		const HRESULT hr = makeMaterialPso(w.device.Get(), fullRs.Get(), vs.Get(), ps.Get(), pso);
		const std::string why = drainInfoQueue(w);
		CHECK_MESSAGE(SUCCEEDED(hr), "PSO against the full signature failed, hr=", hr, ": ", why);
	}

	// Negative control: the pre-Thema-56 signature (five ranges, nine samplers)
	// with the SAME shaders and PSO description. If WARP accepts this, the bug
	// this test guards never existed and the whole premise needs a second look —
	// do not loosen the assertion, report it.
	HE::d3d12mat::MaterialRootSignature legacy;
	HE::d3d12mat::DescribeMaterialRootSignature(legacy, HE::d3d12mat::kLegacyRangeCount,
	                                            HE::d3d12mat::kLegacySamplerCount);
	ComPtr<ID3D12RootSignature> legacyRs;
	{
		const HRESULT hr = makeRootSignature(w.device.Get(), legacy.desc, legacyRs, err);
		const std::string why = drainInfoQueue(w);
		REQUIRE_MESSAGE(SUCCEEDED(hr), "legacy root signature: ", err, why);
	}
	{
		ComPtr<ID3D12PipelineState> pso;
		const HRESULT hr = makeMaterialPso(w.device.Get(), legacyRs.Get(), vs.Get(), ps.Get(), pso);
		const std::string why = drainInfoQueue(w);
		CHECK_MESSAGE(hr == E_INVALIDARG, "the legacy signature was NOT rejected (hr=", hr,
		              ") — the premise of Thema 56 is wrong: ", why);
		CHECK(pso.Get() == nullptr);
		if (!why.empty()) MESSAGE("legacy rejection: ", why);
	}

	// Two more shapes a project ships, both against the full signature: Texture
	// Sample nodes (heTex0 t2 + heTexP0/1 t4/t5) and World Position Offset (the
	// custom vertex, b8/b9 on the VS side).
	auto psoFor = [&](const char* what, const std::string& fragGlsl, const std::string& vertBody)
	{
		const uint64_t h = std::hash<std::string>{}(fragGlsl);
		const auto& f = lib.fragment(h, fragGlsl, B::HLSL);
		REQUIRE_MESSAGE(f.ok, what, ": ", f.log);
		std::string e;
		ComPtr<ID3DBlob> p = fxcBlob(f.source, "ps_5_0", e);
		REQUIRE_MESSAGE(p.Get() != nullptr, what, " pixel shader: ", e);
		ComPtr<ID3DBlob> v = vs;
		if (!vertBody.empty())
		{
			const auto& cv = lib.customVertex(std::hash<std::string>{}(vertBody), vertBody, B::HLSL);
			REQUIRE_MESSAGE(cv.ok, what, ": ", cv.log);
			v = fxcBlob(cv.source, "vs_5_0", e);
			REQUIRE_MESSAGE(v.Get() != nullptr, what, " custom vertex: ", e);
		}
		ComPtr<ID3D12PipelineState> pso;
		const HRESULT hr = makeMaterialPso(w.device.Get(), fullRs.Get(), v.Get(), p.Get(), pso);
		const std::string why = drainInfoQueue(w);
		CHECK_MESSAGE(SUCCEEDED(hr), what, ": PSO failed, hr=", hr, ": ", why);
	};
	{
		MaterialGraph t;
		const int out = t.addNode(MatNodeType::Output);
		const int def = t.addNode(MatNodeType::TextureSample);           // no path → heTex0
		const int a   = t.addNode(MatNodeType::TextureSample);
		t.findNode(a)->s = "Tex/grass.hasset";                            // → heTexP0
		const int b   = t.addNode(MatNodeType::TextureSample);
		t.findNode(b)->s = "Tex/rock.hasset";                             // → heTexP1
		const int add = t.addNode(MatNodeType::Add);
		REQUIRE(t.connect(def, 0, add, 0));
		REQUIRE(t.connect(a,   0, add, 1));
		REQUIRE(t.connect(add, 0, out, HE::kMatOutputBaseColorPin));
		REQUIRE(t.connect(b,   0, out, HE::kMatOutputEmissivePin));
		const HE::MatShaderGen gen = HE::generateFragment(t);
		REQUIRE(gen.textures.size() == 2);
		psoFor("Texture Sample x3", gen.glsl, gen.vertexBody);
	}
	{
		MaterialGraph g = MaterialGraph::makeDefault();
		int out = 0;
		for (auto& n : g.nodes) if (n.type == MatNodeType::Output) out = n.id;
		const int tm  = g.addNode(MatNodeType::Time);
		const int sn  = g.addNode(MatNodeType::Sine);
		const int cmb = g.addNode(MatNodeType::Combine3);
		REQUIRE(g.connect(tm,  0, sn,  0));
		REQUIRE(g.connect(sn,  0, cmb, 0));
		REQUIRE(g.connect(cmb, 0, out, HE::kMatOutputWPOPin));
		const HE::MatShaderGen gen = HE::generateFragment(g);
		REQUIRE_FALSE(gen.vertexBody.empty());
		psoFor("World Position Offset", gen.glsl, gen.vertexBody);
	}

	// A WIRED Landscape Layer Blend — the shape that used to die in FXC with
	// X4500 (heLandscapeWeights unpinned on s14 beside the live heCloudShadow,
	// run 35217490668). Its sampler now lives on s0, the register heAO leaves
	// dead, so the real thing has to hold end to end: FXC accepts it, the
	// bytecode binds t14 AND s0, and the PSO builds against the full signature.
	// The legacy signature (no t14 range) must still refuse it — the positive
	// verdict is worthless without a device that can say no.
	for (int layers : { 3, 8 })
	{
		CAPTURE(layers);
		const std::string lglsl = HE::generateFragment(landscapeGraph(layers)).glsl;
		const auto& lf = lib.fragment(std::hash<std::string>{}(lglsl), lglsl, B::HLSL);
		REQUIRE_MESSAGE(lf.ok, lf.log);
		std::string lerr;
		ComPtr<ID3DBlob> lps = fxcBlob(lf.source, "ps_5_0", lerr);
		REQUIRE_MESSAGE(lps.Get() != nullptr, "wired Landscape Layer Blend pixel shader: ", lerr);
		{
			const std::vector<Binding> b = reflectBindings(lps.Get());
			CHECK_MESSAGE(binds(b, D3D_SIT_TEXTURE, 14), "the landscape PS does not bind t14 (heLandscapeWeights)");
			CHECK_MESSAGE(binds(b, D3D_SIT_SAMPLER, 0),  "the landscape PS does not bind s0 (heLandscapeWeights' sampler)");
			CHECK_MESSAGE(binds(b, D3D_SIT_TEXTURE, 16), "the landscape PS does not bind t16 (heAO)");
			for (UINT sreg : { 1u, 3u, 8u, 9u, 14u, 15u })
				CHECK_MESSAGE(binds(b, D3D_SIT_SAMPLER, sreg), "the landscape PS no longer binds s", sreg);
		}
		{
			ComPtr<ID3D12PipelineState> pso;
			const HRESULT hr = makeMaterialPso(w.device.Get(), fullRs.Get(), vs.Get(), lps.Get(), pso);
			const std::string why = drainInfoQueue(w);
			CHECK_MESSAGE(SUCCEEDED(hr), "wired Landscape Layer Blend: PSO against the full signature failed, hr=", hr, ": ", why);
		}
		{
			ComPtr<ID3D12PipelineState> pso;
			const HRESULT hr = makeMaterialPso(w.device.Get(), legacyRs.Get(), vs.Get(), lps.Get(), pso);
			const std::string why = drainInfoQueue(w);
			CHECK_MESSAGE(hr == E_INVALIDARG, "the legacy signature accepted the landscape PS (hr=", hr, "): ", why);
			CHECK(pso.Get() == nullptr);
		}
	}

	// Thema 117: the clustered variant the renderer now cross-compiles for every
	// graph material (fragmentClustered). Its three ByteAddressBuffers t24..t26
	// are in the bytecode (heLitP's cluster loop reads them behind a runtime
	// gate FXC cannot fold) and the full signature covers them with root SRVs
	// 6..8 — the indices bindClusterRoots sets. Negative control: the same
	// signature WITHOUT those three params (kPreClusterParamCount) must refuse
	// the clustered PS yet still accept the plain one, so the verdict is about
	// t24..t26 and nothing else.
	{
		const auto& cf = lib.fragmentClustered(std::hash<std::string>{}(glsl), glsl, B::HLSL);
		REQUIRE_MESSAGE(cf.ok, cf.log);
		std::string cerr;
		ComPtr<ID3DBlob> cps = fxcBlob(cf.source, "ps_5_0", cerr);
		REQUIRE_MESSAGE(cps.Get() != nullptr, "clustered demo graph pixel shader: ", cerr);
		{
			const std::vector<Binding> b = reflectBindings(cps.Get());
			for (UINT t : { 24u, 25u, 26u })
				CHECK_MESSAGE(binds(b, D3D_SIT_BYTEADDRESS, t), "the clustered PS does not bind a ByteAddressBuffer on t", t);
			const std::vector<Binding> plainB = reflectBindings(ps.Get());
			for (UINT t : { 24u, 25u, 26u })
				CHECK_MESSAGE(!binds(plainB, D3D_SIT_BYTEADDRESS, t), "the PLAIN PS binds t", t, " — fragment() grew cluster code");
		}
		CHECK(full.params[HE::d3d12mat::kRootClusterLights].ParameterType == D3D12_ROOT_PARAMETER_TYPE_SRV);
		CHECK(full.params[HE::d3d12mat::kRootClusterLights].Descriptor.ShaderRegister == 24);
		CHECK(full.params[HE::d3d12mat::kRootClusterGrid].Descriptor.ShaderRegister   == 25);
		CHECK(full.params[HE::d3d12mat::kRootClusterIdx].Descriptor.ShaderRegister    == 26);
		{
			ComPtr<ID3D12PipelineState> pso;
			const HRESULT hr = makeMaterialPso(w.device.Get(), fullRs.Get(), vs.Get(), cps.Get(), pso);
			const std::string why = drainInfoQueue(w);
			CHECK_MESSAGE(SUCCEEDED(hr), "clustered PSO against the full signature failed, hr=", hr, ": ", why);
		}

		HE::d3d12mat::MaterialRootSignature preCluster;
		HE::d3d12mat::DescribeMaterialRootSignature(preCluster, HE::d3d12mat::kRangeCount,
		                                            HE::d3d12mat::kSamplerCount,
		                                            HE::d3d12mat::kPreClusterParamCount);
		ComPtr<ID3D12RootSignature> preClusterRs;
		{
			const HRESULT hr = makeRootSignature(w.device.Get(), preCluster.desc, preClusterRs, err);
			const std::string why = drainInfoQueue(w);
			REQUIRE_MESSAGE(SUCCEEDED(hr), "pre-cluster root signature: ", err, why);
		}
		{
			ComPtr<ID3D12PipelineState> pso;
			const HRESULT hr = makeMaterialPso(w.device.Get(), preClusterRs.Get(), vs.Get(), cps.Get(), pso);
			const std::string why = drainInfoQueue(w);
			CHECK_MESSAGE(hr == E_INVALIDARG, "the pre-cluster signature accepted the clustered PS (hr=", hr,
			              ") — t24..t26 are not what the PSO depends on: ", why);
			CHECK(pso.Get() == nullptr);
			if (!why.empty()) MESSAGE("pre-cluster rejection: ", why);
		}
		{
			ComPtr<ID3D12PipelineState> pso;
			const HRESULT hr = makeMaterialPso(w.device.Get(), preClusterRs.Get(), vs.Get(), ps.Get(), pso);
			const std::string why = drainInfoQueue(w);
			CHECK_MESSAGE(SUCCEEDED(hr), "the PLAIN PS failed against the pre-cluster signature, hr=", hr, ": ", why);
		}
	}
}

// A UI quad's material (Thema 342): MaterialShaderLibrary::uiVertex with the UI-domain fragment, which D3D12Renderer
// builds under HE::d3d12mat::UIMaterialRootSignature with the UI canvas PSO's state (no input layout, no depth, RGBA8).
// Every UI material the engine builds itself has to make a PSO there; heBackdrop (t9) is what the mesh signature lacks.
TEST_CASE("D3D12: UI-domain materials build against the UI material root signature (WARP, Thema 342)")
{
	using Microsoft::WRL::ComPtr;
	using B = HE::MaterialShaderLibrary::Backend;
	WarpDevice w;
	const bool haveWarp = createWarpDevice(w);
	REQUIRE_MESSAGE(haveWarp, w.log);

	HE::MaterialShaderLibrary lib;
	std::string err;
	const auto& uv = lib.uiVertex(B::HLSL);
	REQUIRE_MESSAGE(uv.ok, uv.log);
	ComPtr<ID3DBlob> vs = fxcBlob(uv.source, "vs_5_0", err);
	REQUIRE_MESSAGE(vs.Get() != nullptr, "uiVertex: ", err);

	HE::d3d12mat::UIMaterialRootSignature uiDesc;
	HE::d3d12mat::DescribeUIMaterialRootSignature(uiDesc);
	HE::d3d12mat::MaterialRootSignature meshDesc;
	HE::d3d12mat::DescribeMaterialRootSignature(meshDesc);
	ComPtr<ID3D12RootSignature> uiRs, meshRs;
	{
		const HRESULT hr = makeRootSignature(w.device.Get(), uiDesc.desc, uiRs, err);
		const std::string why = drainInfoQueue(w);
		REQUIRE_MESSAGE(SUCCEEDED(hr), "UI material root signature: ", err, why);
		REQUIRE(SUCCEEDED(makeRootSignature(w.device.Get(), meshDesc.desc, meshRs, err)));
	}
	const auto psoAgainst = [&](ID3D12RootSignature* rs, ID3DBlob* ps, ComPtr<ID3D12PipelineState>& out)
	{
		D3D12_GRAPHICS_PIPELINE_STATE_DESC pd{};
		pd.pRootSignature = rs;
		pd.VS = { vs->GetBufferPointer(), vs->GetBufferSize() };
		pd.PS = { ps->GetBufferPointer(), ps->GetBufferSize() };
		pd.SampleMask               = UINT_MAX;
		pd.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
		pd.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
		pd.PrimitiveTopologyType    = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
		pd.NumRenderTargets         = 1;
		pd.RTVFormats[0]            = DXGI_FORMAT_R8G8B8A8_UNORM;
		pd.SampleDesc.Count         = 1;
		pd.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
		return w.device->CreateGraphicsPipelineState(&pd, IID_PPV_ARGS(&out));
	};
	const auto pixelShader = [&](const MaterialGraph& g)
	{
		const std::string glsl = HE::generateFragment(g).glsl;
		const auto& f = lib.fragment(std::hash<std::string>{}(glsl), glsl, B::HLSL);
		REQUIRE_MESSAGE(f.ok, f.log);
		std::string e;
		ComPtr<ID3DBlob> ps = fxcBlob(f.source, "ps_5_0", e);
		REQUIRE_MESSAGE(ps.Get() != nullptr, "UI pixel shader: ", e);
		return ps;
	};

	HE::UIStateEffect fx[static_cast<int>(HE::UIEffectState::COUNT)];
	for (HE::UIStateEffect& e : fx)
	{ e.glow = { 0.4f, 0.7f, 1.0f, 0.8f }; e.sheen = 0.5f; e.desaturate = 0.5f; }
	std::vector<std::pair<std::string, MaterialGraph>> graphs = {
		{ "state effects", HE::buildUIStateEffectMaterial(fx) },
		{ "radial fill",   HE::buildUIRadialFillMaterial() },
		{ "backdrop",      backdropGraph() },
	};
	for (int i = 0; i < static_cast<int>(HE::UIEffectMaterial::COUNT); ++i)
	{
		const auto kind = static_cast<HE::UIEffectMaterial>(i);
		graphs.emplace_back(HE::uiEffectMaterialName(kind), HE::buildUIEffectMaterial(kind));
	}
	for (const auto& [name, graph] : graphs)
	{
		CAPTURE(name);
		const ComPtr<ID3DBlob> ps = pixelShader(graph);
		ComPtr<ID3D12PipelineState> pso;
		const HRESULT hr = psoAgainst(uiRs.Get(), ps.Get(), pso);
		const std::string why = drainInfoQueue(w);
		CHECK_MESSAGE(SUCCEEDED(hr), "PSO against the UI signature failed, hr=", hr, ": ", why);
	}

	// The registers the renderer feeds: HeUI on b8 (through the root parameter a mesh uses for the WPO vertex's
	// HeLighting) and heBackdrop on t9. The mesh signature has no t9 and must refuse it.
	const ComPtr<ID3DBlob> glass = pixelShader(backdropGraph());
	const std::vector<Binding> b = reflectBindings(glass.Get());
	CHECK(binds(b, D3D_SIT_CBUFFER, 8));
	CHECK(binds(b, D3D_SIT_TEXTURE, HE::d3d12mat::kUIBackdropReg));
	CHECK(uiDesc.params[HE::d3d12mat::kRootLightCBVS].Descriptor.ShaderRegister == 8);
	{
		ComPtr<ID3D12PipelineState> pso;
		const HRESULT hr = psoAgainst(meshRs.Get(), glass.Get(), pso);
		const std::string why = drainInfoQueue(w);
		CHECK_MESSAGE(hr == E_INVALIDARG, "the mesh signature accepted the backdrop PS (hr=", hr, "): ", why);
		CHECK(pso.Get() == nullptr);
	}
}

TEST_CASE("D3D12: a material's tile landscape variant builds against the landscape root signature, and not against the material's (WARP, Thema 326)")
{
	using Microsoft::WRL::ComPtr;
	using B = HE::MaterialShaderLibrary::Backend;
	WarpDevice w;
	const bool haveWarp = createWarpDevice(w);
	REQUIRE_MESSAGE(haveWarp, w.log);

	HE_TEST::RvtOffScope rvtOff;
	HE::MaterialShaderLibrary lib;
	std::string err;
	const HE::MatShaderGen gen = HE::generateFragment(HE::buildAutoLandscapeGraph().graph, HE::weatherFunctionLoader());
	const auto& v = lib.landscapeVertex(B::HLSL);
	REQUIRE_MESSAGE(v.ok, v.log);
	ComPtr<ID3DBlob> vs = fxcBlob(v.source, "vs_5_0", err);
	REQUIRE_MESSAGE(vs.Get() != nullptr, "landscape vertex: ", err);

	// What D3D12RendererImpl::GetOrBuildLandscapeMaterialPSO describes: no input layout (the grid is SV_VertexID).
	const auto makePso = [&](ID3D12RootSignature* rs, ID3DBlob* ps, ComPtr<ID3D12PipelineState>& out)
	{
		D3D12_GRAPHICS_PIPELINE_STATE_DESC pd{};
		pd.pRootSignature        = rs;
		pd.VS                    = { vs->GetBufferPointer(), vs->GetBufferSize() };
		pd.PS                    = { ps->GetBufferPointer(), ps->GetBufferSize() };
		pd.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
		pd.NumRenderTargets      = 1;
		pd.RTVFormats[0]         = DXGI_FORMAT_R16G16B16A16_FLOAT;
		pd.DSVFormat             = DXGI_FORMAT_D32_FLOAT;
		pd.SampleDesc.Count      = 1;
		pd.SampleMask            = UINT_MAX;
		pd.RasterizerState.FillMode        = D3D12_FILL_MODE_SOLID;
		pd.RasterizerState.CullMode        = D3D12_CULL_MODE_NONE;
		pd.RasterizerState.DepthClipEnable = TRUE;
		pd.DepthStencilState.DepthEnable    = TRUE;
		pd.DepthStencilState.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ALL;
		pd.DepthStencilState.DepthFunc      = D3D12_COMPARISON_FUNC_LESS;
		pd.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
		return w.device->CreateGraphicsPipelineState(&pd, IID_PPV_ARGS(&out));
	};

	HE::d3d12mat::LandscapeRootSignature ls;
	HE::d3d12mat::DescribeLandscapeRootSignature(ls);
	ComPtr<ID3D12RootSignature> lsRs;
	{
		const HRESULT hr = makeRootSignature(w.device.Get(), ls.desc, lsRs, err);
		const std::string why = drainInfoQueue(w);
		REQUIRE_MESSAGE(SUCCEEDED(hr), "landscape root signature: ", err, why);
	}
	// The negative control: the plain material signature has neither b12 / b13 nor t47..t55.
	HE::d3d12mat::MaterialRootSignature mat;
	HE::d3d12mat::DescribeMaterialRootSignature(mat);
	ComPtr<ID3D12RootSignature> matRs;
	REQUIRE(SUCCEEDED(makeRootSignature(w.device.Get(), mat.desc, matRs, err)));
	drainInfoQueue(w);

	for (const bool clustered : { false, true })
	{
		const auto& f = lib.landscapeFragment(0x32612, gen.glsl, B::HLSL, clustered);
		REQUIRE_MESSAGE(f.ok, f.log);
		ComPtr<ID3DBlob> ps = fxcBlob(f.source, "ps_5_0", err);
		REQUIRE_MESSAGE(ps.Get() != nullptr, "landscape fragment (clustered ", clustered, "): ", err);
		{
			ComPtr<ID3D12PipelineState> pso;
			const HRESULT hr = makePso(lsRs.Get(), ps.Get(), pso);
			const std::string why = drainInfoQueue(w);
			CHECK_MESSAGE(SUCCEEDED(hr), "PSO against the landscape signature failed (clustered ", clustered, "), hr=", hr, ": ", why);
		}
		{
			ComPtr<ID3D12PipelineState> pso;
			const HRESULT hr = makePso(matRs.Get(), ps.Get(), pso);
			drainInfoQueue(w);
			CHECK_MESSAGE(FAILED(hr), "the material signature took the landscape variant: the negative control does not hold");
		}
	}
}

TEST_CASE("D3D12: the deferred resolve and G-buffer PSOs build against their signatures (WARP, Thema 150)")
{
	// docs/deferred-renderer-plan.md §10.8 Schritt 3. The resolve is heLitP in a
	// fullscreen pass: the material preamble's registers PLUS b4 / t27..t30. Its
	// signature (DescribeResolveRootSignature, what D3D12Renderer serialises)
	// must accept the 8-light and the clustered resolve; the plain material
	// signature must refuse them — otherwise the extra param and range are not
	// what the PSO depends on. The G-buffer PSOs (graph tail + three MRTs) ride
	// on the unchanged material signature.
	using Microsoft::WRL::ComPtr;
	using B   = HE::MaterialShaderLibrary::Backend;
	using MSL = HE::MaterialShaderLibrary;
	namespace dm = HE::d3d12mat;
	static_assert(dm::kResolveGBufferReg == MSL::kHlslResolveGB0Reg, "t27 = heGB0");
	static_assert(dm::kResolveUboReg     == MSL::kHlslResolveUboReg, "b4 = HeResolve");
	static_assert(dm::kResolvePointSamplers[0] == MSL::kHlslResolveGB0Sampler
	           && dm::kResolvePointSamplers[1] == MSL::kHlslResolveGB1Sampler
	           && dm::kResolvePointSamplers[2] == MSL::kHlslResolveGB2Sampler
	           && dm::kResolvePointSamplers[3] == MSL::kHlslResolveDepthSampler,
	              "the resolve's point samplers are the kHlslResolve* ones");
	WarpDevice w;
	const bool haveWarp = createWarpDevice(w);
	REQUIRE_MESSAGE(haveWarp, w.log);

	MSL lib;
	std::string err;
	ComPtr<ID3DBlob> fsVs = fxcBlob(lib.fullscreenVertex(B::HLSL).source, "vs_5_0", err);
	REQUIRE_MESSAGE(fsVs.Get() != nullptr, "fullscreen vertex: ", err);
	ComPtr<ID3DBlob> resolvePs = fxcBlob(lib.deferredResolve(B::HLSL).source, "ps_5_0", err);
	REQUIRE_MESSAGE(resolvePs.Get() != nullptr, "resolve: ", err);
	ComPtr<ID3DBlob> clusterPs = fxcBlob(lib.deferredResolveClustered(B::HLSL).source, "ps_5_0", err);
	REQUIRE_MESSAGE(clusterPs.Get() != nullptr, "clustered resolve: ", err);
	{
		const std::vector<Binding> b = reflectBindings(clusterPs.Get());
		for (UINT t : { 27u, 28u, 29u, 30u })
			CHECK_MESSAGE(binds(b, D3D_SIT_TEXTURE, t), "the resolve no longer binds t", t);
		for (UINT t : { 24u, 25u, 26u })
			CHECK_MESSAGE(binds(b, D3D_SIT_BYTEADDRESS, t), "the clustered resolve does not bind t", t);
		CHECK(binds(b, D3D_SIT_CBUFFER, 4));
	}

	// The renderer's resolve PSO: no input layout, one RGBA16F target (the HDR
	// scene colour), no depth (the depth is t30, a shader resource).
	auto makeResolvePso = [&](ID3D12RootSignature* rs, ID3DBlob* ps, ComPtr<ID3D12PipelineState>& out) {
		D3D12_GRAPHICS_PIPELINE_STATE_DESC pd{};
		pd.pRootSignature        = rs;
		pd.VS                    = { fsVs->GetBufferPointer(), fsVs->GetBufferSize() };
		pd.PS                    = { ps->GetBufferPointer(), ps->GetBufferSize() };
		pd.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
		pd.NumRenderTargets      = 1;
		pd.RTVFormats[0]         = DXGI_FORMAT_R16G16B16A16_FLOAT;
		pd.DSVFormat             = DXGI_FORMAT_UNKNOWN;
		pd.SampleDesc.Count      = 1;
		pd.SampleMask            = UINT_MAX;
		pd.RasterizerState.FillMode        = D3D12_FILL_MODE_SOLID;
		pd.RasterizerState.CullMode        = D3D12_CULL_MODE_NONE;
		pd.RasterizerState.DepthClipEnable = TRUE;
		pd.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
		return w.device->CreateGraphicsPipelineState(&pd, IID_PPV_ARGS(&out));
	};

	dm::ResolveRootSignature rdesc;
	dm::DescribeResolveRootSignature(rdesc);
	CHECK(rdesc.params[dm::kRootClusterLights].Descriptor.ShaderRegister == 24); // bindClusterRoots' indices hold
	CHECK(rdesc.params[dm::kRootResolveCB].Descriptor.ShaderRegister == 4);
	for (const D3D12_STATIC_SAMPLER_DESC& s : rdesc.samplers)
		for (UINT reg : dm::kResolvePointSamplers)
			if (s.ShaderRegister == reg)
				CHECK_MESSAGE(s.Filter == D3D12_FILTER_MIN_MAG_MIP_POINT, "resolve sampler s", reg, " filters");
	ComPtr<ID3D12RootSignature> resolveRs;
	{
		const HRESULT hr = makeRootSignature(w.device.Get(), rdesc.desc, resolveRs, err);
		const std::string why = drainInfoQueue(w);
		REQUIRE_MESSAGE(SUCCEEDED(hr), "resolve root signature: ", err, why);
	}
	for (ID3DBlob* ps : { resolvePs.Get(), clusterPs.Get() })
	{
		ComPtr<ID3D12PipelineState> pso;
		const HRESULT hr = makeResolvePso(resolveRs.Get(), ps, pso);
		const std::string why = drainInfoQueue(w);
		CHECK_MESSAGE(SUCCEEDED(hr), "resolve PSO against the resolve signature failed, hr=", hr, ": ", why);
	}

	// Negative control: the material signature, the same shaders and PSO.
	dm::MaterialRootSignature mdesc;
	dm::DescribeMaterialRootSignature(mdesc);
	ComPtr<ID3D12RootSignature> matRs;
	{
		const HRESULT hr = makeRootSignature(w.device.Get(), mdesc.desc, matRs, err);
		drainInfoQueue(w);
		REQUIRE(SUCCEEDED(hr));
	}
	for (ID3DBlob* ps : { resolvePs.Get(), clusterPs.Get() })
	{
		ComPtr<ID3D12PipelineState> pso;
		const HRESULT hr = makeResolvePso(matRs.Get(), ps, pso);
		const std::string why = drainInfoQueue(w);
		CHECK_MESSAGE(hr == E_INVALIDARG, "the material signature accepted the resolve (hr=", hr,
		              ") — b4/t27..t30 are not what the PSO depends on: ", why);
		CHECK(pso.Get() == nullptr);
	}

	// G-buffer PSOs: the graph material's G-buffer tail (heLitP replaced by the
	// attribute writes) on the material signature, three MRTs as the renderer
	// builds them (SRGB8 + 2x RGBA16F) against the D32 scene depth. The tail
	// also writes oGB3 (SV_Target3, Metal's depth copy) — with NumRenderTargets
	// 3 that output is discarded; the PSO must still be legal.
	const auto gen = HE::generateFragment(makeDemoGraph());
	REQUIRE_FALSE(gen.glslGBuffer.empty());
	const auto& gbf = lib.fragment(std::hash<std::string>{}(gen.glslGBuffer), gen.glslGBuffer, B::HLSL);
	REQUIRE_MESSAGE(gbf.ok, gbf.log);
	ComPtr<ID3DBlob> gbPs = fxcBlob(gbf.source, "ps_5_0", err);
	REQUIRE_MESSAGE(gbPs.Get() != nullptr, "G-buffer fragment: ", err);
	ComPtr<ID3DBlob> stdVs = fxcBlob(lib.standardVertex(B::HLSL).source, "vs_5_0", err);
	REQUIRE(stdVs.Get() != nullptr);
	{
		static const D3D12_INPUT_ELEMENT_DESC layout[] = {
			{ "TEXCOORD", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0,  0, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
			{ "TEXCOORD", 1, DXGI_FORMAT_R32G32B32_FLOAT, 0, 12, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
			{ "TEXCOORD", 2, DXGI_FORMAT_R32G32_FLOAT,    0, 24, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
		};
		D3D12_GRAPHICS_PIPELINE_STATE_DESC pd{};
		pd.pRootSignature        = matRs.Get();
		pd.VS                    = { stdVs->GetBufferPointer(), stdVs->GetBufferSize() };
		pd.PS                    = { gbPs->GetBufferPointer(), gbPs->GetBufferSize() };
		pd.InputLayout           = { layout, 3 };
		pd.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
		pd.NumRenderTargets      = 3;
		pd.RTVFormats[0]         = DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
		pd.RTVFormats[1]         = DXGI_FORMAT_R16G16B16A16_FLOAT;
		pd.RTVFormats[2]         = DXGI_FORMAT_R16G16B16A16_FLOAT;
		pd.DSVFormat             = DXGI_FORMAT_D32_FLOAT;
		pd.SampleDesc.Count      = 1;
		pd.SampleMask            = UINT_MAX;
		pd.RasterizerState.FillMode        = D3D12_FILL_MODE_SOLID;
		pd.RasterizerState.CullMode        = D3D12_CULL_MODE_NONE;
		pd.RasterizerState.DepthClipEnable = TRUE;
		pd.DepthStencilState.DepthEnable    = TRUE;
		pd.DepthStencilState.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ALL;
		pd.DepthStencilState.DepthFunc      = D3D12_COMPARISON_FUNC_LESS;
		for (int i = 0; i < 3; ++i)
			pd.BlendState.RenderTarget[i].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
		ComPtr<ID3D12PipelineState> pso;
		const HRESULT hr = w.device->CreateGraphicsPipelineState(&pd, IID_PPV_ARGS(&pso));
		const std::string why = drainInfoQueue(w);
		CHECK_MESSAGE(SUCCEEDED(hr), "G-buffer material PSO failed, hr=", hr, ": ", why);
		if (!why.empty()) MESSAGE("G-buffer PSO debug-layer notes: ", why);
	}

	// The PSOs of a Masked material's mask alone: the tail cut off behind it, the instanced vertex (model at
	// TEXCOORD4..7), no colour target in a shadow map, the GI / SSAO / reflection pre-pass's own otherwise.
	struct MaskedPso { MSL::MaskedPass pass; std::vector<DXGI_FORMAT> targets; };
	const MaskedPso maskedPsos[] = {
		{ MSL::MaskedPass::Shadow,      {} },
		{ MSL::MaskedPass::GiGBuffer,   { DXGI_FORMAT_R32G32B32A32_FLOAT, DXGI_FORMAT_R16G16B16A16_FLOAT } },
		{ MSL::MaskedPass::ViewPos,     { DXGI_FORMAT_R16G16B16A16_FLOAT } },
		{ MSL::MaskedPass::ReflPrepass, { DXGI_FORMAT_R16G16B16A16_FLOAT, DXGI_FORMAT_R16G16B16A16_FLOAT, DXGI_FORMAT_R32_FLOAT } },
	};
	for (const MaskedPso& mp : maskedPsos)
	{
		CAPTURE(static_cast<int>(mp.pass));
		MaterialGraph g;
		const int out = g.addNode(MatNodeType::Output);
		g.findNode(out)->p[1] = 1.0f;
		const int a = g.addNode(MatNodeType::ConstFloat);
		g.connect(a, 0, out, HE::kMatOutputOpacityPin);
		const std::string cut = MSL::maskedDepthFragment(HE::generateFragment(g).glslGBuffer, mp.pass);
		const auto& df = lib.fragment(std::hash<std::string>{}(cut), cut, B::HLSL);
		REQUIRE_MESSAGE(df.ok, df.log);
		ComPtr<ID3DBlob> ps = fxcBlob(df.source, "ps_5_0", err);
		REQUIRE_MESSAGE(ps.Get() != nullptr, "masked depth fragment: ", err);
		ComPtr<ID3DBlob> vs = fxcBlob(lib.standardVertexInstanced(B::HLSL).source, "vs_5_0", err);
		REQUIRE_MESSAGE(vs.Get() != nullptr, "instanced vertex: ", err);
		constexpr auto kInst = D3D12_INPUT_CLASSIFICATION_PER_INSTANCE_DATA;
		static const D3D12_INPUT_ELEMENT_DESC layout[] = {
			{ "TEXCOORD", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0,  0, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
			{ "TEXCOORD", 1, DXGI_FORMAT_R32G32B32_FLOAT, 0, 12, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
			{ "TEXCOORD", 2, DXGI_FORMAT_R32G32_FLOAT,    0, 24, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
			{ "TEXCOORD", 4, DXGI_FORMAT_R32G32B32A32_FLOAT, 1,  64, kInst, 1 },
			{ "TEXCOORD", 5, DXGI_FORMAT_R32G32B32A32_FLOAT, 1,  80, kInst, 1 },
			{ "TEXCOORD", 6, DXGI_FORMAT_R32G32B32A32_FLOAT, 1,  96, kInst, 1 },
			{ "TEXCOORD", 7, DXGI_FORMAT_R32G32B32A32_FLOAT, 1, 112, kInst, 1 },
		};
		D3D12_GRAPHICS_PIPELINE_STATE_DESC pd{};
		pd.pRootSignature        = matRs.Get();
		pd.VS                    = { vs->GetBufferPointer(), vs->GetBufferSize() };
		pd.PS                    = { ps->GetBufferPointer(), ps->GetBufferSize() };
		pd.InputLayout           = { layout, 7 };
		pd.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
		pd.NumRenderTargets      = static_cast<UINT>(mp.targets.size());
		for (size_t i = 0; i < mp.targets.size(); ++i)
		{
			pd.RTVFormats[i] = mp.targets[i];
			pd.BlendState.RenderTarget[i].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
		}
		pd.DSVFormat             = DXGI_FORMAT_D32_FLOAT;
		pd.SampleDesc.Count      = 1;
		pd.SampleMask            = UINT_MAX;
		pd.RasterizerState.FillMode        = D3D12_FILL_MODE_SOLID;
		pd.RasterizerState.CullMode        = D3D12_CULL_MODE_NONE;
		pd.RasterizerState.DepthClipEnable = TRUE;
		pd.DepthStencilState.DepthEnable    = TRUE;
		pd.DepthStencilState.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ALL;
		pd.DepthStencilState.DepthFunc      = D3D12_COMPARISON_FUNC_LESS;
		ComPtr<ID3D12PipelineState> pso;
		const HRESULT hr = w.device->CreateGraphicsPipelineState(&pd, IID_PPV_ARGS(&pso));
		const std::string why = drainInfoQueue(w);
		CHECK_MESSAGE(SUCCEEDED(hr), "masked PSO failed, hr=", hr, ": ", why);
	}
}

TEST_CASE("D3D12: every node's bytecode binds only registers the material root signature covers")
{
	// The WARP case above builds PSOs for four shapes; this is the net for the
	// other ~70 node shaders without ~70 PSOs: reflect each compiled PS (and the
	// two vertex stages) and check every kept binding against the description's
	// own ranges / static samplers / root CBVs. The legacy description doubles
	// as the negative control — it must leave the lit shaders uncovered, or the
	// coverage check is not checking anything.
	using Microsoft::WRL::ComPtr;
	using B = HE::MaterialShaderLibrary::Backend;
	HE::d3d12mat::MaterialRootSignature rs;
	HE::d3d12mat::DescribeMaterialRootSignature(rs);
	auto uncovered = [&](const std::vector<Binding>& b, UINT ranges, UINT samplers,
	                     UINT params = HE::d3d12mat::kParamCount) {
		std::string out;
		for (const Binding& x : b)
			if (!coveredBy(rs, ranges, samplers, x, params))
				out += (out.empty() ? "" : ", ") + x.name + "(" + std::to_string(static_cast<int>(x.type)) + ":" + std::to_string(x.reg) + ")";
		return out;
	};

	// Negative control for the reflection itself: a shader binding t50 / s15
	// has an uncovered texture, a hand-rolled register outside every range.
	{
		std::string err;
		ComPtr<ID3DBlob> bad = fxcBlob("Texture2D t : register(t50); SamplerState s : register(s15);"
		                               "float4 main(float2 uv : TEXCOORD0) : SV_Target { return t.Sample(s, uv); }",
		                               "ps_5_0", err);
		REQUIRE_MESSAGE(bad.Get() != nullptr, err);
		const std::vector<Binding> b = reflectBindings(bad.Get());
		REQUIRE(b.size() == 2);
		CHECK(uncovered(b, HE::d3d12mat::kRangeCount, HE::d3d12mat::kSamplerCount) == "t(2:50)");
	}

	HE::MaterialShaderLibrary lib;
	{
		std::string err;
		ComPtr<ID3DBlob> vs = fxcBlob(lib.standardVertex(B::HLSL).source, "vs_5_0", err);
		REQUIRE_MESSAGE(vs.Get() != nullptr, err);
		CHECK(uncovered(reflectBindings(vs.Get()), HE::d3d12mat::kRangeCount, HE::d3d12mat::kSamplerCount).empty());
	}
	int shaders = 0, litUncoveredByLegacy = 0, clUncoveredByPreCluster = 0;
	for (const NodeShaderCase& c : allNodeShaderCases())
	{
		std::string err;
		ComPtr<ID3DBlob> ps = fxcBlob(lib.fragment(caseHash(c), c.glsl, B::HLSL).source, "ps_5_0", err);
		REQUIRE_MESSAGE(ps.Get() != nullptr, "'", c.name, "': ", err);
		const std::vector<Binding> b = reflectBindings(ps.Get());
		const std::string miss = uncovered(b, HE::d3d12mat::kRangeCount, HE::d3d12mat::kSamplerCount);
		// UI-domain materials are not drawn through this root signature — D3D12
		// (like D3D11/Vulkan) has no UI-domain material path yet, only Metal and
		// GL bind heBackdrop — so its t9 is outside the signature by design. It
		// must stay the ONLY thing uncovered there, though.
		if (c.name.find("RVT Sample") == 0)
		{
			CHECK_MESSAGE(miss.empty(), "'", c.name, "' binds registers the material root signature does not cover (t40..t46 are its last two ranges): ", miss);
			const std::string without = uncovered(b, HE::d3d12mat::kRangeCount - 1, HE::d3d12mat::kSamplerCount);
			CHECK_MESSAGE((!without.empty() && onlyRvtBindings(without)), "'", c.name, "' without the RVT range: ", without);
		}
		else if (c.name.find("(UI domain)") != std::string::npos)
		{
			const bool onlyBackdrop = miss.empty() || miss == "heBackdrop(2:9)";
			CHECK_MESSAGE(onlyBackdrop, "'", c.name,
			              "' binds registers beyond heBackdrop the material root signature does not cover: ", miss);
		}
		else
			CHECK_MESSAGE(miss.empty(), "'", c.name, "' binds registers the material root signature does not cover: ", miss);
		if (!uncovered(b, HE::d3d12mat::kLegacyRangeCount, HE::d3d12mat::kLegacySamplerCount).empty())
			++litUncoveredByLegacy;
		++shaders;
		// The clustered twin (Thema 117) — what the renderer actually builds now.
		// Same coverage rule; the pre-cluster signature (no root SRVs 6..8) is
		// its negative control and must leave the lit ones uncovered.
		{
			ComPtr<ID3DBlob> cps = fxcBlob(lib.fragmentClustered(caseHash(c), c.glsl, B::HLSL).source, "ps_5_0", err);
			REQUIRE_MESSAGE(cps.Get() != nullptr, "'", c.name, "' (clustered): ", err);
			const std::vector<Binding> cb = reflectBindings(cps.Get());
			const std::string cmiss = uncovered(cb, HE::d3d12mat::kRangeCount, HE::d3d12mat::kSamplerCount);
			if (c.name.find("RVT Sample") == 0)
				CHECK_MESSAGE(cmiss.empty(), "'", c.name, "' (clustered) binds registers the material root signature does not cover: ", cmiss);
			else if (c.name.find("(UI domain)") != std::string::npos)
				CHECK_MESSAGE((cmiss.empty() || cmiss == "heBackdrop(2:9)"), "'", c.name,
				              "' (clustered) binds registers beyond heBackdrop the signature does not cover: ", cmiss);
			else
				CHECK_MESSAGE(cmiss.empty(), "'", c.name, "' (clustered) binds registers the material root signature does not cover: ", cmiss);
			if (!uncovered(cb, HE::d3d12mat::kRangeCount, HE::d3d12mat::kSamplerCount,
			               HE::d3d12mat::kPreClusterParamCount).empty())
				++clUncoveredByPreCluster;
		}
		if (!c.vertBody.empty())
		{
			const auto& cv = lib.customVertex(std::hash<std::string>{}(c.vertBody), c.vertBody, B::HLSL);
			ComPtr<ID3DBlob> vs = fxcBlob(cv.source, "vs_5_0", err);
			REQUIRE_MESSAGE(vs.Get() != nullptr, "'", c.name, "' custom vertex: ", err);
			const std::string vmiss = uncovered(reflectBindings(vs.Get()), HE::d3d12mat::kRangeCount, HE::d3d12mat::kSamplerCount);
			CHECK_MESSAGE(vmiss.empty(), "'", c.name, "' custom vertex binds uncovered registers: ", vmiss);
		}
	}
	// Every Surface-domain case is lit, so the legacy signature must fail
	// nearly all of them; only the UI-domain ones (unlit) can pass it.
	CHECK_MESSAGE(litUncoveredByLegacy > shaders / 2,
	              "the legacy signature covers ", shaders - litUncoveredByLegacy, "/", shaders,
	              " node shaders — the negative control is not biting");
	MESSAGE("material root signature covers ", shaders, " node pixel shaders; the legacy one left ",
	        litUncoveredByLegacy, " of them uncovered");
	// Same bar for the clustered twins: every lit one reads t24..t26.
	CHECK_MESSAGE(clUncoveredByPreCluster > shaders / 2,
	              "the pre-cluster signature covers ", shaders - clUncoveredByPreCluster, "/", shaders,
	              " clustered node shaders — t24..t26 are not in the bytecode, the negative control is not biting");
	MESSAGE("clustered twins: the pre-cluster signature left ", clUncoveredByPreCluster, "/", shaders, " uncovered");
}

// ═══ Thema 57: heBackdrop and heGIReflFwd share s9 — measured, not inferred ═══
// The registry sweep above already runs "Backdrop (UI domain)" through FXC, but
// with the node's radius wired from a constant and nothing else; this is the
// shipped Glass shape end to end, with the bytecode reflected so the verdict
// says WHY it compiles: heBackdrop's sampler is in the bytecode on s9,
// heGIReflFwd's is not (dead — no heLitP in a UI-domain shader), and t32 is
// gone with it. The day a UI-domain shader references heGIReflFwd, FXC will
// refuse the pair with X4500 and this case names the collision.
TEST_CASE("FXC: a wired UI-domain Backdrop compiles because heGIReflFwd is dead on s9")
{
	using Microsoft::WRL::ComPtr;
	using B = HE::MaterialShaderLibrary::Backend;
	HE::MaterialShaderLibrary lib;
	const std::string glsl = HE::generateFragment(backdropGraph()).glsl;
	const auto& hl = lib.fragment(std::hash<std::string>{}(glsl), glsl, B::HLSL);
	REQUIRE_MESSAGE(hl.ok, hl.log);
	std::string err;
	ComPtr<ID3DBlob> ps = fxcBlob(hl.source, "ps_5_0", err);
	REQUIRE_MESSAGE(ps.Get() != nullptr, "wired Backdrop pixel shader (s9 shared with heGIReflFwd): ", err);
	const std::vector<Binding> b = reflectBindings(ps.Get());
	REQUIRE(!b.empty());
	CHECK_MESSAGE(binds(b, D3D_SIT_TEXTURE, 9), "the Backdrop PS does not bind t9 (heBackdrop)");
	CHECK_MESSAGE(binds(b, D3D_SIT_SAMPLER, 9), "the Backdrop PS does not bind s9 (heBackdrop's sampler)");
	CHECK_MESSAGE(!binds(b, D3D_SIT_TEXTURE, 32), "the Backdrop PS binds t32 (heGIReflFwd) — a UI-domain shader reached heLitP?");
	// Exactly one owner of s9 in the bytecode, by name.
	int s9Owners = 0;
	for (const Binding& x : b)
		if (x.type == D3D_SIT_SAMPLER && x.reg == 9) { ++s9Owners; CHECK(x.name == "_heBackdrop_sampler"); }
	CHECK(s9Owners == 1);
}

// ═══ Thema 109: the SSR passes compile under FXC as D3D11/D3D12 build them ═══
// The register checks further up read the emitted HLSL text and never reached a
// compiler, so the trace shipped with implicit-LOD texture() inside its
// uniform-length march loop: SPIRV-Cross emits Sample(), fxc refuses a gradient
// in such a loop (X3511 after a failed unroll), and both D3D backends logged
// once and ran the whole session with SSR off (docs/ssr-hardware-verification-
// 2026-09-30.md). Every stage the D3D SSR chain compiles at runtime is built —
// the reflection pre-pass that feeds the trace included — with both flag sets
// the renderers use: D3D11 and D3D12 Release pass none, D3D12 Debug passes
// DEBUG | SKIP_OPTIMIZATION.
TEST_CASE("FXC: the SSR passes compile exactly as D3D11/D3D12 build them")
{
	using Microsoft::WRL::ComPtr;
	using B = HE::MaterialShaderLibrary::Backend;
	HE::MaterialShaderLibrary lib;
	const auto& trace = lib.ssrTrace(B::HLSL);
	const auto& blur  = lib.ssrBlur(B::HLSL);
	const auto& preVS = lib.reflPrepassVertex(B::HLSL);
	const auto& prePS = lib.reflPrepassFragment(B::HLSL);
	REQUIRE_MESSAGE(trace.ok, trace.log);
	REQUIRE_MESSAGE(blur.ok, blur.log);
	REQUIRE_MESSAGE(preVS.ok, preVS.log);
	REQUIRE_MESSAGE(prePS.ok, prePS.log);
	auto compile = [](const std::string& src, UINT flags, std::string& err,
	                  const char* profile = "ps_5_0") -> bool {
		ComPtr<ID3DBlob> blob, cerr;
		const HRESULT hr = D3DCompile(src.c_str(), src.size(), "ssr", nullptr, nullptr,
		                              "main", profile, flags, 0, &blob, &cerr);
		if (cerr) err.assign(static_cast<const char*>(cerr->GetBufferPointer()), cerr->GetBufferSize());
		return SUCCEEDED(hr) && blob && blob->GetBufferSize() > 0;
	};
	for (const UINT flags : { 0u, static_cast<UINT>(D3DCOMPILE_DEBUG | D3DCOMPILE_SKIP_OPTIMIZATION) })
	{
		std::string err;
		CHECK_MESSAGE(compile(trace.source, flags, err), "ssrTrace (flags ", flags, "): ", err);
		err.clear();
		CHECK_MESSAGE(compile(blur.source, flags, err), "ssrBlur (flags ", flags, "): ", err);
		err.clear();
		CHECK_MESSAGE(compile(preVS.source, flags, err, "vs_5_0"), "refl pre-pass VS (flags ", flags, "): ", err);
		err.clear();
		CHECK_MESSAGE(compile(prePS.source, flags, err), "refl pre-pass PS (flags ", flags, "): ", err);
	}

	// Teeth: put the implicit LOD back (SampleLevel(s, uv, 0) → Sample(s, uv)) and
	// FXC must refuse the trace again. Without this the case would stay green on
	// a compiler that stopped caring, and nobody would know the textureLod in
	// kSSRTraceFS is load-bearing.
	const std::regex lod0(R"(\.SampleLevel\(([^,()]+), ([^,()]+), 0\.0f?\))");
	const std::ptrdiff_t sites = std::distance(
		std::sregex_iterator(trace.source.begin(), trace.source.end(), lod0), std::sregex_iterator());
	CHECK_MESSAGE(sites >= 4, "expected the trace's explicit-LOD samples in the HLSL, found ", sites);
	const std::string implicitLod = std::regex_replace(trace.source, lod0, ".Sample($1, $2)");
	std::string err;
	CHECK_FALSE_MESSAGE(compile(implicitLod, 0, err),
	                    "FXC accepted the trace with implicit-LOD samples — the negative control is not biting");
	CHECK_MESSAGE(err.find("X3511") != std::string::npos, "expected X3511 (loop unroll), got: ", err);
}

// ═══ Thema 57: D3D11 binds heLandscapeWeights (t14 + s0) for material draws ═══
// D3D11Renderer's graph-material draw bound heTex0/heTexP0..3 and their samplers
// and nothing else of the preamble's per-draw state — the landscape weightmap
// (t14) stayed unbound, so a wired Landscape Layer Blend read zeros and fell
// back to layer 0 on D3D11 while GL and Metal painted. The fix has two halves,
// and the second is the one that is easy to forget: the weightmap's sampler is
// pinned to s0 (the register heAO leaves dead), and s0 is ALSO the built-in
// scene shader's albedo sampler, set once per pass. So the draw has to put a
// linear-CLAMP sampler on s0 and the pass's sampler back afterwards, or the
// weightmap is filtered with the built-in pass's WRAP sampler during the draw
// and every built-in draw after it samples clamped.
//
// Both halves are exercised on a D3D11 WARP device through the very functions
// the renderer calls (D3D11MaterialBindings.h): a fullscreen triangle with the
// standard vertex and a wired Landscape Layer Blend pixel shader, a 2x1
// weightmap (texel 0 = layer 0, texel 1 = layer 1) sampled at u = 1.2 — a UV
// only the address mode decides: CLAMP lands on texel 1, WRAP on 0.2 and mostly
// texel 0 — and the pixel read back. That pixel is the evidence: it says both
// that t14 is really bound (the unbound zeros would give layer 0) and that s0
// carried the clamp sampler while the draw ran. The state queries after the
// restore say s0 is back on the built-in pass's sampler and t14 is off.
//
// Since "Landscape: smoother painted edges" the blend clamps the weight coordinate
// to the page's texel centres itself, so the address mode of s0 no longer decides
// the u = 1.2 read: CLAMP and WRAP both give texel 1. The clamp sampler on s0 is
// still bound (it is the cheap half of the fix), and what the pixel proves about
// s0 is now the opposite of what the paragraph above says: the read is robust to
// it. Whether t14 is bound at all is still decided by the pixel (unbound = red).
namespace
{
struct WarpDevice11
{
	Microsoft::WRL::ComPtr<ID3D11Device>        device;
	Microsoft::WRL::ComPtr<ID3D11DeviceContext> ctx;
	Microsoft::WRL::ComPtr<ID3D11InfoQueue>     infoQueue; // null without the SDK layers
	std::string log;
};

// Everything the D3D11 debug layer collected since the last call, as one string
// — the diagnostic a failing pixel check carries.
std::string drainInfoQueue11(WarpDevice11& w)
{
	if (!w.infoQueue) return {};
	std::string out;
	const UINT64 n = w.infoQueue->GetNumStoredMessages();
	for (UINT64 i = 0; i < n; ++i)
	{
		SIZE_T len = 0;
		w.infoQueue->GetMessage(i, nullptr, &len);
		std::vector<char> buf(len);
		auto* msg = reinterpret_cast<D3D11_MESSAGE*>(buf.data());
		if (SUCCEEDED(w.infoQueue->GetMessage(i, msg, &len)) && msg->pDescription)
			out += std::string(msg->pDescription, msg->DescriptionByteLength) + "\n";
	}
	w.infoQueue->ClearStoredMessages();
	return out;
}

// Always WARP (the verdict must not depend on the runner's driver); the debug
// layer when the SDK layers are installed, without it otherwise.
bool createWarpDevice11(WarpDevice11& w)
{
	const D3D_FEATURE_LEVEL want = D3D_FEATURE_LEVEL_11_0;
	D3D_FEATURE_LEVEL got{};
	for (UINT flags : { UINT(D3D11_CREATE_DEVICE_DEBUG), UINT(0) })
	{
		const HRESULT hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, flags,
		                                     &want, 1, D3D11_SDK_VERSION, &w.device, &got, &w.ctx);
		if (SUCCEEDED(hr))
		{
			w.log = flags ? "debug layer on" : "no D3D11 debug layer on this machine";
			if (flags) w.device.As(&w.infoQueue);
			return true;
		}
		w.log = "D3D11CreateDevice(WARP) failed: " + std::to_string(hr);
	}
	return false;
}

// RGBA8 1xN texture with the given texels, as a shader resource.
Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> makeTexture11(ID3D11Device* dev, UINT width,
                                                               const std::vector<uint8_t>& rgba,
                                                               UINT height = 1)
{
	using Microsoft::WRL::ComPtr;
	D3D11_TEXTURE2D_DESC td{};
	td.Width = width; td.Height = height; td.MipLevels = 1; td.ArraySize = 1;
	td.Format = DXGI_FORMAT_R8G8B8A8_UNORM; td.SampleDesc.Count = 1;
	td.Usage = D3D11_USAGE_IMMUTABLE; td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
	D3D11_SUBRESOURCE_DATA init{ rgba.data(), width * 4, 0 };
	ComPtr<ID3D11Texture2D> tex;
	if (FAILED(dev->CreateTexture2D(&td, &init, &tex))) return nullptr;
	ComPtr<ID3D11ShaderResourceView> srv;
	if (FAILED(dev->CreateShaderResourceView(tex.Get(), nullptr, &srv))) return nullptr;
	return srv;
}

Microsoft::WRL::ComPtr<ID3D11SamplerState> makeSampler11(ID3D11Device* dev, D3D11_TEXTURE_ADDRESS_MODE mode)
{
	D3D11_SAMPLER_DESC sd{};
	sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
	sd.AddressU = sd.AddressV = sd.AddressW = mode;
	sd.MaxLOD = D3D11_FLOAT32_MAX;
	Microsoft::WRL::ComPtr<ID3D11SamplerState> s;
	dev->CreateSamplerState(&sd, &s);
	return s;
}

Microsoft::WRL::ComPtr<ID3D11Buffer> makeConstantBuffer11(ID3D11Device* dev, const void* data, UINT bytes)
{
	D3D11_BUFFER_DESC bd{};
	bd.ByteWidth = (bytes + 15u) & ~15u;
	bd.Usage = D3D11_USAGE_IMMUTABLE;
	bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
	std::vector<uint8_t> padded(bd.ByteWidth, 0);
	std::memcpy(padded.data(), data, bytes);
	D3D11_SUBRESOURCE_DATA init{ padded.data(), 0, 0 };
	Microsoft::WRL::ComPtr<ID3D11Buffer> b;
	dev->CreateBuffer(&bd, &init, &b);
	return b;
}

// The renderer's vertex layout for the standard material vertex (pos, normal,
// uv interleaved, 32 B) — the same three TEXCOORD locations the D3D12 case's
// PSO declares. One fullscreen triangle whose UV is `uv` at every vertex.
struct MatVertex11 { float pos[3]; float nrm[3]; float uv[2]; };

// A lit graph whose base colour is a Landscape Layer Blend of three PURE layer
// colours — red, green, blue — so the pixel says which layer (and with which
// weight) the weightmap picked. The registry's landscapeGraph() tints its layers
// 0.8 and would leave the verdict a matter of decimals.
MaterialGraph rgbLandscapeGraph()
{
	MaterialGraph g;
	const int out = g.addNode(MatNodeType::Output);
	const int lb  = g.addNode(MatNodeType::LandscapeLayerBlend);
	g.findNode(lb)->s = "Red\nGreen\nBlue";
	for (int i = 0; i < 3; ++i)
	{
		const int c = g.addNode(MatNodeType::ConstColor);
		for (int k = 0; k < 3; ++k) g.findNode(c)->p[k] = (k == i) ? 1.0f : 0.0f;
		REQUIRE(g.connect(c, 0, lb, i));
	}
	REQUIRE(g.connect(lb, 0, out, HE::kMatOutputBaseColorPin));
	return g;
}

// A lit graph with no landscape blend at all — the negative control: whatever
// sits on t14/s0 must not change its pixel.
MaterialGraph plainColourGraph()
{
	MaterialGraph g;
	const int out = g.addNode(MatNodeType::Output);
	const int c   = g.addNode(MatNodeType::ConstColor);
	g.findNode(c)->p[0] = 0.25f; g.findNode(c)->p[1] = 0.5f; g.findNode(c)->p[2] = 0.75f;
	REQUIRE(g.connect(c, 0, out, HE::kMatOutputBaseColorPin));
	return g;
}

// One 1x1 draw with the bound state as it stands, the pixel read back as RGBA8.
struct Pixel11 { uint8_t r, g, b, a; };
Pixel11 drawOnePixel11(WarpDevice11& w, ID3D11RenderTargetView* rtv, ID3D11Texture2D* target,
                       ID3D11Texture2D* staging)
{
	const float clear[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
	w.ctx->ClearRenderTargetView(rtv, clear);
	w.ctx->OMSetRenderTargets(1, &rtv, nullptr);
	D3D11_VIEWPORT vp{}; vp.Width = 1.0f; vp.Height = 1.0f; vp.MaxDepth = 1.0f;
	w.ctx->RSSetViewports(1, &vp);
	w.ctx->Draw(3, 0);
	w.ctx->CopyResource(staging, target);
	D3D11_MAPPED_SUBRESOURCE m{};
	Pixel11 px{};
	if (SUCCEEDED(w.ctx->Map(staging, 0, D3D11_MAP_READ, 0, &m)))
	{
		std::memcpy(&px, m.pData, sizeof(px));
		w.ctx->Unmap(staging, 0);
	}
	return px;
}
bool near8(uint8_t v, int want, int tol = 2) { return std::abs(int(v) - want) <= tol; }
} // namespace

TEST_CASE("D3D11: a graph material draw binds heLandscapeWeights on t14 with a clamp sampler on s0, and gives s0 back (WARP)")
{
	using Microsoft::WRL::ComPtr;
	using B = HE::MaterialShaderLibrary::Backend;
	WarpDevice11 w;
	REQUIRE_MESSAGE(createWarpDevice11(w), w.log);
	MESSAGE(w.log);
	ID3D11Device* dev = w.device.Get();
	ID3D11DeviceContext* ctx = w.ctx.Get();

	// ── Shaders: the standard vertex + the two pixel shaders, through FXC exactly
	// as the renderer compiles them. The landscape PS must bind t14 and s0 — the
	// registers this test is about — or it is not the shape that was broken.
	HE::MaterialShaderLibrary lib;
	std::string err;
	ComPtr<ID3DBlob> vsBlob = fxcBlob(lib.standardVertex(B::HLSL).source, "vs_5_0", err);
	REQUIRE_MESSAGE(vsBlob.Get() != nullptr, "standard vertex: ", err);
	auto pixelShader = [&](const char* what, const MaterialGraph& g, ComPtr<ID3DBlob>& blob) -> ComPtr<ID3D11PixelShader>
	{
		const std::string glsl = HE::generateFragment(g).glsl;
		const auto& hl = lib.fragment(std::hash<std::string>{}(glsl), glsl, B::HLSL);
		REQUIRE_MESSAGE(hl.ok, what, ": ", hl.log);
		std::string e;
		blob = fxcBlob(hl.source, "ps_5_0", e);
		REQUIRE_MESSAGE(blob.Get() != nullptr, what, " pixel shader: ", e);
		ComPtr<ID3D11PixelShader> ps;
		REQUIRE(SUCCEEDED(dev->CreatePixelShader(blob->GetBufferPointer(), blob->GetBufferSize(), nullptr, &ps)));
		return ps;
	};
	ComPtr<ID3DBlob> lpsBlob, ppsBlob;
	ComPtr<ID3D11PixelShader> landscapePS = pixelShader("rgb landscape", rgbLandscapeGraph(), lpsBlob);
	ComPtr<ID3D11PixelShader> plainPS     = pixelShader("plain colour", plainColourGraph(), ppsBlob);
	{
		const std::vector<Binding> b = reflectBindings(lpsBlob.Get());
		REQUIRE_MESSAGE(binds(b, D3D_SIT_TEXTURE, HE::d3d11mat::kWeightmapSrvSlot),
		                "the landscape PS does not bind t14 (heLandscapeWeights)");
		REQUIRE_MESSAGE(binds(b, D3D_SIT_SAMPLER, HE::d3d11mat::kWeightmapSamplerSlot),
		                "the landscape PS does not bind s0 (heLandscapeWeights' sampler)");
		const std::vector<Binding> pb = reflectBindings(ppsBlob.Get());
		CHECK_MESSAGE(!binds(pb, D3D_SIT_TEXTURE, HE::d3d11mat::kWeightmapSrvSlot), "the plain PS binds t14?");
	}
	ComPtr<ID3D11VertexShader> vs;
	REQUIRE(SUCCEEDED(dev->CreateVertexShader(vsBlob->GetBufferPointer(), vsBlob->GetBufferSize(), nullptr, &vs)));
	static const D3D11_INPUT_ELEMENT_DESC layout[] = {
		{ "TEXCOORD", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0,  0, D3D11_INPUT_PER_VERTEX_DATA, 0 },
		{ "TEXCOORD", 1, DXGI_FORMAT_R32G32B32_FLOAT, 0, 12, D3D11_INPUT_PER_VERTEX_DATA, 0 },
		{ "TEXCOORD", 2, DXGI_FORMAT_R32G32_FLOAT,    0, 24, D3D11_INPUT_PER_VERTEX_DATA, 0 },
	};
	ComPtr<ID3D11InputLayout> il;
	REQUIRE(SUCCEEDED(dev->CreateInputLayout(layout, 3, vsBlob->GetBufferPointer(), vsBlob->GetBufferSize(), &il)));
	// No culling, like the D3D12 case's PSO: the default rasterizer state culls
	// back faces with clockwise = front, and a clip-space triangle wound the GL
	// way is counter-clockwise on a D3D target — culled, and the pixel stays at
	// the clear colour with nothing in the debug layer to say so.
	ComPtr<ID3D11RasterizerState> rasterNoCull;
	{
		D3D11_RASTERIZER_DESC rd{};
		rd.FillMode = D3D11_FILL_SOLID;
		rd.CullMode = D3D11_CULL_NONE;
		rd.DepthClipEnable = TRUE;
		REQUIRE(SUCCEEDED(dev->CreateRasterizerState(&rd, &rasterNoCull)));
	}

	// ── Geometry: a fullscreen triangle with UV (1.2, 0.5) everywhere. u = 1.2 is
	// past the weightmap's right edge on purpose: CLAMP reads the last texel,
	// WRAP reads u = 0.2 — the two samplers give different answers, which is what
	// makes the sampler on s0 observable in a pixel.
	const float kU = 1.2f;
	const MatVertex11 tri[3] = {
		{ { -1.0f, -1.0f, 0.5f }, { 0.0f, 0.0f, 1.0f }, { kU, 0.5f } },
		{ {  3.0f, -1.0f, 0.5f }, { 0.0f, 0.0f, 1.0f }, { kU, 0.5f } },
		{ { -1.0f,  3.0f, 0.5f }, { 0.0f, 0.0f, 1.0f }, { kU, 0.5f } },
	};
	ComPtr<ID3D11Buffer> vb;
	{
		D3D11_BUFFER_DESC bd{};
		bd.ByteWidth = sizeof(tri); bd.Usage = D3D11_USAGE_IMMUTABLE; bd.BindFlags = D3D11_BIND_VERTEX_BUFFER;
		D3D11_SUBRESOURCE_DATA init{ tri, 0, 0 };
		REQUIRE(SUCCEEDED(dev->CreateBuffer(&bd, &init, &vb)));
	}

	// ── Constant buffers as the renderer binds them: U (mvp = identity, so the
	// triangle is already in clip space) at VS b1; HeLighting at PS b0 with
	// viewMode.x = 1, the Unlit view — heLitP hands the base colour back
	// untouched and heApplyFog is a no-op, so the pixel IS the blend result.
	struct MatU { float mvp[16]; float model[16]; float color[4]; float flags[4]; float pbr[4]; };
	static_assert(sizeof(MatU) == 176, "material U block must be std140 176 B");
	MatU u{};
	for (int i = 0; i < 4; ++i) u.mvp[i * 5] = u.model[i * 5] = 1.0f;
	u.color[0] = u.color[1] = u.color[2] = u.color[3] = 1.0f;
	u.pbr[2] = 1.0f;
	ComPtr<ID3D11Buffer> uCB = makeConstantBuffer11(dev, &u, sizeof(u));
	HE::MaterialShaderLibrary::Lighting lit{};
	lit.viewMode[0] = 1.0f;
	lit.giParams[0] = lit.giParams[1] = 1.0f;
	ComPtr<ID3D11Buffer> litCB = makeConstantBuffer11(dev, &lit, sizeof(lit));
	REQUIRE(uCB.Get() != nullptr);
	REQUIRE(litCB.Get() != nullptr);

	// ── Render target: 1x1 RGBA8 + a staging copy to read the pixel back.
	ComPtr<ID3D11Texture2D> target, staging;
	ComPtr<ID3D11RenderTargetView> rtv;
	{
		D3D11_TEXTURE2D_DESC td{};
		td.Width = td.Height = 1; td.MipLevels = td.ArraySize = 1;
		td.Format = DXGI_FORMAT_R8G8B8A8_UNORM; td.SampleDesc.Count = 1;
		td.Usage = D3D11_USAGE_DEFAULT; td.BindFlags = D3D11_BIND_RENDER_TARGET;
		REQUIRE(SUCCEEDED(dev->CreateTexture2D(&td, nullptr, &target)));
		REQUIRE(SUCCEEDED(dev->CreateRenderTargetView(target.Get(), nullptr, &rtv)));
		td.Usage = D3D11_USAGE_STAGING; td.BindFlags = 0; td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
		REQUIRE(SUCCEEDED(dev->CreateTexture2D(&td, nullptr, &staging)));
	}

	// ── The weightmap: 2x2, column 0 = layer 0 (red), column 1 = layer 1 (green).
	// Square like every engine weightmap: a 2:1 map is read as two weight
	// pages (layers 0..3 left, 4..7 right — see the eight-layer case below).
	// And the two samplers: the built-in pass's (WRAP, D3D11Renderer's
	// p.sampler) and the one the fix puts on s0 for the draw (the renderer's
	// own description, so the test cannot pass with a different address mode
	// than the renderer ships).
	ComPtr<ID3D11ShaderResourceView> weightmap = makeTexture11(dev, 2, { 255, 0, 0, 0,  0, 255, 0, 0,
	                                                                     255, 0, 0, 0,  0, 255, 0, 0 }, 2);
	REQUIRE(weightmap.Get() != nullptr);
	ComPtr<ID3D11SamplerState> builtInWrap = makeSampler11(dev, D3D11_TEXTURE_ADDRESS_WRAP);
	const D3D11_SAMPLER_DESC wsd = HE::d3d11mat::WeightmapSamplerDesc();
	CHECK(wsd.AddressU == D3D11_TEXTURE_ADDRESS_CLAMP);
	ComPtr<ID3D11SamplerState> weightClamp;
	REQUIRE(SUCCEEDED(dev->CreateSamplerState(&wsd, &weightClamp)));
	REQUIRE(builtInWrap.Get() != nullptr);

	// ── Pass state as the built-in scene pass leaves it before a material draw:
	// its own sampler on s0. Everything the material path binds per draw follows.
	ctx->IASetInputLayout(il.Get());
	ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
	ctx->RSSetState(rasterNoCull.Get());
	const UINT stride = sizeof(MatVertex11), offset = 0;
	ctx->IASetVertexBuffers(0, 1, vb.GetAddressOf(), &stride, &offset);
	ctx->VSSetShader(vs.Get(), nullptr, 0);
	ctx->VSSetConstantBuffers(1, 1, uCB.GetAddressOf());
	ctx->PSSetConstantBuffers(0, 1, litCB.GetAddressOf());
	ctx->PSSetSamplers(0, 1, builtInWrap.GetAddressOf());

	auto samplerAt = [&](UINT slot) {
		ComPtr<ID3D11SamplerState> s;
		ctx->PSGetSamplers(slot, 1, &s);
		return s;
	};
	auto srvAt = [&](UINT slot) {
		ComPtr<ID3D11ShaderResourceView> s;
		ctx->PSGetShaderResources(slot, 1, &s);
		return s;
	};

	// 1. The fix: weightmap on t14, clamp sampler on s0 → the draw reads the
	//    clamped texel 1 → layer 1, pure green.
	ctx->PSSetShader(landscapePS.Get(), nullptr, 0);
	HE::d3d11mat::BindLandscapeWeights(ctx, weightmap.Get(), weightClamp.Get());
	CHECK(srvAt(HE::d3d11mat::kWeightmapSrvSlot).Get() == weightmap.Get());
	CHECK(samplerAt(HE::d3d11mat::kWeightmapSamplerSlot).Get() == weightClamp.Get());
	drainInfoQueue11(w); // setup chatter is not the draw's
	const Pixel11 fixed = drawOnePixel11(w, rtv.Get(), target.Get(), staging.Get());
	const std::string why = drainInfoQueue11(w);
	CHECK_MESSAGE((near8(fixed.r, 0) && near8(fixed.g, 255) && near8(fixed.b, 0)),
	              "t14 + clamp s0: expected layer 1 (green), got ", int(fixed.r), ",", int(fixed.g), ",", int(fixed.b),
	              " (alpha ", int(fixed.a), "); debug layer: ", why);

	// 2. Restore: s0 is the built-in pass's sampler again, t14 is off — nothing
	//    leaks into the next built-in draw.
	HE::d3d11mat::RestoreAfterMaterialDraw(ctx, builtInWrap.Get());
	CHECK(samplerAt(HE::d3d11mat::kWeightmapSamplerSlot).Get() == builtInWrap.Get());
	CHECK(srvAt(HE::d3d11mat::kWeightmapSrvSlot).Get() == nullptr);

	// 3. The bug's two faces, so the positive verdict has teeth. (a) t14 bound
	//    but s0 left on the built-in WRAP sampler — once the half that was easy to
	//    forget: u = 1.2 wrapped to 0.2 and landed mostly on texel 0 → red-ish.
	//    Since the blend reads its weights through a smoothed coordinate that it
	//    clamps to the page's texel centres itself (emitLayerBlendNode, "smoother
	//    painted edges"), the address mode of s0 no longer decides this read:
	//    u = 1.2 is clamped in the shader, so WRAP gives the same green as CLAMP.
	//    The test pins exactly that, so a shader that goes back to leaning on the
	//    sampler shows up here. (b) t14 unbound (the pre-fix renderer): zeros →
	//    the blend's layer-0 fallback → pure red.
	{
		ID3D11ShaderResourceView* wm = weightmap.Get();
		ctx->PSSetShaderResources(HE::d3d11mat::kWeightmapSrvSlot, 1, &wm);
		const Pixel11 wrapped = drawOnePixel11(w, rtv.Get(), target.Get(), staging.Get());
		CHECK_MESSAGE((near8(wrapped.r, 0) && near8(wrapped.g, 255) && near8(wrapped.b, 0)),
		              "t14 + WRAP s0: the blend clamps its own weight coordinate, expected layer 1 (green) all the same, got ",
		              int(wrapped.r), ",", int(wrapped.g), ",", int(wrapped.b));
		ID3D11ShaderResourceView* nullSrv = nullptr;
		ctx->PSSetShaderResources(HE::d3d11mat::kWeightmapSrvSlot, 1, &nullSrv);
		const Pixel11 unbound = drawOnePixel11(w, rtv.Get(), target.Get(), staging.Get());
		CHECK_MESSAGE((near8(unbound.r, 255) && near8(unbound.g, 0) && near8(unbound.b, 0)),
		              "t14 unbound should fall back to layer 0 (red), got ", int(unbound.r), ",", int(unbound.g), ",", int(unbound.b));
	}

	// 4. Negative control: a material without a Landscape Layer Blend gives the
	//    same pixel whether t14/s0 carry the weightmap + clamp or nothing at all.
	{
		ctx->PSSetShader(plainPS.Get(), nullptr, 0);
		HE::d3d11mat::BindLandscapeWeights(ctx, weightmap.Get(), weightClamp.Get());
		const Pixel11 with = drawOnePixel11(w, rtv.Get(), target.Get(), staging.Get());
		HE::d3d11mat::RestoreAfterMaterialDraw(ctx, builtInWrap.Get());
		const Pixel11 without = drawOnePixel11(w, rtv.Get(), target.Get(), staging.Get());
		CHECK_MESSAGE((near8(with.r, 64) && near8(with.g, 128) && near8(with.b, 191)),
		              "plain material: expected (64,128,191), got ", int(with.r), ",", int(with.g), ",", int(with.b));
		CHECK(with.r == without.r);
		CHECK(with.g == without.g);
		CHECK(with.b == without.b);
	}
}

// Thema 158, Schritt 2: eight landscape layers through the ONE t14/s0 pair.
// Layers 4..7 are the right half of a 2:1 weightmap (TerrainPaint::
// buildWeightTexture); the blend tells the shapes apart by the texture's size.
// Driven through FXC and a real (WARP) draw, so the verdict is about the shader
// the renderer ships, not about the GLSL text:
//   - eight-layer material, 2:1 map  → left half picks layer 1, right half layer 6
//   - eight-layer material, square map (every landscape painted before)
//                                     → layers 0..3 exactly as before, 4..7 silent
//   - three-layer material, 2:1 map  → reads the left page only (a full-width
//                                       read would see page 1's blue as layer 2)
//   - t14 unbound (D3D12's null view) → layer 0, as before
TEST_CASE("D3D11: an eight-layer blend reads layers 4..7 from the right half of the same t14 weightmap (WARP)")
{
	using Microsoft::WRL::ComPtr;
	using B = HE::MaterialShaderLibrary::Backend;
	WarpDevice11 w;
	REQUIRE_MESSAGE(createWarpDevice11(w), w.log);
	ID3D11Device* dev = w.device.Get();
	ID3D11DeviceContext* ctx = w.ctx.Get();

	// Layer i's colour: r = (i + 1) / 8, g = 0.5, b = 0 — the red channel says
	// which layer won (32, 64, … 255).
	MaterialGraph g8;
	{
		const int out = g8.addNode(MatNodeType::Output);
		const int lb  = g8.addNode(MatNodeType::LandscapeLayerBlend);
		g8.findNode(lb)->s = "L0\nL1\nL2\nL3\nL4\nL5\nL6\nL7";
		for (int i = 0; i < 8; ++i)
		{
			const int c = g8.addNode(MatNodeType::ConstColor);
			g8.findNode(c)->p[0] = static_cast<float>(i + 1) / 8.0f;
			g8.findNode(c)->p[1] = 0.5f;
			g8.findNode(c)->p[2] = 0.0f;
			REQUIRE(g8.connect(c, 0, lb, i));
		}
		REQUIRE(g8.connect(lb, 0, out, HE::kMatOutputBaseColorPin));
	}
	auto layerR = [](int i) { return static_cast<int>(std::lround((i + 1) / 8.0 * 255.0)); };

	HE::MaterialShaderLibrary lib;
	std::string err;
	ComPtr<ID3DBlob> vsBlob = fxcBlob(lib.standardVertex(B::HLSL).source, "vs_5_0", err);
	REQUIRE_MESSAGE(vsBlob.Get() != nullptr, "standard vertex: ", err);
	auto pixelShader = [&](const char* what, const MaterialGraph& g, ComPtr<ID3DBlob>& blob) -> ComPtr<ID3D11PixelShader>
	{
		const std::string glsl = HE::generateFragment(g).glsl;
		const auto& hl = lib.fragment(std::hash<std::string>{}(glsl), glsl, B::HLSL);
		REQUIRE_MESSAGE(hl.ok, what, ": ", hl.log);
		std::string e;
		blob = fxcBlob(hl.source, "ps_5_0", e);
		REQUIRE_MESSAGE(blob.Get() != nullptr, what, " pixel shader: ", e);
		ComPtr<ID3D11PixelShader> ps;
		REQUIRE(SUCCEEDED(dev->CreatePixelShader(blob->GetBufferPointer(), blob->GetBufferSize(), nullptr, &ps)));
		return ps;
	};
	ComPtr<ID3DBlob> b8, b3;
	ComPtr<ID3D11PixelShader> ps8 = pixelShader("eight-layer landscape", g8, b8);
	ComPtr<ID3D11PixelShader> ps3 = pixelShader("rgb landscape", rgbLandscapeGraph(), b3);
	{
		// Same two registers as the three-layer blend, nothing more.
		const std::vector<Binding> b = reflectBindings(b8.Get());
		CHECK(binds(b, D3D_SIT_TEXTURE, HE::d3d11mat::kWeightmapSrvSlot));
		CHECK(binds(b, D3D_SIT_SAMPLER, HE::d3d11mat::kWeightmapSamplerSlot));
		const std::vector<Binding> b3r = reflectBindings(b3.Get());
		CHECK(b.size() == b3r.size());
	}

	ComPtr<ID3D11VertexShader> vs;
	REQUIRE(SUCCEEDED(dev->CreateVertexShader(vsBlob->GetBufferPointer(), vsBlob->GetBufferSize(), nullptr, &vs)));
	static const D3D11_INPUT_ELEMENT_DESC layout[] = {
		{ "TEXCOORD", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0,  0, D3D11_INPUT_PER_VERTEX_DATA, 0 },
		{ "TEXCOORD", 1, DXGI_FORMAT_R32G32B32_FLOAT, 0, 12, D3D11_INPUT_PER_VERTEX_DATA, 0 },
		{ "TEXCOORD", 2, DXGI_FORMAT_R32G32_FLOAT,    0, 24, D3D11_INPUT_PER_VERTEX_DATA, 0 },
	};
	ComPtr<ID3D11InputLayout> il;
	REQUIRE(SUCCEEDED(dev->CreateInputLayout(layout, 3, vsBlob->GetBufferPointer(), vsBlob->GetBufferSize(), &il)));
	ComPtr<ID3D11RasterizerState> rasterNoCull;
	{
		D3D11_RASTERIZER_DESC rd{};
		rd.FillMode = D3D11_FILL_SOLID;
		rd.CullMode = D3D11_CULL_NONE;
		rd.DepthClipEnable = TRUE;
		REQUIRE(SUCCEEDED(dev->CreateRasterizerState(&rd, &rasterNoCull)));
	}
	// A fullscreen triangle with the same UV at every vertex.
	auto triangleAt = [&](float u) {
		const MatVertex11 tri[3] = {
			{ { -1.0f, -1.0f, 0.5f }, { 0.0f, 0.0f, 1.0f }, { u, 0.5f } },
			{ {  3.0f, -1.0f, 0.5f }, { 0.0f, 0.0f, 1.0f }, { u, 0.5f } },
			{ { -1.0f,  3.0f, 0.5f }, { 0.0f, 0.0f, 1.0f }, { u, 0.5f } },
		};
		D3D11_BUFFER_DESC bd{};
		bd.ByteWidth = sizeof(tri); bd.Usage = D3D11_USAGE_IMMUTABLE; bd.BindFlags = D3D11_BIND_VERTEX_BUFFER;
		D3D11_SUBRESOURCE_DATA init{ tri, 0, 0 };
		ComPtr<ID3D11Buffer> vb;
		REQUIRE(SUCCEEDED(dev->CreateBuffer(&bd, &init, &vb)));
		return vb;
	};

	struct MatU { float mvp[16]; float model[16]; float color[4]; float flags[4]; float pbr[4]; };
	static_assert(sizeof(MatU) == 176, "material U block must be std140 176 B");
	MatU u{};
	for (int i = 0; i < 4; ++i) u.mvp[i * 5] = u.model[i * 5] = 1.0f;
	u.color[0] = u.color[1] = u.color[2] = u.color[3] = 1.0f;
	u.pbr[2] = 1.0f;
	ComPtr<ID3D11Buffer> uCB = makeConstantBuffer11(dev, &u, sizeof(u));
	HE::MaterialShaderLibrary::Lighting lit{};
	lit.viewMode[0] = 1.0f;                       // Unlit view: the pixel IS the blend
	lit.giParams[0] = lit.giParams[1] = 1.0f;
	ComPtr<ID3D11Buffer> litCB = makeConstantBuffer11(dev, &lit, sizeof(lit));
	REQUIRE(uCB.Get() != nullptr);
	REQUIRE(litCB.Get() != nullptr);

	ComPtr<ID3D11Texture2D> target, staging;
	ComPtr<ID3D11RenderTargetView> rtv;
	{
		D3D11_TEXTURE2D_DESC td{};
		td.Width = td.Height = 1; td.MipLevels = td.ArraySize = 1;
		td.Format = DXGI_FORMAT_R8G8B8A8_UNORM; td.SampleDesc.Count = 1;
		td.Usage = D3D11_USAGE_DEFAULT; td.BindFlags = D3D11_BIND_RENDER_TARGET;
		REQUIRE(SUCCEEDED(dev->CreateTexture2D(&td, nullptr, &target)));
		REQUIRE(SUCCEEDED(dev->CreateRenderTargetView(target.Get(), nullptr, &rtv)));
		td.Usage = D3D11_USAGE_STAGING; td.BindFlags = 0; td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
		REQUIRE(SUCCEEDED(dev->CreateTexture2D(&td, nullptr, &staging)));
	}

	// The 2:1 map as buildWeightTexture lays it out for weightRes = 2: per row
	// [page 0: x0, x1 | page 1: x0, x1]. Page 0 column 0 = layer 1, column 1 =
	// nothing on page 0; page 1 column 1 = layer 6 (its B channel).
	const std::vector<uint8_t> row2to1 = { 0, 255, 0, 0,   0, 0, 0, 0,     0, 0, 0, 0,   0, 0, 255, 0 };
	std::vector<uint8_t> wide = row2to1;
	wide.insert(wide.end(), row2to1.begin(), row2to1.end());
	ComPtr<ID3D11ShaderResourceView> map2to1 = makeTexture11(dev, 4, wide, 2);
	// The square map of a landscape painted before eight layers: column 0 =
	// layer 1, column 1 = layer 3.
	const std::vector<uint8_t> rowSq = { 0, 255, 0, 0,   0, 0, 0, 255 };
	std::vector<uint8_t> square = rowSq;
	square.insert(square.end(), rowSq.begin(), rowSq.end());
	ComPtr<ID3D11ShaderResourceView> mapSquare = makeTexture11(dev, 2, square, 2);
	REQUIRE(map2to1.Get() != nullptr);
	REQUIRE(mapSquare.Get() != nullptr);
	const D3D11_SAMPLER_DESC wsd = HE::d3d11mat::WeightmapSamplerDesc();
	ComPtr<ID3D11SamplerState> weightClamp;
	REQUIRE(SUCCEEDED(dev->CreateSamplerState(&wsd, &weightClamp)));

	ctx->IASetInputLayout(il.Get());
	ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
	ctx->RSSetState(rasterNoCull.Get());
	ctx->VSSetShader(vs.Get(), nullptr, 0);
	ctx->VSSetConstantBuffers(1, 1, uCB.GetAddressOf());
	ctx->PSSetConstantBuffers(0, 1, litCB.GetAddressOf());

	auto drawAt = [&](ID3D11PixelShader* ps, ID3D11ShaderResourceView* map, float uCoord) {
		ComPtr<ID3D11Buffer> vb = triangleAt(uCoord);
		const UINT stride = sizeof(MatVertex11), offset = 0;
		ctx->IASetVertexBuffers(0, 1, vb.GetAddressOf(), &stride, &offset);
		ctx->PSSetShader(ps, nullptr, 0);
		HE::d3d11mat::BindLandscapeWeights(ctx, map, weightClamp.Get());
		return drawOnePixel11(w, rtv.Get(), target.Get(), staging.Get());
	};
	auto isLayer = [&](const Pixel11& px, int layer) {
		return near8(px.r, layerR(layer)) && near8(px.g, 128) && near8(px.b, 0);
	};

	// 1. Eight layers on the 2:1 map: the left half of the terrain reads layer
	//    1 off page 0, the right half layer 6 off page 1. u = 1.2 clamps to the
	//    right edge — inside page 1, not across into nothing.
	for (float uc : { 0.1f, 0.25f })
	{
		const Pixel11 px = drawAt(ps8.Get(), map2to1.Get(), uc);
		CHECK_MESSAGE(isLayer(px, 1), "2:1 map, u=", uc, ": expected layer 1, got ", int(px.r), ",", int(px.g), ",", int(px.b));
	}
	for (float uc : { 0.9f, 1.2f })
	{
		const Pixel11 px = drawAt(ps8.Get(), map2to1.Get(), uc);
		CHECK_MESSAGE(isLayer(px, 6), "2:1 map, u=", uc, ": expected layer 6, got ", int(px.r), ",", int(px.g), ",", int(px.b));
	}
	// Half way across the terrain the page-0 weight fades out while the page-1
	// weight fades in: layers 1 and 6 mix, normalised — not a black seam and
	// no bleed of one page into the other at the clamp.
	{
		const Pixel11 px = drawAt(ps8.Get(), map2to1.Get(), 0.5f);
		const int want = (layerR(1) + layerR(6)) / 2;
		CHECK_MESSAGE(near8(px.r, want, 3), "2:1 map, u=0.5: expected the 1/6 mix r=", want, ", got ", int(px.r));
	}

	// 2. Eight layers on a square (pre-eight-layer) map: layers 0..3 as always,
	//    and the second page reads as nothing.
	{
		const Pixel11 l = drawAt(ps8.Get(), mapSquare.Get(), 0.1f);
		const Pixel11 r = drawAt(ps8.Get(), mapSquare.Get(), 0.9f);
		CHECK_MESSAGE(isLayer(l, 1), "square map, left: expected layer 1, got ", int(l.r));
		CHECK_MESSAGE(isLayer(r, 3), "square map, right: expected layer 3, got ", int(r.r));
	}

	// 3. Three layers on the 2:1 map: page 0 only. On the right half page 0 is
	//    empty → the blend's layer-0 fallback, red. A full-width read would have
	//    landed on page 1's B channel and shown layer 2, blue.
	{
		const Pixel11 l = drawAt(ps3.Get(), map2to1.Get(), 0.1f);
		const Pixel11 r = drawAt(ps3.Get(), map2to1.Get(), 0.9f);
		CHECK_MESSAGE((near8(l.r, 0) && near8(l.g, 255) && near8(l.b, 0)),
		              "3 layers on a 2:1 map, left: expected layer 1 (green), got ", int(l.r), ",", int(l.g), ",", int(l.b));
		CHECK_MESSAGE((near8(r.r, 255) && near8(r.g, 0) && near8(r.b, 0)),
		              "3 layers on a 2:1 map, right: expected the layer-0 fallback (red), got ", int(r.r), ",", int(r.g), ",", int(r.b));
	}

	// 4. Nothing on t14 (what D3D12's null view and an unpainted draw without a
	//    default map look like): zero size, zero weights → layer 0, as before.
	{
		const Pixel11 px = drawAt(ps8.Get(), nullptr, 0.9f);
		CHECK_MESSAGE(isLayer(px, 0), "t14 unbound: expected layer 0, got ", int(px.r), ",", int(px.g), ",", int(px.b));
	}

	// 5. Twelve layers on a 3:1 map (Thema 329): layers 8..11 are the last third. Four
	//    texel columns per page, one marked column each: layer 1 (page 0, column 0),
	//    layer 6 (page 1, column 1), layer 10 (page 2, column 2) and layer 3 (page 0,
	//    column 3). Drawn at the column centres, so no filtering mixes them.
	{
		MaterialGraph g12;
		const int out = g12.addNode(MatNodeType::Output);
		const int lb  = g12.addNode(MatNodeType::LandscapeLayerBlend);
		g12.findNode(lb)->s = "L0\nL1\nL2\nL3\nL4\nL5\nL6\nL7\nL8\nL9\nL10\nL11";
		for (int i = 0; i < 12; ++i)
		{
			const int c = g12.addNode(MatNodeType::ConstColor);
			g12.findNode(c)->p[0] = static_cast<float>(i + 1) / 12.0f;
			g12.findNode(c)->p[1] = 0.5f;
			g12.findNode(c)->p[2] = 0.0f;
			REQUIRE(g12.connect(c, 0, lb, i));
		}
		REQUIRE(g12.connect(lb, 0, out, HE::kMatOutputBaseColorPin));
		ComPtr<ID3DBlob> b12;
		ComPtr<ID3D11PixelShader> ps12 = pixelShader("twelve-layer landscape", g12, b12);
		{
			// Still the same two registers: a third page costs no binding.
			const std::vector<Binding> b = reflectBindings(b12.Get());
			CHECK(binds(b, D3D_SIT_TEXTURE, HE::d3d11mat::kWeightmapSrvSlot));
			CHECK(binds(b, D3D_SIT_SAMPLER, HE::d3d11mat::kWeightmapSamplerSlot));
		}
		std::vector<uint8_t> row3(12 * 4, 0);            // 3 pages x 4 columns, RGBA8
		auto mark = [&](int page, int col, int channel) { row3[(page * 4 + col) * 4 + channel] = 255; };
		mark(0, 0, 1);   // layer 1
		mark(1, 1, 2);   // layer 6
		mark(2, 2, 2);   // layer 10
		mark(0, 3, 3);   // layer 3
		std::vector<uint8_t> map3;
		for (int r = 0; r < 4; ++r) map3.insert(map3.end(), row3.begin(), row3.end());
		ComPtr<ID3D11ShaderResourceView> map3to1 = makeTexture11(dev, 12, map3, 4);
		REQUIRE(map3to1.Get() != nullptr);

		auto layer12R = [](int i) { return static_cast<int>(std::lround((i + 1) / 12.0 * 255.0)); };
		const struct { float u; int layer; } want[] = { { 0.125f, 1 }, { 0.375f, 6 }, { 0.625f, 10 }, { 0.875f, 3 } };
		for (const auto& wn : want)
		{
			const Pixel11 px = drawAt(ps12.Get(), map3to1.Get(), wn.u);
			CHECK_MESSAGE((near8(px.r, layer12R(wn.layer)) && near8(px.g, 128) && near8(px.b, 0)),
			              "3:1 map, u=", wn.u, ": expected layer ", wn.layer, ", got ",
			              int(px.r), ",", int(px.g), ",", int(px.b));
		}
		// The eight-layer blend on the same 3:1 map reads the thirds as thirds: layer 6
		// is still on page 1, layer 10 on a page it does not read (column 2 then holds no
		// weight at all, and falls back to layer 0).
		const Pixel11 p6 = drawAt(ps8.Get(), map3to1.Get(), 0.375f);
		CHECK_MESSAGE(isLayer(p6, 6), "8 layers on a 3:1 map, u=0.375: expected layer 6, got ", int(p6.r));
		const Pixel11 p10 = drawAt(ps8.Get(), map3to1.Get(), 0.625f);
		CHECK_MESSAGE(isLayer(p10, 0), "8 layers on a 3:1 map, u=0.625: expected the layer-0 fallback, got ", int(p10.r));
		// And twelve layers on the 2:1 map of a landscape without a third page: page 2 reads nothing.
		const Pixel11 q6 = drawAt(ps12.Get(), map2to1.Get(), 0.9f);
		CHECK_MESSAGE((near8(q6.r, layer12R(6)) && near8(q6.g, 128) && near8(q6.b, 0)),
		              "12 layers on a 2:1 map, u=0.9: expected layer 6, got ", int(q6.r), ",", int(q6.g), ",", int(q6.b));
	}
	const std::string why = drainInfoQueue11(w);
	MESSAGE(why);
	HE::d3d11mat::RestoreAfterMaterialDraw(ctx, nullptr);
}

// Thema 120: graph materials on D3D11 got no DDGI — fillMatLight left
// giProbe.y at 0 and the preamble's heGIIrradiance (t17/s1) / heGIVisibility
// (t18/s3) were never bound. Worse than unbound: in the built-in scene pass
// those registers hold the local shadow atlas (Texture2DArray), the cluster
// lights (StructuredBuffer) and two point samplers. So the material draw binds
// the atlases + linear clamp there (BindDDGIAtlases) and hands the built-in
// four back afterwards (RestoreBuiltinGISlots) — both driven here on WARP.
//
// The scene is two probes stacked on z (grid 1x1x2, spacing 1, origin 0,
// 2 probes per row → a 16x8 atlas, tile 0 left, tile 1 right) and the pixel at
// world (0,0,0.5), normal +z. Probe 0 sits behind the surface (backface weight
// 0.05), probe 1 in front (1.0); trilinear 0.5 each. Irradiance: tile 0 red,
// tile 1 green. Visibility: tile 0 open (mean 1 > dist 0.5), tile 1 OCCLUDED
// (mean 0 → Chebyshev 0 → floor 0.05). Weights 0.5*0.05*1 and 0.5*1*0.05 are
// equal → irradiance (0.5, 0.5, 0) on a white base → pixel (128,128,0).
// Probe 1's visibility lookup (direction -z) lands on the atlas's bottom-right
// corner, which the linear-CLAMP sampler keeps inside tile 1. Each face of the
// bug moves the pixel somewhere else: no visibility on t18 → both read
// occluded → probe 1 dominates → nearly pure green; no irradiance on t17 →
// black; gate off (ambient 0, no lights) → black.
TEST_CASE("D3D11: a graph material draw reads the DDGI atlases on t17/t18 (s1/s3) and gives the built-in pass its registers back (WARP)")
{
	using Microsoft::WRL::ComPtr;
	using B = HE::MaterialShaderLibrary::Backend;
	WarpDevice11 w;
	REQUIRE_MESSAGE(createWarpDevice11(w), w.log);
	MESSAGE(w.log);
	ID3D11Device* dev = w.device.Get();
	ID3D11DeviceContext* ctx = w.ctx.Get();

	// ── A lit graph with a white base colour (metallic 0 → diffuse = base).
	MaterialGraph g;
	{
		const int out = g.addNode(MatNodeType::Output);
		const int c   = g.addNode(MatNodeType::ConstColor);
		g.findNode(c)->p[0] = g.findNode(c)->p[1] = g.findNode(c)->p[2] = 1.0f;
		REQUIRE(g.connect(c, 0, out, HE::kMatOutputBaseColorPin));
	}
	HE::MaterialShaderLibrary lib;
	std::string err;
	ComPtr<ID3DBlob> vsBlob = fxcBlob(lib.standardVertex(B::HLSL).source, "vs_5_0", err);
	REQUIRE_MESSAGE(vsBlob.Get() != nullptr, "standard vertex: ", err);
	const std::string glsl = HE::generateFragment(g).glsl;
	const auto& hl = lib.fragment(std::hash<std::string>{}(glsl), glsl, B::HLSL);
	REQUIRE_MESSAGE(hl.ok, hl.log);
	ComPtr<ID3DBlob> psBlob = fxcBlob(hl.source, "ps_5_0", err);
	REQUIRE_MESSAGE(psBlob.Get() != nullptr, "lit pixel shader: ", err);
	{
		// The registers this test is about, or it is not the shape that was broken.
		const std::vector<Binding> b = reflectBindings(psBlob.Get());
		REQUIRE_MESSAGE(binds(b, D3D_SIT_TEXTURE, HE::d3d11mat::kGIIrradianceSrvSlot), "the lit PS does not bind t17 (heGIIrradiance)");
		REQUIRE_MESSAGE(binds(b, D3D_SIT_TEXTURE, HE::d3d11mat::kGIVisibilitySrvSlot), "the lit PS does not bind t18 (heGIVisibility)");
		REQUIRE_MESSAGE(binds(b, D3D_SIT_SAMPLER, HE::d3d11mat::kGIIrradianceSamplerSlot), "the lit PS does not bind s1");
		REQUIRE_MESSAGE(binds(b, D3D_SIT_SAMPLER, HE::d3d11mat::kGIVisibilitySamplerSlot), "the lit PS does not bind s3");
	}
	ComPtr<ID3D11VertexShader> vs;
	ComPtr<ID3D11PixelShader>  ps;
	REQUIRE(SUCCEEDED(dev->CreateVertexShader(vsBlob->GetBufferPointer(), vsBlob->GetBufferSize(), nullptr, &vs)));
	REQUIRE(SUCCEEDED(dev->CreatePixelShader(psBlob->GetBufferPointer(), psBlob->GetBufferSize(), nullptr, &ps)));
	static const D3D11_INPUT_ELEMENT_DESC layout[] = {
		{ "TEXCOORD", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0,  0, D3D11_INPUT_PER_VERTEX_DATA, 0 },
		{ "TEXCOORD", 1, DXGI_FORMAT_R32G32B32_FLOAT, 0, 12, D3D11_INPUT_PER_VERTEX_DATA, 0 },
		{ "TEXCOORD", 2, DXGI_FORMAT_R32G32_FLOAT,    0, 24, D3D11_INPUT_PER_VERTEX_DATA, 0 },
	};
	ComPtr<ID3D11InputLayout> il;
	REQUIRE(SUCCEEDED(dev->CreateInputLayout(layout, 3, vsBlob->GetBufferPointer(), vsBlob->GetBufferSize(), &il)));
	ComPtr<ID3D11RasterizerState> rasterNoCull; // see the t14 case above
	{
		D3D11_RASTERIZER_DESC rd{};
		rd.FillMode = D3D11_FILL_SOLID;
		rd.CullMode = D3D11_CULL_NONE;
		rd.DepthClipEnable = TRUE;
		REQUIRE(SUCCEEDED(dev->CreateRasterizerState(&rd, &rasterNoCull)));
	}

	// ── Fullscreen triangle in the z = 0.5 plane, normal +z; the 1x1 viewport's
	// pixel centre is NDC (0,0) → world (0,0,0.5) with mvp = model = identity.
	const MatVertex11 tri[3] = {
		{ { -1.0f, -1.0f, 0.5f }, { 0.0f, 0.0f, 1.0f }, { 0.0f, 0.0f } },
		{ {  3.0f, -1.0f, 0.5f }, { 0.0f, 0.0f, 1.0f }, { 0.0f, 0.0f } },
		{ { -1.0f,  3.0f, 0.5f }, { 0.0f, 0.0f, 1.0f }, { 0.0f, 0.0f } },
	};
	ComPtr<ID3D11Buffer> vb;
	{
		D3D11_BUFFER_DESC bd{};
		bd.ByteWidth = sizeof(tri); bd.Usage = D3D11_USAGE_IMMUTABLE; bd.BindFlags = D3D11_BIND_VERTEX_BUFFER;
		D3D11_SUBRESOURCE_DATA init{ tri, 0, 0 };
		REQUIRE(SUCCEEDED(dev->CreateBuffer(&bd, &init, &vb)));
	}
	struct MatU { float mvp[16]; float model[16]; float color[4]; float flags[4]; float pbr[4]; };
	static_assert(sizeof(MatU) == 176, "material U block must be std140 176 B");
	MatU u{};
	for (int i = 0; i < 4; ++i) u.mvp[i * 5] = u.model[i * 5] = 1.0f;
	u.color[0] = u.color[1] = u.color[2] = u.color[3] = 1.0f;
	u.pbr[1] = 0.5f; u.pbr[2] = 1.0f;
	ComPtr<ID3D11Buffer> uCB = makeConstantBuffer11(dev, &u, sizeof(u));
	REQUIRE(uCB.Get() != nullptr);

	// ── HeLighting, LIT view: no lights, zero ambient, no fog/sky — the only
	// light is the probe field. Filled through the renderer's own helper; the
	// gate-off twin differs in nothing but atlasesBound.
	auto lightingCB = [&](bool atlasesBound) {
		HE::MaterialShaderLibrary::Lighting lit{};
		lit.giParams[0] = lit.giParams[1] = 1.0f;
		lit.camPos[2] = 5.0f;
		// Lighting defaults ambient to 0.1 — zero it, or the flat-ambient floor
		// lifts every verdict below (gate on +0.1, gate off +0.135).
		lit.ambient[0] = lit.ambient[1] = lit.ambient[2] = 0.0f;
		HE::FillMaterialGIProbe(lit, glm::vec3(0.0f), 1.0f, glm::ivec3(1, 1, 2), 2, 1.0f, atlasesBound);
		return makeConstantBuffer11(dev, &lit, sizeof(lit));
	};
	ComPtr<ID3D11Buffer> litOn  = lightingCB(true);
	ComPtr<ID3D11Buffer> litOff = lightingCB(false);
	REQUIRE(litOn.Get() != nullptr);
	REQUIRE(litOff.Get() != nullptr);

	ComPtr<ID3D11Texture2D> target, staging;
	ComPtr<ID3D11RenderTargetView> rtv;
	{
		D3D11_TEXTURE2D_DESC td{};
		td.Width = td.Height = 1; td.MipLevels = td.ArraySize = 1;
		td.Format = DXGI_FORMAT_R8G8B8A8_UNORM; td.SampleDesc.Count = 1;
		td.Usage = D3D11_USAGE_DEFAULT; td.BindFlags = D3D11_BIND_RENDER_TARGET;
		REQUIRE(SUCCEEDED(dev->CreateTexture2D(&td, nullptr, &target)));
		REQUIRE(SUCCEEDED(dev->CreateRenderTargetView(target.Get(), nullptr, &rtv)));
		td.Usage = D3D11_USAGE_STAGING; td.BindFlags = 0; td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
		REQUIRE(SUCCEEDED(dev->CreateTexture2D(&td, nullptr, &staging)));
	}

	// ── The two atlases, 16x8 RGBA8: left 8x8 tile = probe 0, right = probe 1.
	auto atlas = [&](const uint8_t (&tile0)[4], const uint8_t (&tile1)[4]) {
		std::vector<uint8_t> px(16 * 8 * 4);
		for (int y = 0; y < 8; ++y)
			for (int x = 0; x < 16; ++x)
				std::memcpy(&px[(y * 16 + x) * 4], x < 8 ? tile0 : tile1, 4);
		D3D11_TEXTURE2D_DESC td{};
		td.Width = 16; td.Height = 8; td.MipLevels = 1; td.ArraySize = 1;
		td.Format = DXGI_FORMAT_R8G8B8A8_UNORM; td.SampleDesc.Count = 1;
		td.Usage = D3D11_USAGE_IMMUTABLE; td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
		D3D11_SUBRESOURCE_DATA init{ px.data(), 16 * 4, 0 };
		ComPtr<ID3D11Texture2D> tex;
		ComPtr<ID3D11ShaderResourceView> srv;
		if (SUCCEEDED(dev->CreateTexture2D(&td, &init, &tex)))
			dev->CreateShaderResourceView(tex.Get(), nullptr, &srv);
		return srv;
	};
	const uint8_t red[4] = { 255, 0, 0, 255 }, green[4] = { 0, 255, 0, 255 };
	const uint8_t visOpen[4] = { 255, 255, 0, 255 }, visOccluded[4] = { 0, 0, 0, 255 }; // (mean, mean²)
	ComPtr<ID3D11ShaderResourceView> irrAtlas = atlas(red, green);
	ComPtr<ID3D11ShaderResourceView> visAtlas = atlas(visOpen, visOccluded);
	REQUIRE(irrAtlas.Get() != nullptr);
	REQUIRE(visAtlas.Get() != nullptr);
	const D3D11_SAMPLER_DESC lcd = HE::d3d11mat::WeightmapSamplerDesc(); // the renderer's linear clamp
	ComPtr<ID3D11SamplerState> linearClamp;
	REQUIRE(SUCCEEDED(dev->CreateSamplerState(&lcd, &linearClamp)));

	// ── What the built-in scene pass keeps on t17/t18/s1/s3: a Texture2DArray
	// (local shadow atlas), a StructuredBuffer<float4> (cluster lights), a
	// point-wrap and a point-clamp sampler — the types that must come back.
	ComPtr<ID3D11ShaderResourceView> builtinArray, builtinBuffer;
	{
		D3D11_TEXTURE2D_DESC td{};
		td.Width = td.Height = 4; td.MipLevels = 1; td.ArraySize = 2;
		td.Format = DXGI_FORMAT_R32_FLOAT; td.SampleDesc.Count = 1;
		td.Usage = D3D11_USAGE_DEFAULT; td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
		ComPtr<ID3D11Texture2D> tex;
		REQUIRE(SUCCEEDED(dev->CreateTexture2D(&td, nullptr, &tex)));
		REQUIRE(SUCCEEDED(dev->CreateShaderResourceView(tex.Get(), nullptr, &builtinArray)));
		D3D11_BUFFER_DESC bd{};
		bd.ByteWidth = 4 * 16; bd.Usage = D3D11_USAGE_DEFAULT; bd.BindFlags = D3D11_BIND_SHADER_RESOURCE;
		bd.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED; bd.StructureByteStride = 16;
		ComPtr<ID3D11Buffer> buf;
		REQUIRE(SUCCEEDED(dev->CreateBuffer(&bd, nullptr, &buf)));
		REQUIRE(SUCCEEDED(dev->CreateShaderResourceView(buf.Get(), nullptr, &builtinBuffer)));
	}
	ComPtr<ID3D11SamplerState> builtinPoint, builtinShadow;
	{
		D3D11_SAMPLER_DESC sd{};
		sd.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
		sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_WRAP;
		sd.MaxLOD = D3D11_FLOAT32_MAX;
		REQUIRE(SUCCEEDED(dev->CreateSamplerState(&sd, &builtinPoint)));
		sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
		REQUIRE(SUCCEEDED(dev->CreateSamplerState(&sd, &builtinShadow)));
	}
	HE::d3d11mat::BuiltinGISlots builtin;
	builtin.localShadowArray = builtinArray.Get();
	builtin.clusterLights    = builtinBuffer.Get();
	builtin.pointSampler     = builtinPoint.Get();
	builtin.shadowSampler    = builtinShadow.Get();

	ctx->IASetInputLayout(il.Get());
	ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
	ctx->RSSetState(rasterNoCull.Get());
	const UINT stride = sizeof(MatVertex11), offset = 0;
	ctx->IASetVertexBuffers(0, 1, vb.GetAddressOf(), &stride, &offset);
	ctx->VSSetShader(vs.Get(), nullptr, 0);
	ctx->VSSetConstantBuffers(1, 1, uCB.GetAddressOf());
	ctx->PSSetShader(ps.Get(), nullptr, 0);
	HE::d3d11mat::RestoreBuiltinGISlots(ctx, builtin); // the pass state before the material draw

	auto samplerAt = [&](UINT slot) {
		ComPtr<ID3D11SamplerState> s;
		ctx->PSGetSamplers(slot, 1, &s);
		return s;
	};
	auto srvAt = [&](UINT slot) {
		ComPtr<ID3D11ShaderResourceView> s;
		ctx->PSGetShaderResources(slot, 1, &s);
		return s;
	};
	auto draw = [&](ID3D11Buffer* litCB) {
		ctx->PSSetConstantBuffers(0, 1, &litCB);
		return drawOnePixel11(w, rtv.Get(), target.Get(), staging.Get());
	};

	// 1. The fix: atlases on t17/t18, linear clamp on s1/s3, gate up → the
	//    two probes blend 50/50 → (128,128,0).
	HE::d3d11mat::BindDDGIAtlases(ctx, irrAtlas.Get(), visAtlas.Get(), linearClamp.Get());
	CHECK(srvAt(HE::d3d11mat::kGIIrradianceSrvSlot).Get() == irrAtlas.Get());
	CHECK(srvAt(HE::d3d11mat::kGIVisibilitySrvSlot).Get() == visAtlas.Get());
	CHECK(samplerAt(HE::d3d11mat::kGIIrradianceSamplerSlot).Get() == linearClamp.Get());
	CHECK(samplerAt(HE::d3d11mat::kGIVisibilitySamplerSlot).Get() == linearClamp.Get());
	drainInfoQueue11(w);
	const Pixel11 shaded = draw(litOn.Get());
	const std::string why = drainInfoQueue11(w);
	CHECK_MESSAGE((near8(shaded.r, 128, 3) && near8(shaded.g, 128, 3) && near8(shaded.b, 0)),
	              "DDGI bound: expected (128,128,0), got ", int(shaded.r), ",", int(shaded.g), ",", int(shaded.b),
	              "; debug layer: ", why);

	// 2. The gate decides: same bindings, giProbe.y = 0 → flat ambient = 0 → black.
	const Pixel11 gateOff = draw(litOff.Get());
	CHECK_MESSAGE((near8(gateOff.r, 0) && near8(gateOff.g, 0) && near8(gateOff.b, 0)),
	              "gate off: expected black, got ", int(gateOff.r), ",", int(gateOff.g), ",", int(gateOff.b));

	// 3. Teeth, one register at a time. (a) No visibility on t18: both probes
	//    read occluded, the front one wins → ~(12,243,0), NOT the 50/50 blend.
	//    (b) No irradiance on t17 → black.
	{
		ID3D11ShaderResourceView* nullSrv = nullptr;
		ctx->PSSetShaderResources(HE::d3d11mat::kGIVisibilitySrvSlot, 1, &nullSrv);
		const Pixel11 noVis = draw(litOn.Get());
		CHECK_MESSAGE((noVis.g > 200 && noVis.r < 40),
		              "t18 empty: expected ~(12,243,0), got ", int(noVis.r), ",", int(noVis.g), ",", int(noVis.b));
		HE::d3d11mat::BindDDGIAtlases(ctx, nullptr, visAtlas.Get(), linearClamp.Get());
		const Pixel11 noIrr = draw(litOn.Get());
		CHECK_MESSAGE((near8(noIrr.r, 0) && near8(noIrr.g, 0) && near8(noIrr.b, 0)),
		              "t17 empty: expected black, got ", int(noIrr.r), ",", int(noIrr.g), ",", int(noIrr.b));
	}

	// 4. Restore: the built-in pass's array, structured buffer and both point
	//    samplers are back on t17/t18/s1/s3.
	HE::d3d11mat::RestoreBuiltinGISlots(ctx, builtin);
	CHECK(srvAt(HE::d3d11mat::kGIIrradianceSrvSlot).Get() == builtinArray.Get());
	CHECK(srvAt(HE::d3d11mat::kGIVisibilitySrvSlot).Get() == builtinBuffer.Get());
	CHECK(samplerAt(HE::d3d11mat::kGIIrradianceSamplerSlot).Get() == builtinPoint.Get());
	CHECK(samplerAt(HE::d3d11mat::kGIVisibilitySamplerSlot).Get() == builtinShadow.Get());
}

// Thema 117: D3D11 graph materials read point/spot lights from the cluster
// lists (fragmentClustered, ByteAddressBuffers t24..t26) — through the raw
// buffers the renderer creates with HE::d3d11mat::CreateClusterRawBuffer, so
// the test cannot pass with a buffer/view shape the renderer does not ship.
// One 1x1 lit draw, a 1x1x1 cluster grid, twelve lights in the one cell: the
// first eight are black (and also fill the 8-light window, as the renderer
// keeps it full), lights 9..12 are red. Only the lists can make the pixel red.
TEST_CASE("D3D11: a clustered graph material is lit by cluster lights beyond the 8-light window (WARP)")
{
	using Microsoft::WRL::ComPtr;
	using B = HE::MaterialShaderLibrary::Backend;
	WarpDevice11 w;
	REQUIRE_MESSAGE(createWarpDevice11(w), w.log);
	MESSAGE(w.log);
	ID3D11Device* dev = w.device.Get();
	ID3D11DeviceContext* ctx = w.ctx.Get();

	// ── Shaders: standard vertex, the plain-colour graph as the window variant
	// (fragment) and as the clustered one (fragmentClustered), through FXC as
	// the renderer compiles them.
	HE::MaterialShaderLibrary lib;
	std::string err;
	ComPtr<ID3DBlob> vsBlob = fxcBlob(lib.standardVertex(B::HLSL).source, "vs_5_0", err);
	REQUIRE_MESSAGE(vsBlob.Get() != nullptr, "standard vertex: ", err);
	const std::string glsl = HE::generateFragment(plainColourGraph()).glsl;
	const uint64_t hash = std::hash<std::string>{}(glsl);
	const auto& plainHl   = lib.fragment(hash, glsl, B::HLSL);
	const auto& clusterHl = lib.fragmentClustered(hash, glsl, B::HLSL);
	REQUIRE_MESSAGE(plainHl.ok, plainHl.log);
	REQUIRE_MESSAGE(clusterHl.ok, clusterHl.log);
	ComPtr<ID3DBlob> plainBlob   = fxcBlob(plainHl.source, "ps_5_0", err);
	REQUIRE_MESSAGE(plainBlob.Get() != nullptr, "plain pixel shader: ", err);
	ComPtr<ID3DBlob> clusterBlob = fxcBlob(clusterHl.source, "ps_5_0", err);
	REQUIRE_MESSAGE(clusterBlob.Get() != nullptr, "clustered pixel shader: ", err);
	{
		const std::vector<Binding> cb = reflectBindings(clusterBlob.Get());
		const std::vector<Binding> pb = reflectBindings(plainBlob.Get());
		for (UINT t : { HE::d3d11mat::kClusterLightsSrvSlot, HE::d3d11mat::kClusterGridSrvSlot,
		                HE::d3d11mat::kClusterIdxSrvSlot })
		{
			CHECK_MESSAGE(binds(cb, D3D_SIT_BYTEADDRESS, t), "the clustered PS does not bind a ByteAddressBuffer on t", t);
			CHECK_MESSAGE(!binds(pb, D3D_SIT_BYTEADDRESS, t), "the PLAIN PS binds t", t, " — fragment() grew cluster code");
		}
	}
	ComPtr<ID3D11VertexShader> vs;
	ComPtr<ID3D11PixelShader> plainPS, clusterPS;
	REQUIRE(SUCCEEDED(dev->CreateVertexShader(vsBlob->GetBufferPointer(), vsBlob->GetBufferSize(), nullptr, &vs)));
	REQUIRE(SUCCEEDED(dev->CreatePixelShader(plainBlob->GetBufferPointer(), plainBlob->GetBufferSize(), nullptr, &plainPS)));
	REQUIRE(SUCCEEDED(dev->CreatePixelShader(clusterBlob->GetBufferPointer(), clusterBlob->GetBufferSize(), nullptr, &clusterPS)));
	static const D3D11_INPUT_ELEMENT_DESC layout[] = {
		{ "TEXCOORD", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0,  0, D3D11_INPUT_PER_VERTEX_DATA, 0 },
		{ "TEXCOORD", 1, DXGI_FORMAT_R32G32B32_FLOAT, 0, 12, D3D11_INPUT_PER_VERTEX_DATA, 0 },
		{ "TEXCOORD", 2, DXGI_FORMAT_R32G32_FLOAT,    0, 24, D3D11_INPUT_PER_VERTEX_DATA, 0 },
	};
	ComPtr<ID3D11InputLayout> il;
	REQUIRE(SUCCEEDED(dev->CreateInputLayout(layout, 3, vsBlob->GetBufferPointer(), vsBlob->GetBufferSize(), &il)));
	ComPtr<ID3D11RasterizerState> rasterNoCull; // see the landscape case: GL winding is culled otherwise
	{
		D3D11_RASTERIZER_DESC rd{};
		rd.FillMode = D3D11_FILL_SOLID;
		rd.CullMode = D3D11_CULL_NONE;
		rd.DepthClipEnable = TRUE;
		REQUIRE(SUCCEEDED(dev->CreateRasterizerState(&rd, &rasterNoCull)));
	}

	// ── Geometry: a fullscreen triangle at z = 0.5, normal +Z. With identity
	// mvp/model the one pixel's world position is (0, 0, 0.5).
	const MatVertex11 tri[3] = {
		{ { -1.0f, -1.0f, 0.5f }, { 0.0f, 0.0f, 1.0f }, { 0.5f, 0.5f } },
		{ {  3.0f, -1.0f, 0.5f }, { 0.0f, 0.0f, 1.0f }, { 0.5f, 0.5f } },
		{ { -1.0f,  3.0f, 0.5f }, { 0.0f, 0.0f, 1.0f }, { 0.5f, 0.5f } },
	};
	ComPtr<ID3D11Buffer> vb;
	{
		D3D11_BUFFER_DESC bd{};
		bd.ByteWidth = sizeof(tri); bd.Usage = D3D11_USAGE_IMMUTABLE; bd.BindFlags = D3D11_BIND_VERTEX_BUFFER;
		D3D11_SUBRESOURCE_DATA init{ tri, 0, 0 };
		REQUIRE(SUCCEEDED(dev->CreateBuffer(&bd, &init, &vb)));
	}
	struct MatU { float mvp[16]; float model[16]; float color[4]; float flags[4]; float pbr[4]; };
	static_assert(sizeof(MatU) == 176, "material U block must be std140 176 B");
	MatU u{};
	for (int i = 0; i < 4; ++i) u.mvp[i * 5] = u.model[i * 5] = 1.0f;
	u.color[0] = u.color[1] = u.color[2] = u.color[3] = 1.0f;
	u.pbr[2] = 1.0f;
	ComPtr<ID3D11Buffer> uCB = makeConstantBuffer11(dev, &u, sizeof(u));
	REQUIRE(uCB.Get() != nullptr);

	ComPtr<ID3D11Texture2D> target, staging;
	ComPtr<ID3D11RenderTargetView> rtv;
	{
		D3D11_TEXTURE2D_DESC td{};
		td.Width = td.Height = 1; td.MipLevels = td.ArraySize = 1;
		td.Format = DXGI_FORMAT_R8G8B8A8_UNORM; td.SampleDesc.Count = 1;
		td.Usage = D3D11_USAGE_DEFAULT; td.BindFlags = D3D11_BIND_RENDER_TARGET;
		REQUIRE(SUCCEEDED(dev->CreateTexture2D(&td, nullptr, &target)));
		REQUIRE(SUCCEEDED(dev->CreateRenderTargetView(target.Get(), nullptr, &rtv)));
		td.Usage = D3D11_USAGE_STAGING; td.BindFlags = 0; td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
		REQUIRE(SUCCEEDED(dev->CreateTexture2D(&td, nullptr, &staging)));
	}

	// ── Lights. Every one sits 1 unit above the pixel on its normal, range
	// 100, so N·L = 1 and the falloff is the same for all. The red ones split
	// an intensity of 2 four ways: the four list lights together must equal
	// ONE window light of intensity 2 (the positive control below).
	const float kLightPos[3] = { 0.0f, 0.0f, 1.5f };
	const float kRange = 100.0f;
	const int   kLists = 12, kBlack = 8;
	std::vector<float> lights(static_cast<size_t>(kLists) * 16, 0.0f);
	for (int i = 0; i < kLists; ++i)
	{
		float* l = &lights[static_cast<size_t>(i) * 16];
		l[0] = kLightPos[0]; l[1] = kLightPos[1]; l[2] = kLightPos[2]; l[3] = 1.0f; // point
		l[6] = -1.0f;                                                                // dir (unused)
		if (i >= kBlack) { l[8] = 1.0f; l[11] = 0.5f; }                              // red, 0.5
		l[12] = kRange;                                                              // range, no atlas, no GI channel
	}
	const uint32_t grid[2] = { 0u, static_cast<uint32_t>(kLists) };
	std::vector<uint32_t> indices(kLists);
	for (int i = 0; i < kLists; ++i) indices[i] = static_cast<uint32_t>(i);

	// The renderer's raw buffer shape, filled the renderer's way (WRITE_DISCARD).
	ComPtr<ID3D11Buffer> rawBuf[3];
	ComPtr<ID3D11ShaderResourceView> rawSrv[3];
	const UINT rawBytes[3] = { static_cast<UINT>(lights.size() * sizeof(float)), sizeof(grid),
	                           static_cast<UINT>(indices.size() * sizeof(uint32_t)) };
	const void* rawData[3] = { lights.data(), grid, indices.data() };
	for (int i = 0; i < 3; ++i)
	{
		REQUIRE_MESSAGE(HE::d3d11mat::CreateClusterRawBuffer(dev, rawBytes[i], &rawBuf[i], &rawSrv[i]),
		                "raw cluster buffer ", i, ": ", drainInfoQueue11(w));
		D3D11_MAPPED_SUBRESOURCE m{};
		REQUIRE(SUCCEEDED(ctx->Map(rawBuf[i].Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &m)));
		std::memcpy(m.pData, rawData[i], rawBytes[i]);
		ctx->Unmap(rawBuf[i].Get(), 0);
	}

	// HeLighting: lit view, no ambient, no sky/AO/GI/CSM (all gates 0), camera
	// straight above the pixel. `window` puts lights 1..n of the list into the
	// window (the renderer's full-window rule); `red` instead puts ONE red
	// intensity-2 light there; `gate` turns the cluster path on.
	auto lighting = [&](int window, bool red, bool gate) {
		HE::MaterialShaderLibrary::Lighting lit{};
		lit.ambient[0] = lit.ambient[1] = lit.ambient[2] = 0.0f;
		lit.camPos[0] = 0.0f; lit.camPos[1] = 0.0f; lit.camPos[2] = 5.0f;
		lit.giParams[0] = lit.giParams[1] = 1.0f; // viewport 1x1 — the cell pick divides by it
		const int n = red ? 1 : window;
		for (int i = 0; i < n; ++i)
		{
			for (int k = 0; k < 3; ++k) lit.lightPos[i][k] = kLightPos[k];
			lit.lightPos[i][3]    = 1.0f;
			lit.lightDir[i][2]    = -1.0f;
			lit.lightParams[i][0] = kRange;
			if (red) { lit.lightColor[i][0] = 1.0f; lit.lightColor[i][3] = 2.0f; }
		}
		lit.counts[0] = static_cast<float>(n);
		if (gate)
		{
			// 1x1x1 grid: the one cell holds every list light. Slice scale 0
			// keeps cz at 0 whatever the depth; camFwd looks down -Z, near 0.1.
			lit.clusterParams[0] = lit.clusterParams[1] = lit.clusterParams[2] = 1.0f;
			lit.clusterParams[3] = 0.0f;
			lit.clusterCamFwd[2] = -1.0f;
			lit.clusterCamFwd[3] = 0.1f;
		}
		return makeConstantBuffer11(dev, &lit, sizeof(lit));
	};

	ctx->IASetInputLayout(il.Get());
	ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
	ctx->RSSetState(rasterNoCull.Get());
	const UINT stride = sizeof(MatVertex11), offset = 0;
	ctx->IASetVertexBuffers(0, 1, vb.GetAddressOf(), &stride, &offset);
	ctx->VSSetShader(vs.Get(), nullptr, 0);
	ctx->VSSetConstantBuffers(1, 1, uCB.GetAddressOf());
	ID3D11ShaderResourceView* lists[3] = { rawSrv[0].Get(), rawSrv[1].Get(), rawSrv[2].Get() };
	HE::d3d11mat::BindClusterLists(ctx, lists);
	{
		ComPtr<ID3D11ShaderResourceView> got;
		ctx->PSGetShaderResources(HE::d3d11mat::kClusterIdxSrvSlot, 1, &got);
		CHECK(got.Get() == rawSrv[2].Get());
	}
	auto draw = [&](ID3D11PixelShader* ps, ID3D11Buffer* litCB, const char* what) {
		ctx->PSSetShader(ps, nullptr, 0);
		ctx->PSSetConstantBuffers(0, 1, &litCB);
		drainInfoQueue11(w);
		const Pixel11 px = drawOnePixel11(w, rtv.Get(), target.Get(), staging.Get());
		const std::string why = drainInfoQueue11(w);
		MESSAGE(what, ": ", int(px.r), ",", int(px.g), ",", int(px.b),
		        why.empty() ? "" : " — debug layer: ", why);
		return px;
	};

	// 1. Positive control: the plain (window) variant, one red intensity-2
	//    window light. This is the pixel the cluster lists must reproduce; it
	//    also proves the lit path is readable here (unbound textures are 0).
	ComPtr<ID3D11Buffer> redWindow = lighting(0, /*red=*/true, /*gate=*/false);
	const Pixel11 ref = draw(plainPS.Get(), redWindow.Get(), "plain PS, one red window light");
	REQUIRE_MESSAGE((ref.r > 40 && ref.r < 250 && ref.g < 4 && ref.b < 4),
	                "positive control is not a readable red: ", int(ref.r), ",", int(ref.g), ",", int(ref.b));

	// 2. The fix: clustered variant, gate on, window = the eight black lights.
	//    Lights 9..12 reach the pixel only through t24..t26.
	ComPtr<ID3D11Buffer> gated = lighting(kBlack, false, /*gate=*/true);
	const Pixel11 lit = draw(clusterPS.Get(), gated.Get(), "clustered PS, gate on, 12 list lights");
	CHECK_MESSAGE((near8(lit.r, ref.r, 3) && lit.g < 4 && lit.b < 4),
	              "the four red list lights (9..12) should equal the window control ", int(ref.r),
	              ", got ", int(lit.r), ",", int(lit.g), ",", int(lit.b));

	// 3. Negative controls. (a) The plain variant on the SAME buffer: it sees
	//    only the window — eight black lights — and stays black; that is the
	//    8-light limit this step lifts. (b) The clustered variant with the gate
	//    off: same lists bound, yet black — the light comes from the gated path.
	const Pixel11 plain = draw(plainPS.Get(), gated.Get(), "plain PS, same buffer");
	CHECK_MESSAGE((plain.r < 4 && plain.g < 4 && plain.b < 4),
	              "the window variant saw a light beyond its 8 black ones: ", int(plain.r), ",", int(plain.g), ",", int(plain.b));
	ComPtr<ID3D11Buffer> ungated = lighting(kBlack, false, /*gate=*/false);
	const Pixel11 off = draw(clusterPS.Get(), ungated.Get(), "clustered PS, gate off");
	CHECK_MESSAGE((off.r < 4 && off.g < 4 && off.b < 4),
	              "gate 0 still lit from the lists: ", int(off.r), ",", int(off.g), ",", int(off.b));

	// 4. Gate off is the window variant's behaviour: the clustered shader with
	//    the red window light gives the control pixel (HE_FORWARD_CLUSTER=0 and
	//    a light-less frame leave the gate at 0 and must still light).
	const Pixel11 fallback = draw(clusterPS.Get(), redWindow.Get(), "clustered PS, gate off, red window light");
	CHECK_MESSAGE((near8(fallback.r, ref.r, 1) && fallback.g < 4 && fallback.b < 4),
	              "gate 0 should shade the window like fragment(): ", int(fallback.r), " vs ", int(ref.r));
}

// Thema 126 gave D3D11 graph materials the sky cube (heSkyEnv, t15/s15) and the
// screen-space AO (heAO, t16) through BindSkyEnvAndAO / RestoreBuiltinSkyEnvAOSlots
// — until now only checked as source text (test_culling.cpp). The clash is t16:
// the built-in scene pass keeps its forward SSR result there, bound once per
// pass, and a Texture2D-for-Texture2D mix-up is silent. So the pixel has to
// say which texture the draw read.
//
// Shading set up so the pixel is ONE term: base white, metallic 1 (no diffuse
// lobe, so Nup's horizon clamp never enters), roughness 1 (the IBL direction
// Rrough is exactly the normal, the Schlick term collapses to 1), no lights,
// ambient 0, fog density 0. heLitP then returns envSpec * 0.4 * ssao, with
// envSpec = heSkyEnv(N). The cube's six faces carry six different colours at
// 2.0, so a face reads as 204 in its channels and 0 elsewhere; the AO buffer
// is 128/255 and the "built-in SSR" texture 64/255, so the AO-scaled pixel
// says whose .r the texelFetch on t16 returned.
TEST_CASE("D3D11: a graph material draw reads the sky cube on t15/s15 and the AO on t16, and gives t16 back to the SSR result (WARP)")
{
	using Microsoft::WRL::ComPtr;
	using B = HE::MaterialShaderLibrary::Backend;
	WarpDevice11 w;
	REQUIRE_MESSAGE(createWarpDevice11(w), w.log);
	MESSAGE(w.log);
	ID3D11Device* dev = w.device.Get();
	ID3D11DeviceContext* ctx = w.ctx.Get();

	MaterialGraph g;
	{
		const int out = g.addNode(MatNodeType::Output);
		const int c   = g.addNode(MatNodeType::ConstColor);
		g.findNode(c)->p[0] = g.findNode(c)->p[1] = g.findNode(c)->p[2] = 1.0f;
		REQUIRE(g.connect(c, 0, out, HE::kMatOutputBaseColorPin));
		const int one = g.addNode(MatNodeType::ConstFloat);
		g.findNode(one)->p[0] = 1.0f;
		REQUIRE(g.connect(one, 0, out, HE::kMatOutputMetallicPin));
		REQUIRE(g.connect(one, 0, out, HE::kMatOutputRoughnessPin));
		REQUIRE(g.connect(one, 0, out, HE::kMatOutputAOPin));
	}
	HE::MaterialShaderLibrary lib;
	std::string err;
	ComPtr<ID3DBlob> vsBlob = fxcBlob(lib.standardVertex(B::HLSL).source, "vs_5_0", err);
	REQUIRE_MESSAGE(vsBlob.Get() != nullptr, "standard vertex: ", err);
	const std::string glsl = HE::generateFragment(g).glsl;
	const auto& hl = lib.fragment(std::hash<std::string>{}(glsl), glsl, B::HLSL);
	REQUIRE_MESSAGE(hl.ok, hl.log);
	ComPtr<ID3DBlob> psBlob = fxcBlob(hl.source, "ps_5_0", err);
	REQUIRE_MESSAGE(psBlob.Get() != nullptr, "lit pixel shader: ", err);
	{
		// The registers this test is about, or it is not the shape that was broken.
		const std::vector<Binding> b = reflectBindings(psBlob.Get());
		REQUIRE_MESSAGE(binds(b, D3D_SIT_TEXTURE, HE::d3d11mat::kSkyEnvSrvSlot), "the lit PS does not bind t15 (heSkyEnv)");
		REQUIRE_MESSAGE(binds(b, D3D_SIT_SAMPLER, HE::d3d11mat::kSkyEnvSamplerSlot), "the lit PS does not bind s15");
		REQUIRE_MESSAGE(binds(b, D3D_SIT_TEXTURE, HE::d3d11mat::kAOSrvSlot), "the lit PS does not bind t16 (heAO)");
	}
	ComPtr<ID3D11VertexShader> vs;
	ComPtr<ID3D11PixelShader>  ps;
	REQUIRE(SUCCEEDED(dev->CreateVertexShader(vsBlob->GetBufferPointer(), vsBlob->GetBufferSize(), nullptr, &vs)));
	REQUIRE(SUCCEEDED(dev->CreatePixelShader(psBlob->GetBufferPointer(), psBlob->GetBufferSize(), nullptr, &ps)));
	static const D3D11_INPUT_ELEMENT_DESC layout[] = {
		{ "TEXCOORD", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0,  0, D3D11_INPUT_PER_VERTEX_DATA, 0 },
		{ "TEXCOORD", 1, DXGI_FORMAT_R32G32B32_FLOAT, 0, 12, D3D11_INPUT_PER_VERTEX_DATA, 0 },
		{ "TEXCOORD", 2, DXGI_FORMAT_R32G32_FLOAT,    0, 24, D3D11_INPUT_PER_VERTEX_DATA, 0 },
	};
	ComPtr<ID3D11InputLayout> il;
	REQUIRE(SUCCEEDED(dev->CreateInputLayout(layout, 3, vsBlob->GetBufferPointer(), vsBlob->GetBufferSize(), &il)));
	ComPtr<ID3D11RasterizerState> rasterNoCull; // see the t14 case above
	{
		D3D11_RASTERIZER_DESC rd{};
		rd.FillMode = D3D11_FILL_SOLID;
		rd.CullMode = D3D11_CULL_NONE;
		rd.DepthClipEnable = TRUE;
		REQUIRE(SUCCEEDED(dev->CreateRasterizerState(&rd, &rasterNoCull)));
	}

	// ── One fullscreen triangle per normal: the six cube axes, in the cube's
	// face order (+X,-X,+Y,-Y,+Z,-Z). The normal IS the sample direction.
	const glm::vec3 axes[6] = { { 1, 0, 0 }, { -1, 0, 0 }, { 0, 1, 0 }, { 0, -1, 0 }, { 0, 0, 1 }, { 0, 0, -1 } };
	ComPtr<ID3D11Buffer> vbs[6];
	for (int f = 0; f < 6; ++f)
	{
		const glm::vec3 n = axes[f];
		const MatVertex11 tri[3] = {
			{ { -1.0f, -1.0f, 0.5f }, { n.x, n.y, n.z }, { 0.0f, 0.0f } },
			{ {  3.0f, -1.0f, 0.5f }, { n.x, n.y, n.z }, { 0.0f, 0.0f } },
			{ { -1.0f,  3.0f, 0.5f }, { n.x, n.y, n.z }, { 0.0f, 0.0f } },
		};
		D3D11_BUFFER_DESC bd{};
		bd.ByteWidth = sizeof(tri); bd.Usage = D3D11_USAGE_IMMUTABLE; bd.BindFlags = D3D11_BIND_VERTEX_BUFFER;
		D3D11_SUBRESOURCE_DATA init{ tri, 0, 0 };
		REQUIRE(SUCCEEDED(dev->CreateBuffer(&bd, &init, &vbs[f])));
	}
	struct MatU { float mvp[16]; float model[16]; float color[4]; float flags[4]; float pbr[4]; };
	static_assert(sizeof(MatU) == 176, "material U block must be std140 176 B");
	MatU u{};
	for (int i = 0; i < 4; ++i) u.mvp[i * 5] = u.model[i * 5] = 1.0f;
	u.color[0] = u.color[1] = u.color[2] = u.color[3] = 1.0f;
	u.pbr[0] = u.pbr[1] = u.pbr[2] = 1.0f;
	ComPtr<ID3D11Buffer> uCB = makeConstantBuffer11(dev, &u, sizeof(u));
	REQUIRE(uCB.Get() != nullptr);

	// ── HeLighting, LIT view, the two gates under test: fog.z (heSkyEnv) and
	// fog.w (heAO). fog.x = 0 keeps heApplyFog out of the pixel.
	auto lightingCB = [&](bool skyGate, bool aoGate) {
		HE::MaterialShaderLibrary::Lighting lit{};
		lit.giParams[0] = lit.giParams[1] = 1.0f; // the 1x1 viewport
		lit.camPos[2] = 5.0f;
		lit.ambient[0] = lit.ambient[1] = lit.ambient[2] = 0.0f;
		lit.fog[2] = skyGate ? 1.0f : 0.0f;
		lit.fog[3] = aoGate  ? 1.0f : 0.0f;
		return makeConstantBuffer11(dev, &lit, sizeof(lit));
	};
	ComPtr<ID3D11Buffer> litBoth = lightingCB(true, true);
	ComPtr<ID3D11Buffer> litSky  = lightingCB(true, false);
	ComPtr<ID3D11Buffer> litNone = lightingCB(false, false);
	REQUIRE(litBoth.Get() != nullptr);
	REQUIRE(litSky.Get() != nullptr);
	REQUIRE(litNone.Get() != nullptr);

	ComPtr<ID3D11Texture2D> target, staging;
	ComPtr<ID3D11RenderTargetView> rtv;
	{
		D3D11_TEXTURE2D_DESC td{};
		td.Width = td.Height = 1; td.MipLevels = td.ArraySize = 1;
		td.Format = DXGI_FORMAT_R8G8B8A8_UNORM; td.SampleDesc.Count = 1;
		td.Usage = D3D11_USAGE_DEFAULT; td.BindFlags = D3D11_BIND_RENDER_TARGET;
		REQUIRE(SUCCEEDED(dev->CreateTexture2D(&td, nullptr, &target)));
		REQUIRE(SUCCEEDED(dev->CreateRenderTargetView(target.Get(), nullptr, &rtv)));
		td.Usage = D3D11_USAGE_STAGING; td.BindFlags = 0; td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
		REQUIRE(SUCCEEDED(dev->CreateTexture2D(&td, nullptr, &staging)));
	}

	// ── The cube, created and filled exactly as the renderer does (shared
	// desc / view / upload): 4x4 faces, one colour per face, values 0 or 2.
	constexpr UINT kN = 4;
	const float faceRGB[6][3] = { { 2, 0, 0 }, { 0, 2, 2 }, { 0, 2, 0 }, { 2, 0, 2 }, { 0, 0, 2 }, { 2, 2, 0 } };
	ComPtr<ID3D11Texture2D> cubeTex;
	ComPtr<ID3D11ShaderResourceView> cube;
	{
		const D3D11_TEXTURE2D_DESC td = HE::d3d11mat::SkyEnvCubeDesc(kN);
		const D3D11_SHADER_RESOURCE_VIEW_DESC cv = HE::d3d11mat::SkyEnvCubeSrvDesc();
		REQUIRE(SUCCEEDED(dev->CreateTexture2D(&td, nullptr, &cubeTex)));
		REQUIRE(SUCCEEDED(dev->CreateShaderResourceView(cubeTex.Get(), &cv, &cube)));
		std::vector<uint16_t> half(static_cast<size_t>(kN) * kN * 6 * 4);
		for (int f = 0; f < 6; ++f)
			for (UINT i = 0; i < kN * kN; ++i)
				for (int k = 0; k < 4; ++k)
					half[(static_cast<size_t>(f) * kN * kN + i) * 4 + k] = glm::packHalf1x16(k < 3 ? faceRGB[f][k] : 1.0f);
		HE::d3d11mat::UploadSkyEnvCube(ctx, cubeTex.Get(), kN, half.data());
	}
	// The AO buffer at 128/255, a white one, and the built-in pass's forward SSR
	// result at 64/255 — three different .r values for the texelFetch on t16.
	ComPtr<ID3D11ShaderResourceView> aoHalf  = makeTexture11(dev, 1, { 128, 128, 128, 255 });
	ComPtr<ID3D11ShaderResourceView> aoWhite = makeTexture11(dev, 1, { 255, 255, 255, 255 });
	ComPtr<ID3D11ShaderResourceView> ssr     = makeTexture11(dev, 1, { 64, 64, 64, 255 });
	REQUIRE(aoHalf.Get() != nullptr);
	REQUIRE(aoWhite.Get() != nullptr);
	REQUIRE(ssr.Get() != nullptr);
	const D3D11_SAMPLER_DESC lcd = HE::d3d11mat::WeightmapSamplerDesc(); // the renderer's linear clamp
	ComPtr<ID3D11SamplerState> linearClamp;
	REQUIRE(SUCCEEDED(dev->CreateSamplerState(&lcd, &linearClamp)));

	// ── Pass state as the built-in scene pass leaves it: SSR on t16, t15 empty.
	ctx->IASetInputLayout(il.Get());
	ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
	ctx->RSSetState(rasterNoCull.Get());
	ctx->VSSetShader(vs.Get(), nullptr, 0);
	ctx->VSSetConstantBuffers(1, 1, uCB.GetAddressOf());
	ctx->PSSetShader(ps.Get(), nullptr, 0);
	HE::d3d11mat::RestoreBuiltinSkyEnvAOSlots(ctx, ssr.Get());

	auto srvAt = [&](UINT slot) {
		ComPtr<ID3D11ShaderResourceView> s;
		ctx->PSGetShaderResources(slot, 1, &s);
		return s;
	};
	auto draw = [&](int face, ID3D11Buffer* litCB) {
		const UINT stride = sizeof(MatVertex11), offset = 0;
		ctx->IASetVertexBuffers(0, 1, vbs[face].GetAddressOf(), &stride, &offset);
		ctx->PSSetConstantBuffers(0, 1, &litCB);
		return drawOnePixel11(w, rtv.Get(), target.Get(), staging.Get());
	};
	auto rgb = [](const Pixel11& p) {
		return std::to_string(p.r) + "," + std::to_string(p.g) + "," + std::to_string(p.b);
	};
	// 0.4 * faceRGB * ao in 8 bits, per channel.
	auto expectFace = [&](const Pixel11& p, int face, float ao) {
		const int want[3] = { int(std::lround(0.4f * faceRGB[face][0] * ao * 255.0f)),
		                      int(std::lround(0.4f * faceRGB[face][1] * ao * 255.0f)),
		                      int(std::lround(0.4f * faceRGB[face][2] * ao * 255.0f)) };
		return near8(p.r, want[0], 3) && near8(p.g, want[1], 3) && near8(p.b, want[2], 3);
	};

	// 1. The fix, white AO: each normal reads its own face through the SPIRV-
	//    Cross TextureCube sample the renderer ships — six colours, six faces.
	HE::d3d11mat::BindSkyEnvAndAO(ctx, cube.Get(), aoWhite.Get(), linearClamp.Get());
	CHECK(srvAt(HE::d3d11mat::kSkyEnvSrvSlot).Get() == cube.Get());
	CHECK(srvAt(HE::d3d11mat::kAOSrvSlot).Get() == aoWhite.Get());
	{
		ComPtr<ID3D11SamplerState> s;
		ctx->PSGetSamplers(HE::d3d11mat::kSkyEnvSamplerSlot, 1, &s);
		CHECK(s.Get() == linearClamp.Get());
	}
	drainInfoQueue11(w);
	for (int f = 0; f < 6; ++f)
	{
		const Pixel11 p = draw(f, litBoth.Get());
		const std::string why = drainInfoQueue11(w);
		CHECK_MESSAGE(expectFace(p, f, 1.0f), "normal ", std::string("+-")[f & 1], std::string("XYZ")[f / 2],
		              " should read face ", f, " (0.4 * (", faceRGB[f][0], ",", faceRGB[f][1], ",", faceRGB[f][2],
		              ")), got ", rgb(p), "; debug layer: ", why);
	}

	// 2. The fix, the real AO: half the light → (0,0,102) for +Z.
	HE::d3d11mat::BindSkyEnvAndAO(ctx, cube.Get(), aoHalf.Get(), linearClamp.Get());
	const float aoR = 128.0f / 255.0f, ssrR = 64.0f / 255.0f;
	const Pixel11 withAO = draw(4, litBoth.Get());
	CHECK_MESSAGE(expectFace(withAO, 4, aoR), "AO 128 on t16: expected ~(0,0,102), got ", rgb(withAO));

	// 3. Teeth. (a) t16 left on the SSR result (the draw before Thema 126's
	//    bind: the cube on t15, nothing put on t16) → the pixel follows the SSR
	//    texture's .r, (0,0,51) — NOT the AO's 102. (b) No cube on t15 with
	//    fog.z raised → black. (c) fog.w = 0: the AO texture is bound and
	//    ignored → the unoccluded 204. (d) fog.z = 0: the cube is ignored and the
	//    cascade starts from black, no ambient → black.
	{
		ID3D11ShaderResourceView* s = ssr.Get();
		ctx->PSSetShaderResources(HE::d3d11mat::kAOSrvSlot, 1, &s);
		const Pixel11 readsSSR = draw(4, litBoth.Get());
		CHECK_MESSAGE(expectFace(readsSSR, 4, ssrR), "t16 = SSR: expected ~(0,0,51), got ", rgb(readsSSR));
		CHECK_MESSAGE(std::abs(int(readsSSR.b) - int(withAO.b)) > 30,
		              "t16 = SSR and t16 = AO give the same pixel (", rgb(readsSSR), " vs ", rgb(withAO),
		              ") — the test cannot tell the two textures apart");

		HE::d3d11mat::BindSkyEnvAndAO(ctx, nullptr, aoHalf.Get(), linearClamp.Get());
		const Pixel11 noCube = draw(4, litBoth.Get());
		CHECK_MESSAGE((noCube.r < 3 && noCube.g < 3 && noCube.b < 3), "t15 empty: expected black, got ", rgb(noCube));

		HE::d3d11mat::BindSkyEnvAndAO(ctx, cube.Get(), aoHalf.Get(), linearClamp.Get());
		const Pixel11 aoGateOff = draw(4, litSky.Get());
		CHECK_MESSAGE(expectFace(aoGateOff, 4, 1.0f), "fog.w = 0: expected the unoccluded ~(0,0,204), got ", rgb(aoGateOff));
		const Pixel11 skyGateOff = draw(4, litNone.Get());
		CHECK_MESSAGE((skyGateOff.r < 3 && skyGateOff.g < 3 && skyGateOff.b < 3),
		              "fog.z = 0: expected black, got ", rgb(skyGateOff));
		MESSAGE("+Z: AO on t16 ", rgb(withAO), " | SSR left on t16 ", rgb(readsSSR), " | t15 empty ", rgb(noCube),
		        " | fog.w 0 ", rgb(aoGateOff), " | fog.z 0 ", rgb(skyGateOff));
	}

	// 4. Restore: t15 off (the decal pass binds the scene depth there), t16 the
	//    built-in pass's SSR result again.
	HE::d3d11mat::RestoreBuiltinSkyEnvAOSlots(ctx, ssr.Get());
	CHECK(srvAt(HE::d3d11mat::kSkyEnvSrvSlot).Get() == nullptr);
	CHECK(srvAt(HE::d3d11mat::kAOSrvSlot).Get() == ssr.Get());
}

// The open half of Thema 126: SkyEnvBake.h argues that GL, Metal and Vulkan
// share one cube face/texel convention, and D3D11Renderer / D3D12Renderer
// upload the bake unchanged on that same argument — measured nowhere for D3D.
// Here it is measured: every texel of a 4x4 cube carries its own (face, s, t),
// the cube goes up through the renderer's UploadSkyEnvCube, and a plain
// TextureCube point sample along SkyEnvFaceDirection(face, u, v) — the
// direction the bake evaluated the sky for at that texel — must hand back
// exactly that texel. Off-centre texels are the point: a centre sample cannot
// see a flipped or transposed face. A flipped upload is the negative control.
TEST_CASE("D3D11: every sky-cube texel samples back along the direction the bake gave it (WARP)")
{
	using Microsoft::WRL::ComPtr;
	WarpDevice11 w;
	REQUIRE_MESSAGE(createWarpDevice11(w), w.log);
	MESSAGE(w.log);
	ID3D11Device* dev = w.device.Get();
	ID3D11DeviceContext* ctx = w.ctx.Get();

	constexpr UINT kN = 4, kProbes = 6 * kN * kN;
	static const char* kVS =
		"float4 main(uint id : SV_VertexID) : SV_Position {\n"
		"    float2 p = float2((id << 1) & 2, id & 2);\n"
		"    return float4(p * 2.0 - 1.0, 0.5, 1.0);\n"
		"}\n";
	static const char* kPS =
		"TextureCube<float4> cube : register(t0);\n"
		"Buffer<float4>      dirs : register(t1);\n"
		"SamplerState        pt   : register(s0);\n"
		"float4 main(float4 pos : SV_Position) : SV_Target {\n"
		"    return cube.SampleLevel(pt, dirs.Load(int(pos.x)).xyz, 0.0);\n"
		"}\n";
	std::string err;
	ComPtr<ID3DBlob> vsBlob = fxcBlob(kVS, "vs_5_0", err);
	REQUIRE_MESSAGE(vsBlob.Get() != nullptr, err);
	ComPtr<ID3DBlob> psBlob = fxcBlob(kPS, "ps_5_0", err);
	REQUIRE_MESSAGE(psBlob.Get() != nullptr, err);
	ComPtr<ID3D11VertexShader> vs;
	ComPtr<ID3D11PixelShader>  ps;
	REQUIRE(SUCCEEDED(dev->CreateVertexShader(vsBlob->GetBufferPointer(), vsBlob->GetBufferSize(), nullptr, &vs)));
	REQUIRE(SUCCEEDED(dev->CreatePixelShader(psBlob->GetBufferPointer(), psBlob->GetBufferSize(), nullptr, &ps)));

	// ── Probe i = (face, t, s) in the bake's order; its direction is the bake's
	// own texel centre, SkyEnvFaceDirection(face, u, v) (BuildSkyEnvFaceRow).
	struct Probe { int face, s, t; };
	std::vector<Probe> probes;
	std::vector<float> dirs;
	for (int f = 0; f < 6; ++f)
		for (UINT t = 0; t < kN; ++t)
			for (UINT s = 0; s < kN; ++s)
			{
				const float uu = (s + 0.5f) / kN * 2.0f - 1.0f;
				const float vv = (t + 0.5f) / kN * 2.0f - 1.0f;
				const glm::vec3 d = glm::normalize(HE::SkyEnvFaceDirection(f, uu, vv));
				probes.push_back({ f, int(s), int(t) });
				dirs.insert(dirs.end(), { d.x, d.y, d.z, 0.0f });
			}
	REQUIRE(probes.size() == kProbes);
	ComPtr<ID3D11Buffer> dirBuf;
	ComPtr<ID3D11ShaderResourceView> dirSRV;
	{
		D3D11_BUFFER_DESC bd{};
		bd.ByteWidth = UINT(dirs.size() * sizeof(float));
		bd.Usage = D3D11_USAGE_IMMUTABLE; bd.BindFlags = D3D11_BIND_SHADER_RESOURCE;
		D3D11_SUBRESOURCE_DATA init{ dirs.data(), 0, 0 };
		REQUIRE(SUCCEEDED(dev->CreateBuffer(&bd, &init, &dirBuf)));
		D3D11_SHADER_RESOURCE_VIEW_DESC sd{};
		sd.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
		sd.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
		sd.Buffer.FirstElement = 0;
		sd.Buffer.NumElements = kProbes;
		REQUIRE(SUCCEEDED(dev->CreateShaderResourceView(dirBuf.Get(), &sd, &dirSRV)));
	}

	// ── kProbes x 1 float target: pixel i = the cube's answer for probe i.
	ComPtr<ID3D11Texture2D> target, staging;
	ComPtr<ID3D11RenderTargetView> rtv;
	{
		D3D11_TEXTURE2D_DESC td{};
		td.Width = kProbes; td.Height = 1; td.MipLevels = td.ArraySize = 1;
		td.Format = DXGI_FORMAT_R32G32B32A32_FLOAT; td.SampleDesc.Count = 1;
		td.Usage = D3D11_USAGE_DEFAULT; td.BindFlags = D3D11_BIND_RENDER_TARGET;
		REQUIRE(SUCCEEDED(dev->CreateTexture2D(&td, nullptr, &target)));
		REQUIRE(SUCCEEDED(dev->CreateRenderTargetView(target.Get(), nullptr, &rtv)));
		td.Usage = D3D11_USAGE_STAGING; td.BindFlags = 0; td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
		REQUIRE(SUCCEEDED(dev->CreateTexture2D(&td, nullptr, &staging)));
	}
	ComPtr<ID3D11SamplerState> point;
	{
		D3D11_SAMPLER_DESC sd{};
		sd.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
		sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
		sd.MaxLOD = D3D11_FLOAT32_MAX;
		REQUIRE(SUCCEEDED(dev->CreateSamplerState(&sd, &point)));
	}
	ComPtr<ID3D11RasterizerState> rasterNoCull;
	{
		D3D11_RASTERIZER_DESC rd{};
		rd.FillMode = D3D11_FILL_SOLID;
		rd.CullMode = D3D11_CULL_NONE;
		rd.DepthClipEnable = TRUE;
		REQUIRE(SUCCEEDED(dev->CreateRasterizerState(&rd, &rasterNoCull)));
	}

	// Upload a cube whose texel (f, row, col) carries (f, s, t) — with `layout`
	// deciding which (s, t) a stored texel claims, so a wrong layout can be
	// staged on purpose — and return how many probes came back as some OTHER
	// texel, with the first few named.
	enum class Layout { Bake, RowsReversed, ColumnsReversed };
	auto run = [&](Layout layout, std::string& firstMisses) -> int {
		ComPtr<ID3D11Texture2D> cubeTex;
		ComPtr<ID3D11ShaderResourceView> cube;
		const D3D11_TEXTURE2D_DESC td = HE::d3d11mat::SkyEnvCubeDesc(kN);
		const D3D11_SHADER_RESOURCE_VIEW_DESC cv = HE::d3d11mat::SkyEnvCubeSrvDesc();
		if (FAILED(dev->CreateTexture2D(&td, nullptr, &cubeTex)) ||
		    FAILED(dev->CreateShaderResourceView(cubeTex.Get(), &cv, &cube)))
		{
			firstMisses = "cube creation failed";
			return -1;
		}
		std::vector<uint16_t> half(static_cast<size_t>(kN) * kN * 6 * 4);
		for (int f = 0; f < 6; ++f)
			for (UINT row = 0; row < kN; ++row)
				for (UINT col = 0; col < kN; ++col)
				{
					const UINT s = layout == Layout::ColumnsReversed ? kN - 1 - col : col;
					const UINT t = layout == Layout::RowsReversed    ? kN - 1 - row : row;
					uint16_t* px = &half[((static_cast<size_t>(f) * kN + row) * kN + col) * 4];
					px[0] = glm::packHalf1x16(float(f));
					px[1] = glm::packHalf1x16(float(s));
					px[2] = glm::packHalf1x16(float(t));
					px[3] = glm::packHalf1x16(1.0f);
				}
		HE::d3d11mat::UploadSkyEnvCube(ctx, cubeTex.Get(), kN, half.data());

		ctx->IASetInputLayout(nullptr);
		ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
		ctx->RSSetState(rasterNoCull.Get());
		ctx->VSSetShader(vs.Get(), nullptr, 0);
		ctx->PSSetShader(ps.Get(), nullptr, 0);
		ID3D11ShaderResourceView* srvs[2] = { cube.Get(), dirSRV.Get() };
		ctx->PSSetShaderResources(0, 2, srvs);
		ctx->PSSetSamplers(0, 1, point.GetAddressOf());
		const float clear[4] = { -1.0f, -1.0f, -1.0f, -1.0f };
		ctx->ClearRenderTargetView(rtv.Get(), clear);
		ctx->OMSetRenderTargets(1, rtv.GetAddressOf(), nullptr);
		D3D11_VIEWPORT vp{}; vp.Width = float(kProbes); vp.Height = 1.0f; vp.MaxDepth = 1.0f;
		ctx->RSSetViewports(1, &vp);
		ctx->Draw(3, 0);
		ctx->CopyResource(staging.Get(), target.Get());
		D3D11_MAPPED_SUBRESOURCE m{};
		if (FAILED(ctx->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &m)))
		{
			firstMisses = "readback failed";
			return -1;
		}
		const float* got = static_cast<const float*>(m.pData);
		int misses = 0;
		for (UINT i = 0; i < kProbes; ++i)
		{
			const Probe& p = probes[i];
			const float* g = got + i * 4;
			if (int(std::lround(g[0])) == p.face && int(std::lround(g[1])) == p.s && int(std::lround(g[2])) == p.t)
				continue;
			if (++misses <= 4)
				firstMisses += "probe (face " + std::to_string(p.face) + ", s " + std::to_string(p.s) + ", t " +
				               std::to_string(p.t) + ") read (" + std::to_string(g[0]) + ", " + std::to_string(g[1]) +
				               ", " + std::to_string(g[2]) + "); ";
		}
		ctx->Unmap(staging.Get(), 0);
		ID3D11ShaderResourceView* none[2] = { nullptr, nullptr };
		ctx->PSSetShaderResources(0, 2, none);
		return misses;
	};

	// 1. The renderer's layout: all 96 texels come back where the bake put them.
	drainInfoQueue11(w);
	std::string misses;
	const int bake = run(Layout::Bake, misses);
	const std::string why = drainInfoQueue11(w);
	CHECK_MESSAGE(bake == 0, bake, " of ", kProbes, " texels sampled back from the wrong place: ", misses,
	              "debug layer: ", why);

	// 2. Negative controls: the same check against an upload with each face's
	//    rows reversed (a v flip) and one with its columns reversed (a u flip)
	//    — every texel of a 4x4 face moves, so every probe must miss.
	std::string flipMisses;
	CHECK(run(Layout::RowsReversed, flipMisses) == int(kProbes));
	CHECK(run(Layout::ColumnsReversed, flipMisses) == int(kProbes));
}

TEST_CASE("D3D11: G-buffer + deferred resolve shade a graph material like its forward draw (WARP, Thema 150)")
{
	// The P4 gate of docs/deferred-renderer-plan.md on a software device: the
	// SAME graph drawn (a) forward through fragment() and (b) through its
	// G-buffer tail into the renderer's three targets + typeless depth, then
	// lit by deferredResolve over a fullscreen triangle — with the D3D11
	// renderer's registers (kHlslResolve*) and depth convention (-1, 1, 0).
	// 8x8 and a TILTED triangle under an off-centre point light, so every pixel
	// has its own world position: a wrong uv→NDC sign or depth scale moves P
	// and changes the light falloff (negative control 1). Then the clustered
	// resolve against the clustered forward variant with 12 list lights, four
	// of them lit, past an 8-light window of black ones.
	using Microsoft::WRL::ComPtr;
	using B   = HE::MaterialShaderLibrary::Backend;
	using MSL = HE::MaterialShaderLibrary;
	WarpDevice11 w;
	REQUIRE_MESSAGE(createWarpDevice11(w), w.log);
	MESSAGE(w.log);
	ID3D11Device* dev = w.device.Get();
	ID3D11DeviceContext* ctx = w.ctx.Get();
	constexpr UINT kW = 8, kH = 8;

	// ── Shaders, through FXC as the renderer compiles them.
	MSL lib;
	const auto gen = HE::generateFragment(plainColourGraph());
	REQUIRE_FALSE(gen.glslGBuffer.empty());
	const uint64_t fwdHash = std::hash<std::string>{}(gen.glsl);
	const uint64_t gbHash  = std::hash<std::string>{}(gen.glslGBuffer);
	auto blobOf = [&](const MSL::Compiled& c, const char* profile, const char* what) {
		std::string err;
		REQUIRE_MESSAGE(c.ok, what, ": ", c.log);
		ComPtr<ID3DBlob> b = fxcBlob(c.source, profile, err);
		REQUIRE_MESSAGE(b.Get() != nullptr, what, ": ", err);
		return b;
	};
	ComPtr<ID3DBlob> vsB    = blobOf(lib.standardVertex(B::HLSL), "vs_5_0", "standard vertex");
	ComPtr<ID3DBlob> fwdB   = blobOf(lib.fragment(fwdHash, gen.glsl, B::HLSL), "ps_5_0", "forward fragment");
	ComPtr<ID3DBlob> fwdClB = blobOf(lib.fragmentClustered(fwdHash, gen.glsl, B::HLSL), "ps_5_0", "forward clustered fragment");
	ComPtr<ID3DBlob> gbB    = blobOf(lib.fragment(gbHash, gen.glslGBuffer, B::HLSL), "ps_5_0", "G-buffer fragment");
	ComPtr<ID3DBlob> fsB    = blobOf(lib.fullscreenVertex(B::HLSL), "vs_5_0", "fullscreen vertex");
	ComPtr<ID3DBlob> resB   = blobOf(lib.deferredResolve(B::HLSL), "ps_5_0", "deferred resolve");
	ComPtr<ID3DBlob> resClB = blobOf(lib.deferredResolveClustered(B::HLSL), "ps_5_0", "clustered deferred resolve");

	// What the resolve bytecode really binds (FXC strips what is dead): the
	// renderer binds exactly these registers.
	for (ID3DBlob* rb : { resB.Get(), resClB.Get() })
	{
		const std::vector<Binding> b = reflectBindings(rb);
		CHECK(binds(b, D3D_SIT_CBUFFER, 0));
		CHECK(binds(b, D3D_SIT_CBUFFER, MSL::kHlslResolveUboReg));
		for (UINT t : { UINT(MSL::kHlslResolveGB0Reg), UINT(MSL::kHlslResolveGB1Reg),
		                UINT(MSL::kHlslResolveGB2Reg), UINT(MSL::kHlslResolveDepthReg) })
			CHECK_MESSAGE(binds(b, D3D_SIT_TEXTURE, t), "the resolve does not read t", t);
		for (UINT s : { UINT(MSL::kHlslResolveGB0Sampler), UINT(MSL::kHlslResolveGB1Sampler),
		                UINT(MSL::kHlslResolveGB2Sampler), UINT(MSL::kHlslResolveDepthSampler) })
			CHECK_MESSAGE(binds(b, D3D_SIT_SAMPLER, s), "the resolve does not sample through s", s);
		for (const Binding& x : b)
			if (x.type == D3D_SIT_SAMPLER) CHECK_MESSAGE(x.reg <= 15u, x.name, " on s", x.reg);
	}
	for (UINT t : { 24u, 25u, 26u })
		CHECK(binds(reflectBindings(resClB.Get()), D3D_SIT_BYTEADDRESS, t));

	ComPtr<ID3D11VertexShader> vs, fsVS;
	ComPtr<ID3D11PixelShader> fwdPS, fwdClPS, gbPS, resPS, resClPS;
	REQUIRE(SUCCEEDED(dev->CreateVertexShader(vsB->GetBufferPointer(), vsB->GetBufferSize(), nullptr, &vs)));
	REQUIRE(SUCCEEDED(dev->CreateVertexShader(fsB->GetBufferPointer(), fsB->GetBufferSize(), nullptr, &fsVS)));
	REQUIRE(SUCCEEDED(dev->CreatePixelShader(fwdB->GetBufferPointer(), fwdB->GetBufferSize(), nullptr, &fwdPS)));
	REQUIRE(SUCCEEDED(dev->CreatePixelShader(fwdClB->GetBufferPointer(), fwdClB->GetBufferSize(), nullptr, &fwdClPS)));
	REQUIRE(SUCCEEDED(dev->CreatePixelShader(gbB->GetBufferPointer(), gbB->GetBufferSize(), nullptr, &gbPS)));
	REQUIRE(SUCCEEDED(dev->CreatePixelShader(resB->GetBufferPointer(), resB->GetBufferSize(), nullptr, &resPS)));
	REQUIRE(SUCCEEDED(dev->CreatePixelShader(resClB->GetBufferPointer(), resClB->GetBufferSize(), nullptr, &resClPS)));
	static const D3D11_INPUT_ELEMENT_DESC layout[] = {
		{ "TEXCOORD", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0,  0, D3D11_INPUT_PER_VERTEX_DATA, 0 },
		{ "TEXCOORD", 1, DXGI_FORMAT_R32G32B32_FLOAT, 0, 12, D3D11_INPUT_PER_VERTEX_DATA, 0 },
		{ "TEXCOORD", 2, DXGI_FORMAT_R32G32_FLOAT,    0, 24, D3D11_INPUT_PER_VERTEX_DATA, 0 },
	};
	ComPtr<ID3D11InputLayout> il;
	REQUIRE(SUCCEEDED(dev->CreateInputLayout(layout, 3, vsB->GetBufferPointer(), vsB->GetBufferSize(), &il)));
	ComPtr<ID3D11RasterizerState> rasterNoCull;
	{
		D3D11_RASTERIZER_DESC rd{};
		rd.FillMode = D3D11_FILL_SOLID; rd.CullMode = D3D11_CULL_NONE; rd.DepthClipEnable = TRUE;
		REQUIRE(SUCCEEDED(dev->CreateRasterizerState(&rd, &rasterNoCull)));
	}
	ComPtr<ID3D11DepthStencilState> depthLess;
	{
		D3D11_DEPTH_STENCIL_DESC dd{};
		dd.DepthEnable = TRUE; dd.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ALL; dd.DepthFunc = D3D11_COMPARISON_LESS;
		REQUIRE(SUCCEEDED(dev->CreateDepthStencilState(&dd, &depthLess)));
	}
	ComPtr<ID3D11SamplerState> pointClamp;
	{
		D3D11_SAMPLER_DESC sd{};
		sd.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
		sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
		sd.MaxLOD = D3D11_FLOAT32_MAX;
		REQUIRE(SUCCEEDED(dev->CreateSamplerState(&sd, &pointClamp)));
	}

	// ── Targets: two float outputs (forward / resolve), the renderer's G-buffer
	// formats, and its typeless depth with a DSV and an SRV (createDepthViews).
	auto makeRT = [&](DXGI_FORMAT fmt, ComPtr<ID3D11Texture2D>& tex, ComPtr<ID3D11RenderTargetView>& rtv,
	                  ComPtr<ID3D11ShaderResourceView>* srv) {
		D3D11_TEXTURE2D_DESC td{};
		td.Width = kW; td.Height = kH; td.MipLevels = td.ArraySize = 1;
		td.Format = fmt; td.SampleDesc.Count = 1; td.Usage = D3D11_USAGE_DEFAULT;
		td.BindFlags = D3D11_BIND_RENDER_TARGET | (srv ? D3D11_BIND_SHADER_RESOURCE : 0u);
		REQUIRE(SUCCEEDED(dev->CreateTexture2D(&td, nullptr, &tex)));
		REQUIRE(SUCCEEDED(dev->CreateRenderTargetView(tex.Get(), nullptr, &rtv)));
		if (srv) REQUIRE(SUCCEEDED(dev->CreateShaderResourceView(tex.Get(), nullptr, srv->GetAddressOf())));
	};
	ComPtr<ID3D11Texture2D> outTex, gbTex[3], staging;
	ComPtr<ID3D11RenderTargetView> outRTV, gbRTV[3];
	ComPtr<ID3D11ShaderResourceView> gbSRV[3];
	makeRT(DXGI_FORMAT_R32G32B32A32_FLOAT, outTex, outRTV, nullptr);
	makeRT(DXGI_FORMAT_R8G8B8A8_UNORM_SRGB, gbTex[0], gbRTV[0], &gbSRV[0]);
	makeRT(DXGI_FORMAT_R16G16B16A16_FLOAT,  gbTex[1], gbRTV[1], &gbSRV[1]);
	makeRT(DXGI_FORMAT_R16G16B16A16_FLOAT,  gbTex[2], gbRTV[2], &gbSRV[2]);
	{
		D3D11_TEXTURE2D_DESC td{};
		outTex->GetDesc(&td);
		td.Usage = D3D11_USAGE_STAGING; td.BindFlags = 0; td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
		REQUIRE(SUCCEEDED(dev->CreateTexture2D(&td, nullptr, &staging)));
	}
	ComPtr<ID3D11Texture2D> depthTex;
	ComPtr<ID3D11DepthStencilView> dsv;
	ComPtr<ID3D11ShaderResourceView> depthSRV;
	{
		D3D11_TEXTURE2D_DESC td{};
		td.Width = kW; td.Height = kH; td.MipLevels = td.ArraySize = 1;
		td.Format = DXGI_FORMAT_R24G8_TYPELESS; td.SampleDesc.Count = 1; td.Usage = D3D11_USAGE_DEFAULT;
		td.BindFlags = D3D11_BIND_DEPTH_STENCIL | D3D11_BIND_SHADER_RESOURCE;
		REQUIRE(SUCCEEDED(dev->CreateTexture2D(&td, nullptr, &depthTex)));
		D3D11_DEPTH_STENCIL_VIEW_DESC dvd{};
		dvd.Format = DXGI_FORMAT_D24_UNORM_S8_UINT; dvd.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2D;
		REQUIRE(SUCCEEDED(dev->CreateDepthStencilView(depthTex.Get(), &dvd, &dsv)));
		D3D11_SHADER_RESOURCE_VIEW_DESC svd{};
		svd.Format = DXGI_FORMAT_R24_UNORM_X8_TYPELESS; svd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
		svd.Texture2D.MipLevels = 1;
		REQUIRE(SUCCEEDED(dev->CreateShaderResourceView(depthTex.Get(), &svd, &depthSRV)));
	}

	// ── Geometry: one triangle over the whole 8x8 viewport, depth 0.3 → 0.7
	// across it, normal tilted off +Z. Identity mvp/model: world = clip.
	const glm::vec3 nrm = glm::normalize(glm::vec3(0.3f, -0.2f, 1.0f));
	const MatVertex11 tri[3] = {
		{ { -1.0f, -1.0f, 0.3f }, { nrm.x, nrm.y, nrm.z }, { 0.5f, 0.5f } },
		{ {  3.0f, -1.0f, 0.5f }, { nrm.x, nrm.y, nrm.z }, { 0.5f, 0.5f } },
		{ { -1.0f,  3.0f, 0.7f }, { nrm.x, nrm.y, nrm.z }, { 0.5f, 0.5f } },
	};
	ComPtr<ID3D11Buffer> vb;
	{
		D3D11_BUFFER_DESC bd{};
		bd.ByteWidth = sizeof(tri); bd.Usage = D3D11_USAGE_IMMUTABLE; bd.BindFlags = D3D11_BIND_VERTEX_BUFFER;
		D3D11_SUBRESOURCE_DATA init{ tri, 0, 0 };
		REQUIRE(SUCCEEDED(dev->CreateBuffer(&bd, &init, &vb)));
	}
	struct MatU { float mvp[16]; float model[16]; float color[4]; float flags[4]; float pbr[4]; };
	MatU u{};
	for (int i = 0; i < 4; ++i) u.mvp[i * 5] = u.model[i * 5] = 1.0f;
	u.color[0] = u.color[1] = u.color[2] = u.color[3] = 1.0f;
	u.pbr[1] = 0.5f; u.pbr[2] = 1.0f;
	ComPtr<ID3D11Buffer> uCB = makeConstantBuffer11(dev, &u, sizeof(u));

	// ── Lighting: one point light off-centre in front of the surface, a little
	// ambient, the camera in front; every image gate (GI, CSM, sky, AO) at 0.
	MSL::Lighting lit{};
	lit.ambient[0] = lit.ambient[1] = lit.ambient[2] = 0.05f;
	lit.camPos[0] = 0.2f; lit.camPos[1] = 0.1f; lit.camPos[2] = 3.0f;
	lit.giParams[0] = float(kW); lit.giParams[1] = float(kH); // the resolve's uv divides by it
	lit.lightPos[0][0] = 0.4f; lit.lightPos[0][1] = -0.3f; lit.lightPos[0][2] = 1.4f; lit.lightPos[0][3] = 1.0f;
	lit.lightDir[0][2] = -1.0f;
	lit.lightColor[0][0] = 1.0f; lit.lightColor[0][1] = 0.9f; lit.lightColor[0][2] = 0.8f; lit.lightColor[0][3] = 3.0f;
	lit.lightParams[0][0] = 4.0f;
	lit.counts[0] = 1.0f;
	ComPtr<ID3D11Buffer> litCB = makeConstantBuffer11(dev, &lit, sizeof(lit));
	MSL::ResolveUniforms ru;
	for (int i = 0; i < 4; ++i) ru.invViewProj[i * 5] = 1.0f; // inverse(identity)
	ru.depthParams[0] = -1.0f; ru.depthParams[1] = 1.0f; ru.depthParams[2] = 0.0f; ru.depthParams[3] = 0.0f;
	ComPtr<ID3D11Buffer> ruCB = makeConstantBuffer11(dev, &ru, sizeof(ru));

	D3D11_VIEWPORT vp{}; vp.Width = float(kW); vp.Height = float(kH); vp.MaxDepth = 1.0f;
	ctx->RSSetViewports(1, &vp);
	ctx->RSSetState(rasterNoCull.Get());
	const UINT stride = sizeof(MatVertex11), offset = 0;
	auto bindMesh = [&]() {
		ctx->IASetInputLayout(il.Get());
		ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
		ctx->IASetVertexBuffers(0, 1, vb.GetAddressOf(), &stride, &offset);
		ctx->VSSetShader(vs.Get(), nullptr, 0);
		ctx->VSSetConstantBuffers(1, 1, uCB.GetAddressOf());
		ctx->OMSetDepthStencilState(depthLess.Get(), 0);
	};
	auto readOut = [&]() {
		ctx->CopyResource(staging.Get(), outTex.Get());
		std::vector<float> px(kW * kH * 4, 0.0f);
		D3D11_MAPPED_SUBRESOURCE m{};
		if (SUCCEEDED(ctx->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &m)))
		{
			for (UINT y = 0; y < kH; ++y)
				std::memcpy(&px[y * kW * 4], static_cast<const uint8_t*>(m.pData) + y * m.RowPitch, kW * 16);
			ctx->Unmap(staging.Get(), 0);
		}
		return px;
	};
	const float black[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
	auto drawForward = [&](ID3D11PixelShader* ps, ID3D11Buffer* lcb) {
		ctx->ClearRenderTargetView(outRTV.Get(), black);
		ctx->ClearDepthStencilView(dsv.Get(), D3D11_CLEAR_DEPTH, 1.0f, 0);
		ID3D11RenderTargetView* rt = outRTV.Get();
		ctx->OMSetRenderTargets(1, &rt, dsv.Get());
		bindMesh();
		ctx->PSSetShader(ps, nullptr, 0);
		ctx->PSSetConstantBuffers(0, 1, &lcb);
		ctx->Draw(3, 0);
		return readOut();
	};
	// The renderer's G-buffer pass: three MRTs + depth, GL's clear values.
	auto drawGBuffer = [&]() {
		const float c1[4] = { 0.5f, 0.5f, 1.0f, 0.5f };
		ctx->ClearRenderTargetView(gbRTV[0].Get(), black);
		ctx->ClearRenderTargetView(gbRTV[1].Get(), c1);
		ctx->ClearRenderTargetView(gbRTV[2].Get(), black);
		ctx->ClearDepthStencilView(dsv.Get(), D3D11_CLEAR_DEPTH, 1.0f, 0);
		ID3D11RenderTargetView* rts[3] = { gbRTV[0].Get(), gbRTV[1].Get(), gbRTV[2].Get() };
		ctx->OMSetRenderTargets(3, rts, dsv.Get());
		bindMesh();
		ctx->PSSetShader(gbPS.Get(), nullptr, 0);
		ctx->PSSetConstantBuffers(0, 1, litCB.GetAddressOf());
		ctx->Draw(3, 0);
		ID3D11RenderTargetView* none = nullptr;
		ctx->OMSetRenderTargets(1, &none, nullptr); // depth OFF before its SRV goes on
	};
	// The renderer's resolve draw: no vertex buffer, inputs on t27..t30.
	auto drawResolve = [&](ID3D11PixelShader* ps, ID3D11Buffer* lcb, ID3D11Buffer* rcb) {
		ctx->ClearRenderTargetView(outRTV.Get(), black);
		ID3D11RenderTargetView* rt = outRTV.Get();
		ctx->OMSetRenderTargets(1, &rt, nullptr);
		ctx->IASetInputLayout(nullptr);
		ID3D11Buffer* noVB = nullptr; UINT zero = 0;
		ctx->IASetVertexBuffers(0, 1, &noVB, &zero, &zero);
		ctx->VSSetShader(fsVS.Get(), nullptr, 0);
		ctx->PSSetShader(ps, nullptr, 0);
		ctx->PSSetConstantBuffers(0, 1, &lcb);
		ctx->PSSetConstantBuffers(MSL::kHlslResolveUboReg, 1, &rcb);
		ID3D11ShaderResourceView* in[4] = { gbSRV[0].Get(), gbSRV[1].Get(), gbSRV[2].Get(), depthSRV.Get() };
		ctx->PSSetShaderResources(MSL::kHlslResolveGB0Reg, 4, in);
		ID3D11SamplerState* pc = pointClamp.Get();
		for (int s : { MSL::kHlslResolveGB0Sampler, MSL::kHlslResolveGB1Sampler,
		               MSL::kHlslResolveGB2Sampler, MSL::kHlslResolveDepthSampler })
			ctx->PSSetSamplers(UINT(s), 1, &pc);
		ctx->Draw(3, 0);
		std::vector<float> px = readOut();
		ID3D11ShaderResourceView* nulls[4] = {};
		ctx->PSSetShaderResources(MSL::kHlslResolveGB0Reg, 4, nulls);
		return px;
	};
	struct Diff { float mean = 0, max = 0, lumMin = 1e9f, lumMax = 0; };
	auto compare = [&](const std::vector<float>& a, const std::vector<float>& b) {
		Diff d;
		for (UINT i = 0; i < kW * kH; ++i)
		{
			for (int k = 0; k < 3; ++k)
			{
				const float e = std::fabs(a[i * 4 + k] - b[i * 4 + k]);
				d.mean += e; d.max = std::max(d.max, e);
			}
			const float l = a[i * 4] + a[i * 4 + 1] + a[i * 4 + 2];
			d.lumMin = std::min(d.lumMin, l); d.lumMax = std::max(d.lumMax, l);
		}
		d.mean /= float(kW * kH * 3);
		return d;
	};

	// 1. Forward vs deferred, 8-light window.
	drainInfoQueue11(w);
	const std::vector<float> fwd = drawForward(fwdPS.Get(), litCB.Get());
	drawGBuffer();
	const std::vector<float> def = drawResolve(resPS.Get(), litCB.Get(), ruCB.Get());
	const std::string why = drainInfoQueue11(w);
	const Diff d = compare(fwd, def);
	MESSAGE("forward vs deferred: mean ", d.mean, " max ", d.max, " (forward luminance ",
	        d.lumMin, "..", d.lumMax, ")", why.empty() ? "" : " — debug layer: ", why);
	// The rig is only a witness if the light really varies across it.
	REQUIRE_MESSAGE(d.lumMax - d.lumMin > 0.05f, "the point light does not vary over the 8x8 surface");
	CHECK_MESSAGE(d.mean < 1.0f / 255.0f, "deferred drifts from forward: mean ", d.mean);
	CHECK_MESSAGE(d.max  < 4.0f / 255.0f, "deferred drifts from forward: max ", d.max);

	// Negative control 1: the GL/Vulkan uv→NDC sign instead of D3D's. P moves,
	// the falloff changes — the comparison above would have caught it.
	MSL::ResolveUniforms ruFlip = ru;
	ruFlip.depthParams[0] = 1.0f;
	ComPtr<ID3D11Buffer> ruFlipCB = makeConstantBuffer11(dev, &ruFlip, sizeof(ruFlip));
	const Diff dFlip = compare(fwd, drawResolve(resPS.Get(), litCB.Get(), ruFlipCB.Get()));
	MESSAGE("negative control (wrong uv sign): mean ", dFlip.mean, " max ", dFlip.max);
	CHECK_MESSAGE(dFlip.max > 8.0f / 255.0f, "a wrong uv sign went unnoticed — the rig is blind to P");

	// Negative control 2: the G-buffer base-colour view (depthParams.w = 1)
	// shows the graph's 0.25/0.5/0.75 unlit — proof the resolve read GB0 and
	// not a stale or unbound view.
	MSL::ResolveUniforms ruView = ru;
	ruView.depthParams[3] = 1.0f;
	ComPtr<ID3D11Buffer> ruViewCB = makeConstantBuffer11(dev, &ruView, sizeof(ruView));
	const std::vector<float> view = drawResolve(resPS.Get(), litCB.Get(), ruViewCB.Get());
	CHECK_MESSAGE((std::fabs(view[0] - 0.25f) < 0.01f && std::fabs(view[1] - 0.5f) < 0.01f
	               && std::fabs(view[2] - 0.75f) < 0.01f),
	              "G-buffer base-colour view: ", view[0], ",", view[1], ",", view[2]);

	// 2. Clustered: 12 point lights in the lists, 0..7 black (they fill the
	// forward variant's window), 8..11 coloured and placed apart.
	const int kLists = 12, kBlack = 8;
	std::vector<float> lights(size_t(kLists) * 16, 0.0f);
	const float pos[4][3] = { { -0.6f, 0.5f, 1.2f }, { 0.7f, 0.6f, 1.0f }, { -0.4f, -0.7f, 1.5f }, { 0.5f, -0.5f, 0.9f } };
	const float col[4][3] = { { 1.0f, 0.2f, 0.2f }, { 0.2f, 1.0f, 0.2f }, { 0.2f, 0.3f, 1.0f }, { 1.0f, 1.0f, 0.3f } };
	for (int i = 0; i < kLists; ++i)
	{
		float* l = &lights[size_t(i) * 16];
		const float* p = i >= kBlack ? pos[i - kBlack] : pos[0];
		l[0] = p[0]; l[1] = p[1]; l[2] = p[2]; l[3] = 1.0f; // point
		l[6] = -1.0f;
		if (i >= kBlack) { l[8] = col[i - kBlack][0]; l[9] = col[i - kBlack][1]; l[10] = col[i - kBlack][2]; l[11] = 1.5f; }
		l[12] = 3.0f; // range, no atlas, no GI channel
	}
	const uint32_t grid[2] = { 0u, uint32_t(kLists) };
	std::vector<uint32_t> indices(kLists);
	for (int i = 0; i < kLists; ++i) indices[i] = uint32_t(i);
	ComPtr<ID3D11Buffer> rawBuf[3];
	ComPtr<ID3D11ShaderResourceView> rawSrv[3];
	const UINT rawBytes[3] = { UINT(lights.size() * sizeof(float)), sizeof(grid), UINT(indices.size() * sizeof(uint32_t)) };
	const void* rawData[3] = { lights.data(), grid, indices.data() };
	for (int i = 0; i < 3; ++i)
	{
		REQUIRE(HE::d3d11mat::CreateClusterRawBuffer(dev, rawBytes[i], &rawBuf[i], &rawSrv[i]));
		D3D11_MAPPED_SUBRESOURCE m{};
		REQUIRE(SUCCEEDED(ctx->Map(rawBuf[i].Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &m)));
		std::memcpy(m.pData, rawData[i], rawBytes[i]);
		ctx->Unmap(rawBuf[i].Get(), 0);
	}
	ID3D11ShaderResourceView* lists[3] = { rawSrv[0].Get(), rawSrv[1].Get(), rawSrv[2].Get() };
	HE::d3d11mat::BindClusterLists(ctx, lists);

	// Forward: the full window (eight black point lights, the renderer's
	// FillMaterialLightWindow) + the gate in heLight. Resolve: the window the
	// renderer gives it — FillMaterialDirectionalWindow over the same 12 point
	// lights, i.e. EMPTY — and the grid in HeResolve.
	MSL::Lighting fwdLit = lit;
	for (int i = 0; i < 8; ++i)
	{
		for (int k = 0; k < 4; ++k) { fwdLit.lightPos[i][k] = 0; fwdLit.lightColor[i][k] = 0; fwdLit.lightParams[i][k] = 0; }
		fwdLit.lightPos[i][0] = pos[0][0]; fwdLit.lightPos[i][1] = pos[0][1]; fwdLit.lightPos[i][2] = pos[0][2];
		fwdLit.lightPos[i][3] = 1.0f;
		fwdLit.lightParams[i][0] = 3.0f;
	}
	fwdLit.counts[0] = 8.0f;
	fwdLit.clusterParams[0] = fwdLit.clusterParams[1] = fwdLit.clusterParams[2] = 1.0f;
	fwdLit.clusterCamFwd[2] = -1.0f; fwdLit.clusterCamFwd[3] = 0.1f;
	RenderWorld rw;
	for (int i = 0; i < kLists; ++i)
	{
		LightData ld;
		ld.type = 1; // point
		ld.position = glm::vec3(lights[size_t(i) * 16], lights[size_t(i) * 16 + 1], lights[size_t(i) * 16 + 2]);
		rw.lights.push_back(ld);
	}
	MSL::Lighting resLit = fwdLit;
	HE::FillMaterialDirectionalWindow(rw, resLit);
	CHECK(resLit.counts[0] == 0.0f);
	CHECK(resLit.lightColor[0][3] == 0.0f);
	MSL::ResolveUniforms ruCl = ru;
	ruCl.clusterParams[0] = ruCl.clusterParams[1] = ruCl.clusterParams[2] = 1.0f;
	ruCl.clusterCamFwd[2] = -1.0f; ruCl.clusterCamFwd[3] = 0.1f;
	ComPtr<ID3D11Buffer> fwdLitCB = makeConstantBuffer11(dev, &fwdLit, sizeof(fwdLit));
	ComPtr<ID3D11Buffer> resLitCB = makeConstantBuffer11(dev, &resLit, sizeof(resLit));
	ComPtr<ID3D11Buffer> ruClCB   = makeConstantBuffer11(dev, &ruCl, sizeof(ruCl));

	drainInfoQueue11(w);
	const std::vector<float> fwdCl = drawForward(fwdClPS.Get(), fwdLitCB.Get());
	drawGBuffer();
	const std::vector<float> defCl = drawResolve(resClPS.Get(), resLitCB.Get(), ruClCB.Get());
	const std::string whyCl = drainInfoQueue11(w);
	const Diff dc = compare(fwdCl, defCl);
	MESSAGE("clustered forward vs clustered deferred: mean ", dc.mean, " max ", dc.max, " (luminance ",
	        dc.lumMin, "..", dc.lumMax, ")", whyCl.empty() ? "" : " — debug layer: ", whyCl);
	REQUIRE_MESSAGE(dc.lumMax > 0.2f, "the four list lights do not reach the surface");
	CHECK_MESSAGE(dc.mean < 1.0f / 255.0f, "clustered deferred drifts from clustered forward: mean ", dc.mean);
	CHECK_MESSAGE(dc.max  < 4.0f / 255.0f, "clustered deferred drifts from clustered forward: max ", dc.max);

	// Negative control 3: the 8-light resolve over the same G-buffer sees only
	// the black window — the four lit lights reach the deferred image through
	// the lists alone.
	const Diff dWin = compare(fwdCl, drawResolve(resPS.Get(), fwdLitCB.Get(), ruClCB.Get()));
	MESSAGE("negative control (8-light resolve, black window): mean ", dWin.mean);
	CHECK_MESSAGE(dWin.mean > 0.05f, "the window resolve matched the clustered image — the lists were not needed");
	// Negative control 4, why the resolve gets a trimmed window: hand the
	// clustered resolve a window holding the four LIT lights (what
	// FillMaterialLightWindow gives a scene whose first lights shine) and they
	// are counted twice — heLitP walks the window, heClusterLighting the lists.
	MSL::Lighting fullLit = fwdLit;
	for (int i = 0; i < 4; ++i)
	{
		const float* l = &lights[size_t(kBlack + i) * 16];
		for (int k = 0; k < 4; ++k)
		{
			fullLit.lightPos[i][k]    = l[k];
			fullLit.lightColor[i][k]  = l[8 + k];
			fullLit.lightParams[i][k] = l[12 + k];
		}
	}
	fullLit.counts[0] = 4.0f;
	ComPtr<ID3D11Buffer> fullLitCB = makeConstantBuffer11(dev, &fullLit, sizeof(fullLit));
	const Diff dFull = compare(fwdCl, drawResolve(resClPS.Get(), fullLitCB.Get(), ruClCB.Get()));
	MESSAGE("negative control (untrimmed window, lit lights): mean ", dFull.mean);
	CHECK_MESSAGE(dFull.mean > 0.05f, "lit window lights were not counted twice — the control is blind");
}

TEST_CASE("D3D12: G-buffer + deferred resolve shade a graph material like its forward draw (WARP, Thema 150)")
{
	// The D3D11 case above on D3D12, with what only D3D12 has: the renderer's
	// two signatures (DescribeMaterialRootSignature for the forward and G-buffer
	// draws, DescribeResolveRootSignature with its point-clamp s2/s4/s5/s6 for
	// the resolve), ONE table of 17 material slots + 4 G-buffer inputs (the two
	// ring blocks D3D12Renderer hands the resolve), the R32_TYPELESS depth with
	// a D32 DSV and an R32_FLOAT SRV, explicit barriers between the passes, and
	// the cluster lists as root SRVs 6..8. Same rig: 8x8, tilted triangle,
	// off-centre point light; then 12 list lights past a black 8-light window.
	using Microsoft::WRL::ComPtr;
	using B   = HE::MaterialShaderLibrary::Backend;
	using MSL = HE::MaterialShaderLibrary;
	namespace dm = HE::d3d12mat;
	WarpDevice w;
	REQUIRE_MESSAGE(createWarpDevice(w), w.log);
	ID3D12Device* dev = w.device.Get();
	constexpr UINT kW = 8, kH = 8;

	MSL lib;
	const auto gen = HE::generateFragment(plainColourGraph());
	REQUIRE_FALSE(gen.glslGBuffer.empty());
	const uint64_t fwdHash = std::hash<std::string>{}(gen.glsl);
	const uint64_t gbHash  = std::hash<std::string>{}(gen.glslGBuffer);
	auto blobOf = [&](const MSL::Compiled& c, const char* profile, const char* what) {
		std::string err;
		REQUIRE_MESSAGE(c.ok, what, ": ", c.log);
		ComPtr<ID3DBlob> b = fxcBlob(c.source, profile, err);
		REQUIRE_MESSAGE(b.Get() != nullptr, what, ": ", err);
		return b;
	};
	ComPtr<ID3DBlob> vsB    = blobOf(lib.standardVertex(B::HLSL), "vs_5_0", "standard vertex");
	ComPtr<ID3DBlob> fwdB   = blobOf(lib.fragment(fwdHash, gen.glsl, B::HLSL), "ps_5_0", "forward fragment");
	ComPtr<ID3DBlob> fwdClB = blobOf(lib.fragmentClustered(fwdHash, gen.glsl, B::HLSL), "ps_5_0", "forward clustered fragment");
	ComPtr<ID3DBlob> gbB    = blobOf(lib.fragment(gbHash, gen.glslGBuffer, B::HLSL), "ps_5_0", "G-buffer fragment");
	ComPtr<ID3DBlob> fsB    = blobOf(lib.fullscreenVertex(B::HLSL), "vs_5_0", "fullscreen vertex");
	ComPtr<ID3DBlob> resB   = blobOf(lib.deferredResolve(B::HLSL), "ps_5_0", "deferred resolve");
	ComPtr<ID3DBlob> resClB = blobOf(lib.deferredResolveClustered(B::HLSL), "ps_5_0", "clustered deferred resolve");

	// ── Signatures, exactly the renderer's descriptions.
	std::string err;
	dm::MaterialRootSignature mdesc;  dm::DescribeMaterialRootSignature(mdesc);
	dm::ResolveRootSignature  rdesc;  dm::DescribeResolveRootSignature(rdesc);
	ComPtr<ID3D12RootSignature> matRs, resRs;
	REQUIRE_MESSAGE(SUCCEEDED(makeRootSignature(dev, mdesc.desc, matRs, err)), err, drainInfoQueue(w));
	REQUIRE_MESSAGE(SUCCEEDED(makeRootSignature(dev, rdesc.desc, resRs, err)), err, drainInfoQueue(w));

	// ── PSOs: forward (one RGBA32F target), G-buffer (the renderer's three
	// MRT formats), resolve (no IA, no depth). All against D32.
	static const D3D12_INPUT_ELEMENT_DESC layout[] = {
		{ "TEXCOORD", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0,  0, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
		{ "TEXCOORD", 1, DXGI_FORMAT_R32G32B32_FLOAT, 0, 12, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
		{ "TEXCOORD", 2, DXGI_FORMAT_R32G32_FLOAT,    0, 24, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
	};
	const DXGI_FORMAT gbFmt[3] = { DXGI_FORMAT_R8G8B8A8_UNORM_SRGB, DXGI_FORMAT_R16G16B16A16_FLOAT,
	                               DXGI_FORMAT_R16G16B16A16_FLOAT };
	auto makePso = [&](ID3D12RootSignature* rs, ID3DBlob* vs, ID3DBlob* ps, bool mesh, UINT nRT,
	                   const DXGI_FORMAT* fmts, const char* what) {
		D3D12_GRAPHICS_PIPELINE_STATE_DESC pd{};
		pd.pRootSignature        = rs;
		pd.VS                    = { vs->GetBufferPointer(), vs->GetBufferSize() };
		pd.PS                    = { ps->GetBufferPointer(), ps->GetBufferSize() };
		if (mesh) pd.InputLayout = { layout, 3 };
		pd.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
		pd.NumRenderTargets      = nRT;
		for (UINT i = 0; i < nRT; ++i)
		{
			pd.RTVFormats[i] = fmts[i];
			pd.BlendState.RenderTarget[i].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
		}
		pd.DSVFormat             = mesh ? DXGI_FORMAT_D32_FLOAT : DXGI_FORMAT_UNKNOWN;
		pd.SampleDesc.Count      = 1;
		pd.SampleMask            = UINT_MAX;
		pd.RasterizerState.FillMode        = D3D12_FILL_MODE_SOLID;
		pd.RasterizerState.CullMode        = D3D12_CULL_MODE_NONE;
		pd.RasterizerState.DepthClipEnable = TRUE;
		pd.DepthStencilState.DepthEnable    = mesh ? TRUE : FALSE;
		pd.DepthStencilState.DepthWriteMask = mesh ? D3D12_DEPTH_WRITE_MASK_ALL : D3D12_DEPTH_WRITE_MASK_ZERO;
		pd.DepthStencilState.DepthFunc      = D3D12_COMPARISON_FUNC_LESS;
		ComPtr<ID3D12PipelineState> pso;
		const HRESULT hr = dev->CreateGraphicsPipelineState(&pd, IID_PPV_ARGS(&pso));
		REQUIRE_MESSAGE(SUCCEEDED(hr), what, ": hr=", hr, " ", drainInfoQueue(w));
		return pso;
	};
	const DXGI_FORMAT outFmt = DXGI_FORMAT_R32G32B32A32_FLOAT;
	ComPtr<ID3D12PipelineState> fwdPso   = makePso(matRs.Get(), vsB.Get(), fwdB.Get(),   true, 1, &outFmt, "forward PSO");
	ComPtr<ID3D12PipelineState> fwdClPso = makePso(matRs.Get(), vsB.Get(), fwdClB.Get(), true, 1, &outFmt, "clustered forward PSO");
	ComPtr<ID3D12PipelineState> gbPso    = makePso(matRs.Get(), vsB.Get(), gbB.Get(),    true, 3, gbFmt,   "G-buffer PSO");
	ComPtr<ID3D12PipelineState> resPso   = makePso(resRs.Get(), fsB.Get(), resB.Get(),   false, 1, &outFmt, "resolve PSO");
	ComPtr<ID3D12PipelineState> resClPso = makePso(resRs.Get(), fsB.Get(), resClB.Get(), false, 1, &outFmt, "clustered resolve PSO");
	drainInfoQueue(w); // the G-buffer PSO's "slot 3 discarded" note is expected (oGB3)

	// ── Resources.
	D3D12_HEAP_PROPERTIES defHeap{}; defHeap.Type = D3D12_HEAP_TYPE_DEFAULT;
	D3D12_HEAP_PROPERTIES upHeap{};  upHeap.Type  = D3D12_HEAP_TYPE_UPLOAD;
	D3D12_HEAP_PROPERTIES rbHeap{};  rbHeap.Type  = D3D12_HEAP_TYPE_READBACK;
	auto makeTex = [&](DXGI_FORMAT fmt, D3D12_RESOURCE_FLAGS flags, D3D12_RESOURCE_STATES state,
	                   const D3D12_CLEAR_VALUE* cv) {
		D3D12_RESOURCE_DESC td{};
		td.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
		td.Width = kW; td.Height = kH; td.DepthOrArraySize = 1; td.MipLevels = 1;
		td.Format = fmt; td.SampleDesc.Count = 1; td.Flags = flags;
		ComPtr<ID3D12Resource> r;
		REQUIRE(SUCCEEDED(dev->CreateCommittedResource(&defHeap, D3D12_HEAP_FLAG_NONE, &td, state, cv, IID_PPV_ARGS(&r))));
		return r;
	};
	auto makeBuf = [&](const D3D12_HEAP_PROPERTIES& hp, UINT64 size, D3D12_RESOURCE_STATES state) {
		D3D12_RESOURCE_DESC bd{};
		bd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
		bd.Width = size; bd.Height = 1; bd.DepthOrArraySize = 1; bd.MipLevels = 1;
		bd.SampleDesc.Count = 1; bd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
		ComPtr<ID3D12Resource> r;
		REQUIRE(SUCCEEDED(dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &bd, state, nullptr, IID_PPV_ARGS(&r))));
		return r;
	};
	// Optimised clear values = the clears below (the renderer's rule), so the
	// debug layer's verdict is about the passes, not about clear speed.
	auto clearOf = [](DXGI_FORMAT f, float r, float g, float b, float a) {
		D3D12_CLEAR_VALUE cv{}; cv.Format = f;
		cv.Color[0] = r; cv.Color[1] = g; cv.Color[2] = b; cv.Color[3] = a;
		return cv;
	};
	const D3D12_CLEAR_VALUE outCv = clearOf(outFmt, 0, 0, 0, 0);
	ComPtr<ID3D12Resource> outTex = makeTex(outFmt, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET,
	                                        D3D12_RESOURCE_STATE_RENDER_TARGET, &outCv);
	ComPtr<ID3D12Resource> gbTex[3];
	for (int i = 0; i < 3; ++i)
	{
		const D3D12_CLEAR_VALUE cv = i == 1 ? clearOf(gbFmt[i], 0.5f, 0.5f, 1.0f, 0.5f) : clearOf(gbFmt[i], 0, 0, 0, 0);
		gbTex[i] = makeTex(gbFmt[i], D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET, D3D12_RESOURCE_STATE_RENDER_TARGET, &cv);
	}
	ComPtr<ID3D12Resource> depthTex;
	{
		D3D12_CLEAR_VALUE dcv{}; dcv.Format = DXGI_FORMAT_D32_FLOAT; dcv.DepthStencil.Depth = 1.0f;
		depthTex = makeTex(DXGI_FORMAT_R32_TYPELESS, D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL,
		                   D3D12_RESOURCE_STATE_DEPTH_WRITE, &dcv);
	}
	const UINT readRow = (kW * 16u + D3D12_TEXTURE_DATA_PITCH_ALIGNMENT - 1) & ~(D3D12_TEXTURE_DATA_PITCH_ALIGNMENT - 1);
	ComPtr<ID3D12Resource> readback = makeBuf(rbHeap, UINT64(readRow) * kH, D3D12_RESOURCE_STATE_COPY_DEST);

	// Descriptors: 4 RTVs (out + G-buffer), 1 DSV, and the resolve's table —
	// 17 material slots (null views of the declared dimension, the template's
	// rule) + GB0..2 + depth. The forward/G-buffer draws use its first 17.
	ComPtr<ID3D12DescriptorHeap> rtvHeap, dsvHeap, srvHeap;
	{
		D3D12_DESCRIPTOR_HEAP_DESC hd{};
		hd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV; hd.NumDescriptors = 4;
		REQUIRE(SUCCEEDED(dev->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&rtvHeap))));
		hd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_DSV; hd.NumDescriptors = 1;
		REQUIRE(SUCCEEDED(dev->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&dsvHeap))));
		hd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV; hd.NumDescriptors = dm::kResolveSrvCount;
		hd.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
		REQUIRE(SUCCEEDED(dev->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&srvHeap))));
	}
	const UINT rtvInc = dev->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
	const UINT srvInc = dev->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
	auto rtvAt = [&](UINT i) { D3D12_CPU_DESCRIPTOR_HANDLE h = rtvHeap->GetCPUDescriptorHandleForHeapStart(); h.ptr += SIZE_T(i) * rtvInc; return h; };
	auto srvAt = [&](UINT i) { D3D12_CPU_DESCRIPTOR_HANDLE h = srvHeap->GetCPUDescriptorHandleForHeapStart(); h.ptr += SIZE_T(i) * srvInc; return h; };
	dev->CreateRenderTargetView(outTex.Get(), nullptr, rtvAt(0));
	for (UINT i = 0; i < 3; ++i) dev->CreateRenderTargetView(gbTex[i].Get(), nullptr, rtvAt(1 + i));
	const D3D12_CPU_DESCRIPTOR_HANDLE dsv = dsvHeap->GetCPUDescriptorHandleForHeapStart();
	{
		D3D12_DEPTH_STENCIL_VIEW_DESC dvd{};
		dvd.Format = DXGI_FORMAT_D32_FLOAT; dvd.ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2D;
		dev->CreateDepthStencilView(depthTex.Get(), &dvd, dsv);
	}
	for (UINT slot = 0; slot < dm::kSrvPerDraw; ++slot)
	{
		D3D12_SHADER_RESOURCE_VIEW_DESC nv{};
		nv.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
		nv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
		if (slot == dm::kSlotCsm || slot == dm::kSlotLocalShadow)
		{
			nv.Format = DXGI_FORMAT_R32_FLOAT;
			nv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2DARRAY;
			nv.Texture2DArray.MipLevels = 1; nv.Texture2DArray.ArraySize = 1;
		}
		else if (slot == dm::kSlotSkyEnv)
		{
			nv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURECUBE;
			nv.TextureCube.MipLevels = 1;
		}
		else
		{
			nv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
			nv.Texture2D.MipLevels = 1;
		}
		dev->CreateShaderResourceView(nullptr, &nv, srvAt(slot));
	}
	auto srv2D = [&](ID3D12Resource* r, DXGI_FORMAT fmt, UINT slot) {
		D3D12_SHADER_RESOURCE_VIEW_DESC sv{};
		sv.Format = fmt; sv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
		sv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
		sv.Texture2D.MipLevels = 1;
		dev->CreateShaderResourceView(r, &sv, srvAt(slot));
	};
	for (UINT i = 0; i < 3; ++i) srv2D(gbTex[i].Get(), gbFmt[i], dm::kResolveSlotGB0 + i);
	srv2D(depthTex.Get(), DXGI_FORMAT_R32_FLOAT, dm::kResolveSlotDepth);

	// ── Geometry + constants (the D3D11 case's numbers) in one upload buffer,
	// every block at a 256-B offset.
	const glm::vec3 nrm = glm::normalize(glm::vec3(0.3f, -0.2f, 1.0f));
	const MatVertex11 tri[3] = {
		{ { -1.0f, -1.0f, 0.3f }, { nrm.x, nrm.y, nrm.z }, { 0.5f, 0.5f } },
		{ {  3.0f, -1.0f, 0.5f }, { nrm.x, nrm.y, nrm.z }, { 0.5f, 0.5f } },
		{ { -1.0f,  3.0f, 0.7f }, { nrm.x, nrm.y, nrm.z }, { 0.5f, 0.5f } },
	};
	constexpr UINT64 kUpBytes = 64 * 1024;
	ComPtr<ID3D12Resource> up = makeBuf(upHeap, kUpBytes, D3D12_RESOURCE_STATE_GENERIC_READ);
	uint8_t* upPtr = nullptr;
	{
		const D3D12_RANGE noRead{ 0, 0 };
		REQUIRE(SUCCEEDED(up->Map(0, &noRead, reinterpret_cast<void**>(&upPtr))));
	}
	UINT64 upCursor = 0;
	auto push = [&](const void* data, size_t bytes) {
		const UINT64 off = upCursor;
		REQUIRE(off + bytes <= kUpBytes);
		std::memcpy(upPtr + off, data, bytes);
		upCursor = (off + bytes + 255) & ~UINT64(255);
		return up->GetGPUVirtualAddress() + off;
	};
	const D3D12_GPU_VIRTUAL_ADDRESS vbVA = push(tri, sizeof(tri));
	const D3D12_VERTEX_BUFFER_VIEW vbv{ vbVA, sizeof(tri), sizeof(MatVertex11) };
	struct MatU { float mvp[16]; float model[16]; float color[4]; float flags[4]; float pbr[4]; };
	MatU u{};
	for (int i = 0; i < 4; ++i) u.mvp[i * 5] = u.model[i * 5] = 1.0f;
	u.color[0] = u.color[1] = u.color[2] = u.color[3] = 1.0f;
	u.pbr[1] = 0.5f; u.pbr[2] = 1.0f;
	const D3D12_GPU_VIRTUAL_ADDRESS uVA = push(&u, sizeof(u));
	const float params[64] = {};
	const D3D12_GPU_VIRTUAL_ADDRESS parVA = push(params, sizeof(params));

	MSL::Lighting lit{};
	lit.ambient[0] = lit.ambient[1] = lit.ambient[2] = 0.05f;
	lit.camPos[0] = 0.2f; lit.camPos[1] = 0.1f; lit.camPos[2] = 3.0f;
	lit.giParams[0] = float(kW); lit.giParams[1] = float(kH);
	lit.lightPos[0][0] = 0.4f; lit.lightPos[0][1] = -0.3f; lit.lightPos[0][2] = 1.4f; lit.lightPos[0][3] = 1.0f;
	lit.lightDir[0][2] = -1.0f;
	lit.lightColor[0][0] = 1.0f; lit.lightColor[0][1] = 0.9f; lit.lightColor[0][2] = 0.8f; lit.lightColor[0][3] = 3.0f;
	lit.lightParams[0][0] = 4.0f;
	lit.counts[0] = 1.0f;
	const D3D12_GPU_VIRTUAL_ADDRESS litVA = push(&lit, sizeof(lit));
	MSL::ResolveUniforms ru;
	for (int i = 0; i < 4; ++i) ru.invViewProj[i * 5] = 1.0f;
	ru.depthParams[0] = -1.0f; ru.depthParams[1] = 1.0f; ru.depthParams[2] = 0.0f; ru.depthParams[3] = 0.0f;
	const D3D12_GPU_VIRTUAL_ADDRESS ruVA = push(&ru, sizeof(ru));
	MSL::ResolveUniforms ruFlip = ru;  ruFlip.depthParams[0] = 1.0f;
	const D3D12_GPU_VIRTUAL_ADDRESS ruFlipVA = push(&ruFlip, sizeof(ruFlip));
	MSL::ResolveUniforms ruView = ru;  ruView.depthParams[3] = 1.0f;
	const D3D12_GPU_VIRTUAL_ADDRESS ruViewVA = push(&ruView, sizeof(ruView));

	// Cluster lists (root SRVs t24..t26), the D3D11 case's twelve lights.
	const int kLists = 12, kBlack = 8;
	std::vector<float> lights(size_t(kLists) * 16, 0.0f);
	const float pos[4][3] = { { -0.6f, 0.5f, 1.2f }, { 0.7f, 0.6f, 1.0f }, { -0.4f, -0.7f, 1.5f }, { 0.5f, -0.5f, 0.9f } };
	const float col[4][3] = { { 1.0f, 0.2f, 0.2f }, { 0.2f, 1.0f, 0.2f }, { 0.2f, 0.3f, 1.0f }, { 1.0f, 1.0f, 0.3f } };
	for (int i = 0; i < kLists; ++i)
	{
		float* l = &lights[size_t(i) * 16];
		const float* p = i >= kBlack ? pos[i - kBlack] : pos[0];
		l[0] = p[0]; l[1] = p[1]; l[2] = p[2]; l[3] = 1.0f;
		l[6] = -1.0f;
		if (i >= kBlack) { l[8] = col[i - kBlack][0]; l[9] = col[i - kBlack][1]; l[10] = col[i - kBlack][2]; l[11] = 1.5f; }
		l[12] = 3.0f;
	}
	const uint32_t grid[2] = { 0u, uint32_t(kLists) };
	std::vector<uint32_t> indices(kLists);
	for (int i = 0; i < kLists; ++i) indices[i] = uint32_t(i);
	const D3D12_GPU_VIRTUAL_ADDRESS listVA[3] = { push(lights.data(), lights.size() * sizeof(float)),
	                                              push(grid, sizeof(grid)),
	                                              push(indices.data(), indices.size() * sizeof(uint32_t)) };
	MSL::Lighting fwdLit = lit;
	for (int i = 0; i < 8; ++i)
	{
		for (int k = 0; k < 4; ++k) { fwdLit.lightPos[i][k] = 0; fwdLit.lightColor[i][k] = 0; fwdLit.lightParams[i][k] = 0; }
		fwdLit.lightPos[i][0] = pos[0][0]; fwdLit.lightPos[i][1] = pos[0][1]; fwdLit.lightPos[i][2] = pos[0][2];
		fwdLit.lightPos[i][3] = 1.0f;
		fwdLit.lightParams[i][0] = 3.0f;
	}
	fwdLit.counts[0] = 8.0f;
	fwdLit.clusterParams[0] = fwdLit.clusterParams[1] = fwdLit.clusterParams[2] = 1.0f;
	fwdLit.clusterCamFwd[2] = -1.0f; fwdLit.clusterCamFwd[3] = 0.1f;
	RenderWorld rw;
	for (int i = 0; i < kLists; ++i)
	{
		LightData ld;
		ld.type = 1;
		ld.position = glm::vec3(lights[size_t(i) * 16], lights[size_t(i) * 16 + 1], lights[size_t(i) * 16 + 2]);
		rw.lights.push_back(ld);
	}
	MSL::Lighting resLit = fwdLit;
	HE::FillMaterialDirectionalWindow(rw, resLit);
	MSL::ResolveUniforms ruCl = ru;
	ruCl.clusterParams[0] = ruCl.clusterParams[1] = ruCl.clusterParams[2] = 1.0f;
	ruCl.clusterCamFwd[2] = -1.0f; ruCl.clusterCamFwd[3] = 0.1f;
	const D3D12_GPU_VIRTUAL_ADDRESS fwdLitVA = push(&fwdLit, sizeof(fwdLit));
	const D3D12_GPU_VIRTUAL_ADDRESS resLitVA = push(&resLit, sizeof(resLit));
	const D3D12_GPU_VIRTUAL_ADDRESS ruClVA   = push(&ruCl, sizeof(ruCl));

	// ── One command list per image, run to completion.
	ComPtr<ID3D12CommandQueue> queue;
	ComPtr<ID3D12CommandAllocator> alloc;
	ComPtr<ID3D12GraphicsCommandList> cl;
	ComPtr<ID3D12Fence> fence;
	UINT64 fenceVal = 0;
	{
		D3D12_COMMAND_QUEUE_DESC qd{}; qd.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
		REQUIRE(SUCCEEDED(dev->CreateCommandQueue(&qd, IID_PPV_ARGS(&queue))));
		REQUIRE(SUCCEEDED(dev->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&alloc))));
		REQUIRE(SUCCEEDED(dev->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, alloc.Get(), nullptr,
		                                         IID_PPV_ARGS(&cl))));
		REQUIRE(SUCCEEDED(cl->Close()));
		REQUIRE(SUCCEEDED(dev->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence))));
	}
	auto barrier = [&](ID3D12Resource* r, D3D12_RESOURCE_STATES a, D3D12_RESOURCE_STATES b) {
		D3D12_RESOURCE_BARRIER rb{};
		rb.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
		rb.Transition.pResource = r; rb.Transition.StateBefore = a; rb.Transition.StateAfter = b;
		rb.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
		cl->ResourceBarrier(1, &rb);
	};
	const D3D12_VIEWPORT vp{ 0.0f, 0.0f, float(kW), float(kH), 0.0f, 1.0f };
	const D3D12_RECT scissor{ 0, 0, LONG(kW), LONG(kH) };
	const float black[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
	std::string debugLog;
	auto run = [&](auto&& record) {
		REQUIRE(SUCCEEDED(alloc->Reset()));
		REQUIRE(SUCCEEDED(cl->Reset(alloc.Get(), nullptr)));
		cl->RSSetViewports(1, &vp);
		cl->RSSetScissorRects(1, &scissor);
		ID3D12DescriptorHeap* heaps[] = { srvHeap.Get() };
		cl->SetDescriptorHeaps(1, heaps);
		record();
		// out → readback
		barrier(outTex.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_COPY_SOURCE);
		D3D12_TEXTURE_COPY_LOCATION src{}, dst{};
		src.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX; src.pResource = outTex.Get();
		dst.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;  dst.pResource = readback.Get();
		dst.PlacedFootprint.Footprint = { outFmt, kW, kH, 1, readRow };
		cl->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
		barrier(outTex.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET);
		REQUIRE(SUCCEEDED(cl->Close()));
		ID3D12CommandList* lists[] = { cl.Get() };
		queue->ExecuteCommandLists(1, lists);
		REQUIRE(SUCCEEDED(queue->Signal(fence.Get(), ++fenceVal)));
		if (fence->GetCompletedValue() < fenceVal)
		{
			HANDLE ev = CreateEventW(nullptr, FALSE, FALSE, nullptr);
			REQUIRE(ev != nullptr);
			REQUIRE(SUCCEEDED(fence->SetEventOnCompletion(fenceVal, ev)));
			WaitForSingleObject(ev, INFINITE);
			CloseHandle(ev);
		}
		debugLog += drainInfoQueue(w);
		REQUIRE_MESSAGE(SUCCEEDED(dev->GetDeviceRemovedReason()), "device removed: ", debugLog);
		std::vector<float> px(size_t(kW) * kH * 4, 0.0f);
		uint8_t* mapped = nullptr;
		const D3D12_RANGE readAll{ 0, SIZE_T(readRow) * kH };
		REQUIRE(SUCCEEDED(readback->Map(0, &readAll, reinterpret_cast<void**>(&mapped))));
		for (UINT y = 0; y < kH; ++y)
			std::memcpy(&px[size_t(y) * kW * 4], mapped + size_t(y) * readRow, kW * 16);
		const D3D12_RANGE noWrite{ 0, 0 };
		readback->Unmap(0, &noWrite);
		return px;
	};
	// The material draw's root arguments (D3D12Renderer's drawMatInstance).
	auto bindMaterial = [&](ID3D12PipelineState* pso, D3D12_GPU_VIRTUAL_ADDRESS light) {
		cl->SetGraphicsRootSignature(matRs.Get());
		cl->SetPipelineState(pso);
		cl->SetGraphicsRootConstantBufferView(dm::kRootLightCB,   light);
		cl->SetGraphicsRootConstantBufferView(dm::kRootObjectCB,  uVA);
		cl->SetGraphicsRootConstantBufferView(dm::kRootParamsCB,  parVA);
		cl->SetGraphicsRootConstantBufferView(dm::kRootLightCBVS, light);
		cl->SetGraphicsRootConstantBufferView(dm::kRootParamsCBVS, parVA);
		cl->SetGraphicsRootDescriptorTable(dm::kRootSrvTable, srvHeap->GetGPUDescriptorHandleForHeapStart());
		cl->SetGraphicsRootShaderResourceView(dm::kRootClusterLights, listVA[0]);
		cl->SetGraphicsRootShaderResourceView(dm::kRootClusterGrid,   listVA[1]);
		cl->SetGraphicsRootShaderResourceView(dm::kRootClusterIdx,    listVA[2]);
		cl->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
		cl->IASetVertexBuffers(0, 1, &vbv);
	};
	auto forward = [&](ID3D12PipelineState* pso, D3D12_GPU_VIRTUAL_ADDRESS light) {
		return run([&] {
			const D3D12_CPU_DESCRIPTOR_HANDLE rt = rtvAt(0);
			cl->ClearRenderTargetView(rt, black, 0, nullptr);
			cl->ClearDepthStencilView(dsv, D3D12_CLEAR_FLAG_DEPTH, 1.0f, 0, 0, nullptr);
			cl->OMSetRenderTargets(1, &rt, FALSE, &dsv);
			bindMaterial(pso, light);
			cl->DrawInstanced(3, 1, 0, 0);
		});
	};
	// G-buffer pass + resolve in ONE list, with the renderer's barrier order:
	// DSV off the OM, depth DEPTH_WRITE → PSR and G-buffer RT → PSR, draw,
	// and back. The G-buffer clears are GL's.
	auto deferred = [&](ID3D12PipelineState* rpso, D3D12_GPU_VIRTUAL_ADDRESS rLight, D3D12_GPU_VIRTUAL_ADDRESS rUbo) {
		return run([&] {
			const D3D12_CPU_DESCRIPTOR_HANDLE gbRtv[3] = { rtvAt(1), rtvAt(2), rtvAt(3) };
			const float c1[4] = { 0.5f, 0.5f, 1.0f, 0.5f };
			cl->ClearRenderTargetView(gbRtv[0], black, 0, nullptr);
			cl->ClearRenderTargetView(gbRtv[1], c1, 0, nullptr);
			cl->ClearRenderTargetView(gbRtv[2], black, 0, nullptr);
			cl->ClearDepthStencilView(dsv, D3D12_CLEAR_FLAG_DEPTH, 1.0f, 0, 0, nullptr);
			cl->OMSetRenderTargets(3, gbRtv, FALSE, &dsv);
			bindMaterial(gbPso.Get(), litVA);
			cl->DrawInstanced(3, 1, 0, 0);

			const D3D12_CPU_DESCRIPTOR_HANDLE rt = rtvAt(0);
			cl->ClearRenderTargetView(rt, black, 0, nullptr);
			cl->OMSetRenderTargets(1, &rt, FALSE, nullptr);
			barrier(depthTex.Get(), D3D12_RESOURCE_STATE_DEPTH_WRITE, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
			for (auto& g : gbTex)
				barrier(g.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
			cl->SetGraphicsRootSignature(resRs.Get());
			cl->SetPipelineState(rpso);
			cl->SetGraphicsRootConstantBufferView(dm::kRootLightCB,  rLight);
			cl->SetGraphicsRootConstantBufferView(dm::kRootResolveCB, rUbo);
			cl->SetGraphicsRootDescriptorTable(dm::kRootSrvTable, srvHeap->GetGPUDescriptorHandleForHeapStart());
			cl->SetGraphicsRootShaderResourceView(dm::kRootClusterLights, listVA[0]);
			cl->SetGraphicsRootShaderResourceView(dm::kRootClusterGrid,   listVA[1]);
			cl->SetGraphicsRootShaderResourceView(dm::kRootClusterIdx,    listVA[2]);
			cl->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
			cl->DrawInstanced(3, 1, 0, 0);
			barrier(depthTex.Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_DEPTH_WRITE);
			for (auto& g : gbTex)
				barrier(g.Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET);
		});
	};
	struct Diff { float mean = 0, max = 0, lumMin = 1e9f, lumMax = 0; };
	auto compare = [&](const std::vector<float>& a, const std::vector<float>& b) {
		Diff d;
		for (UINT i = 0; i < kW * kH; ++i)
		{
			for (int k = 0; k < 3; ++k)
			{
				const float e = std::fabs(a[i * 4 + k] - b[i * 4 + k]);
				d.mean += e; d.max = std::max(d.max, e);
			}
			const float l = a[i * 4] + a[i * 4 + 1] + a[i * 4 + 2];
			d.lumMin = std::min(d.lumMin, l); d.lumMax = std::max(d.lumMax, l);
		}
		d.mean /= float(kW * kH * 3);
		return d;
	};

	// 1. Forward vs deferred, 8-light window.
	drainInfoQueue(w);
	const std::vector<float> fwd = forward(fwdPso.Get(), litVA);
	const std::vector<float> def = deferred(resPso.Get(), litVA, ruVA);
	const Diff d = compare(fwd, def);
	MESSAGE("D3D12 forward vs deferred: mean ", d.mean, " max ", d.max, " (forward luminance ",
	        d.lumMin, "..", d.lumMax, ")", std::string(debugLog.empty() ? "" : " — debug layer: "), debugLog);
	REQUIRE_MESSAGE(d.lumMax - d.lumMin > 0.05f, "the point light does not vary over the 8x8 surface");
	CHECK_MESSAGE(d.mean < 1.0f / 255.0f, "deferred drifts from forward: mean ", d.mean);
	CHECK_MESSAGE(d.max  < 4.0f / 255.0f, "deferred drifts from forward: max ", d.max);

	// Negative control 1: GL/Vulkan's uv sign instead of D3D's — P moves.
	const Diff dFlip = compare(fwd, deferred(resPso.Get(), litVA, ruFlipVA));
	MESSAGE("negative control (wrong uv sign): mean ", dFlip.mean, " max ", dFlip.max);
	CHECK_MESSAGE(dFlip.max > 8.0f / 255.0f, "a wrong uv sign went unnoticed — the rig is blind to P");

	// Negative control 2: the base-colour view shows the graph's 0.25/0.5/0.75
	// unlit — the resolve read GB0 through the table's slot 17, not a null view.
	const std::vector<float> view = deferred(resPso.Get(), litVA, ruViewVA);
	CHECK_MESSAGE((std::fabs(view[0] - 0.25f) < 0.01f && std::fabs(view[1] - 0.5f) < 0.01f
	               && std::fabs(view[2] - 0.75f) < 0.01f),
	              "G-buffer base-colour view: ", view[0], ",", view[1], ",", view[2]);

	// 2. Clustered: forward with the full (black) window + gate, resolve with
	// the trimmed window and the grid in HeResolve; lists as root SRVs.
	debugLog.clear();
	const std::vector<float> fwdCl = forward(fwdClPso.Get(), fwdLitVA);
	const std::vector<float> defCl = deferred(resClPso.Get(), resLitVA, ruClVA);
	const Diff dc = compare(fwdCl, defCl);
	MESSAGE("D3D12 clustered forward vs clustered deferred: mean ", dc.mean, " max ", dc.max, " (luminance ",
	        dc.lumMin, "..", dc.lumMax, ")", std::string(debugLog.empty() ? "" : " — debug layer: "), debugLog);
	REQUIRE_MESSAGE(dc.lumMax > 0.2f, "the four list lights do not reach the surface");
	CHECK_MESSAGE(dc.mean < 1.0f / 255.0f, "clustered deferred drifts from clustered forward: mean ", dc.mean);
	CHECK_MESSAGE(dc.max  < 4.0f / 255.0f, "clustered deferred drifts from clustered forward: max ", dc.max);

	// Negative control 3: the 8-light resolve over the same G-buffer sees only
	// the black window — the lit lights arrive through the root SRVs alone.
	const Diff dWin = compare(fwdCl, deferred(resPso.Get(), fwdLitVA, ruClVA));
	MESSAGE("negative control (8-light resolve, black window): mean ", dWin.mean);
	CHECK_MESSAGE(dWin.mean > 0.05f, "the window resolve matched the clustered image — the lists were not needed");
	up->Unmap(0, nullptr);
}
#endif // _WIN32
#endif // HE_TESTS_HAVE_SHADERC

#if defined(HE_TESTS_HAVE_SHADERC)
TEST_CASE("Wind Sway's vertex body cross-compiles for Metal and GL")
{
	// The HLSL/SPIR-V side runs through allNodeShaderCases; these are the two
	// backends a Mac can actually draw with. Metal pins HeLighting to vertex
	// buffer 2, so the wind channels must survive the pinned compile.
	MaterialGraph g = MaterialGraph::makeDefault();
	int out = 0;
	for (auto& n : g.nodes) if (n.type == MatNodeType::Output) out = n.id;
	const int sway = g.addNode(MatNodeType::WindSway);
	REQUIRE(g.connect(sway, 0, out, HE::kMatOutputWPOPin));
	const HE::MatShaderGen gen = HE::generateFragment(g);
	REQUIRE_FALSE(gen.vertexBody.empty());

	using B = HE::MaterialShaderLibrary::Backend;
	HE::MaterialShaderLibrary lib;
	const uint64_t vh = std::hash<std::string>{}(gen.vertexBody);
	for (B b : { B::Metal, B::GLSL410, B::GLSLES300 })
	{
		const auto& cv = lib.customVertex(vh, gen.vertexBody, b);
		CHECK_MESSAGE(cv.ok, "Wind Sway vertex failed for backend ", (int)b, ": ", cv.log);
		CHECK_FALSE(cv.source.empty());
	}
}

TEST_CASE("GL links a WPO material: HeLighting is the same block in both stages")
{
	// OpenGL links vertex + fragment into ONE program, and a uniform block of
	// the same name must be declared identically in both. The WPO vertex used
	// to declare a four-vec4 prefix of HeLighting; every WPO graph that read
	// Time (and every Wind Sway) then failed at link time on GL with
	// "Uniform type mismatch '<uniform HeLighting>'" — seen in a headless GL
	// dump, invisible to every compile-only test. This compares the block the
	// two cross-compiled GLSL stages actually carry.
	MaterialGraph g = MaterialGraph::makeDefault(); // lit → the fragment reads heLight
	int out = 0;
	for (auto& n : g.nodes) if (n.type == MatNodeType::Output) out = n.id;
	const int sway = g.addNode(MatNodeType::WindSway);
	REQUIRE(g.connect(sway, 0, out, HE::kMatOutputWPOPin));
	const HE::MatShaderGen gen = HE::generateFragment(g);
	REQUIRE_FALSE(gen.vertexBody.empty());

	// GLSL ES spells the fragment's members `highp vec4`; the vertex stage
	// defaults to highp and leaves it out. Same precision, so drop the word.
	auto block = [](const std::string& src) -> std::string {
		const size_t b = src.find("uniform HeLighting");
		if (b == std::string::npos) return {};
		const size_t e = src.find("heLight;", b);
		if (e == std::string::npos) return {};
		std::string s = src.substr(b, e - b);
		for (size_t p; (p = s.find("highp ")) != std::string::npos; ) s.erase(p, 6);
		return s;
	};
	using B = HE::MaterialShaderLibrary::Backend;
	HE::MaterialShaderLibrary lib;
	for (B b : { B::GLSL410, B::GLSLES300 })
	{
		const auto& fs = lib.fragment(std::hash<std::string>{}(gen.glsl), gen.glsl, b);
		const auto& vs = lib.customVertex(std::hash<std::string>{}(gen.vertexBody), gen.vertexBody, b);
		REQUIRE_MESSAGE(fs.ok, fs.log);
		REQUIRE_MESSAGE(vs.ok, vs.log);
		const std::string fb = block(fs.source), vb = block(vs.source);
		REQUIRE_FALSE(fb.empty());
		REQUIRE_FALSE(vb.empty());
		CHECK_MESSAGE(vb == fb, "backend ", (int)b, "\nvertex:\n", vb, "\nfragment:\n", fb);
		// The wind lives in the prefix both stages share.
		CHECK(vb.find("vec4 camPos;") != std::string::npos);
		CHECK(vb.find("mat4 localShadowVP[16];") != std::string::npos); // the whole block, not a prefix
	}
}
#endif // HE_TESTS_HAVE_SHADERC

// ═══ Codegen stack depth (Thema 158, Schritt 7) ══════════════════════════════
// emitNode recurses once per graph level (emitNode -> inputExpr -> emitNode).
// With the whole node switch in one function MSVC reserved one frame for every
// case's temporaries: ~26 KB per level in Release, ~43 KB in Debug. The auto
// landscape graph needed 0.84-0.96 MB of stack and crashed the editor's 1 MB
// main thread at random on Windows (0xC00000FD, every backend). Split into
// per-family functions it is ~1.4 KB per level (Release). The codegen runs here
// on threads with a SMALL stack, so a regression overflows instead of passing
// by the luck of a shallow caller: the auto views on 512 KB (old: 0.84 MB and
// up) and a 256-deep chain on 4 MB (old: 6.8 MB; new: 0.4 MB, Debug ~2 MB).
#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <pthread.h>
#endif
#include <functional>

namespace
{
struct StackJob { std::function<void()> fn; };

#if defined(_WIN32)
DWORD WINAPI stackJobMain(LPVOID p) { static_cast<StackJob*>(p)->fn(); return 0; }
bool runOnSmallStack(size_t bytes, std::function<void()> fn)
{
	StackJob job{ std::move(fn) };
	const HANDLE t = ::CreateThread(nullptr, bytes, stackJobMain, &job, STACK_SIZE_PARAM_IS_A_RESERVATION, nullptr);
	if (!t) return false;
	::WaitForSingleObject(t, INFINITE);
	::CloseHandle(t);
	return true;
}
#else
void* stackJobMain(void* p) { static_cast<StackJob*>(p)->fn(); return nullptr; }
bool runOnSmallStack(size_t bytes, std::function<void()> fn)
{
	StackJob job{ std::move(fn) };
	pthread_attr_t a;
	pthread_attr_init(&a);
	pthread_attr_setstacksize(&a, bytes);
	pthread_t t;
	const bool ok = pthread_create(&t, &a, stackJobMain, &job) == 0;
	pthread_attr_destroy(&a);
	if (ok) pthread_join(t, nullptr);
	return ok;
}
#endif
} // namespace

TEST_CASE("Material codegen fits a small thread stack: auto landscape views and a 256-deep chain")
{
	(void)HE::matNodeRegistry(); // static init on the main thread
	using V = HE::AutoLandscapeView;
	for (V view : { V::Lit, V::MasksRockSnowWater, V::MasksDirtWet, V::Normal, V::Surface })
	{
		const HE::AutoLandscapeGraph a = HE::buildAutoLandscapeGraph(view);
		std::string glsl;
		REQUIRE(runOnSmallStack(512 * 1024, [&] { glsl = HE::generateFragment(a.graph, HE::weatherFunctionLoader()).glsl; }));
		CHECK(!glsl.empty());
		CHECK(glsl == HE::generateFragment(a.graph, HE::weatherFunctionLoader()).glsl); // the thread changes nothing
	}

	HE::MaterialGraph g;
	const int out = g.addNode(HE::MatNodeType::Output);
	int prev = g.addNode(HE::MatNodeType::ConstColor);
	for (int i = 0; i < 256; ++i)
	{
		const int add = g.addNode(HE::MatNodeType::Add);
		REQUIRE(g.connect(prev, 0, add, 0));
		prev = add;
	}
	REQUIRE(g.connect(prev, 0, out, HE::kMatOutputBaseColorPin));
	std::string glsl;
	REQUIRE(runOnSmallStack(4 * 1024 * 1024, [&] { glsl = HE::generateFragment(g).glsl; }));
	size_t adds = 0;
	// "vec3 nK = nJ + vec3(0.000000);" per Add (the lit tail adds a zero emissive too)
	for (size_t p = 0; (p = glsl.find(" + vec3(0.000000);\n", p)) != std::string::npos; ++p) ++adds;
	CHECK(adds == 256);
	CHECK(glsl.find("vec3(1.0, 0.0, 1.0)") == std::string::npos); // no cycle magenta
}

// ── Material quality (Thema 336) ─────────────────────────────────────────────

TEST_CASE("Quality Level node: one uniform read, 0 Low .. 2 High, High when nobody filled the lane")
{
	REQUIRE(HE::matNodeDesc(MatNodeType::QualityLevel).outputs.size() == 1u);
	CHECK(HE::matNodeDesc(MatNodeType::QualityLevel).inputs.empty());
	REQUIRE(HE::matNodeDescByName("Quality Level") != nullptr);

	MaterialGraph g;
	const int out = g.addNode(MatNodeType::Output);
	const int q   = g.addNode(MatNodeType::QualityLevel);
	const int mul = g.addNode(MatNodeType::Multiply);
	CHECK(g.connect(q, 0, mul, 0));
	CHECK(g.connect(mul, 0, out, HE::kMatOutputBaseColorPin));
	const std::string glsl = HE::generateFragmentGlsl(g);
	// counts.y = material quality + 1; 0 (a pass that never filled it) reads as High.
	CHECK(glsl.find("heLight.counts.y > 0.5 ? heLight.counts.y - 1.0 : 2.0") != std::string::npos);

	MaterialGraph back;
	REQUIRE(HE::materialGraphFromJson(HE::materialGraphToJson(g), back));
	CHECK(HE::generateFragmentGlsl(back) == glsl);
}

TEST_CASE("Noise helpers: octaves follow the quality lane, and the full-quality path is the fixed loop it always was")
{
	// A graph with no noise does not carry the quality function at all.
	{
		MaterialGraph g;
		const int out = g.addNode(MatNodeType::Output);
		const int t   = g.addNode(MatNodeType::Time);
		const int mul = g.addNode(MatNodeType::Multiply);
		CHECK(g.connect(t, 0, mul, 0));
		CHECK(g.connect(mul, 0, out, HE::kMatOutputBaseColorPin));
		CHECK(HE::generateFragmentGlsl(g).find("heQualityOct") == std::string::npos);
	}
	// Each fbm flavour: the count comes from the lane (2 / 3 / 4 octaves for Low / Medium
	// / High, 4 when the lane is 0), the short loop runs only below 4, and the original
	// `< 4` loop is still there verbatim for the full-quality path.
	struct Flavour { MatNodeType type; float p0; const char* fixedLoop; const char* shortLoop; };
	for (const Flavour& f : { Flavour{ MatNodeType::Fbm, 0.0f,
	                                   "for (int i = 0; i < 4; i++) { v += a * heValueNoise(p);",
	                                   "for (int i = 0; i < n; i++) { v += a * heValueNoise(p);" },
	                          Flavour{ MatNodeType::Fbm, 1.0f,
	                                   "for (int k = 0; k < 4; k++) { v += a * mix(heValueNoiseI(p, ib),",
	                                   "for (int k = 0; k < n; k++) { v += a * mix(heValueNoiseI(p, ib)," },
	                          Flavour{ MatNodeType::FbmGrad, 0.0f,
	                                   "for (int k = 0; k < 4; k++) { vec3 n = heValueNoiseIGrad(p, ib);",
	                                   "for (int k = 0; k < oct; k++) { vec3 n = heValueNoiseIGrad(p, ib);" } })
	{
		MaterialGraph g;
		const int out = g.addNode(MatNodeType::Output);
		const int uv  = g.addNode(MatNodeType::UV);
		const int fb  = g.addNode(f.type);
		g.findNode(fb)->p[0] = f.p0;
		const int mul = g.addNode(MatNodeType::Multiply);
		CHECK(g.connect(uv, 0, fb, 0));
		CHECK(g.connect(fb, 0, mul, 0));
		CHECK(g.connect(mul, 0, out, HE::kMatOutputBaseColorPin));
		const std::string glsl = HE::generateFragmentGlsl(g);
		INFO("node ", (int)f.type, " p0 ", f.p0);
		CHECK(glsl.find("int heQualityOct() { float q = heLight.counts.y; return q < 0.5 ? 4 : 1 + int(q + 0.5); }")
		      != std::string::npos);
		CHECK(glsl.find(f.fixedLoop) != std::string::npos);
		CHECK(glsl.find(f.shortLoop) != std::string::npos);
	}
}

TEST_CASE("FillMaterialWeather: the season lane is the season + 1, and a default environment is summer")
{
	HE::MaterialShaderLibrary::Lighting lit;
	EnvironmentSettings env;
	HE::FillMaterialWeather(env, lit);
	CHECK(lit.weather2[0] == doctest::Approx(env.puddleSize));
	CHECK(lit.weather2[1] == doctest::Approx(2.0f));   // summer (1) + 1
	env.season = 0.0f;                                 // spring must not read as "nobody filled it"
	HE::FillMaterialWeather(env, lit);
	CHECK(lit.weather2[1] == doctest::Approx(1.0f));
}

TEST_CASE("FillMaterialWind: the quality lane is the material quality + 1, and 0 stays 'not filled'")
{
	HE::MaterialShaderLibrary::Lighting lit;
	lit.counts[0] = 5.0f;                  // the light count: the lane must not touch it
	EnvironmentSettings env;
	// The smallest concrete IRenderer: the quality push is the base class's, and nothing
	// else of a renderer is needed to see what it publishes.
	struct StubRenderer final : IRenderer
	{
		void Initialize(HE::Window*) override {}
		void Shutdown() override {}
		void Render() override {}
		Capabilities GetCapabilities() const override { return {}; }
	} r;

	r.SetQualitySettings(IRenderer::QualitySettings{ 2, 0 });
	HE::FillMaterialWind(env, lit);
	CHECK(lit.counts[1] == doctest::Approx(1.0f));   // Low
	r.SetQualitySettings(IRenderer::QualitySettings{ 2, 1 });
	HE::FillMaterialWind(env, lit);
	CHECK(lit.counts[1] == doctest::Approx(2.0f));   // Medium
	r.SetQualitySettings(IRenderer::QualitySettings{ 2, 2 });
	HE::FillMaterialWind(env, lit);
	CHECK(lit.counts[1] == doctest::Approx(3.0f));   // High: the shader reads level 2, 4 octaves
	CHECK(lit.counts[0] == doctest::Approx(5.0f));

	// Out of range is clamped, never 0 (which the shader reads as "nobody filled it").
	r.SetQualitySettings(IRenderer::QualitySettings{ 2, -7 });
	HE::FillMaterialWind(env, lit);
	CHECK(lit.counts[1] == doctest::Approx(1.0f));
	r.SetQualitySettings(IRenderer::QualitySettings{ 2, 9 });
	HE::FillMaterialWind(env, lit);
	CHECK(lit.counts[1] == doctest::Approx(3.0f));
	CHECK(IRenderer::MaterialQualityLevel() == 2);

	r.SetQualitySettings(IRenderer::QualitySettings{ 2, 2 });   // leave the process at full quality
}

TEST_CASE("Far image follows the season: summer bake, live ground colour from weather2.z (Thema 330 step 6)")
{
	using B = HE::MaterialShaderLibrary::Backend;
	HE_TEST::RvtOffScope rvtOff;
	// Every material with the rock rule gets the recolouring in its far early-out, the summer-only one too: with RVT the
	// ground drawn there only samples the pages (the Season node is in the page painter), so whether it applies is the
	// extractor's call through weather2.z (0 unless the material follows the season). A material without the rule: none.
	const HE::MatShaderGen seasons = HE::generateFragment(
		HE::buildAutoLandscapeGraph(HE::AutoLandscapeView::Lit, HE::AutoLandscapeGroupId::Mountains, false, false, true).graph,
		HE::weatherFunctionLoader());
	REQUIRE(seasons.glsl.find("heLight.weather2.y") != std::string::npos);
	const std::string farSrc = HE::MaterialShaderLibrary::landscapeFragmentSource(seasons.glsl, false, true, /*farImage=*/true);
	CHECK(farSrc.find("if (heLight.weather2.z > 0.0)") != std::string::npos);
	// The rock rule from the block, not from the shader's parameters (the RVT ground's shader has none of them).
	CHECK(farSrc.find("floatBitsToUint(heLight.weather2.w)") != std::string::npos);
	// The painted Grass (page 0 G) takes the ground's factor, the painted Dirt (B) the season tint from weather2.y: Dirt is
	// tinted in every group that follows the season, which is what lets the shader assume it.
	CHECK(farSrc.find("* heW.r + heW.g) * heK") != std::string::npos);
	CHECK(farSrc.find("float heD = heW.b * heK") != std::string::npos);
	CHECK(farSrc.find("heSw[2] * vec3(1.000, 0.880, 0.740)") != std::string::npos);
	for (int i = 0; i < HE::kAutoLandscapeGroupCount; ++i)
	{
		const HE::AutoLandscapeSeasonLayout l = HE::autoLandscapeSeasonLayout(static_cast<HE::AutoLandscapeGroupId>(i));
		if (HE::autoLandscapeHasSeasons(l)) CHECK(l.tint[static_cast<int>(HE::AutoLandscapeLayer::Dirt)]);
	}
	const HE::MatShaderGen plain = HE::generateFragment(HE::buildAutoLandscapeGraph().graph, HE::weatherFunctionLoader());
	CHECK(HE::MaterialShaderLibrary::landscapeFragmentSource(plain.glsl, false, true, true).find("if (heLight.weather2.z > 0.0)") != std::string::npos);
	HE::MaterialGraph flat;
	flat.connect(flat.addNode(HE::MatNodeType::ConstColor), 0, flat.addNode(HE::MatNodeType::Output), HE::kMatOutputBaseColorPin);
	CHECK(HE::MaterialShaderLibrary::landscapeFragmentSource(HE::generateFragment(flat).glsl, false, true, true).find("weather2.z") == std::string::npos);
	// It compiles where the far image is drawn.
	HE::MaterialShaderLibrary lib;
	for (const B b : { B::Metal, B::SpirV })
	{
		const auto& f = lib.landscapeFragment(0x330, seasons.glsl, b, false);
		CHECK_MESSAGE(f.ok, "landscapeFragment failed: ", f.log);
	}

	// The packing, decoded the way the shader does: within one step of 6/127 in log2 (about 3 %).
	CHECK(HE::PackLandscapeSeasonGroundTint(glm::vec3(1.0f)) == 0.0f);
	const glm::vec3 tint(0.45f, 0.34f, 2.4f);
	const float packed = HE::PackLandscapeSeasonGroundTint(tint);
	CHECK(std::isfinite(packed));
	CHECK(packed >= 1.0f);
	CHECK(packed < 2.0f);
	uint32_t q;
	std::memcpy(&q, &packed, sizeof(q));
	const glm::vec3 back = glm::exp2(glm::vec3(float((q >> 14) & 127u), float((q >> 7) & 127u), float(q & 127u)) * (6.0f / 127.0f) - 3.0f);
	for (int i = 0; i < 3; ++i) CHECK(std::fabs(std::log2(back[i] / tint[i])) <= 3.0f / 127.0f + 1e-4f);
	// The rock rule: slope and blend at 10 bits, decoded like the shader.
	const float rock = HE::PackLandscapeRockRule(0.42f, 0.07f);
	CHECK(rock >= 1.0f);
	CHECK(rock < 2.0f);
	std::memcpy(&q, &rock, sizeof(q));
	CHECK(float((q >> 10) & 1023u) / 1023.0f == doctest::Approx(0.42f).epsilon(0.002));
	CHECK(float(q & 1023u) / 1023.0f == doctest::Approx(0.07f).epsilon(0.01));
}
