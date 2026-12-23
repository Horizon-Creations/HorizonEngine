#include "doctest.h"

#include "EditorConfig.h"
#include "EditorSettingsCatalog.h"
#include "McpToolHooks.h"
#include "ProjectManager.h"
#include "TestFsUtil.h"

#include <HorizonScene/AudioEngine.h>
#include <Physics/CollisionLayers.h>
#include <Renderer/UIFont.h>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

// ─── Reading and writing the knobs from outside the editor ───────────────────
// Two claims, and the first one is the only one that can lie convincingly:
//
//   1. A PROJECT WRITE OUTLIVES THE SESSION. The tool sets a field on a struct
//      the editor holds in memory; whether that reaches the .heproj manifest is
//      a separate act, and a test that read the struct back would pass either
//      way. So the project tests run against a REAL ProjectManager over a
//      temporary directory and check by LOADING THE PROJECT AGAIN through a
//      second manager. That is the only question worth asking here.
//
//   2. AN EDITOR WRITE LANDS IN THE FIELD IT NAMES. Sixty fields and one
//      hand-written table between them, so the test walks the WHOLE catalogue
//      and round-trips every writable key rather than spot-checking three: a
//      row whose member pointer names the neighbouring field is invisible until
//      somebody wonders why Bloom Threshold moves the intensity.
//
// The rest are the refusals, and they matter for different reasons:
//   • the Remote Control rows are the switch this bridge itself came through,
//   • a wrong type or an out-of-range number must be refused rather than
//     written and clamped somewhere the caller cannot see,
//   • `scriptLanguage` and `appProject` say what the project IS,
//   • a startup scene that is not there gives a packaged game that cannot boot,
//     reported as a successful export,
//   • the two values that reach their owner through a callback have to actually
//     call it — a write that only set the struct would be a number in a file
//     that changes nothing.

using HE::Ed::McpSettingsHooks;
using HE::Ed::McpTool;
using HE::Ed::McpToolRegistry;
using HE::Ed::SettingStorage;
using HE::Ed::SettingType;
using HE::Ed::ToolResult;
using HE::Ed::editorSettingCatalog;
using HE::Ed::kRemoteControlCategory;
using nlohmann::json;

namespace fs = std::filesystem;

namespace {

std::string codeOf(const ToolResult& r)
{
	return r.isError ? r.errorCode : std::string("<ok>");
}

// The whole surface, over a real project on disk.
struct Fixture
{
	fs::path        root;
	ProjectManager  pm;
	EditorConfig    cfg;
	McpToolRegistry registry;

	bool        haveProject   = true;
	int         saveCount     = 0;
	bool        saveFails     = false;
	int         layersApplied = 0;
	int         persistCount  = 0;
	std::vector<std::string> applied;   // the `apply` names that were honoured
	bool        vsync = true;
	AudioEngine audio;                  // init(true) in the tests that listen to it

	explicit Fixture(const std::string& name, bool withProject = true)
	{
		root = fs::temp_directory_path() /
		       ("he_test_mcp_settings_" + name + "_" + std::to_string(::rand()));
		fs::create_directories(root);
		if (withProject)
			REQUIRE(pm.createNewProject((root / "Demo").string(), "Demo"));
		else
			haveProject = false;

		McpSettingsHooks h;
		h.project = [this]() -> ProjectData* {
			return haveProject ? &pm.currentProject() : nullptr;
		};
		h.saveProject = [this] {
			++saveCount;
			if (saveFails) return false;
			return pm.saveProject(pm.currentProject().path);
		};
		h.applyCollisionLayers = [this] { ++layersApplied; };
		// EditorApplication's body, over a mixer without a device.
		h.applyAudioBuses = [this](const std::string& gone) {
			if (!audio.isInitialized()) return false;
			if (!gone.empty()) audio.removeBus(gone);
			audio.applyBusConfig(pm.currentProject().audioBuses);
			return true;
		};
		h.editorConfig         = [this] { return &cfg; };
		h.persistEditorConfig  = [this] { ++persistCount; return true; };
		h.readExternalSetting  = [this](const std::string& key, json& out) {
			if (key == "display.vsync")   { out = vsync;               return true; }
			if (key == "display.backend") { out = std::string("Metal"); return true; }
			return false;
		};
		h.writeExternalSetting = [this](const std::string& key, const json& in,
		                                std::string& err) {
			if (key == "display.vsync")
			{
				if (!in.is_boolean()) { err = "expected a boolean"; return false; }
				vsync = in.get<bool>();
				return true;
			}
			err = "'" + key + "' is not writable";
			return false;
		};
		h.applySetting = [this](const std::string& what, const EditorConfig&) {
			applied.push_back(what);
		};
		HE::Ed::registerSettingsTools(registry, std::move(h));
	}

	~Fixture() { he_test::removeAllQuiet(root); }

	ToolResult call(const std::string& name, const json& args = json::object())
	{
		const McpTool* t = registry.find(name);
		REQUIRE_MESSAGE(t != nullptr, "no such tool registered: " << name);
		return t->handler(args);
	}

	ToolResult set(const std::string& key, const json& value)
	{
		return call("settings_set", json{ { "key", key }, { "value", value } });
	}

