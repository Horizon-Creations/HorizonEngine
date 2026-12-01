#include "HcEditorUtil.h"
#include "HcRename.h"         // one planner for what a rename touches
#include <Types/TypeRegistry.h>
#include "EditorHelp.h"       // Help::Scope — the shared default-value rows key their help here
#include "EditorWidgets.h"    // danger buttons for deletion
#include "EditorTheme.h"      // the tooltip's heading / dim tiers
#include "HcNodeDocs.h"       // what each engine call does
#include <cstdint>
#include <ContentManager/ContentManager.h>
#include <ContentManager/Assets.h>
#include <ContentManager/HAsset.h>
#include <HorizonCode/HorizonCode.h>
#include <HorizonScene/EngineApi.h>
#include <UIWidget/UIWidgetAnim.h>   // the easing + direction vocabularies, for their dropdowns
#include <UIWidget/UIElement.h>      // control classes in the type picker
#include <SDL3/SDL_gamepad.h>        // …and SDL's own spelling of the pad buttons and axes
#include <Types/Enums.h>
#include <filesystem>
#include <algorithm>
#include <cctype>
#include <cfloat>
#include <cstring>
#include <climits>
#include <cstdio>
#include <string>
#include <imgui.h>
#include <misc/cpp/imgui_stdlib.h>

namespace HcEditorUtil
{
namespace
{
	// The ids of every node that mirrors function `fn`'s interface — the nodes
	// whose links have to survive an interface edit.
	std::vector<int> functionNodeIds(const HorizonCode::Graph& g, const std::string& fn)
	{
		using T = HorizonCode::NodeType;
		std::vector<int> ids;
		for (const HorizonCode::Node& n : g.nodes)
			if ((n.type == T::FunctionEntry || n.type == T::FunctionCall ||
			     n.type == T::FunctionReturn) && n.s == fn)
				ids.push_back(n.id);
		return ids;
	}

	// Type combo over the value pin types (Exec excluded). Index maps to PinType
	// starting at Float (=1). Returns true when changed.
	bool pinTypeCombo(const char* id, HorizonCode::PinType& type)
	{
		int t = (int)type - 1; // PinType: Exec=0, Float=1, …, Ref=7, Transform=8
		if (t < 0) t = 0;
		ImGui::SetNextItemWidth(78.0f);
		if (ImGui::Combo(id, &t, "Float\0Bool\0Int\0String\0Vec2\0Color\0Object\0Transform\0"))
		{ type = (HorizonCode::PinType)(t + 1); return true; }
		return false;
	}
}
namespace
{
	std::vector<ClassRef> toClassRefs(const ContentManager::AssetFileList& files)
	{
		std::vector<ClassRef> out;
		out.reserve(files->size());
		for (const ContentManager::AssetFileEntry& f : *files)
			out.push_back({ f.label, f.path, f.bytes });
		return out;
	}
}

// Both read ContentManager's file index, which walks the trees once per content
// change rather than once per call. The walks used to happen here, per call, and
// the callers were draw code — seven panels scanned both content roots and opened
// every .hasset each frame a dropdown (or the widget palette) was on screen.
std::vector<ClassRef> listAssets(ContentManager* cm, HE::AssetType type)
{
	if (!cm) return {};
	return toClassRefs(cm->assetFiles(type));
}

std::string pathStem(const std::string& path)
{
	std::string s = path;
	if (const size_t p = s.find_last_of("/\\"); p != std::string::npos) s.erase(0, p + 1);
	if (const size_t d = s.rfind('.'); d != std::string::npos) s.erase(d);
	return s;
}

bool contains(const std::vector<std::string>& v, const std::string& s)
{
	return std::find(v.begin(), v.end(), s) != v.end();
}

std::vector<ClassRef> listHorizonCodeClasses(ContentManager* cm)
{ return listAssets(cm, HE::AssetType::HorizonCodeClass); }

std::vector<ClassRef> listScenes(ContentManager* cm)
{
	// Project-relative ("Content/123.hescene"), the key the exporter packs each
	// scene under (sceneUuidForPath) and what the game's loadSceneInto resolves.
	// Typing a bare "123.hescene" mismatches both — this list is why nobody has to.
	if (!cm) return {};
	return toClassRefs(cm->sceneFiles());
}

// ── Hover tooltips ────────────────────────────────────────────────────────────
namespace
{
	const char* tooltipTypeName(HorizonCode::PinType t)
	{
		using P = HorizonCode::PinType;
		switch (t)
		{
			case P::Float:     return "Float";
			case P::Double:    return "Double";
			case P::Bool:      return "Bool";
			case P::Int:       return "Int";
			case P::String:    return "String";
			case P::Vec2:      return "Vec2";
			case P::Color:     return "Color";
			case P::Vec3:      return "Vec3";
			case P::Vec4:      return "Vec4";
			case P::Ref:       return "Object";
			case P::Transform: return "Transform";
			case P::Enum:      return "Enum";
			case P::Struct:    return "Struct";
			default:           return "Exec";
		}
	}

	// ── One pin, drawn the way the canvas draws it ───────────────────────────
	// The pin list used to be text: "  > In (exec)" and "  entity: Int". Two
	// problems with that, and they are the same problem twice — the reader has
	// to translate. A ">" is not what an exec pin looks like on a node, and a
	// type name in grey says nothing about the colour of the wire that fits it.
	//
	// So the tooltip borrows the canvas's own vocabulary: a triangle for exec, a
	// filled circle for data, a 2×2 grid for a container, each in the type's
	// colour — the same three shapes GraphEditor draws, in the same colours
	// pinTypeColor hands it.
	// The same four shapes the canvas draws (GraphEditor.cpp), at text height.
	// It used to take a BOOL for "is a container" and drew the array grid for all
	// three, so a hover on a Map pin claimed an array of the value type — the pin
	// on the node said Map, the tooltip explaining it said something else, and the
	// tooltip is the half a reader trusts. `keyColor` is the Map's left column;
	// 0 means "not a map" and the single colour is used throughout.
	//
	// Painted in SCREEN space rather than at the cursor, because a variable row
	// draws its glyph on top of a Selectable it has already emitted — an ImGui
	// item there would steal IsItemHovered() from the row. drawPinGlyph below is
	// the cursor-driven wrapper for everyone else.
	void addPinGlyph(ImDrawList* dl, ImVec2 p, float line, bool isExec,
	                 HorizonCode::ContainerKind kind, std::uint32_t color,
	                 std::uint32_t keyColor = 0)
	{
		const float r = line * 0.28f;
		const ImVec2 c(p.x + line * 0.5f, p.y + line * 0.5f);
		// Through GetColorU32 so a row inside BeginDisabled dims with everything
		// else: a raw pin colour would paint a disabled row at full brightness.
		color = ImGui::GetColorU32(color);
		if (keyColor) keyColor = ImGui::GetColorU32(keyColor);

		if (isExec)
			dl->AddTriangleFilled(ImVec2(c.x - r, c.y - r), ImVec2(c.x - r, c.y + r),
			                      ImVec2(c.x + r, c.y), color);
		else if (kind == HorizonCode::ContainerKind::Array)
		{
			const float o = r * 0.55f, h = r * 0.42f;
			for (int gy = -1; gy <= 1; gy += 2)
				for (int gx = -1; gx <= 1; gx += 2)
					dl->AddRectFilled(ImVec2(c.x + gx * o - h, c.y + gy * o - h),
					                  ImVec2(c.x + gx * o + h, c.y + gy * o + h), color);
		}
		else if (kind == HorizonCode::ContainerKind::Set)
		{
			// Three dots in a triangle: round like the scalar it holds, clustered,
			// no order implied. Same proportions as the canvas glyph.
			const float d = r * 0.55f, dr = r * 0.42f;
			dl->AddCircleFilled(ImVec2(c.x,                c.y - d),        dr, color, 10);
			dl->AddCircleFilled(ImVec2(c.x - d * 0.866f,   c.y + d * 0.5f), dr, color, 10);
			dl->AddCircleFilled(ImVec2(c.x + d * 0.866f,   c.y + d * 0.5f), dr, color, 10);
		}
		else if (kind == HorizonCode::ContainerKind::Map)
		{
			// Two columns, key on the left. Without the key colour a Map<String,
			// Int> and a Map<Int,Int> would look the same here, which is exactly
			// the question a hover is asked.
			const float e = r * 0.97f, g = r * 0.08f;
			dl->AddRectFilled(ImVec2(c.x - e, c.y - e), ImVec2(c.x - g, c.y + e),
			                  keyColor ? keyColor : color);
			dl->AddRectFilled(ImVec2(c.x + g, c.y - e), ImVec2(c.x + e, c.y + e), color);
		}
		else
			dl->AddCircleFilled(c, r, color);
	}

	// The gap between a glyph and the text that belongs to it.
	constexpr float kGlyphGap = 6.0f;

	void drawPinGlyph(bool isExec, HorizonCode::ContainerKind kind, std::uint32_t color,
	                  std::uint32_t keyColor = 0)
	{
		const float line = ImGui::GetTextLineHeight();
		addPinGlyph(ImGui::GetWindowDrawList(), ImGui::GetCursorScreenPos(), line,
		            isExec, kind, color, keyColor);
		// The glyph is drawn, not laid out — this is what reserves its space.
		ImGui::Dummy(ImVec2(line, line));
		ImGui::SameLine(0.0f, kGlyphGap);
	}

	// "Inputs" / "Outputs", as a quiet caption rather than another line of prose.
	void drawPinHeading(const char* text)
	{
		ImGui::Spacing();
		ImGui::PushStyleColor(ImGuiCol_Text, HE::Ed::Theme::TextDim);
		ImGui::TextUnformatted(text);
		ImGui::PopStyleColor();
	}

