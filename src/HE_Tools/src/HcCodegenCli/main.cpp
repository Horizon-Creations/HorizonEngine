// hc_codegen — the HorizonCode → C++ generation CLI (plan §10.2).
//
//   hc_codegen --fixtures --out DIR          generate the parity-test fixtures
//   hc_codegen --out DIR file.hcode.json...  generate from graph JSON files
//   --require-all                            a graph that cannot be compiled is
//                                            an error, not an interpreted
//                                            fallback (the export's Stop mode)
//   hc_codegen --api-direct FILE             write the engine-API parity source:
//                                            every registry row called directly
//                                            (HE::impl::cpp::directCallsSource)
//   hc_codegen --native-classes PROJECT FILE write a C++ project's native-class
//                                            registration from its class assets
//                                            (what the editor's build does first;
//                                            for building Source/ by hand, pass
//                                            FILE as -DHORIZON_NATIVE_CLASSES_SOURCE)
//
// Used at build time to compile the test fixtures into he_tests, and handy for
// eyeballing emission during development. The editor export worker calls the
// HE::hccg library in-process instead.

#include <HorizonScene/HcCodegen.h>
#include <HorizonScene/EngineApiCpp.h>
#include "fixtures.h"   // tests/fixtures/hcodegen (target include dir)
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

namespace fs = std::filesystem;

static bool writeIfChanged(const fs::path& path, const std::string& contents)
{
    // Leave up-to-date files untouched so downstream builds stay incremental.
    {
        std::ifstream in(path, std::ios::binary);
        if (in)
        {
            std::stringstream ss;
            ss << in.rdbuf();
            if (ss.str() == contents) return true;
        }
    }
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out) return false;
    out << contents;
    return (bool)out;
}

int main(int argc, char** argv)
{
    std::string outDir;
    bool fixtures = false;
    bool requireAll = false;
    bool cmake = false;   // also write the export's CMakeLists.txt (generateCMakeLists)
    std::vector<std::string> inputs;
    for (int i = 1; i < argc; ++i)
    {
        const std::string a = argv[i];
        if (a == "--fixtures") fixtures = true;
        else if (a == "--require-all") requireAll = true;
        else if (a == "--cmake") cmake = true;
        else if (a == "--out" && i + 1 < argc) outDir = argv[++i];
        else if (a == "--api-direct" && i + 1 < argc)
        {
            // A mode of its own: no graphs, just the registry spelled as calls.
            const fs::path file = argv[++i];
            std::error_code ec;
            if (file.has_parent_path()) fs::create_directories(file.parent_path(), ec);
            if (!writeIfChanged(file, HE::impl::cpp::directCallsSource()))
            { std::fprintf(stderr, "hc_codegen: cannot write %s\n", file.string().c_str()); return 1; }
            return 0;
        }
        else if (a == "--native-classes" && i + 2 < argc)
        {
            const fs::path project = argv[++i];
            const fs::path file    = argv[++i];
            if (!HE::hccg::writeNativeClassesSource(project, file))
            { std::fprintf(stderr, "hc_codegen: cannot write %s\n", file.string().c_str()); return 1; }
            std::printf("hc_codegen: %zu native classes -> %s\n",
                        HE::hccg::findNativeClasses(project).size(), file.string().c_str());
            return 0;
        }
        else inputs.push_back(a);
    }
    if (outDir.empty() || (!fixtures && inputs.empty()))
    {
        std::fprintf(stderr, "usage: hc_codegen [--fixtures] [--cmake] --out DIR [graph.json...]\n");
        return 2;
    }

    std::vector<HE::hccg::ClassSource> sources;
    if (fixtures)
        sources = hcfix::all();
    for (const std::string& file : inputs)
    {
        std::ifstream in(file, std::ios::binary);
        if (!in) { std::fprintf(stderr, "hc_codegen: cannot read %s\n", file.c_str()); return 1; }
        std::stringstream ss;
        ss << in.rdbuf();
        HorizonCode::Graph g;
        if (!HorizonCode::fromJson(ss.str(), g))
        { std::fprintf(stderr, "hc_codegen: invalid graph json %s\n", file.c_str()); return 1; }
        const std::string stem = fs::path(file).stem().string();
        sources.push_back({ stem, fs::path(file).filename().string(), std::move(g) });
    }

    HE::hccg::Options opt;
    opt.engineVersion = "dev";
    // Fixtures must all compile — a fallback there has always been a build
    // error, which is the same rule --require-all asks for everywhere else.
    if (requireAll || fixtures) opt.onFailure = HE::hccg::OnFailure::Stop;
    const HE::hccg::Result res = HE::hccg::generate(sources, opt);
    for (const auto& w : res.warnings)
        std::fprintf(stderr, "hc_codegen: warning: %s\n", w.c_str());
    for (const auto& fb : res.fallbacks)
        std::fprintf(stderr, "hc_codegen: fallback: %s: %s\n", fb.key.c_str(), fb.reason.c_str());
    if (!res.ok) { std::fprintf(stderr, "hc_codegen: generation failed\n"); return 1; }

    std::error_code ec;
    fs::create_directories(outDir, ec);
    std::vector<std::string> cppFiles;
    for (const auto& f : res.files)
    {
        if (!writeIfChanged(fs::path(outDir) / f.name, f.contents))
        { std::fprintf(stderr, "hc_codegen: cannot write %s\n", f.name.c_str()); return 1; }
        if (fs::path(f.name).extension() == ".cpp") cppFiles.push_back(f.name);
    }
    // The project the export builds the library with (ExportDialogPanel does the
    // same in-process), so the generated code can be built against an SDK by hand.
    if (cmake && !writeIfChanged(fs::path(outDir) / "CMakeLists.txt",
                                 HE::hccg::generateCMakeLists(opt, cppFiles)))
    { std::fprintf(stderr, "hc_codegen: cannot write CMakeLists.txt\n"); return 1; }
    return 0;
}