	// What the MANIFEST says, read through a second manager. The only honest
	// answer to "did that survive".
	ProjectData reload()
	{
		ProjectManager fresh;
		REQUIRE(fresh.loadProject(pm.currentProject().path));
		return fresh.currentProject();
	}
};

// A value of the right shape for a descriptor, different from what is there now.
json otherValue(const HE::Ed::SettingDesc& d, const EditorConfig& cfg)
{
	switch (d.type)
	{
	case SettingType::Bool:   return json(!(cfg.*(d.pb)));
	case SettingType::Int:
	{
		const int cur = cfg.*(d.pi);
		const int lo  = static_cast<int>(d.minValue), hi = static_cast<int>(d.maxValue);
		return json(cur == lo ? std::min(hi, cur + 1) : cur - 1);
	}
	case SettingType::Float:
	{
		const double cur = static_cast<double>(cfg.*(d.pf));
		const double mid = (d.minValue + d.maxValue) * 0.5;
		return json(cur == mid ? d.minValue : mid);
	}
	case SettingType::String: return json(std::string("he-test-value"));
	case SettingType::Enum:
	{
		const int cur = cfg.*(d.pi);
		const int next = (cur + 1) % static_cast<int>(d.options.size());
		return json(d.options[static_cast<std::size_t>(next)]);
	}
	}
	return json();
}

} // namespace

TEST_CASE("settings tools: all of them register with legal names and schemas")
{
	Fixture f("reg");
	for (const char* n : { "settings_get", "settings_set",
	                       "audio_bus_list", "audio_bus_set", "audio_bus_remove" })
	{
		const McpTool* t = f.registry.find(n);
		REQUIRE_MESSAGE(t != nullptr, "missing tool: " << n);
		CHECK(McpToolRegistry::enforceNameRule(t->name));
		CHECK(t->inputSchema["type"] == "object");
	}
	CHECK_FALSE(f.registry.find("settings_get")->mutates);
	CHECK(f.registry.find("settings_set")->mutates);
	CHECK_FALSE(f.registry.find("audio_bus_list")->mutates);
	CHECK(f.registry.find("audio_bus_set")->mutates);
	CHECK(f.registry.find("audio_bus_remove")->mutates);
	// 0.1f as a double is above 0.1: a client that checks the schema would refuse a legal Q.
	const json eq = f.registry.find("audio_bus_set")->inputSchema["properties"]["eq"];
	CHECK(eq["properties"]["bands"]["items"]["properties"]["q"]["minimum"] == 0.1);
}

TEST_CASE("the editor catalogue is internally consistent")
{
	// Every row has to be addressable, typed and — unless it lives elsewhere —
	// actually bound to a field. A descriptor with no member pointer would read
	// and write nothing while reporting success.
	std::vector<std::string> seen;
	for (const HE::Ed::SettingDesc& d : editorSettingCatalog())
	{
		CAPTURE(d.key);
		CHECK_FALSE(d.key.empty());
		CHECK_FALSE(d.label.empty());
		CHECK_FALSE(d.category.empty());
		for (const std::string& s : seen) CHECK(s != d.key);
		seen.push_back(d.key);

		if (d.storage == SettingStorage::Config)
		{
			const int bound = (d.pb ? 1 : 0) + (d.pi ? 1 : 0) + (d.pf ? 1 : 0) + (d.ps ? 1 : 0);
			CHECK(bound == 1);
			if (d.type == SettingType::Bool)   CHECK(d.pb != nullptr);
			if (d.type == SettingType::Int)    CHECK(d.pi != nullptr);
			if (d.type == SettingType::Float)  CHECK(d.pf != nullptr);
			if (d.type == SettingType::String) CHECK(d.ps != nullptr);
			if (d.type == SettingType::Enum) { CHECK(d.pi != nullptr); CHECK(d.options.size() >= 2); }
		}
		else
			CHECK(d.pb == nullptr);

		// A row that cannot be written has to say why; an unexplained refusal is
		// one a caller can only retry.
		if (!d.writable) CHECK_FALSE(d.readOnlyReason.empty());
	}
	CHECK(seen.size() > 20);
}

TEST_CASE("settings_set: every writable editor row lands in the field it names")
{
	Fixture f("roundtrip");
	int written = 0;
	for (const HE::Ed::SettingDesc& d : editorSettingCatalog())
	{
		if (d.storage != SettingStorage::Config || !d.writable) continue;
		CAPTURE(d.key);
		const json want = otherValue(d, f.cfg);
		const ToolResult w = f.set(d.key, want);
		REQUIRE_MESSAGE(codeOf(w) == "<ok>", d.key << ": " << w.errorMessage);
		CHECK(w.content["changed"] == true);

		// Read it back through settings_get, not through the struct: the read
		// path is the one a client actually uses, and a broken one would make the
		// write untestable from outside.
		const ToolResult g = f.call("settings_get", json{ { "key", d.key } });
		REQUIRE(codeOf(g) == "<ok>");
		// A Float row is a `float` field, so what comes back is the double the
		// caller sent rounded to single precision. Comparing exactly would fail
		// on every non-representable value and say nothing about the binding.
		if (d.type == SettingType::Float)
			CHECK(g.content["value"].get<double>() ==
			      doctest::Approx(want.get<double>()).epsilon(1e-6));
		else
			CHECK(g.content["value"] == want);
		++written;
	}
	CHECK(written > 20);
}