	void drawPinRows(const std::vector<HorizonCode::PinDesc>& execPins,
	                 const std::vector<HorizonCode::PinDesc>& dataPins,
	                 const char* execFallback)
	{
		for (const auto& p : execPins)
		{
			drawPinGlyph(true, HorizonCode::ContainerKind::None,
			             pinTypeColor(HorizonCode::PinType::Exec));
			ImGui::TextUnformatted((p.name && *p.name) ? p.name : execFallback);
		}
		for (const auto& p : dataPins)
		{
			const HorizonCode::ContainerKind k =
				HorizonCode::containerKindOf(p.isArray, p.container);
			drawPinGlyph(false, k, pinTypeColor(p.type),
			             k == HorizonCode::ContainerKind::Map ? pinTypeColor(p.keyType) : 0u);
			if (p.name && *p.name)
			{
				ImGui::TextUnformatted(p.name);
				ImGui::SameLine(0.0f, 6.0f);
			}
			// The type in the pin's own colours: the one thing that says which
			// wires will connect to it. Spelled out rather than punctuated —
			// "Map<String, Bool>", not "Bool{String:}", which is the shape this
			// tooltip used to claim was self-explanatory.
			// PinDesc's typeName/keyTypeName are BORROWED and nullable (they are
			// null for every built-in type), so they cannot go into a std::string
			// unguarded.
			drawTypeLabel(p.type, p.isArray, p.container, p.keyType,
			              p.typeName ? p.typeName : "",
			              p.keyTypeName ? p.keyTypeName : "");
		}
	}
} // namespace

// ── Node documentation (see the header) ──────────────────────────────────────
std::string nodeDocTopic(const HorizonCode::Node& n)
{
	// The reference page is generated per FUNCTION, so the anchor is the thing
	// itself: a registry id for an engine call, the display name for a built-in.
	// Display names are already what the scene format stores, so they are as
	// stable an identifier as the format is.
	if (n.type == HorizonCode::NodeType::EngineCall && !n.s.empty())
		return "horizoncode-nodes#" + n.s;
	std::string id = HorizonCode::nodeDisplayName(n.type);
	id.erase(std::remove(id.begin(), id.end(), ' '), id.end());
	return id.empty() ? std::string() : "horizoncode-nodes#node." + id;
}

std::string drawNodeDoc(const HorizonCode::Node& n)
{
	using T = HorizonCode::NodeType;
	const HE::api::ApiFn* fn =
		(n.type == T::EngineCall && !n.s.empty()) ? HE::api::find(n.s) : nullptr;

	// ── Heading ─────────────────────────────────────────────────────────────
	// The name the node carries on the canvas, so the tooltip and the thing it
	// describes are recognisably the same object.
	const std::string title = fn ? (fn->displayName ? fn->displayName : fn->id)
	                             : HorizonCode::nodeDisplayName(n.type);
	ImGui::PushStyleColor(ImGuiCol_Text, HE::Ed::Theme::TextHeading);
	ImGui::TextUnformatted(title.c_str());
	ImGui::PopStyleColor();

	// The provenance line: which category it comes from, and — for an engine
	// call — the registry id, which is what a script or a bug report names.
	ImGui::PushStyleColor(ImGuiCol_Text, HE::Ed::Theme::TextDim);
	if (fn)  ImGui::Text("%s  \xc2\xb7  %s", fn->category, fn->id);
	else if (const char* cat = HorizonCode::nodeCategory(n.type); cat && *cat)
		ImGui::TextUnformatted(cat);
	ImGui::PopStyleColor();
	ImGui::Spacing();

	// ── What it does ────────────────────────────────────────────────────────
	{
		std::string body;
		if (fn)
		{
			body = HE::Ed::NodeDocs::engineCall(fn->id);
			if (body.empty()) body = "No description yet for this engine call.";
		}
		else if (n.type == T::EngineCall && !n.s.empty())
		{
			// An old graph's node: the engine API was rebuilt (Thema 360) and old
			// projects are not converted; say what to use instead.
			const std::string hint = HE::api::replacementHint(n.s);
			body = "This engine call no longer exists (" +
			       (hint.empty() ? std::string("removed or renamed") : hint) +
			       "). Replace the node with the new one.";
		}
		else if (const char* d = HorizonCode::nodeTooltip(n.type); d && *d)
		{
			body = d;
		}
		if (!body.empty()) ImGui::TextUnformatted(body.c_str());
	}

	// Exec or pure is a property of the node, not of the sentence describing it,
	// so it is its own line rather than something every description repeats.
	if (fn)
	{
		ImGui::PushStyleColor(ImGuiCol_Text, HE::Ed::Theme::TextDim);
		ImGui::TextUnformatted(fn->isExec ? "Runs when executed."
		                                  : "Pure — evaluated whenever an output is used.");
		ImGui::PopStyleColor();
	}

	// User-defined-type nodes: name the definition they are bound to, so a
	// canvas full of "Make Struct" nodes is readable on hover.
	if (!fn && !n.typeName.empty())
	{
		const bool known = HE::TypeRegistry::instance().hasStruct(n.typeName)
		                || HE::TypeRegistry::instance().hasEnum(n.typeName);
		ImGui::PushStyleColor(ImGuiCol_Text, known ? HE::Ed::Theme::TextDim
		                                           : ImVec4(0.95f, 0.55f, 0.45f, 1.0f));
		ImGui::Text("Type: %s%s",
		            std::filesystem::path(n.typeName).stem().string().c_str(),
		            known ? "" : "  (definition missing!)");
		ImGui::PopStyleColor();
	}

	// ── Pins ────────────────────────────────────────────────────────────────
	const HorizonCode::NodeSig sig = HorizonCode::signatureOf(n);
	if (!sig.execIns.empty() || !sig.dataIns.empty())
	{
		drawPinHeading("Inputs");
		drawPinRows(sig.execIns, sig.dataIns, "In");
	}
	if (!sig.execOuts.empty() || !sig.dataOuts.empty())
	{
		drawPinHeading("Outputs");
		drawPinRows(sig.execOuts, sig.dataOuts, "Out");
	}

	return nodeDocTopic(n);
}

std::string drawNodeDoc(HorizonCode::NodeType t)
{
	HorizonCode::Node tmp;
	tmp.type = t;
	return drawNodeDoc(tmp);
}

// ── Shared graph colors ──────────────────────────────────────────────────────
const char* pinTypeName(HorizonCode::PinType t) { return tooltipTypeName(t); }

std::uint32_t pinTypeColor(HorizonCode::PinType t)
{
	using P = HorizonCode::PinType;
	switch (t)
	{
		case P::Exec:   return IM_COL32(235, 235, 235, 255);
		case P::Float:  return IM_COL32(160, 200, 120, 255);
		// Float's green, darker: the same kind of thing, more of it.
		case P::Double: return IM_COL32(100, 170,  70, 255);
		case P::Bool:   return IM_COL32(210,  90,  90, 255);
		case P::Int:    return IM_COL32(110, 200, 200, 255);
		case P::String: return IM_COL32(220, 130, 210, 255);
		case P::Vec2:   return IM_COL32(120, 200, 210, 255);
		case P::Color:  return IM_COL32(230, 210, 110, 255);
		// Vectors get their own family (teal), distinct from Color's yellow —
		// telling a position from a colour at a glance is the whole point of
		// having split the types.
		case P::Vec3:   return IM_COL32( 90, 210, 200, 255);
		case P::Vec4:   return IM_COL32( 70, 180, 195, 255);
		case P::Ref:    return IM_COL32(180, 140, 240, 255);
		case P::Transform: return IM_COL32(240, 160, 100, 255);   // orange
		case P::Enum:   return IM_COL32(100, 220, 160, 255);      // mint
		case P::Struct: return IM_COL32( 90, 150, 235, 255);      // struct blue
	}
	return IM_COL32_WHITE;
}

namespace
{
	std::uint32_t darken(std::uint32_t c, float f)
	{
		const int r = (int)((c >> IM_COL32_R_SHIFT) & 0xFF);
		const int g = (int)((c >> IM_COL32_G_SHIFT) & 0xFF);
		const int b = (int)((c >> IM_COL32_B_SHIFT) & 0xFF);
		return IM_COL32((int)(r * f), (int)(g * f), (int)(b * f), 255);
	}
	// The value type a data node's color should reflect (Get/Set → its propType,
	// a literal → its own type, math/logic/string → their result type).
	HorizonCode::PinType nodeValueType(const HorizonCode::Node& n)
	{
		using T = HorizonCode::NodeType; using P = HorizonCode::PinType;
		switch (n.type)
		{
			case T::GetVariable: case T::SetVariable:
			case T::GetProperty: case T::SetProperty:
			case T::GetExternal: case T::SetExternal: return n.propType;
			case T::ConstFloat:  return P::Float;
			case T::ConstBool:   return P::Bool;
			case T::ConstInt:    return P::Int;
			case T::ConstString: return P::String;
			case T::ConstVec2:   return P::Vec2;
			case T::ConstColor:  return P::Color;
			case T::ConstTransform: return P::Transform;
			case T::Add: case T::Subtract: case T::Multiply: case T::Divide: return P::Float;
			// Coloured by what they PRODUCE, so a Make node reads as its vector
			// type and a Break node as the floats it hands out.
			case T::MakeVector2: return P::Vec2;
			case T::MakeVector3: case T::MakeVector4: return P::Color;
			case T::BreakVector2: case T::BreakVector3: case T::BreakVector4: return P::Float;
			case T::Greater: case T::Less: case T::Equals:
			case T::And: case T::Or: case T::Not: return P::Bool;
			case T::Concat: case T::ToString: return P::String;
			case T::ArrayMake: case T::ArrayGet: case T::ArrayAdd:
			case T::ArraySet: case T::ArrayInsert: case T::ArrayRemove: return n.propType;
			case T::ArrayLength: case T::ArrayIndexOf: return P::Int;
			case T::ArrayContains: return P::Bool;
			default: return P::Ref;
		}
	}
}

// ── HC class registry ────────────────────────────────────────────────────────
ClassInfo classInfoFromGraph(const HorizonCode::Graph& g, const std::string& label,
                             const std::string& path, ClassInfo::Kind kind)
{
	using T = HorizonCode::NodeType;
	ClassInfo ci; ci.label = label; ci.path = path; ci.kind = kind;
	for (const auto& n : g.nodes)
		if (n.type == T::FunctionEntry && n.access == 0 && !n.s.empty())
		{
			MemberFn f; f.name = n.s; f.hasResult = !n.results.empty();
			for (const auto& p : n.params) f.paramTypes.push_back(p.type);
			ci.functions.push_back(std::move(f));
		}
	for (const auto& v : g.variables)
		if (v.access == 0 && v.scope == 0) // function-locals are never part of the interface
			ci.variables.push_back({ v.name, v.type, v.className });
	return ci;
}

bool classInfoForPath(ContentManager* cm, const std::string& path, ClassInfo& out)
{
	if (!cm || path.empty()) return false;
	const HE::UUID id = cm->loadAsset(path);
	const std::string label = std::filesystem::path(path).stem().string();
	HorizonCode::Graph g;
	if (const HorizonCodeClassAsset* a = cm->getHorizonCodeClass(id);
	    a && !a->graphJson.empty() && HorizonCode::fromJson(a->graphJson, g))
		{ out = classInfoFromGraph(g, label, path, ClassInfo::Class); return true; }
	if (const UIWidgetAsset* w = cm->getWidget(id);
	    w && !w->graphJson.empty() && HorizonCode::fromJson(w->graphJson, g))
		{ out = classInfoFromGraph(g, label, path, ClassInfo::Widget); return true; }
	return false;
}

std::vector<ClassInfo> listClasses(ContentManager* cm,
                                   const HorizonCode::Graph* levelGraph,
                                   const HorizonCode::Graph* giGraph)
{
	std::vector<ClassInfo> out;
	for (const auto& c : listAssets(cm, HE::AssetType::HorizonCodeClass))
	{ ClassInfo ci; if (classInfoForPath(cm, c.path, ci)) out.push_back(std::move(ci)); }
	for (const auto& c : listAssets(cm, HE::AssetType::Widget))
	{ ClassInfo ci; if (classInfoForPath(cm, c.path, ci)) out.push_back(std::move(ci)); }
	if (levelGraph) out.push_back(classInfoFromGraph(*levelGraph, "Level", "", ClassInfo::Level));
	if (giGraph)    out.push_back(classInfoFromGraph(*giGraph, "Game Instance", "", ClassInfo::GameInstance));
	return out;
}

namespace
{
	const char* valueTypeName(HorizonCode::PinType t)
	{
		using P = HorizonCode::PinType;
		switch (t)
		{
			case P::Float:  return "Float";  case P::Bool:  return "Bool";
			case P::Double: return "Double";
			case P::Int:    return "Int";    case P::String:return "String";
			case P::Vec2:   return "Vec2";   case P::Color: return "Color";
			case P::Vec3:   return "Vec3";   case P::Vec4:  return "Vec4";
			case P::Transform: return "Transform";
			case P::Ref:    return "Object"; default:       return "Exec";
		}
	}
	std::string lc(std::string s)
	{ for (char& c : s) c = (char)std::tolower((unsigned char)c); return s; }
}

bool drawTypePicker(const char* label, ContentManager* cm,
                    HorizonCode::PinType& type, std::string* className,
                    std::string* typeName)
{
	using P = HorizonCode::PinType;
	bool changed = false;
	HE::UIWidgetType uiType{};
	std::string cur = (type == P::Ref && className && HE::uiClassFromKey(*className, uiType))
		? std::string(HE::uiWidgetTypeName(uiType))
		: (type == P::Ref && className && !className->empty())
		? std::filesystem::path(*className).stem().string()
		: ((type == P::Enum || type == P::Struct) && typeName && !typeName->empty())
		? std::filesystem::path(*typeName).stem().string()
		: valueTypeName(type);
	if (ImGui::BeginCombo(label, cur.c_str()))
	{
		static std::string search;
		// What the lists hold is taken once, as the dropdown opens, and only
		// filtered while it stays open. It used to be fetched every frame —
		// and the Objects half through listClasses, which loads every class and
		// widget asset and parses its graph for an interface this list never
		// shows (EDT-902). Only one combo is open at a time, so one set of
		// statics serves every picker.
		static std::vector<HE::EnumDef>   s_enums;
		static std::vector<HE::StructDef> s_structs;
		static std::vector<ClassRef>      s_objects;
		if (ImGui::IsWindowAppearing())
		{
			search.clear(); ImGui::SetKeyboardFocusHere();
			auto& reg = HE::TypeRegistry::instance();
			s_enums   = reg.enums();
			s_structs = reg.structs();
			// Every class and widget asset by name. listClasses also dropped the
			// ones whose graph is empty or does not parse — but a widget without
			// logic is still a widget a variable can point at.
			s_objects.clear();
			for (HE::AssetType t : { HE::AssetType::HorizonCodeClass, HE::AssetType::Widget })
				for (ClassRef& c : listAssets(cm, t)) s_objects.push_back(std::move(c));
		}
		ImGui::SetNextItemWidth(180.0f);
		ImGui::InputTextWithHint("##typesearch", "Search…", &search);
		const std::string q = lc(search);
		std::string lower; // one buffer for every item's lowered label, not a string per item
		auto hit = [&](std::string_view s)
		{
			if (q.empty()) return true;
			lower.assign(s);
			for (char& c : lower) c = (char)std::tolower((unsigned char)c);
			return lower.find(q) != std::string::npos;
		};

		ImGui::TextDisabled("Default");
		const P defs[] = { P::Float, P::Double, P::Bool, P::Int, P::String,
		                   P::Vec2, P::Vec3, P::Vec4, P::Color, P::Transform };
		for (P d : defs)
			if (hit(valueTypeName(d)) && ImGui::Selectable(valueTypeName(d), type == d && (!className || className->empty())))
			{ type = d; if (className) className->clear(); if (typeName) typeName->clear(); changed = true; }

		if (typeName) // user-defined types (Enum/Struct assets) where allowed
		{
			const auto& enums = s_enums;
			if (!enums.empty())
			{
				ImGui::Separator();
				ImGui::TextDisabled("Enums");
				for (const auto& d : enums)
					if (hit(d.name) && ImGui::Selectable((d.name + "##e").c_str(),
					        type == P::Enum && *typeName == d.assetPath))
					{ type = P::Enum; *typeName = d.assetPath; if (className) className->clear(); changed = true; }
			}
			const auto& structs = s_structs;
			if (!structs.empty())
			{
				ImGui::Separator();
				ImGui::TextDisabled("Structs");
				for (const auto& d : structs)
					if (hit(d.name) && ImGui::Selectable((d.name + "##s").c_str(),
					        type == P::Struct && *typeName == d.assetPath))
					{ type = P::Struct; *typeName = d.assetPath; if (className) className->clear(); changed = true; }
			}
		}

		if (className) // object types only where a class binding is allowed
		{
			ImGui::Separator();
			ImGui::TextDisabled("Objects");
			for (const ClassRef& c : s_objects)
				if (hit(c.label) && ImGui::Selectable(c.label.c_str(), type == P::Ref && *className == c.path))
				{ type = P::Ref; *className = c.path; if (typeName) typeName->clear(); changed = true; }
			// Widget elements as classes: a variable of one holds a Get Element's
			// reference, and dragging off it lists that type's properties.
			ImGui::Separator();
			ImGui::TextDisabled("Controls");
			for (HE::UIWidgetType t : HE::uiWidgetTypeRegistry())
			{
				const std::string key = HE::uiClassKey(t);
				const std::string lbl = std::string(HE::uiWidgetTypeName(t)) + "##ui";
				if (hit(HE::uiWidgetTypeName(t)) && ImGui::Selectable(lbl.c_str(), type == P::Ref && *className == key))
				{ type = P::Ref; *className = key; if (typeName) typeName->clear(); changed = true; }
			}
		}
		ImGui::EndCombo();
	}
	return changed;
}

bool drawContainerPicker(const char* label, bool& isArray,
                         HorizonCode::ContainerKind& container)
{
	using CK = HorizonCode::ContainerKind;
	// The stored pair is (isArray, container); the picker works on the RESOLVED
	// kind so the legacy "isArray without a kind" row shows as Array, and every
	// write sets both fields together.
	const CK cur = HorizonCode::containerKindOf(isArray, container);
	int idx = cur == CK::Array ? 1 : cur == CK::Set ? 2 : cur == CK::Map ? 3 : 0;
	const int before = idx;
	if (ImGui::Combo(label, &idx, "Single value\0Array\0Set\0Map\0") && idx != before)
	{
		container = idx == 1 ? CK::Array : idx == 2 ? CK::Set : idx == 3 ? CK::Map : CK::None;
		isArray   = idx != 0;
		return true;
	}
	if (ImGui::IsItemHovered())
		ImGui::SetTooltip("Array: an ordered list, reached by index.\n"
		                  "Set: no duplicates, iterated in the order elements were first added.\n"
		                  "Map: keyed values, iterated in the order keys were first inserted.");
	return false;
}

bool drawKeyTypePicker(const char* label, HorizonCode::PinType& keyType,
                       std::string& keyTypeName)
{
	using P = HorizonCode::PinType;
	bool changed = false;
	const std::string cur = (keyType == P::Enum && !keyTypeName.empty())
		? std::filesystem::path(keyTypeName).stem().string()
		: valueTypeName(keyType);
	if (ImGui::BeginCombo(label, cur.c_str()))
	{
		// Only the types with a cheap, exact identity — see isValidMapKeyType.
		const P keys[] = { P::String, P::Int, P::Ref };
		for (P k : keys)
			if (ImGui::Selectable(valueTypeName(k), keyType == k && keyTypeName.empty()))
			{ keyType = k; keyTypeName.clear(); changed = true; }
		const auto enums = HE::TypeRegistry::instance().enums();
		if (!enums.empty())
		{
			ImGui::Separator();
			ImGui::TextDisabled("Enums");
			for (const auto& d : enums)
				if (ImGui::Selectable((d.name + "##k").c_str(),
				        keyType == P::Enum && keyTypeName == d.assetPath))
				{ keyType = P::Enum; keyTypeName = d.assetPath; changed = true; }
		}
		ImGui::EndCombo();
	}
	if (ImGui::IsItemHovered())
		ImGui::SetTooltip("Map keys may be Int, String, Enum or Object.\n"
		                  "Float is not a key type: equality on floats is not something\n"
		                  "keyed data can rest on.");
	return changed;
}

// ── Readable type labels ─────────────────────────────────────────────────────
// Types used to be spelled as a suffix on the value type, so a map of String to
// Bool read "Bool{String:}". It is compact and nobody reads it: the value comes
// first, the key sits inside braces, and the trailing colon points at nothing.
// So types are written the way they are said — "Map<String, Bool>", key first,
// which is also how docs/horizoncode-reference.md has always written them.
namespace
{
	// The name ONE half of a label carries. A user-defined type is named by its
	// DEFINITION (the asset stem, exactly like the variable list and the "Type:"
	// line in a node tooltip) — "Enum" and "Struct" say nothing about which one.
	// Shared by every emitter below so the written and the drawn label cannot
	// drift apart.
	//
	// Ref is in here too: an Object variable knows the CLASS it holds, and
	// "Array<PlayerState>" is the answer to what an "Array<Object>" leaves open.
	// An untyped object has no class, falls through, and stays "Object".
	std::string typePartName(HorizonCode::PinType t, const std::string& typeName)
	{
		using P = HorizonCode::PinType;
		if (t == P::Enum || t == P::Struct || t == P::Ref)
			if (const std::string stem = std::filesystem::path(typeName).stem().string();
			    !stem.empty())
				return stem;
		// pinTypeName rather than the local valueTypeName, which has no Enum case
		// at all — that is how an enum-keyed map came out as "{Exec:}".
		return pinTypeName(t);
	}

