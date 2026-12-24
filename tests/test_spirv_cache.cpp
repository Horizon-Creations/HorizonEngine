#include "doctest.h"
#include "TestFsUtil.h"
#include <JobSystem/JobSystem.h>
#include <SpirvCache.h>
#include <material/MaterialShaderLibrary.h>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

// GLSL → SPIR-V remembered on disk, and compiled on several threads: the same words as from
// one compile after the other, always.

#if defined(HE_HAVE_SHADERC)

namespace fs = std::filesystem;
using namespace he::shaderc;

namespace
{
	std::string fragment(int n)
	{
		return "#version 450\nlayout(location = 0) out vec4 c;\nvoid main() { c = vec4(" + std::to_string(n) + ".0); }\n";
	}
	std::vector<fs::path> files(const fs::path& dir)
	{
		std::vector<fs::path> out;
		std::error_code ec;
		for (const auto& e : fs::directory_iterator(dir, ec)) out.push_back(e.path());
		return out;
	}
	// The cache on a folder of its own, off again afterwards.
	struct Cache
	{
		fs::path dir = fs::temp_directory_path() / "he_spirv_cache";
		Cache()  { he_test::removeAllQuiet(dir); setSpirvCacheDir(dir.string()); }
		~Cache() { setSpirvCacheDir(""); he_test::removeAllQuiet(dir); }
	};
}

TEST_CASE("SPIR-V cache: the second compile reads what the first one wrote")
{
	const Result plain = compile(fragment(1), Stage::Fragment, Target::SpirvBinary);
	REQUIRE(plain.ok);
	Cache cache;
	CHECK(files(cache.dir).empty());
	const Result first = compile(fragment(1), Stage::Fragment, Target::SpirvBinary);
	REQUIRE(files(cache.dir).size() == 1);
	CHECK(first.spirv == plain.spirv);

	// Another answer in that file, well formed: what comes back is the file's.
	const spirvcache::Header asked = [&] {
		std::ifstream in(files(cache.dir)[0], std::ios::binary);
		spirvcache::Header h{};
		in.read(reinterpret_cast<char*>(&h), sizeof(h));
		return h;
	}();
	const std::vector<uint32_t> other = compile(fragment(2), Stage::Fragment, Target::SpirvBinary).spirv;
	REQUIRE(other != plain.spirv);
	spirvcache::store(cache.dir, asked, other);
	CHECK(compile(fragment(1), Stage::Fragment, Target::SpirvBinary).spirv == other);

	// Every target goes through the same words.
	const Result glsl = compile(fragment(3), Stage::Fragment, Target::Glsl410), again = compile(fragment(3), Stage::Fragment, Target::Glsl410);
	CHECK(glsl.ok);
	CHECK(glsl.source == again.source);
}

TEST_CASE("SPIR-V cache: a damaged file, another text, another stage and another compiler are misses")
{
	const std::vector<uint32_t> right = compile(fragment(1), Stage::Fragment, Target::SpirvBinary).spirv;
	Cache cache;
	const spirvcache::Header h = spirvcache::headerFor(fragment(1), Stage::Fragment, 7);
	std::vector<uint32_t> out;
	CHECK_FALSE(spirvcache::load(cache.dir, h, out));
	spirvcache::store(cache.dir, h, right);
	REQUIRE(spirvcache::load(cache.dir, h, out));
	CHECK(out == right);
	CHECK_FALSE(spirvcache::load(cache.dir, spirvcache::headerFor(fragment(2), Stage::Fragment, 7), out));
	CHECK_FALSE(spirvcache::load(cache.dir, spirvcache::headerFor(fragment(1), Stage::Vertex, 7), out));
	CHECK_FALSE(spirvcache::load(cache.dir, spirvcache::headerFor(fragment(1), Stage::Fragment, 8), out));

	REQUIRE(files(cache.dir).size() == 1);
	const fs::path file = files(cache.dir)[0];
	std::string whole;
	{ std::ifstream in(file, std::ios::binary); whole.assign(std::istreambuf_iterator<char>(in), {}); }
	const auto write = [&](const std::string& bytes) { std::ofstream(file, std::ios::binary | std::ios::trunc) << bytes; };
	std::string flipped = whole;
	flipped[whole.size() - 3] ^= 1;
	for (const std::string& bad : { flipped, whole.substr(0, whole.size() - 4), whole + "more", whole.substr(0, 20), std::string() })
	{
		write(bad);
		CHECK_FALSE(spirvcache::load(cache.dir, h, out));
	}
	write(whole);
	CHECK(spirvcache::load(cache.dir, h, out));

	// And a compile over a damaged file mends it.
	CHECK(compile(fragment(4), Stage::Fragment, Target::SpirvBinary).ok);
	for (const fs::path& p : files(cache.dir)) std::ofstream(p, std::ios::binary | std::ios::trunc) << "rubbish";
	CHECK(compile(fragment(4), Stage::Fragment, Target::SpirvBinary).spirv == compile(fragment(4), Stage::Fragment, Target::SpirvBinary).spirv);
}