TEST_CASE("settings_set: the Remote Control rows are never written from here")
{
	Fixture f("remote");
	int rows = 0;
	for (const HE::Ed::SettingDesc& d : editorSettingCatalog())
	{
		if (d.category != kRemoteControlCategory) continue;
		++rows;
		CAPTURE(d.key);
		// Readable — a client may see the state it is living in…
		const ToolResult g = f.call("settings_get", json{ { "key", d.key } });
		CHECK(codeOf(g) == "<ok>");
		CHECK(g.content["writable"] == false);
		// …and not writable, whatever it sends.
		const ToolResult w = f.set(d.key, d.type == SettingType::Bool ? json(false) : json(1234));
		CHECK(codeOf(w) == "read_only");
		CHECK(w.errorMessage.find("Remote Control") != std::string::npos);
	}
	REQUIRE(rows >= 2);
	// And nothing moved.
	CHECK_FALSE(f.cfg.McpServerEnabled);
	CHECK(f.cfg.McpPort == 0);
}

TEST_CASE("settings_set: a wrong type or an out-of-range number is refused")
{
	Fixture f("types");
	const float before = f.cfg.BloomIntensity;

	CHECK(codeOf(f.set("postProcess.bloomIntensity", json("a lot")))  == "invalid_argument");
	CHECK(codeOf(f.set("postProcess.bloomIntensity", json(999.0)))    == "invalid_argument");
	CHECK(codeOf(f.set("postProcess.bloomIntensity", json(-1.0)))     == "invalid_argument");
	CHECK(f.cfg.BloomIntensity == before);

	CHECK(codeOf(f.set("postProcess.bloomEnabled", json(1)))          == "invalid_argument");
	CHECK(codeOf(f.set("collab.maxAssetMB",        json(1.5)))        == "invalid_argument");
	CHECK(codeOf(f.set("collab.maxAssetMB",        json(99999)))      == "invalid_argument");
	CHECK(codeOf(f.set("nonsense.key",             json(true)))       == "not_found");
}

TEST_CASE("settings_set: an enum takes its NAME or its index, and nothing else")
{
	Fixture f("enums");
	CHECK(codeOf(f.set("postProcess.antiAliasing", json("SMAA"))) == "<ok>");
	CHECK(f.cfg.AntiAliasing == 2);
	CHECK(codeOf(f.set("postProcess.antiAliasing", json("taa")))  == "<ok>");   // case-insensitive
	CHECK(f.cfg.AntiAliasing == 3);
	CHECK(codeOf(f.set("postProcess.antiAliasing", json(1)))      == "<ok>");
	CHECK(f.cfg.AntiAliasing == 1);

	const ToolResult bad = f.set("postProcess.antiAliasing", json("MLAA"));
	CHECK(codeOf(bad) == "invalid_argument");
	// The refusal has to be actionable: it names what would have worked.
	CHECK(bad.errorMessage.find("SMAA") != std::string::npos);
	CHECK(codeOf(f.set("postProcess.antiAliasing", json(99))) == "invalid_argument");
	CHECK(f.cfg.AntiAliasing == 1);

	// And the read answers with the name, with the index alongside it.
	const ToolResult g = f.call("settings_get", json{ { "key", "postProcess.antiAliasing" } });
	REQUIRE(codeOf(g) == "<ok>");
	CHECK(g.content["value"] == "FXAA");
	CHECK(g.content["index"] == 1);
	CHECK(g.content["options"].size() == 8);   // Off, FXAA, SMAA, TAA, MetalFX, FSR, DLSS, XeSS
}

TEST_CASE("settings_set: the values that travel through a callback actually do")
{
	Fixture f("callbacks");
	// A field that IS in the config and additionally has to reach the frame
	// pacer. Setting only the struct would be a number in a file.
	REQUIRE(codeOf(f.set("display.maxFps", json(120.0))) == "<ok>");
	CHECK(f.cfg.MaxFps == doctest::Approx(120.0));
	REQUIRE(f.applied.size() == 1);
	CHECK(f.applied[0] == "maxfps");

	// A value that is not in the config at all: it goes out through the hook and
	// comes back through the other one.
	REQUIRE(f.vsync);
	const ToolResult w = f.set("display.vsync", json(false));
	REQUIRE(codeOf(w) == "<ok>");
	CHECK_FALSE(f.vsync);
	CHECK(w.content["value"] == false);
	// It does not live in config.json, so it is not "waiting to be written".
	CHECK(w.content["persisted"] == false);

	// A row that does neither does not call the apply hook.
	const std::size_t before = f.applied.size();
	REQUIRE(codeOf(f.set("postProcess.bloomThreshold", json(2.0))) == "<ok>");
	CHECK(f.applied.size() == before);
}