	// "Array" / "Set" / "Map", or nullptr when the type is a plain value.
	const char* containerWord(HorizonCode::ContainerKind k)
	{
		switch (k)
		{
			case HorizonCode::ContainerKind::Array: return "Array";
			case HorizonCode::ContainerKind::Set:   return "Set";
			case HorizonCode::ContainerKind::Map:   return "Map";
			default: return nullptr;
		}
	}

	// One coloured piece of a type label. `color` is the RAW colour — every
	// emitter runs it through GetColorU32 so a disabled row dims properly.
	struct LabelPart
	{
		std::string   text;
		std::uint32_t color;
	};

	// The label, broken into its coloured pieces. The ONE place the spelling
	// lives: the text form, the ImGui-item form and the draw-list form are all
	// this list joined differently, so no two of them can disagree about what a
	// map is called.
	std::vector<LabelPart> typeLabelParts(HorizonCode::PinType type, bool isArray,
	                                      HorizonCode::ContainerKind container,
	                                      HorizonCode::PinType keyType,
	                                      const std::string& typeName,
	                                      const std::string& keyTypeName)
	{
		// The RESOLVED kind: a pin authored before Set/Map existed carries isArray
		// with no kind at all and still has to read as an Array.
		const HorizonCode::ContainerKind k = HorizonCode::containerKindOf(isArray, container);
		const std::uint32_t valueCol = pinTypeColor(type);
		const std::uint32_t dim = ImGui::ColorConvertFloat4ToU32(HE::Ed::Theme::TextDim);

		const char* word = containerWord(k);
		if (!word) return { { typePartName(type, typeName), valueCol } };
		if (k == HorizonCode::ContainerKind::Map)
			// The key in the KEY's colour is the whole point: it is what separates a
			// Map<String,Bool> from a Map<Int,Bool> — and a map from an array —
			// before a single word has been read.
			return { { "Map<", dim },
			         { typePartName(keyType, keyTypeName), pinTypeColor(keyType) },
			         { ", ", dim },
			         { typePartName(type, typeName), valueCol },
			         { ">", dim } };
		return { { std::string(word) + "<", dim },
		         { typePartName(type, typeName), valueCol },
		         { ">", dim } };
	}