TEST_CASE("SPIR-V cache: a failed compile leaves nothing, a full folder loses its oldest files")
{
	Cache cache;
	CHECK_FALSE(compile("#version 450\nnonsense", Stage::Fragment, Target::SpirvBinary).ok);
	CHECK(files(cache.dir).empty());
	for (int i = 0; i < 8; ++i) CHECK(compile(fragment(10 + i), Stage::Fragment, Target::SpirvBinary).ok);
	REQUIRE(files(cache.dir).size() == 8);
	spirvcache::prune(cache.dir, 8);
	CHECK(files(cache.dir).size() == 8);
	spirvcache::prune(cache.dir, 4);
	CHECK(files(cache.dir).size() == 3);
}

TEST_CASE("Shader compiles: many at once give the words of one after the other")
{
	std::vector<std::string> texts;
	for (int i = 0; i < 48; ++i) texts.push_back(fragment(i));
	std::vector<std::vector<uint32_t>> alone(texts.size()), together(texts.size());
	for (size_t i = 0; i < texts.size(); ++i) alone[i] = compile(texts[i], Stage::Fragment, Target::SpirvBinary).spirv;
	const auto allAtOnce = [&]
	{
		for (auto& t : together) t.clear();
		// Every text twice, half a round apart: two threads write and read the same file, too.
		std::vector<std::vector<uint32_t>> twin(texts.size());
		parallel_for(texts.size() * 2, [&](size_t i) {
			auto& out = i < texts.size() ? together[i] : twin[(i + texts.size() / 2) % texts.size()];
			out = compile(texts[i < texts.size() ? i : (i + texts.size() / 2) % texts.size()], Stage::Fragment, Target::SpirvBinary).spirv;
		}, "test", 1);
		for (size_t i = 0; i < texts.size(); ++i)
		{
			CHECK_FALSE(alone[i].empty());
			CHECK(alone[i] == together[i]);
			CHECK(alone[i] == twin[i]);
		}
	};
	allAtOnce();
	Cache cache;
	allAtOnce();   // written together ...
	CHECK(files(cache.dir).size() == texts.size());
	allAtOnce();   // ... and read together
}

TEST_CASE("Material shaders: compiled ahead they are what the draw would have compiled")
{
	using Lib = HE::MaterialShaderLibrary;
	std::vector<Lib::Ahead> wanted;
	for (int i = 0; i < 12; ++i) wanted.push_back({ 100u + i, fragment(i), i % 2 == 1 });
	wanted.push_back(wanted[3]);                                                  // twice the same is compiled once
	wanted.push_back({ 999u, "#version 450\nnonsense", false });
	Lib one, ahead;
	ahead.compileAhead(wanted, Lib::Backend::SpirV);
	for (const Lib::Ahead& w : wanted)
	{
		const std::string never = "#version 450\nif this is compiled the library did not have it";
		const Lib::Compiled& a = w.clustered ? ahead.fragmentClustered(w.sourceHash, never, Lib::Backend::SpirV)
		                                     : ahead.fragment(w.sourceHash, never, Lib::Backend::SpirV);
		const Lib::Compiled& b = w.clustered ? one.fragmentClustered(w.sourceHash, w.glsl, Lib::Backend::SpirV)
		                                     : one.fragment(w.sourceHash, w.glsl, Lib::Backend::SpirV);
		CHECK(a.ok == b.ok);
		CHECK(a.ok == (w.sourceHash != 999u));
		CHECK(a.spirv == b.spirv);
	}
}

#endif