TEST_CASE("settings_set: the backend is readable and will not be changed")
{
	// The memory this guards: a dialog field that remembered "Software" across
	// projects turned every later packaged game into a dark window with no
	// scene. The backend is chosen at startup; this interface does not move it.
	Fixture f("backend");
	const ToolResult g = f.call("settings_get", json{ { "key", "display.backend" } });
	REQUIRE(codeOf(g) == "<ok>");
	CHECK(g.content["value"] == "Metal");
	CHECK(g.content["writable"] == false);
	CHECK(codeOf(f.set("display.backend", json("Software"))) == "read_only");
}

TEST_CASE("settings_set: an editor write reports honestly where it landed")
{
	Fixture f("persist");
	const ToolResult w = f.set("viewport.cameraSpeed", json(12.0));
	REQUIRE(codeOf(w) == "<ok>");
	CHECK(w.content["persisted"] == true);
	CHECK(f.persistCount == 1);

	// Without the hook, the truthful answer is "in effect now, on disk later" —
	// never a persisted:true nobody honoured.
	Fixture g("nopersist");
	McpSettingsHooks h;
	h.editorConfig = [&g] { return &g.cfg; };
	McpToolRegistry reg;
	HE::Ed::registerSettingsTools(reg, std::move(h));
	const ToolResult r = reg.find("settings_set")->handler(
		json{ { "key", "viewport.cameraSpeed" }, { "value", 12.0 } });
	REQUIRE(codeOf(r) == "<ok>");
	CHECK(r.content["persisted"] == false);
	CHECK(r.content["note"].get<std::string>().find("closes") != std::string::npos);
	CHECK(reg.find("settings_get")->handler(json::object())
	         .content["editor"]["persistsImmediately"] == false);
}

// ─── The project half ────────────────────────────────────────────────────────

TEST_CASE("settings_get: no project open is a state, not an error")
{
	Fixture f("noproj", /*withProject=*/false);
	const ToolResult all = f.call("settings_get");
	REQUIRE(codeOf(all) == "<ok>");
	CHECK(all.content["project"]["open"] == false);
	// …but the editor half is still there, because it does not need one.
	CHECK(all.content["editor"]["settings"].size() > 20);

	CHECK(codeOf(f.call("settings_get", json{ { "scope", "project" } })) == "no_project");
	CHECK(codeOf(f.set("project.allowFiles", json(true)))                == "no_project");
}

TEST_CASE("settings_set: a project write reaches the MANIFEST, not just the struct")
{
	Fixture f("projwrite");
	REQUIRE_FALSE(f.pm.currentProject().allowFiles);

	const ToolResult w = f.set("project.allowFiles", json(true));
	REQUIRE(codeOf(w) == "<ok>");
	CHECK(w.content["changed"] == true);
	CHECK(w.content["persisted"] == true);
	CHECK(w.content["value"] == true);

	// The only question worth asking: a SECOND manager, loading the file.
	CHECK(f.reload().allowFiles);

	// Several more, including the ones whose shapes differ.
	REQUIRE(codeOf(f.set("project.allowProcesses", json(true)))            == "<ok>");
	REQUIRE(codeOf(f.set("project.appVersion",     json("2.3")))           == "<ok>");
	REQUIRE(codeOf(f.set("project.themeMode",      json("dark")))          == "<ok>");
	REQUIRE(codeOf(f.set("project.fontScriptGreek", json(true)))           == "<ok>");
	REQUIRE(codeOf(f.set("project.advancedShaderEffects", json(false)))    == "<ok>");

	const ProjectData back = f.reload();
	CHECK(back.allowProcesses);
	CHECK(back.appVersion == "2.3");
	CHECK(back.themeMode  == "Dark");           // canonicalised, not echoed
	CHECK((back.fontScripts & HE::UIFontScriptGreek) != 0u);
	CHECK_FALSE(back.advancedShaderEffects);
}

TEST_CASE("settings_set: a manifest that cannot be written is not reported as a success")
{
	Fixture f("savefail");
	f.saveFails = true;
	const ToolResult w = f.set("project.allowFiles", json(true));
	CHECK(codeOf(w) == "write_failed");
	// The struct did move — the message says so rather than pretending nothing
	// happened, because pretending is what makes the next read confusing.
	CHECK(w.errorMessage.find("memory") != std::string::npos);
}

TEST_CASE("settings_set: the five fields that say what the project IS are read-only")
{
	Fixture f("readonly");
	for (const char* key : { "project.name", "project.path", "project.id",
	                         "project.scriptLanguage", "project.appProject" })
	{
		CAPTURE(key);
		const ToolResult g = f.call("settings_get", json{ { "key", key } });
		REQUIRE(codeOf(g) == "<ok>");
		CHECK(g.content["writable"] == false);
		CHECK_FALSE(g.content["readOnlyReason"].get<std::string>().empty());
		const ToolResult w = f.set(key, json("Lua"));
		CHECK(codeOf(w) == "read_only");
	}
	CHECK(f.saveCount == 0);
}