	// The label painted straight into a draw list, returning its width. Used
	// where an ImGui item would be in the way (a variable row keeps its
	// Selectable as the last item) — and it cannot wrap, which is what a type
	// label wants anyway.
	float addTypeLabel(ImDrawList* dl, ImVec2 pos, HorizonCode::PinType type, bool isArray,
	                   HorizonCode::ContainerKind container, HorizonCode::PinType keyType,
	                   const std::string& typeName, const std::string& keyTypeName)
	{
		const float x0 = pos.x;
		for (const LabelPart& p : typeLabelParts(type, isArray, container, keyType,
		                                         typeName, keyTypeName))
		{
			dl->AddText(pos, ImGui::GetColorU32(p.color), p.text.c_str());
			pos.x += ImGui::CalcTextSize(p.text.c_str()).x;
		}
		return pos.x - x0;
	}

}

std::string typeLabel(HorizonCode::PinType type, bool isArray,
                      HorizonCode::ContainerKind container, HorizonCode::PinType keyType,
                      const std::string& typeName, const std::string& keyTypeName)
{
	std::string out;
	for (const LabelPart& p : typeLabelParts(type, isArray, container, keyType,
	                                         typeName, keyTypeName))
		out += p.text;
	return out;
}

void drawTypeLabel(HorizonCode::PinType type, bool isArray,
                   HorizonCode::ContainerKind container, HorizonCode::PinType keyType,
                   const std::string& typeName, const std::string& keyTypeName)
{
	// Wrapping OFF for the whole label. Every caller draws this inside a tooltip
	// under WrapText(35 em), and a label built from several items does not wrap
	// like one string: a piece that starts past the wrap column gets a wrap width
	// of one pixel and breaks after EVERY character, after which SameLine(0,0)
	// picks up the top of that stack and the rest of the label lands on the line
	// above. A type label is short — a hard line that widens the tooltip is the
	// better failure. (< 0 disables wrapping; paired exactly once below.)
	ImGui::PushTextWrapPos(-1.0f);

	// Every part is its own ImGui item, so they need SameLine(0,0) between them
	// or each one starts a new line. The LAST part is left as a plain
	// TextUnformatted — that is what leaves the cursor where the header promises
	// it, so a caller's following SameLine() lands after the whole label.
	const std::vector<LabelPart> parts =
		typeLabelParts(type, isArray, container, keyType, typeName, keyTypeName);
	for (std::size_t i = 0; i < parts.size(); ++i)
	{
		// The raw colour: TextUnformatted runs ImGuiCol_Text through GetColorU32
		// itself, so pre-dimming it here would apply the alpha twice.
		ImGui::PushStyleColor(ImGuiCol_Text, ImGui::ColorConvertU32ToFloat4(parts[i].color));
		ImGui::TextUnformatted(parts[i].text.c_str());
		ImGui::PopStyleColor();
		if (i + 1 < parts.size()) ImGui::SameLine(0.0f, 0.0f);
	}

	ImGui::PopTextWrapPos();
}

bool variableRow(const VariableRowDesc& v, bool selected, VariableRowStyle style)
{
	const bool twoLine = (style == VariableRowStyle::Detailed);
	const float line = ImGui::GetTextLineHeight();
	const ImGuiStyle& st = ImGui::GetStyle();
	// Detailed reserves the second line INSIDE the selectable, so the whole entry
	// is the hit area and the click target does not shrink to the name.
	const float gap = st.ItemSpacing.y * 0.5f;
	const float height = twoLine ? line * 2.0f + gap : 0.0f;

	ImGui::PushID(v.name);
	const ImVec2 p0 = ImGui::GetCursorScreenPos();
	const bool clicked = ImGui::Selectable("##var", selected, 0, ImVec2(0.0f, height));
	ImGui::PopID();

	// Draw list from here on. Another ImGui item would become "the last item" and
	// the caller's IsItemHovered()/BeginDragDropSource() would attach to the
	// label instead of to the row.
	ImDrawList* dl = ImGui::GetWindowDrawList();
	const HorizonCode::ContainerKind k = HorizonCode::containerKindOf(v.isArray, v.container);
	// An Object variable is named by the class it holds; everything else by its
	// own definition asset. They are different fields and never both set.
	const std::string& valueName = v.className.empty() ? v.typeName : v.className;

	addPinGlyph(dl, p0, line, false, k, pinTypeColor(v.type),
	            k == HorizonCode::ContainerKind::Map ? pinTypeColor(v.keyType) : 0u);

	const float textX = p0.x + line + kGlyphGap;
	dl->AddText(ImVec2(textX, p0.y), ImGui::GetColorU32(ImGuiCol_Text), v.name);

	if (v.note && *v.note)
	{
		// A note replaces the type: the inherited list says "private", and there
		// the type is not the thing the reader came for.
		const ImVec2 at = twoLine ? ImVec2(textX, p0.y + line + gap)
		                          : ImVec2(textX + ImGui::CalcTextSize(v.name).x + kGlyphGap * 2.0f,
		                                   p0.y);
		dl->AddText(at, ImGui::GetColorU32(HE::Ed::Theme::TextDim), v.note);
	}
	else if (twoLine)
		addTypeLabel(dl, ImVec2(textX, p0.y + line + gap), v.type, v.isArray, v.container,
		             v.keyType, valueName, v.keyTypeName);
	else
		addTypeLabel(dl, ImVec2(textX + ImGui::CalcTextSize(v.name).x + kGlyphGap * 2.0f, p0.y),
		             v.type, v.isArray, v.container, v.keyType, valueName, v.keyTypeName);

	return clicked;
}

const std::vector<EngineModuleStyle>& engineModuleStyles()
{
	// Hues spread round the wheel so two neighbouring modules never look alike
	// in a stripe four pixels wide; none is the events' red or the functions'
	// purple, which the headers already mean.
	static const std::vector<EngineModuleStyle> k = {
		{ "Core",      "CORE", IM_COL32(150, 160, 175, 255) },
		{ "World",     "WLD",  IM_COL32( 92, 178,  96, 255) },
		{ "Rendering", "RND",  IM_COL32(232, 150,  48, 255) },
		{ "Physics",   "PHY",  IM_COL32( 64, 156, 230, 255) },
		{ "Animation", "ANI",  IM_COL32(220, 104, 170, 255) },
		{ "Gameplay",  "GAME", IM_COL32(222, 196,  64, 255) },
		{ "Audio",     "AUD",  IM_COL32( 64, 200, 200, 255) },
		{ "UI",        "UI",   IM_COL32(120, 200, 255, 255) },
		{ "Input",     "INP",  IM_COL32(170, 220,  80, 255) },
		{ "Net",       "NET",  IM_COL32( 96, 120, 240, 255) },
		{ "Storage",   "STO",  IM_COL32(176, 132,  92, 255) },
		{ "Platform",  "PLAT", IM_COL32(196, 196, 208, 255) },
		{ "Content",   "CNT",  IM_COL32(140, 200, 160, 255) },
		{ "Scripting", "SCR",  IM_COL32(200, 160, 240, 255) },
		{ "Settings",  "SET",  IM_COL32(240, 120,  96, 255) },
	};
	return k;
}

const EngineModuleStyle* engineModuleStyleOf(const HorizonCode::Node& n)
{
	if (n.type != HorizonCode::NodeType::EngineCall || !HE::api::isEngineApiId(n.s)) return nullptr;
	const std::string module = n.s.substr(0, n.s.find('.'));
	for (const EngineModuleStyle& m : engineModuleStyles())
		if (module == m.module) return &m;
	return nullptr;
}

std::uint32_t nodeHeaderColor(const HorizonCode::Node& n)
{
	using T = HorizonCode::NodeType;
	// Design B: every public-API node shares one slate header; its module is the
	// stripe and the tag (engineModuleStyleOf), not the header colour.
	if (engineModuleStyleOf(n)) return IM_COL32(66, 72, 84, 255);
	switch (n.type)
	{
		// Entry/exit + delegation are the "control" families with fixed colors.
		case T::Event: case T::BindEvent: case T::EmitEvent:
			return IM_COL32(172, 62, 62, 255);   // events → red
		case T::FunctionEntry: case T::FunctionCall: case T::FunctionReturn:
		case T::CallExternal:
			return IM_COL32(140, 88, 184, 255);  // functions → purple
		case T::Branch: case T::Sequence: case T::ForEach:
			return IM_COL32(96, 96, 104, 255);   // flow → gray
		case T::EngineCall:
			return IM_COL32(56, 132, 132, 255);  // engine API → teal
		// Reference/object producers carry the Ref (purple) tint.
		case T::GetSelf: case T::GetGameInstance:
		case T::CreateObject: case T::DestroyObject:
		case T::CreateWidget: case T::ShowWidget: case T::HideWidget: case T::DestroyWidget:
		case T::ShowSelf: case T::HideSelf:
			return darken(pinTypeColor(HorizonCode::PinType::Ref), 0.78f);
		// Everything data-ish is colored by its value type (Bool getter always red…).
		default:
			return darken(pinTypeColor(nodeValueType(n)), 0.72f);
	}
}

void drawFunctionInterface(HorizonCode::Graph& g, HorizonCode::Node& entry, bool& edited)
{
	using namespace HorizonCode;
	bool changed = false;

	// Snapshot BEFORE the rows below mutate the interface: removing a parameter
	// mid-list shifts every pin behind it, and the existing links were addressed
	// against the layout as it is NOW. The remap after the sync moves each wire
	// to the pin that still carries its name — instead of letting it silently
	// slide onto the neighbouring parameter (see LinkRemapSnapshot).
	const LinkRemapSnapshot before = captureLinkRemapSnapshot(g, functionNodeIds(g, entry.s));

	auto editList = [&](const char* title, const char* prefix, std::vector<FuncParam>& list)
	{
		ImGui::SeparatorText(title);
		int removeIdx = -1;
		for (size_t i = 0; i < list.size(); ++i)
		{
			ImGui::PushID((int)(title[0]) * 4096 + (int)i);
			ImGui::SetNextItemWidth(110.0f);
			ImGui::InputText("##nm", &list[i].name);
			if (ImGui::IsItemDeactivatedAfterEdit()) changed = true;
			ImGui::SameLine();
			if (pinTypeCombo("##ty", list[i].type)) changed = true;
			ImGui::SameLine();
			if (EditorWidgets::dangerSmallButton("\xc3\x97")) removeIdx = (int)i;
			ImGui::PopID();
		}
		if (removeIdx >= 0) { list.erase(list.begin() + removeIdx); changed = true; }
		char btn[24]; std::snprintf(btn, sizeof btn, "+ Add##%s", title);
		if (ImGui::SmallButton(btn))
		{
			FuncParam p;
			p.name = std::string(prefix) + std::to_string(list.size() + 1);
			list.push_back(p);
			changed = true;
		}
	};

	editList("Inputs",  "in",  entry.params);
	// Outputs are hidden entirely on a function that runs somewhere else: a
	// remote call is fire-and-forget (plan §7.2), and there is nobody on the
	// other machine to hand a value back to. Saying so where the rows would be
	// is better than letting somebody add one and find out three machines
	// later that nothing reads it.
	if (entry.runOn == (std::uint8_t)RunOn::Local)
		editList("Outputs", "out", entry.results);
	else
	{
		ImGui::SeparatorText("Outputs");
		ImGui::TextDisabled("A function that runs on another machine returns\n"
		                    "nothing: there is nobody here to hand it back to.");
	}

	if (changed)
	{
		syncFunctionSignatures(g);
		remapLinksFromSnapshot(g, before);
		edited = true;
	}
}

void seedFunctionName(const HorizonCode::Node& entry, FnNameEdit& e)
{
	// Typing changes `buf` and nothing else, so `seed` still matches the node —
	// which is exactly when the buffer must be left alone.
	if (e.node == entry.id && e.seed == entry.s) return;
	e.buf  = entry.s;
	e.node = entry.id;
	e.seed = entry.s;
}

bool commitFunctionName(HorizonCode::Graph& g, HorizonCode::Node& entry, FnNameEdit& e,
                        const std::string& selfKey)
{
	const std::string oldName = entry.s;
	if (e.buf == oldName) return false;

	// An empty name on either side is not a name, it is the absence of one, and
	// matching on it would sweep up every call that has picked no function yet.
	if (oldName.empty() || e.buf.empty())
	{
		entry.s = e.buf;
	}
	else
	{
		// One planner decides what a rename touches, here and in the sweep over
		// the rest of the project — including this graph's own Call Function (Ref)
		// nodes pointed back at itself through a Get Self.
		const HcRename::Target t{ selfKey, HcRename::Member::Function, oldName, e.buf };
		const HcRename::Plan p = HcRename::planGraph(g, HcRename::Role::Declares, { selfKey },
		                                             selfKey, {}, t);
		HcRename::apply(g, p, t);
	}

	// The field goes on showing what it just committed instead of being re-seeded
	// from the node it changed.
	e.node = entry.id;
	e.seed = entry.s;
	return true;
}

bool drawReturnFunctionPicker(HorizonCode::Graph& g, HorizonCode::Node& ret)
{
	using namespace HorizonCode;
	// Its own scope, because "Function" already means something else one row
	// away: on a Call node it is the name of a function on ANOTHER object, and
	// here it is which of this graph's functions this Return belongs to.
	HE::Ed::Help::Scope helpScope("Function Return");

	bool changed = false;
	const bool fnOpen = ImGui::BeginCombo("Function", ret.s.empty() ? "(none)" : ret.s.c_str());
	if (!fnOpen) EditorWidgets::helpForLabel("Function");
	if (fnOpen)
	{
		for (const Node& e : g.nodes)
			if (e.type == NodeType::FunctionEntry && !e.s.empty())
				if (ImGui::Selectable(e.s.c_str(), ret.s == e.s))
				{
					ret.s = e.s;
					ret.results = e.results; // mirror this function's outputs onto the Return
					changed = true;
				}
		ImGui::EndCombo();
	}
	ImGui::TextDisabled("Feeds this function's return values.");
	return changed;
}

float literalNodeBodyHeight(const HorizonCode::Node& n)
{
	using T = HorizonCode::NodeType;
	switch (n.type)
	{
		case T::ConstBool:   return 22.0f;
		case T::ConstInt:
		case T::ConstFloat:
		case T::ConstVec2:   return 24.0f;
		case T::ConstColor:  return 22.0f;
		case T::ConstEnum:   return 24.0f;
		case T::ConstTransform: return 72.0f;   // three rows: position / rotation / scale
		case T::ConstString:
		{
			// Grow with the line count up to a cap; past that the field scrolls.
			int lines = 1;
			for (char c : n.s) if (c == '\n') ++lines;
			if (lines > 5) lines = 5;
			return 8.0f + (float)lines * 17.0f;
		}
		default: return 0.0f;
	}
}

bool drawLiteralNodeBody(HorizonCode::Node& n, bool& committed)
{
	using T = HorizonCode::NodeType;
	bool changed = false;
	ImGui::SetNextItemWidth(-FLT_MIN);   // fill the body width
	switch (n.type)
	{
		case T::ConstBool:
		{
			bool b = n.f[0] != 0.0f;
			if (ImGui::Checkbox("##litv", &b)) { n.f[0] = b ? 1.0f : 0.0f; changed = true; committed = true; }
			break;
		}
		case T::ConstEnum:
		{
			HE::EnumDef def;
			if (!HE::TypeRegistry::instance().getEnum(n.typeName, def) || def.entries.empty())
			{ ImGui::TextDisabled("(no definition)"); break; }
			const HE::EnumEntry* cur = def.findValue((int)n.f[0]);
			if (ImGui::BeginCombo("##litv", cur ? cur->name.c_str() : "(pick)"))
			{
				for (const auto& e : def.entries)
					if (ImGui::Selectable(e.name.c_str(), cur && cur->name == e.name))
					{ n.f[0] = (float)e.value; changed = true; committed = true; }
				ImGui::EndCombo();
			}
			break;
		}
		case T::ConstInt:
		{
			int v = (int)n.f[0];
			if (ImGui::InputInt("##litv", &v, 0, 0)) { n.f[0] = (float)v; changed = true; }
			committed |= ImGui::IsItemDeactivatedAfterEdit();
			break;
		}
		case T::ConstFloat:
		{
			float v = n.f[0];
			if (ImGui::InputFloat("##litv", &v, 0.0f, 0.0f, "%.4g")) { n.f[0] = v; changed = true; }
			committed |= ImGui::IsItemDeactivatedAfterEdit();
			break;
		}
		case T::ConstVec2:
		{
			float v[2] = { n.f[0], n.f[1] };
			if (ImGui::InputFloat2("##litv", v, "%.3g")) { n.f[0] = v[0]; n.f[1] = v[1]; changed = true; }
			committed |= ImGui::IsItemDeactivatedAfterEdit();
			break;
		}
		case T::ConstColor:
		{
			if (ImGui::ColorEdit4("##litv", n.f,
			        ImGuiColorEditFlags_NoInputs | ImGuiColorEditFlags_NoLabel | ImGuiColorEditFlags_AlphaBar))
				changed = true;
			committed |= ImGui::IsItemDeactivatedAfterEdit();
			break;
		}
		case T::ConstString:
		{
			if (ImGui::InputTextMultiline("##litv", &n.s, ImVec2(-FLT_MIN, -FLT_MIN),
			        ImGuiInputTextFlags_None))
				changed = true;
			committed |= ImGui::IsItemDeactivatedAfterEdit();
			break;
		}
		case T::ConstTransform:
		{
			auto row = [&](const char* lbl, glm::vec3& v)
			{
				ImGui::SetNextItemWidth(-FLT_MIN);
				if (ImGui::InputFloat3(lbl, &v.x, "%.3g")) changed = true;
				committed |= ImGui::IsItemDeactivatedAfterEdit();
			};
			row("##pos", n.tpos);   // position
			row("##rot", n.trot);   // rotation (euler degrees)
			row("##scl", n.tscl);   // scale
			break;
		}
		default: break;
	}
	return changed;
}

// ── Searchable menu: ranking + keyboard driving ──────────────────────────────
// One session at a time (the add-node palette and the drag-off menu are both
// popups and can never be open together), so the state is a single file-static.
//
// The ranking is settled at the END of a frame, once every entry has registered,
// and the highlight it produces is drawn on the NEXT one. That one-frame delay is
// what makes the whole thing work in immediate mode: an entry has to be drawn
// before we know whether something better comes after it — at 60 Hz the highlight
// simply appears to follow the typing.
//
// Enter normally picks within the same frame, EXCEPT when the query also changed
// in it (ImGui delivers a whole burst of queued keys at once, so a fast typer's
// last letter and their Enter can arrive together): the pick is then held over
// one frame, or it would insert whatever the PREVIOUS query had highlighted.
namespace
{
	struct SearchNav
	{
		std::string text;                 // raw search field contents
		std::string query;                // lowercased `text`, as ranked against
		std::string activeKey;            // the highlighted entry
		std::string bestKey;              // best-ranked entry seen this frame
		int         bestScore = INT_MAX;
		// Entries registered this frame, in order: the first keyCount of keys.
		// The strings outlive the frame so the next one assigns into their
		// capacity instead of allocating a string per row (EDT-909).
		std::vector<std::string> keys;
		std::size_t keyCount = 0;
		int  move        = 0;             // pending ↑/↓ steps from the search field
		bool enterQueued = false;         // Enter pressed; the highlight takes it next frame
		bool scrollTo    = false;         // bring the highlight into view
		bool refocus     = false;         // Enter deactivates the field — take it back
		bool queryDirty  = false;         // query edited this frame → re-pick the best match
		bool swallowEnter = false;        // Enter was already held when the menu opened
	};
	SearchNav s_nav;