TEST_CASE("settings_get: the startup scene is answered project-relative, and not written")
{
	// Not a policy: ProjectManager::saveProject is a read-modify-write that keeps
	// the manifest's own "startupScene" key and never writes this field back. A
	// setter here would move the struct, report persisted:true because the file
	// WAS written, and lose the value on the next load. The editor has no surface
	// for it either — what a BUILD boots into is the export profile's own
	// startupScene, and that one project_package takes as an argument.
	Fixture f("startup");
	const std::string had = f.pm.currentProject().startupScene;
	REQUIRE_FALSE(had.empty());          // the preset seeds one

	const ToolResult g = f.call("settings_get", json{ { "key", "project.startupScene" } });
	REQUIRE(codeOf(g) == "<ok>");
	CHECK(g.content["writable"] == false);
	// Absolute in the struct (that is the field), project-relative on the wire —
	// an absolute path off this machine means nothing to anybody else.
	CHECK(fs::path(had).is_absolute());
	CHECK(g.content["value"] == "Content/StartupScene.hescene");
	CHECK(g.content["readOnlyReason"].get<std::string>().find("project_package")
	      != std::string::npos);

	const ToolResult w = f.set("project.startupScene", json("Content/Other.hescene"));
	CHECK(codeOf(w) == "read_only");
	CHECK(f.pm.currentProject().startupScene == had);
	CHECK(f.saveCount == 0);
}

TEST_CASE("settings_set: the active export profile has to name one that exists")
{
	Fixture f("profile");
	auto& proj = f.pm.currentProject();
	REQUIRE(proj.exportProfiles.size() >= 2);

	const ToolResult bad = f.set("project.activeExportProfile", json("Release"));
	CHECK(codeOf(bad) == "invalid_argument");
	CHECK(bad.errorMessage.find(proj.exportProfiles[0].name) != std::string::npos);

	const std::string want = proj.exportProfiles[0].name;
	REQUIRE(codeOf(f.set("project.activeExportProfile", json(want))) == "<ok>");
	CHECK(f.reload().activeExportProfile == want);
}

TEST_CASE("settings_get: the project scope carries the export profiles and the matrix")
{
	Fixture f("projread");
	const ToolResult r = f.call("settings_get", json{ { "scope", "project" } });
	REQUIRE(codeOf(r) == "<ok>");
	const json& p = r.content["project"];
	CHECK(p["settings"].size() > 15);
	CHECK(p["exportProfiles"].size() >= 2);
	CHECK(p["collisionLayers"]["layers"].size() == HE::CollisionLayerConfig::kCount);
	CHECK(p["collisionLayers"]["isDefault"] == true);
	// A fresh project collides with everything, so there is nothing blocked yet.
	CHECK(p["collisionLayers"]["blockedPairs"].empty());
	CHECK_FALSE(r.content.contains("editor"));
}

TEST_CASE("settings_set: the collision matrix stays symmetric and reaches the simulation")
{
	Fixture f("layers");
	REQUIRE(codeOf(f.set("project.collisionLayers.name.1", json("Player"))) == "<ok>");
	REQUIRE(codeOf(f.set("project.collisionLayers.collides.1.2", json(false))) == "<ok>");

	const ProjectData back = f.reload();
	CHECK(back.collisionLayers.layerName(1) == "Player");
	// Both cells, because Jolt does not promise which order it asks in.
	CHECK_FALSE(back.collisionLayers.collides(1, 2));
	CHECK_FALSE(back.collisionLayers.collides(2, 1));
	// The matrix only reaches a RUNNING simulation through this callback.
	CHECK(f.layersApplied == 2);

	// The pair now shows up in the read, with the key that set it.
	const ToolResult r = f.call("settings_get", json{ { "scope", "project" } });
	REQUIRE(codeOf(r) == "<ok>");
	REQUIRE(r.content["project"]["collisionLayers"]["blockedPairs"].size() == 1);
	CHECK(r.content["project"]["collisionLayers"]["blockedPairs"][0]["key"]
	      == "project.collisionLayers.collides.1.2");

	// Out of range is a refusal rather than a write past the end of the array.
	CHECK(codeOf(f.set("project.collisionLayers.name.99", json("X")))       == "invalid_argument");
	CHECK(codeOf(f.set("project.collisionLayers.collides.1", json(false)))  == "invalid_argument");
	CHECK(codeOf(f.set("project.collisionLayers.collides.1.99", json(false))) == "invalid_argument");
	CHECK(codeOf(f.set("project.collisionLayers.name.1", json(7)))          == "invalid_argument");
}

// ─── The mixer ───────────────────────────────────────────────────────────────

TEST_CASE("audio_bus_*: create, change, rename and remove reach the manifest and the running mixer")
{
	Fixture f("buses");
	REQUIRE(f.audio.init(true));
	const std::vector<std::uint8_t> second(48000 * 2, 0);   // looped: still playing when counted
	const auto playOn = [&](const char* bus) {
		REQUIRE(f.audio.play(second, 48000, 1, 1.0f, 1.0f, true, bus) != 0);
	};

	ToolResult r = f.call("audio_bus_set", json{ { "name", "Music" }, { "volume", 0.5 } });
	REQUIRE_MESSAGE(codeOf(r) == "<ok>", r.errorMessage);
	CHECK(r.content["created"] == true);
	CHECK(r.content["changed"] == true);
	CHECK(r.content["persisted"] == true);
	CHECK(r.content["appliedToRunningEngine"] == true);
	REQUIRE(codeOf(f.call("audio_bus_set", json{ { "name", "SFX" } })) == "<ok>");
	{
		const HE::AudioBusConfig c = f.reload().audioBuses;
		REQUIRE(c.buses.size() == 2);
		CHECK(c.buses[0].volume == doctest::Approx(0.5f));
		CHECK(c.buses[1].name == "SFX");
		CHECK(c.buses[1].volume == doctest::Approx(1.0f));
	}
	CHECK(f.audio.getBusVolume("Music") == doctest::Approx(0.5f));

	// A change is a change of that bus only, and stops nothing.
	playOn("Music");
	playOn("SFX");
	r = f.call("audio_bus_set", json{ { "name", "Music" },
		{ "eq", { { "bands", json::array({ { { "type", "lowPass" }, { "freq", 800 }, { "q", 0.1 } } }) } } } });
	REQUIRE_MESSAGE(codeOf(r) == "<ok>", r.errorMessage);
	CHECK(r.content["created"] == false);
	CHECK(r.content["bus"]["volume"] == 0.5);
	CHECK(f.audio.hasBusEq("Music"));
	CHECK(f.audio.busVoiceCount("Music") == 1);
	{
		const HE::AudioBusConfig c = f.reload().audioBuses;
		REQUIRE(c.buses.size() == 2);
		CHECK(c.buses[0].volume == doctest::Approx(0.5f));
		REQUIRE(c.buses[0].eq.bands.size() == 1);
		CHECK(c.buses[0].eq.bands[0].type == HE::AudioEqBandType::LowPass);
		CHECK(c.buses[0].eq.bands[0].freqHz == doctest::Approx(800.0f));
	}

	// What the list answers can be sent back as it is, and then nothing changes.
	r = f.call("audio_bus_list");
	REQUIRE(codeOf(r) == "<ok>");
	CHECK(r.content["master"] == 1.0);
	CHECK_FALSE(r.content.contains("note"));
	REQUIRE(r.content["buses"].size() == 2);
	for (const json& bus : r.content["buses"])
	{
		const ToolResult again = f.call("audio_bus_set", bus);
		REQUIRE_MESSAGE(codeOf(again) == "<ok>", again.errorMessage);
		CHECK(again.content["changed"] == false);
	}

	// A rename the file did not take stops nothing.
	f.saveFails = true;
	REQUIRE(codeOf(f.call("audio_bus_set", json{ { "name", "Music" }, { "rename", "Score" } })) == "write_failed");
	CHECK(f.audio.busVoiceCount("Music") == 1);
	f.saveFails = false;

	// Renamed in place: one bus, same volume and EQ, same position, the old one gone.
	r = f.call("audio_bus_set", json{ { "name", "Music" }, { "rename", "Score" } });
	REQUIRE_MESSAGE(codeOf(r) == "<ok>", r.errorMessage);
	CHECK(r.content["bus"]["name"] == "Score");
	CHECK(r.content["created"] == false);
	CHECK(r.content["note"].get<std::string>().find("'Music'") != std::string::npos);
	{
		const HE::AudioBusConfig c = f.reload().audioBuses;
		REQUIRE(c.buses.size() == 2);
		CHECK(c.buses[0].name == "Score");
		CHECK(c.buses[0].volume == doctest::Approx(0.5f));
		CHECK(c.buses[0].eq.bands.size() == 1);
	}
	CHECK(f.audio.busNames() == std::vector<std::string>{ "SFX", "Score" });
	CHECK(f.audio.busVoiceCount("Music") == 0);
	CHECK(f.audio.hasBusEq("Score"));
	CHECK(f.audio.busVoiceCount("SFX") == 1);   // the other bus plays on

	// Removed, voices and all; with the last one the key leaves the file.
	REQUIRE(codeOf(f.call("audio_bus_remove", json{ { "name", "SFX" } })) == "<ok>");
	CHECK(f.audio.busVoiceCount("SFX") == 0);
	r = f.call("audio_bus_remove", json{ { "name", "Score" } });
	REQUIRE(codeOf(r) == "<ok>");
	CHECK(r.content["removed"] == "Score");
	CHECK(f.audio.busNames().empty());
	CHECK(f.reload().audioBuses.isDefault());
}

TEST_CASE("audio_bus_*: Master is the fader — a volume, and nothing else")
{
	Fixture f("master");
	const ToolResult w = f.call("audio_bus_set", json{ { "name", "Master" }, { "volume", 0.25 } });
	REQUIRE_MESSAGE(codeOf(w) == "<ok>", w.errorMessage);
	CHECK(w.content["master"] == 0.25);
	CHECK(w.content["appliedToRunningEngine"] == false);   // this fixture opened no device
	CHECK(f.reload().audioBuses.masterVolume == doctest::Approx(0.25f));
	CHECK(f.reload().audioBuses.buses.empty());
	CHECK(f.call("audio_bus_list").content["master"] == 0.25);

	const int saves = f.saveCount;
	for (const json& args : { json{ { "name", "Master" } },
	                          json{ { "name", "Master" }, { "volume", 1 }, { "rename", "Main" } },
	                          json{ { "name", "Master" }, { "volume", 1 }, { "eq", { { "bands", json::array() } } } } })
	{
		CAPTURE(args.dump());
		CHECK(codeOf(f.call("audio_bus_set", args)) == "invalid_argument");
	}
	CHECK(codeOf(f.call("audio_bus_remove", json{ { "name", "Master" } })) == "invalid_argument");
	CHECK(f.saveCount == saves);
	CHECK(f.pm.currentProject().audioBuses.masterVolume == doctest::Approx(0.25f));
}