	// ↑/↓ inside a single-line InputText are only delivered (and only taken away
	// from ImGui's own nav, which would otherwise walk the focus out of the field)
	// when the history flag is set — that is exactly what this callback is for.
	int searchNavCallback(ImGuiInputTextCallbackData* d)
	{
		if (d->EventFlag == ImGuiInputTextFlags_CallbackHistory)
			s_nav.move += (d->EventKey == ImGuiKey_UpArrow) ? -1 : 1;
		return 0;
	}

	// How well `lowerLabel` answers `q` — lower is better, ties go to whichever
	// entry the menu drew first. Entries that don't contain the query at all are
	// still rankable (a menu may list a whole category because the CATEGORY
	// matched), they just lose to every real match.
	int rankMatch(const std::string& lowerLabel, const std::string& q)
	{
		if (q.empty()) return 0;                       // no query → the first entry leads
		const size_t pos = lowerLabel.find(q);
		if (pos == std::string::npos) return 9000;
		if (lowerLabel.size() == q.size()) return 0;   // exact name
		const int extra = static_cast<int>(lowerLabel.size() - q.size()); // prefer the tighter fit
		if (pos == 0) return 100 + extra;                                 // "add" → "Add"
		const bool wordStart = !std::isalnum(static_cast<unsigned char>(lowerLabel[pos - 1]));
		if (wordStart) return 300 + static_cast<int>(pos) + extra;        // "vec" → "Make Vec2"
		return 600 + static_cast<int>(pos) + extra;                       // anywhere inside a word
	}
} // namespace

std::string searchMenuBegin(const char* id, const char* hint, float width)
{
	if (ImGui::IsWindowAppearing())
	{
		s_nav = SearchNav{};
		s_nav.scrollTo = true;
		// An Enter that is ALREADY held when the menu opens was never aimed at
		// this menu — it is a stuck key (a key-up the backend lost) or a press
		// carried over from whatever the user confirmed last. Honoring it would
		// insta-pick the default highlight the moment the popup appears, so
		// Enter is swallowed until the key has been seen released once.
		s_nav.swallowEnter = ImGui::IsKeyDown(ImGuiKey_Enter)
		                  || ImGui::IsKeyDown(ImGuiKey_KeypadEnter);
		ImGui::SetKeyboardFocusHere();
	}
	if (s_nav.swallowEnter && !ImGui::IsKeyDown(ImGuiKey_Enter)
	                       && !ImGui::IsKeyDown(ImGuiKey_KeypadEnter))
		s_nav.swallowEnter = false;
	// EnterReturnsTrue deactivates the field, so an Enter that picks nothing (no
	// match) would leave the user typing into a dead box — take the focus back.
	if (s_nav.refocus) { ImGui::SetKeyboardFocusHere(); s_nav.refocus = false; }

	ImGui::SetNextItemWidth(width);
	if (ImGui::InputTextWithHint(id, hint, &s_nav.text,
	        ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_CallbackHistory,
	        searchNavCallback))
	{ s_nav.enterQueued = !s_nav.swallowEnter; s_nav.refocus = true; }

	std::string q = s_nav.text;
	std::transform(q.begin(), q.end(), q.begin(),
		[](unsigned char c){ return (char)std::tolower(c); });
	s_nav.queryDirty = (q != s_nav.query);
	s_nav.query      = q;

	s_nav.keyCount = 0;
	s_nav.bestKey.clear();
	s_nav.bestScore = INT_MAX;
	return q;
}

bool searchMenuItem(const std::string& label, bool disabled)
{
	if (disabled) // never highlighted, never reachable by ↑/↓ or Enter
	{
		ImGui::Selectable(label.c_str(), false, ImGuiSelectableFlags_Disabled);
		return false;
	}

	// Rank on the VISIBLE text: an "##id" suffix disambiguates the ImGui id, it is
	// not part of what the user is searching for. Lowered into one buffer that
	// every row reuses.
	static std::string s_shown;
	s_shown.assign(label, 0, label.find("##"));
	std::transform(s_shown.begin(), s_shown.end(), s_shown.begin(),
		[](unsigned char c){ return (char)std::tolower(c); });
	const int score = rankMatch(s_shown, s_nav.query);
	if (score < s_nav.bestScore) { s_nav.bestScore = score; s_nav.bestKey = label; }
	if (s_nav.keyCount < s_nav.keys.size()) s_nav.keys[s_nav.keyCount] = label;
	else                                    s_nav.keys.push_back(label);
	++s_nav.keyCount;

	// The highlight still belongs to the previous query while the query is being
	// edited this frame, so an Enter that arrived with the keystroke waits.
	const bool highlighted = (label == s_nav.activeKey);
	bool picked = false;
	if (highlighted && s_nav.enterQueued && !s_nav.queryDirty)
	{ s_nav.enterQueued = false; picked = true; }

	if (highlighted) ImGui::PushStyleColor(ImGuiCol_Header, ImVec4(0.90f, 0.55f, 0.10f, 0.55f));
	const bool clicked = ImGui::Selectable(label.c_str(), highlighted);
	if (highlighted) ImGui::PopStyleColor();
	if (highlighted && s_nav.scrollTo) ImGui::SetScrollHereY(0.5f);

	return clicked || picked;
}

void searchMenuEnd()
{
	// Settle the highlight for the next frame. Editing the query re-picks the
	// best match (that IS the point); otherwise the highlight stays where it is
	// — including where ↑/↓ put it — as long as that entry is still listed.
	auto indexOf = [](const std::string& k) -> int {
		for (size_t i = 0; i < s_nav.keyCount; ++i)
			if (s_nav.keys[i] == k) return static_cast<int>(i);
		return -1; };

	bool scroll = false;
	int  idx    = indexOf(s_nav.activeKey);
	if (idx < 0 || s_nav.queryDirty)
	{
		s_nav.activeKey = s_nav.bestKey;
		idx             = indexOf(s_nav.activeKey);
		scroll          = true;
	}
	if (s_nav.move != 0 && s_nav.keyCount > 0)
	{
		idx = std::clamp(idx + s_nav.move, 0, static_cast<int>(s_nav.keyCount) - 1);
		s_nav.activeKey = s_nav.keys[static_cast<std::size_t>(idx)];
		scroll          = true;
	}
	s_nav.scrollTo = scroll;
	s_nav.move     = 0;
	// An Enter held over for the re-ranked highlight survives into the next frame;
	// one that simply found nothing to pick (empty list) must not linger.
	if (!s_nav.queryDirty) s_nav.enterQueued = false;
}

bool apiGroupAllowed(const char* apiId, const std::vector<const char*>& allowedGroups)
{
	return !apiId || HE::api::groupAllowed(apiId, allowedGroups);
}

namespace
{
	// Registry rows the PALETTE does not offer, though the row itself stays —
	// scripts and saved graphs still call them.
	//
	// "Core.Log.info" is the one case: the Print node does the same job, is a
	// proper node with an exec pass-through, and Lua/Python reach the row directly
	// as Engine.Core.Log.info. Two entries doing one thing is what this list
	// exists to stop; deleting the row instead would take the script binding with it.
	constexpr const char* kPaletteHidden[] = { "Core.Log.info" };

	bool paletteHidden(const char* id)
	{
		for (const char* h : kPaletteHidden)
			if (id && std::strcmp(id, h) == 0) return true;
		return false;
	}