TEST_CASE("audio_bus_set: a bus called Master from an older file is shown and can be renamed")
{
	Fixture f("oldmaster");
	f.pm.currentProject().audioBuses.fromJson(
		json::parse(R"({"master":1.0,"buses":[{"name":"Master","volume":0.25}]})"));
	const ToolResult l = f.call("audio_bus_list");
	REQUIRE(l.content["buses"].size() == 1);
	CHECK(l.content["note"].get<std::string>().find("rename") != std::string::npos);

	// Without `rename` the name still means the fader.
	REQUIRE(codeOf(f.call("audio_bus_set", json{ { "name", "Master" }, { "volume", 0.5 } })) == "<ok>");
	REQUIRE(codeOf(f.call("audio_bus_set", json{ { "name", "Master" }, { "rename", "Main" } })) == "<ok>");
	const HE::AudioBusConfig c = f.reload().audioBuses;
	CHECK(c.masterVolume == doctest::Approx(0.5f));
	REQUIRE(c.buses.size() == 1);
	CHECK(c.buses[0].name == "Main");
	CHECK(c.buses[0].volume == doctest::Approx(0.25f));
}

TEST_CASE("audio_bus_*: a refusal names the reason and changes nothing")
{
	Fixture f("busargs");
	REQUIRE(codeOf(f.call("audio_bus_set", json{ { "name", "Music" }, { "volume", 0.5 } })) == "<ok>");
	REQUIRE(codeOf(f.call("audio_bus_set", json{ { "name", "SFX" } })) == "<ok>");
	const json before = f.call("audio_bus_list").content;
	const int  saves  = f.saveCount;

	const auto band = [](json b) { return json{ { "bands", json::array({ std::move(b) }) } }; };
	json nine = json::array();
	for (int i = 0; i < 9; ++i) nine.push_back(json{ { "type", "peak" } });

	struct Case { json args; const char* code; const char* says; };
	const Case cases[] = {
		{ json::object(),                                                    "invalid_argument", "name" },
		{ { { "name", 7 } },                                                 "invalid_argument", "name" },
		{ { { "name", "Music" }, { "volume", 2.5 } },                        "invalid_argument", "2.5" },
		{ { { "name", "Music" }, { "volume", -0.1 } },                       "invalid_argument", "0 to 2" },
		{ { { "name", "Music" }, { "volume", "loud" } },                     "invalid_argument", "loud" },
		{ { { "name", "Music" }, { "rename", "SFX" } },                      "already_exists",   "SFX" },
		{ { { "name", "Music" }, { "rename", "Master" } },                   "invalid_argument", "fader" },
		{ { { "name", "Music" }, { "rename", "" } },                         "invalid_argument", "rename" },
		{ { { "name", "Nope" },  { "rename", "Voice" } },                    "not_found",        "Music, SFX" },
		{ { { "name", "Music" }, { "eq", "flat" } },                         "invalid_argument", "bands" },
		// `enabled` alone would throw the bus's bands away.
		{ { { "name", "Music" }, { "eq", { { "enabled", false } } } },       "invalid_argument", "bands" },
		{ { { "name", "Music" }, { "eq", { { "bands", nine } } } },          "invalid_argument", "8" },
		{ { { "name", "Music" }, { "eq", band("peak") } },                   "invalid_argument", "eq.bands[0]" },
		{ { { "name", "Music" }, { "eq", band({ { "type", "notch" } }) } },  "invalid_argument", "lowShelf" },
		{ { { "name", "Music" }, { "eq", band({ { "freq", 5 } }) } },        "invalid_argument", "eq.bands[0].freq" },
		{ { { "name", "Music" }, { "eq", band({ { "gainDb", "x" } }) } },    "invalid_argument", "gainDb" },
		{ { { "name", "Music" }, { "eq", band({ { "gain", 3 } }) } },        "invalid_argument", "gain is not" },
		// A refused change does not leave the bus it would have created behind.
		{ { { "name", "New" },   { "volume", 9 } },                          "invalid_argument", "volume" },
	};
	for (const Case& c : cases)
	{
		CAPTURE(c.args.dump());
		const ToolResult r = f.call("audio_bus_set", c.args);
		CHECK(codeOf(r) == c.code);
		CHECK_MESSAGE(r.errorMessage.find(c.says) != std::string::npos, r.errorMessage);
	}
	CHECK(codeOf(f.call("audio_bus_remove")) == "invalid_argument");
	const ToolResult unknown = f.call("audio_bus_remove", json{ { "name", "Nope" } });
	CHECK(codeOf(unknown) == "not_found");
	CHECK(unknown.errorMessage.find("Music, SFX") != std::string::npos);
	CHECK(f.call("audio_bus_list").content == before);
	CHECK(f.saveCount == saves);

	// Not written is not done either, or the same rename or remove sent again would meet
	// "not_found" while the file still has the bus.
	const json rename{ { "name", "Music" }, { "rename", "music" } };   // only in case: another name
	const json remove{ { "name", "music" } };
	f.saveFails = true;
	CHECK(codeOf(f.call("audio_bus_set", json{ { "name", "Music" }, { "volume", 1 } }))    == "write_failed");
	CHECK(codeOf(f.call("audio_bus_set", json{ { "name", "Master" }, { "volume", 0.5 } })) == "write_failed");
	CHECK(codeOf(f.call("audio_bus_set", json{ { "name", "New" } }))                       == "write_failed");
	CHECK(codeOf(f.call("audio_bus_set", rename))                                          == "write_failed");
	CHECK(f.call("audio_bus_list").content == before);
	f.saveFails = false;
	CHECK(codeOf(f.call("audio_bus_set", rename)) == "<ok>");
	f.saveFails = true;
	CHECK(codeOf(f.call("audio_bus_remove", remove)) == "write_failed");
	f.saveFails = false;
	CHECK(codeOf(f.call("audio_bus_remove", remove)) == "<ok>");
	REQUIRE(f.reload().audioBuses.buses.size() == 1);
	CHECK(f.reload().audioBuses.buses[0].name == "SFX");

	f.haveProject = false;
	CHECK(codeOf(f.call("audio_bus_list")) == "no_project");
	CHECK(codeOf(f.call("audio_bus_set", json{ { "name", "Music" } }))    == "no_project");
	CHECK(codeOf(f.call("audio_bus_remove", json{ { "name", "Music" } })) == "no_project");
}

TEST_CASE("settings_get: a category filter answers only that page")
{
	Fixture f("filter");
	const ToolResult r = f.call("settings_get", json{ { "category", "Permissions" } });
	REQUIRE(codeOf(r) == "<ok>");
	const json& rows = r.content["project"]["settings"];
	REQUIRE(rows.size() == 3);
	for (const json& row : rows) CHECK(row["category"] == "Permissions");
	// A filtered read answers only what it asked for — no profiles, no matrix.
	CHECK_FALSE(r.content["project"].contains("exportProfiles"));
	// …and the editor half of the same category is simply empty.
	CHECK(r.content["editor"]["settings"].empty());

	const ToolResult gi = f.call("settings_get", json{ { "category", "Global Illumination" } });
	REQUIRE(codeOf(gi) == "<ok>");
	CHECK(gi.content["editor"]["settings"].size() >= 8);
}

TEST_CASE("settings_get/set: bad arguments are named, not guessed at")
{
	Fixture f("args");
	CHECK(codeOf(f.call("settings_get", json{ { "scope", "everything" } })) == "invalid_argument");
	CHECK(codeOf(f.call("settings_get", json{ { "key", "no.such.thing" } })) == "not_found");
	CHECK(codeOf(f.call("settings_set", json{ { "key", "display.maxFps" } })) == "invalid_argument");
	CHECK(codeOf(f.call("settings_set", json{ { "value", 1 } }))              == "invalid_argument");
}

TEST_CASE("settings_get: every row a client is told it may write, it may write")
{
	// The promise the whole pair rests on: `writable: true` and a refusal are not
	// both allowed to be true of the same key.
	Fixture f("promise");
	const ToolResult all = f.call("settings_get");
	REQUIRE(codeOf(all) == "<ok>");
	for (const json& row : all.content["project"]["settings"])
	{
		if (!row["writable"].get<bool>()) continue;
		CAPTURE(row["key"].get<std::string>());
		// Setting a row to the value it already has must succeed: that is the
		// cheapest possible write and it exercises the same path.
		const ToolResult w = f.set(row["key"].get<std::string>(), row["value"]);
		CHECK_MESSAGE(codeOf(w) == "<ok>", w.errorMessage);
		CHECK(w.content["changed"] == false);
	}
}

TEST_CASE("writeEditorSetting: a Config row without its member pointer is refused, not dereferenced")
{
	// A descriptor whose type names a member the row never set. Reading such a row
	// already returns false; a write must refuse it with a message instead of
	// going through a null pointer-to-member.
	const std::pair<SettingType, json> cases[] = {
		{ SettingType::Bool,   json(true) },
		{ SettingType::Int,    json(1) },
		{ SettingType::Float,  json(1.0) },
		{ SettingType::String, json("x") },
		{ SettingType::Enum,   json(0) },
	};
	for (const auto& [type, value] : cases)
	{
		HE::Ed::SettingDesc d;
		d.key = "test.unwired";
		d.storage = SettingStorage::Config;
		d.writable = true;
		d.type = type;
		d.options = { "a", "b" };

		EditorConfig cfg;
		const EditorConfig before = cfg;
		std::string error;
		bool changed = true;
		CHECK_FALSE(HE::Ed::writeEditorSetting(cfg, d, value, error, changed));
		CHECK_FALSE(changed);
		CHECK_FALSE(error.empty());
		CHECK(cfg.QuickSettingsFavorites == before.QuickSettingsFavorites);
	}
}