	// One place for "does this row belong in the menu right now", so the listing
	// and the category scan below can never disagree about it.
	bool apiRowMatches(const HE::api::ApiFn& fn, const std::string& lowerQuery,
	                   const std::vector<const char*>& allowedGroups)
	{
		if (paletteHidden(fn.id))                      return false;
		if (!apiGroupAllowed(fn.id, allowedGroups))    return false;
		if (lowerQuery.empty())                        return true;
		// Case-insensitive "contains", in place: this runs per registry row and
		// frame while the palette is open, and lowering three copies of every
		// row's names was three allocations each (EDT-909).
		const auto has = [&lowerQuery](const char* hay)
		{
			if (!hay) return false;
			const std::size_t n = lowerQuery.size();
			for (const char* h = hay; *h; ++h)
			{
				std::size_t i = 0;
				while (i < n && h[i] &&
				       static_cast<char>(std::tolower(static_cast<unsigned char>(h[i]))) == lowerQuery[i])
					++i;
				if (i == n) return true;
			}
			return false;
		};
		const char* shown = fn.displayName ? fn.displayName : fn.id;
		return has(shown) || has(fn.id) || has(fn.category);
	}
} // namespace

std::vector<const char*> engineApiCategories(const std::string& lowerQuery,
                                             const std::vector<const char*>& allowedGroups)
{
	std::vector<const char*> out;
	for (const HE::api::ApiFn& fn : HE::api::registry())
	{
		if (!apiRowMatches(fn, lowerQuery, allowedGroups)) continue;
		bool seen = false;
		for (const char* c : out) if (std::strcmp(c, fn.category) == 0) { seen = true; break; }
		if (!seen) out.push_back(fn.category);
	}
	return out;
}

std::string drawEngineApiMenu(const std::string& lowerQuery,
                              const std::vector<const char*>& allowedGroups,
                              const char* onlyCategory,
                              bool* headerDrawn)
{
	std::string picked;
	const char* header = nullptr; // current category header, drawn lazily
	for (const HE::api::ApiFn& fn : HE::api::registry())
	{
		if (onlyCategory && std::strcmp(fn.category, onlyCategory) != 0) continue;
		if (!apiRowMatches(fn, lowerQuery, allowedGroups)) continue;
		const char* shown = fn.displayName ? fn.displayName : fn.id; // readable name
		// Shared header: the caller already drew (or is about to draw) one for
		// this section, so only the flag is touched.
		if (headerDrawn)
		{
			if (!*headerDrawn)
			{ ImGui::TextDisabled("%s", onlyCategory ? onlyCategory : fn.category); *headerDrawn = true; }
		}
		else if (!header || std::strcmp(header, fn.category) != 0)
		{ ImGui::TextDisabled("%s", fn.category); header = fn.category; }
		// Unique ImGui id via the stable api id (display names may repeat later).
		// One buffer for every row's label.
		static std::string s_label;
		s_label.assign(shown);
		s_label += "##";
		s_label += fn.id;
		if (searchMenuItem(s_label)) picked = fn.id;
		if (ImGui::IsItemHovered())
		{
			// Same self-documentation as the canvas hover: build the EngineCall
			// node this pick would create and show its full tooltip.
			HorizonCode::Node tmp;
			tmp.type = HorizonCode::NodeType::EngineCall;
			tmp.s = fn.id; tmp.hasArg = fn.isExec;
			for (const auto& p : fn.params)  tmp.params.push_back(HE::api::toFuncParam(p));
			for (const auto& r : fn.results) tmp.results.push_back(HE::api::toFuncParam(r));
			if (ImGui::BeginTooltip())
			{
				// Scoped: PopTextWrapPos acts on the CURRENT window, and EndTooltip
				// switches back to the menu underneath — an unscoped guard would push
				// on the tooltip and pop on the menu, which is the "too many times"
				// error the add menu showed.
				{
					EditorWidgets::WrapText wrap(ImGui::GetFontSize() * 35.0f);
					drawNodeDoc(tmp);
				}
				ImGui::EndTooltip();
			}
		}
	}
	return picked;
}

std::string engineCallTitle(const std::string& apiId)
{
	if (const HE::api::ApiFn* fn = HE::api::find(apiId))
		if (fn->displayName) return fn->displayName;
	if (apiId.empty()) return "Engine Call";
	// A node of an old graph: say where it went (no automatic rewrite).
	const std::string hint = HE::api::replacementHint(apiId);
	return hint.empty() ? apiId : apiId + " (" + hint + ")";
}

std::string castTargetLabel(const std::string& targetKey)
{
	if (targetKey.empty()) return {};
	// An engine class is already its own label (the match is exact, and an asset
	// path can never be one); a class asset shows as its file stem, the name the
	// content browser and the class tab use for it too.
	if (HorizonCode::findEngineClass(targetKey)) return targetKey;
	return std::filesystem::path(targetKey).stem().string();
}

std::string assetNodeTitle(const char* base, const std::string& assetPath)
{
	const std::string fallback = base ? base : "";
	if (assetPath.empty()) return fallback;
	const std::string stem = std::filesystem::path(assetPath).stem().string();
	return stem.empty() ? fallback : (fallback + ": " + stem);
}

std::string castTitle(const std::string& targetKey)
{
	const std::string label = castTargetLabel(targetKey);
	return label.empty() ? std::string("Cast") : ("Cast To " + label);
}

void setCastTarget(HorizonCode::Node& n, const std::string& targetKey)
{
	n.s = targetKey;
	const std::string label = castTargetLabel(targetKey);
	n.params.clear();
	if (!label.empty())
	{
		HorizonCode::FuncParam p;
		p.name = "As " + label;
		p.type = HorizonCode::PinType::Ref;
		n.params.push_back(std::move(p));
	}
}

bool drawStructDefaultEditor(HorizonCode::Variable& v)
{
	using P = HorizonCode::PinType; using V = HorizonCode::Value;
	HE::Ed::Help::Scope helpScope("HorizonCode Default Value");
	HE::StructDef def;
	ImGui::SeparatorText("Default");
	if (v.typeName.empty() || !HE::TypeRegistry::instance().getStruct(v.typeName, def))
	{ ImGui::TextDisabled("(no definition)"); return false; }
	if (def.fields.empty())
	{ ImGui::TextDisabled("The struct has no fields yet."); return false; }

	ImGui::TextDisabled("Per-field defaults for THIS graph's variable.");
	ImGui::TextDisabled("Untouched fields follow the struct's own defaults.");

	// The two lines above are prose and wrap with whatever the host pane pushed —
	// which is right for them and wrong for everything below. What follows is a
	// two-column table: the field name, then SameLine(140.0f), then the field's
	// editor or a parenthetical saying why there isn't one. Both hosts (the Level
	// Script / Game Instance sidebar at 220 px, the widget graph's details pane)
	// push a wrap position on their whole pane for their explanatory text, and it
	// reaches in here: from x = 140 in a 220 px sidebar the note "(array — seeds
	// from the field's own default)" had some 60 px to wrap in and came out as a
	// five-line ragged sliver, so one field occupied five rows of a table that is
	// read by scanning the left column.
	//
	// So the table opts out for its whole length. The column is positive rather
	// than the negative value ImGui reads as "never wrap": negative is also how
	// SetNextItemWidth's "N pixels in from the right" is spelled, and a guard
	// carrying one cannot be told apart from that idiom pasted in by mistake —
	// which is a guard that silently does nothing. A column past any pane this is
	// drawn in says the same thing and can only mean it.
	constexpr float kNoWrapColumn = 1.0e6f;
	EditorWidgets::WrapText rowsClipRatherThanWrap(kNoWrapColumn);

	bool changed = false;
	for (const HE::StructField& f : def.fields)
	{
		ImGui::PushID(f.name.c_str());
		// A field renamed since this graph was loaded still finds its override
		// under the former name; an edit or Reset moves it off that key.
		const std::string key = def.storedKey(f,
			[&v](const std::string& k) { return v.structDefaults.count(k) != 0; });
		auto it = v.structDefaults.find(key);
		const bool overridden = it != v.structDefaults.end();

		ImGui::AlignTextToFramePadding();
		ImGui::TextUnformatted(f.name.c_str());
		ImGui::SameLine(140.0f);

		// Nested structs and arrays keep their own defaults in v1 — overriding
		// them per graph needs a nested editor, which this row can't be.
		if (f.isArray || f.type == P::Struct)
		{
			ImGui::TextDisabled(f.isArray ? "(array — seeds from the field's own default)"
			                              : "(struct — seeds from its own defaults)");
			ImGui::PopID();
			continue;
		}

		// Seed the editable copy from the current effective value the first time
		// this field is touched, so editing starts where the default is.
		V edit = overridden ? it->second : f.defaultValue;
		edit.type = f.type;
		bool touched = false;
		ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x - 76.0f);
		switch (f.type)
		{
			case P::Float:  if (ImGui::DragFloat("##sd", &edit.f, 0.1f)) touched = true; break;
			case P::Double: if (ImGui::DragScalar("##sd", ImGuiDataType_Double, &edit.d, 0.1f)) touched = true; break;
			case P::Int:    if (ImGui::DragInt("##sd", &edit.i)) touched = true; break;
			case P::Bool:   if (ImGui::Checkbox("##sd", &edit.b)) touched = true; break;
			case P::String: ImGui::InputText("##sd", &edit.s);
			                if (ImGui::IsItemDeactivatedAfterEdit()) touched = true; break;
			case P::Vec2:   if (ImGui::DragFloat2("##sd", &edit.v2.x, 0.1f)) touched = true; break;
			case P::Color:  if (ImGui::ColorEdit4("##sd", &edit.col.x,
			                        ImGuiColorEditFlags_NoInputs | ImGuiColorEditFlags_AlphaBar)) touched = true; break;
			// Number fields, not a colour picker: a vector is a magnitude and a
			// direction, and the picker clamps to 0..1 with no way to type a
			// negative. That gap is exactly why vectors were not authorable.
			case P::Vec3:   if (ImGui::DragFloat3("##sd", &edit.v3.x, 0.1f)) touched = true; break;
			case P::Vec4:   if (ImGui::DragFloat4("##sd", &edit.v4.x, 0.1f)) touched = true; break;
			case P::Transform:
				if (ImGui::DragFloat3("Pos##sd", &edit.tpos.x, 0.1f))  touched = true;
				EditorWidgets::helpForLabel("Pos##sd");
				if (ImGui::DragFloat3("Rot##sd", &edit.trot.x, 0.5f))  touched = true;
				EditorWidgets::helpForLabel("Rot##sd");
				if (ImGui::DragFloat3("Scl##sd", &edit.tscl.x, 0.05f)) touched = true;
				EditorWidgets::helpForLabel("Scl##sd");
				break;
			case P::Enum:
			{
				// Stored as the entry NAME, like every other enum default.
				HE::EnumDef ed;
				if (!HE::TypeRegistry::instance().getEnum(f.typeName, ed) || ed.entries.empty())
				{ ImGui::TextDisabled("(no enum definition)"); break; }
				std::string cur = !edit.s.empty() ? edit.s
				                : (!f.defaultValue.s.empty() ? f.defaultValue.s
				                                             : ed.entries.front().name);
				if (const HE::EnumEntry* live = ed.findEntry(cur)) cur = live->name;   // renamed entry
				if (ImGui::BeginCombo("##sd", cur.c_str()))
				{
					for (const auto& en : ed.entries)
						if (ImGui::Selectable(en.name.c_str(), en.name == cur))
						{ edit.s = en.name; touched = true; }
					ImGui::EndCombo();
				}
				break;
			}
			default: ImGui::TextDisabled("\xe2\x80\x94"); break;
		}
		if (touched)
		{
			if (overridden && key != f.name) v.structDefaults.erase(key);
			v.structDefaults[f.name] = edit;
			changed = true;
		}

		ImGui::SameLine();
		if (overridden)
		{
			if (EditorWidgets::smallButton("Reset")) { v.structDefaults.erase(key); changed = true; }
		}
		else
		{
			ImGui::TextDisabled("(default)");
		}
		ImGui::PopID();
	}
	return changed;
}

bool drawArraySlotsEditor(std::vector<HorizonCode::Value>& items,
                          HorizonCode::PinType elemType, const std::string& elemTypeName)
{
	using P = HorizonCode::PinType; using V = HorizonCode::Value;
	bool changed = false;
	HE::Ed::Help::Scope helpScope("HorizonCode Default Value");
	ImGui::TextDisabled("%d element%s seed the array on creation.",
	                    (int)items.size(), items.size() == 1 ? "" : "s");
	int removeIdx = -1;
	for (size_t i = 0; i < items.size(); ++i)
	{
		V& it = items[i];
		ImGui::PushID((int)i);
		ImGui::Text("%d", (int)i);
		ImGui::SameLine(28.0f);
		// Leave room for the remove button on the right.
		ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x - 30.0f);
		switch (elemType)
		{
			case P::Float:  if (ImGui::DragFloat("##el", &it.f, 0.1f)) changed = true; break;
			case P::Double: if (ImGui::DragScalar("##el", ImGuiDataType_Double, &it.d, 0.1f)) changed = true; break;
			case P::Int:  { int tmp = it.i; if (ImGui::DragInt("##el", &tmp)) { it.i = tmp; changed = true; } break; }
			case P::Bool: { bool b = it.b; if (ImGui::Checkbox("##el", &b)) { it.b = b; changed = true; } break; }
			case P::String: ImGui::InputText("##el", &it.s);
			                if (ImGui::IsItemDeactivatedAfterEdit()) changed = true; break;
			case P::Vec2:   if (ImGui::DragFloat2("##el", &it.v2.x, 0.1f)) changed = true; break;
			case P::Color:  if (ImGui::ColorEdit4("##el", &it.col.x)) changed = true; break;
			case P::Vec3:   if (ImGui::DragFloat3("##el", &it.v3.x, 0.1f)) changed = true; break;
			case P::Vec4:   if (ImGui::DragFloat4("##el", &it.v4.x, 0.1f)) changed = true; break;
			case P::Transform:
				if (ImGui::DragFloat3("Pos##el", &it.tpos.x, 0.1f))  changed = true;
				EditorWidgets::helpForLabel("Pos##el");
				if (ImGui::DragFloat3("Rot##el", &it.trot.x, 0.5f))  changed = true;
				EditorWidgets::helpForLabel("Rot##el");
				if (ImGui::DragFloat3("Scl##el", &it.tscl.x, 0.05f)) changed = true;
				EditorWidgets::helpForLabel("Scl##el");
				break;
			case P::Enum:
			{
				// Slots persist the entry NAME, like every other enum default.
				HE::EnumDef ed;
				if (!HE::TypeRegistry::instance().getEnum(elemTypeName, ed) || ed.entries.empty())
				{ ImGui::TextDisabled("(no enum definition)"); break; }
				const std::string cur = it.s.empty() ? ed.entries.front().name : it.s;
				if (ImGui::BeginCombo("##el", cur.c_str()))
				{
					for (const auto& en : ed.entries)
						if (ImGui::Selectable(en.name.c_str(), en.name == cur))
						{ it.s = en.name; changed = true; }
					ImGui::EndCombo();
				}
				break;
			}
			case P::Struct: ImGui::TextDisabled("(struct — seeds from its own defaults)"); break;
			case P::Ref:    ImGui::TextDisabled("(object — resolved at runtime)"); break;
			default: break;
		}
		ImGui::SameLine();
		if (EditorWidgets::dangerSmallButton("\xc3\x97")) removeIdx = (int)i;
		ImGui::PopID();
	}
	if (removeIdx >= 0)
	{
		items.erase(items.begin() + removeIdx);
		changed = true;
	}
	// The list has no fixed length: slots are added and removed freely here, and
	// at runtime Array Append/Insert/Remove grow and shrink it the same way.
	if (EditorWidgets::button("+ Add Slot"))
	{
		V nv; nv.type = elemType; nv.typeName = elemTypeName;  // per-type zeros (scale 1)
		items.push_back(std::move(nv));
		changed = true;
	}
	return changed;
}

bool drawArrayDefaultEditor(HorizonCode::Variable& v)
{
	ImGui::SeparatorText("Default");
	if (v.kind() == HorizonCode::ContainerKind::Map)
	{
		// A map's authored pairs are not editable here yet — see
		// docs/horizoncode-containers-plan.md §3. The declaration is complete
		// (the storage, the JSON and the seeding all handle authored pairs);
		// what is missing is a two-column slot editor. A graph fills the map.
		EditorWidgets::WrapText wrap;
		ImGui::TextDisabled("Starts empty — a map's pairs are not authorable here yet. "
		                    "Fill it with Map Set.");
		return false;
	}
	if (v.kind() == HorizonCode::ContainerKind::Set)
		ImGui::TextDisabled("Duplicates collapse to the first occurrence.");
	return drawArraySlotsEditor(v.defaultItems, v.type, v.typeName);
}

namespace
{
	// Resolve a unified pin to its data-in index + descriptor (or -1 when the
	// pin isn't a data input).
	int dataInIndexOf(const HorizonCode::Node& n, int unifiedPin, HorizonCode::PinDesc& outDesc)
	{
		const HorizonCode::NodeSig s = HorizonCode::signatureOf(n);
		const int dataIn0 = (int)(s.execIns.size() + s.execOuts.size());
		const int di = unifiedPin - dataIn0;
		if (di < 0 || di >= (int)s.dataIns.size()) return -1;
		outDesc = s.dataIns[di];
		return di;
	}

	// Is this data-in the Target pin of an engine row that stands in the caller
	// for it when it is left empty? The registry is asked rather than a list kept
	// here — the rule is set in ONE post-pass over the table (EngineApi.cpp), and
	// a second list here is how the editor would come to disagree with the engine
	// about which nodes have it.
	bool pinDefaultsToSelf(const HorizonCode::Node& n, int dataInIndex)
	{
		if (n.type != HorizonCode::NodeType::EngineCall || dataInIndex < 0) return false;
		const HE::api::ApiFn* fn = HE::api::find(n.s);
		return fn && dataInIndex < (int)fn->params.size() &&
		       fn->params[(size_t)dataInIndex].selfDefault;
	}
}

bool pinSupportsInlineDefault(const HorizonCode::Node& n, int unifiedPin)
{
	using P = HorizonCode::PinType;
	HorizonCode::PinDesc pd{};
	const int di = dataInIndexOf(n, unifiedPin, pd);
	if (di < 0 || pd.isArray) return false;
	return pd.type == P::Bool || pd.type == P::Int ||
	       pd.type == P::Float || pd.type == P::Double || pd.type == P::String ||
	       pd.type == P::Enum;
}

float pinInlineEditorWidth(const HorizonCode::Node& n, int unifiedPin)
{
	using P = HorizonCode::PinType;
	HorizonCode::PinDesc pd{};
	const int di = dataInIndexOf(n, unifiedPin, pd);
	if (di < 0) return 0.0f;
	// A number is happy in the default slot. A NAME is not: it has
	// to be readable to be checkable, and as a dropdown it also has an arrow to
	// put somewhere. Wide enough for "Ping Pong" and most element names, capped
	// because a node is not a panel — the list that opens is sized to its
	// entries, so a long path is one click from being read in full. An enum
	// entry is a name too (its dropdown is the same control the String case
	// uses once it has a list), so it gets the same width.
	if (pd.type == P::String || pd.type == P::Enum) return 112.0f;
	// A checkbox is a square the height of the label (13 + 2 × 1 padding); a
	// number-box slot around it only made the node wider.
	if (pd.type == P::Bool) return 16.0f;
	return 0.0f;
}

void drawPinDefaultEditor(HorizonCode::Node& n, int unifiedPin, bool& committed,
                          const ParamChoices& choices, const ParamHasChoices& hasChoices)
{
	using P = HorizonCode::PinType; using V = HorizonCode::Value;
	HorizonCode::PinDesc pd{};
	const int di = dataInIndexOf(n, unifiedPin, pd);
	if (di < 0) return;
	// The Target pin of a character verb. A number box here was never any use:
	// entity ids are minted at run time and differ between two starts of the same
	// scene, so no literal an author can type into it is ever the right one — you
	// wire it, or you mean yourself. So the pin says which of the two it is doing
	// instead of offering a zero to drag.
	// A literal someone did type stays visible and editable — hiding a value that
	// is still being used would be the worse half of this.
	if (pinDefaultsToSelf(n, di) &&
	    (n.pinDefaults.find(di) == n.pinDefaults.end() || n.pinDefaults[di].i == 0))
	{
		ImGui::AlignTextToFramePadding();   // on the label's baseline, not above it
		ImGui::TextDisabled("Self");
		if (ImGui::IsItemHovered())
			ImGui::SetTooltip("Empty means the entity this object sits on.\n"
			                  "Wire another entity in to act on that one instead.");
		return;
	}
	// A pin shown for the first time starts at the registry's default, not at 0
	// (ApiParam::def): drawing it is what writes the value into the graph.
	// An Int pin takes one too when it is not 0 (a query's layerMask: 0 sees nothing).
	if (n.pinDefaults.find(di) == n.pinDefaults.end() && (pd.type == P::Float || pd.type == P::Int) &&
	    n.type == HorizonCode::NodeType::EngineCall)
		if (const HE::api::ApiFn* fn = HE::api::find(n.s); fn && di < (int)fn->params.size())
		{
			const float d = fn->params[(size_t)di].def;
			if (pd.type == P::Float) n.pinDefaults[di] = V::ofFloat(d);
			else if (d != 0.0f)      n.pinDefaults[di] = V::ofInt(static_cast<int>(d));
		}
	// The stored default keeps the PIN's type (retypes re-seed on next edit).
	V& v = n.pinDefaults[di];
	// Float → Double keeps the number: the datetime/fs rows moved from one to
	// the other, and a literal typed into one of those pins before then is still
	// what its author meant.
	if (v.type == P::Float && pd.type == P::Double) { const float f = v.f; v = V::ofDouble(f); }
	if (v.type != pd.type) { v = V{}; v.type = pd.type; }
	// No SetNextItemWidth here: the canvas pushed the width of the slot it gave
	// us (GraphEditor), and "fill the window" would lay the widget out across
	// the whole canvas to be clipped back to a stub — the arrow first.
	switch (pd.type)
	{
		case P::Bool:
			if (ImGui::Checkbox("##pd", &v.b)) committed = true;
			break;
		case P::Int:
		{
			int tmp = v.i;
			if (ImGui::DragInt("##pd", &tmp)) v.i = tmp;
			committed |= ImGui::IsItemDeactivatedAfterEdit();
			break;
		}
		case P::Float:
			ImGui::DragFloat("##pd", &v.f, 0.1f, 0.0f, 0.0f, "%.3g");
			committed |= ImGui::IsItemDeactivatedAfterEdit();
			break;
		case P::Double:
			// %.0f rather than %.3g: the numbers on these pins are epoch seconds
			// and byte counts, which %g would show as 1.76e+09 — the very
			// rounding this type exists to avoid, just on screen instead.
			ImGui::DragScalar("##pd", ImGuiDataType_Double, &v.d, 1.0f, nullptr, nullptr, "%.0f");
			committed |= ImGui::IsItemDeactivatedAfterEdit();
			break;
		case P::String:
		{
			// A list where there is one, a text box where there is not. The
			// pick lands in the same place the typing would have, so nothing
			// downstream can tell which control wrote it.
			//
			// Every visible pin asks this every frame, so with `hasChoices` the
			// list itself is only built in a frame the dropdown is open (EDT-1002);
			// without it the old way stands — fetch, and an empty list is a no.
			std::vector<std::string> opts;
			bool listed = false;
			if (hasChoices) listed = choices && hasChoices(n, pd.name);
			else
			{
				if (choices) opts = choices(n, pd.name);
				listed = !opts.empty();
			}
			if (!listed)
			{
				ImGui::InputText("##pd", &v.s);
				committed |= ImGui::IsItemDeactivatedAfterEdit();
				break;
			}
			// The CURRENT value previews even when the list does not hold it: a
			// name authored before the list existed, or one whose asset has
			// since been renamed, has to stay readable. Hiding it would be the
			// second half of the bug this control is here to prevent.
			HE::Ed::Help::Scope helpScope("Node Parameter");
			const bool open = ImGui::BeginCombo("##pd", v.s.empty() ? "(pick one)" : v.s.c_str());
			// The pin has no visible label, so the tooltip is looked up under the
			// PARAMETER's name — "animation" asks for "Node Parameter/Animation".
			// A parameter with no entry simply has no tooltip, which is what it
			// had when it was a text box.
			if (!open)
			{
				std::string label = pd.name;
				if (!label.empty()) label[0] = (char)std::toupper((unsigned char)label[0]);
				EditorWidgets::helpForLabel(label.c_str());
			}
			if (open)
			{
				if (hasChoices) opts = choices(n, pd.name);
				for (const std::string& o : opts)
					if (ImGui::Selectable(o.c_str(), v.s == o)) { v.s = o; committed = true; }
				ImGui::EndCombo();
			}
			break;
		}
		case P::Enum:
		{
			// Same control as a Const/Make Enum literal's node body (drawLiteralNodeBody)
			// — the definition's entry names — just anchored to this pin instead of a
			// separate literal node. Keyed on the PIN's typeName, not the stored value's:
			// a struct-field or variable pin can be repointed to a different enum asset,
			// and a stale index from the old one is worse read as "(pick)" again than as
			// whatever entry happens to share its number in the new definition.
			const std::string tn = pd.typeName ? pd.typeName : std::string();
			if (v.typeName != tn) { v = V{}; v.type = P::Enum; v.typeName = tn; }
			if (tn.empty()) { ImGui::TextDisabled("(no type)"); break; }
			HE::EnumDef def;
			if (!HE::TypeRegistry::instance().getEnum(tn, def) || def.entries.empty())
			{ ImGui::TextDisabled("(no definition)"); break; }
			const HE::EnumEntry* cur = def.findValue(v.i);
			if (ImGui::BeginCombo("##pd", cur ? cur->name.c_str() : "(pick)"))
			{
				for (const auto& e : def.entries)
					if (ImGui::Selectable(e.name.c_str(), cur && cur->name == e.name))
					{ v.i = e.value; committed = true; }
				ImGui::EndCombo();
			}
			break;
		}
		default: break;
	}
}

// Both of these used to be their own combo on the node's BODY, under a pin that
// still had a text box beside it — two controls for one value, one of which was
// the error-prone kind. They are lists like every other list now, drawn at the
// pin itself (engineParamChoices), and what is left of them is the sentence that
// explains where the entries come from.
const char* engineParamHint(const HorizonCode::Node& n)
{
	if (n.type != HorizonCode::NodeType::EngineCall) return nullptr;
	if (n.s.rfind("World.Level.", 0) == 0)
		return "Levels come from the project and are packed and\nresolved by this exact string.";
	if (n.s.rfind("save.", 0) == 0)
		return "Fields come from the project's default SaveGame\nTemplate, filtered to what this call can carry.";
	return nullptr;
}

namespace
{
	// Where a parameter's list comes from — decided on names alone, no I/O. Both
	// engineParamChoices and engineParamHasChoices start here, so "has a list"
	// and "the list is not empty" cannot disagree: if they did, a pin would flip
	// between a text box and an empty dropdown.
	enum class ChoiceSource { None, Vocabulary, Scenes, Assets, SaveFields, AudioBuses };
	struct ParamSource { ChoiceSource from = ChoiceSource::None; HE::AssetType type = HE::AssetType::Unknown; };

	std::function<std::vector<std::string>()>& audioBusSource()
	{
		static std::function<std::vector<std::string>()> s;
		return s;
	}

	ParamSource paramSourceOf(const HorizonCode::Node& n, const std::string& param)
	{
		using S = ChoiceSource;
		if (n.type != HorizonCode::NodeType::EngineCall || param.empty()) return {};
		const std::string& row = n.s;
		// A typed asset pin (Thema 360, typeName "asset:<AssetType>") says itself
		// what it takes — before the name rules below, which are the older rows'.
		for (const HorizonCode::FuncParam& p : n.params)
		{
			if (p.name == param && p.typeName == HE::api::kAudioBusTypeName) return { S::AudioBuses };
			if (p.name != param || p.typeName.rfind("asset:", 0) != 0) continue;
			const std::string kind = p.typeName.substr(6);
			if (kind == HE::assetTypeName(HE::AssetType::Scene)) return { S::Scenes };
			for (uint32_t t = 1; t <= static_cast<uint32_t>(HE::AssetType::CameraShake); ++t)
				if (kind == HE::assetTypeName(static_cast<HE::AssetType>(t)))
					return { S::Assets, static_cast<HE::AssetType>(t) };
			return {};
		}
		auto startsWith = [&row](const char* p){ return row.rfind(p, 0) == 0; };
		if (param == "easing" || param == "direction" ||
		    (param == "mode" && row == "theme.setMode") ||
		    (param == "button" && row == "input.gamepadButton") ||
		    (param == "axis" && row == "input.gamepadAxis"))
			return { S::Vocabulary };
		if (param == "class")       return { S::Assets, HE::AssetType::HorizonCodeClass };
		if (param == "widgetAsset") return { S::Assets, HE::AssetType::Widget };
		if (param == "themeAsset")  return { S::Assets, HE::AssetType::Theme };
		if (param == "asset" && startsWith("audio.")) return { S::Assets, HE::AssetType::Audio };
		if (param == "field" && startsWith("save.")) return { S::SaveFields };
		return {};
	}

	// The engine's own closed vocabularies.
	std::vector<std::string> vocabularyChoices(const std::string& row, const std::string& param)
	{
		std::vector<std::string> out;
		if (param == "easing")
		{
			for (int i = 0; i < (int)HE::UIEase::COUNT; ++i)
				out.push_back(HE::uiEaseName((HE::UIEase)i));
		}
		else if (param == "direction")
		{
			for (int i = 0; i < (int)HE::UIAnimDirection::COUNT; ++i)
				out.push_back(HE::uiAnimDirectionName((HE::UIAnimDirection)i));
		}
		else if (param == "mode" && row == "theme.setMode")
		{
			// The three ScriptApi::setThemeMode accepts, and the third is the point:
			// "System" is a rule, not a colour.
			out = { "Light", "Dark", "System" };
		}
		// Asked of SDL rather than written out here: these names are ITS spelling
		// ("dpup", "lefttrigger"), and a second copy would be a list that drifts.
		else if (param == "button" && row == "input.gamepadButton")
		{
			for (int i = 0; i < SDL_GAMEPAD_BUTTON_COUNT; ++i)
				if (const char* s = SDL_GetGamepadStringForButton((SDL_GamepadButton)i)) out.push_back(s);
		}
		else if (param == "axis" && row == "input.gamepadAxis")
		{
			for (int i = 0; i < SDL_GAMEPAD_AXIS_COUNT; ++i)
				if (const char* s = SDL_GetGamepadStringForAxis((SDL_GamepadAxis)i)) out.push_back(s);
		}
		return out;
	}

	// The fields of the project's default SaveGame Template that a save.* call
	// can carry. The accessor's TYPE decides which fields it may touch: Get Saved
	// Number offers the numbers, and offering it a string field would be
	// offering a call that cannot work.
	//
	// The template's JSON is parsed once per change of its text, not once per
	// frame and pin: the pin asks every frame whether it has a list. Keyed on the
	// text itself, so an unsaved edit in the template's own tab shows up as it
	// always did, and the cache cannot answer for another project's template.
	// The template's parsed schema, or null when there is no project, no default
	// template or no such asset.
	const HE::StructDef* saveSchema(ContentManager* cm)
	{
		const std::string tpl = HE::api::save::defaultTemplate();
		if (!cm || tpl.empty()) return nullptr;
		const SaveGameTemplateAsset* a = cm->getSaveGameTemplate(cm->loadAsset(tpl));
		if (!a) return nullptr;
		static std::string    s_json;
		static HE::StructDef  s_schema;
		static bool           s_parsed = false;
		if (!s_parsed || s_json != a->json)
		{
			s_json   = a->json;   // copied before the parse: `a` is only good until the next load
			s_schema = HE::StructDef{};
			s_parsed = true;
			if (!HE::TypeRegistry::structFromJson(s_json, s_schema)) s_schema = HE::StructDef{};
		}
		return &s_schema;
	}

	bool acceptsSaveField(const std::string& row, const HE::StructField& f)
	{
		using P = HorizonCode::PinType;
		if (f.isArray) return false;
		if (row == "save.getNumber" || row == "save.setNumber")
			return f.type == P::Float || f.type == P::Int || f.type == P::Enum;
		if (row == "save.getString" || row == "save.setString") return f.type == P::String;
		if (row == "save.getBool"   || row == "save.setBool")   return f.type == P::Bool;
		if (row == "save.getStruct" || row == "save.setStruct") return f.type == P::Struct;
		return true;
	}

	std::vector<std::string> saveFieldChoices(const std::string& row, ContentManager* cm)
	{
		std::vector<std::string> out;
		const HE::StructDef* schema = saveSchema(cm);
		if (!schema) return out;
		for (const auto& f : schema->fields)
			if (acceptsSaveField(row, f)) out.push_back(f.name);
		return out;
	}

	// Same answer as !saveFieldChoices(...).empty(), without the list: the pin asks
	// this every frame.
	bool hasSaveFields(const std::string& row, ContentManager* cm)
	{
		const HE::StructDef* schema = saveSchema(cm);
		return schema && std::any_of(schema->fields.begin(), schema->fields.end(),
			[&row](const HE::StructField& f){ return acceptsSaveField(row, f); });
	}

	// Same answer as !vocabularyChoices(...).empty(). The UI vocabularies are
	// closed enums, so only SDL's spellings still need asking.
	bool hasVocabulary(const std::string& row, const std::string& param)
	{
		if (param == "easing")    return (int)HE::UIEase::COUNT > 0;
		if (param == "direction") return (int)HE::UIAnimDirection::COUNT > 0;
		if (param == "mode")      return row == "theme.setMode";
		return !vocabularyChoices(row, param).empty();
	}
}

bool engineParamHasChoices(const HorizonCode::Node& n, const std::string& param,
                           ContentManager* cm)
{
	const ParamSource src = paramSourceOf(n, param);
	switch (src.from)
	{
		case ChoiceSource::None:       return false;
		case ChoiceSource::Vocabulary: return hasVocabulary(n.s, param);
		case ChoiceSource::Scenes:     return cm && !cm->sceneFiles()->empty();
		case ChoiceSource::Assets:     return cm && !cm->assetFiles(src.type)->empty();
		case ChoiceSource::SaveFields: return hasSaveFields(n.s, cm);
		case ChoiceSource::AudioBuses: return static_cast<bool>(audioBusSource());
	}
	return false;
}

void setAudioBusSource(std::function<std::vector<std::string>()> source)
{
	audioBusSource() = std::move(source);
}

std::vector<std::string> engineParamChoices(const HorizonCode::Node& n,
                                            const std::string& param, ContentManager* cm)
{
	std::vector<std::string> out;
	const ParamSource src = paramSourceOf(n, param);
	// A path that is typed is a path that is one rename away from loading
	// nothing, and the failure is silent in every one of the project cases.
	switch (src.from)
	{
		case ChoiceSource::None: break;
		case ChoiceSource::Vocabulary: out = vocabularyChoices(n.s, param); break;
		case ChoiceSource::Scenes:
			if (cm) for (const auto& s : *cm->sceneFiles()) out.push_back(s.path);
			break;
		case ChoiceSource::Assets:
			if (cm) for (const auto& a : *cm->assetFiles(src.type)) out.push_back(a.path);
			break;
		case ChoiceSource::SaveFields: out = saveFieldChoices(n.s, cm); break;
		case ChoiceSource::AudioBuses: if (audioBusSource()) out = audioBusSource()(); break;
	}
	return out;
}

int dragMatchPinOn(const HorizonCode::Node& n, HorizonCode::PinType dragType,
                   HorizonCode::ContainerKind dragCtr, bool srcIsInput, bool srcIsExec)
{
	const HorizonCode::NodeSig s = HorizonCode::signatureOf(n);
	const int eIn = (int)s.execIns.size(), eOut = (int)s.execOuts.size();
	const int dIn = (int)s.dataIns.size();
	if (srcIsExec)
	{
		if (srcIsInput) return eOut ? eIn : -1;   // feed the dragged exec-in ← first exec-out
		return eIn ? 0 : -1;                       // dragged exec-out → first exec-in
	}
	// "Matching" is what Graph::connect accepts, which now includes the
	// elementary conversions — a Float output does fit an Int input.
	if (srcIsInput)                                // dragged data-in ← a matching data-out
	{
		for (size_t i = 0; i < s.dataOuts.size(); ++i)
			if (HorizonCode::canConvertPinType(s.dataOuts[i].type, dragType) &&
			    s.dataOuts[i].kind() == dragCtr)
				return eIn + eOut + dIn + (int)i;
		return -1;
	}
	for (size_t i = 0; i < s.dataIns.size(); ++i)  // dragged data-out → a matching data-in
		if (HorizonCode::canConvertPinType(dragType, s.dataIns[i].type) &&
		    s.dataIns[i].kind() == dragCtr)
			return eIn + eOut + (int)i;
	return -1;
}

int dragMatchPin(HorizonCode::NodeType t, HorizonCode::PinType dragType,
                 HorizonCode::ContainerKind dragCtr, bool srcIsInput, bool srcIsExec)
{
	// Probe a fresh node's signature: this answers "would this node TYPE fit at
	// all", which is what the menu listing needs. propType is seeded with the
	// dragged type so type-parametric nodes (array ops, Print, …) match. The
	// index it returns is only valid for an equally bare node — a user-type node
	// grows pins once it is bound to a definition, so the host wires through
	// dragMatchPinOn on the spawned node instead.
	HorizonCode::Node tpl;
	tpl.type = t; tpl.propType = dragType;
	tpl.isArray = dragCtr != HorizonCode::ContainerKind::None;
	tpl.container = dragCtr;
	// A reroute fits EVERY pin: exec pins get the exec shape (hasArg), data
	// pins the data one, already typed like the drag. Only for this type —
	// hasArg means something else on Event / InputAction / EngineCall.
	if (t == HorizonCode::NodeType::Reroute) tpl.hasArg = srcIsExec;
	// A Map node's KEY is not derivable from the drag (its value type is what
	// the wire carries), so a bare probe keeps the default String key and a map
	// pin only matches a String-keyed drag. The spawned node re-matches through
	// dragMatchPinOn once its pickers are set.
	return dragMatchPinOn(tpl, dragType, dragCtr, srcIsInput, srcIsExec);
}

int dragMatchApiPin(const HE::api::ApiFn& fn, HorizonCode::PinType dragType,
                    HorizonCode::ContainerKind dragCtr, bool srcIsInput, bool srcIsExec)
{
	// EngineCall unified pins: [execIn?][execOut?][params…][results…].
	const int e = fn.isExec ? 1 : 0;
	if (srcIsExec) return fn.isExec ? (srcIsInput ? e : 0) : -1;
	// Registry params are scalar-or-array; a Set/Map drag matches nothing here.
	if (dragCtr == HorizonCode::ContainerKind::Set ||
	    dragCtr == HorizonCode::ContainerKind::Map)
		return -1;
	const bool dragArray = dragCtr == HorizonCode::ContainerKind::Array;
	if (srcIsInput)
	{
		for (size_t i = 0; i < fn.results.size(); ++i)
			if (fn.results[i].type == dragType && fn.results[i].isArray == dragArray)
				return e + e + (int)fn.params.size() + (int)i;
		return -1;
	}
	for (size_t i = 0; i < fn.params.size(); ++i)
		if (fn.params[i].type == dragType && fn.params[i].isArray == dragArray)
			return e + e + (int)i;
	return -1;
}
}
