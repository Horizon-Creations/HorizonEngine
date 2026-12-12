// asset_compiler — Usage: asset_compiler <source_dir> <output_dir> [--force]
//
// Walks <source_dir> recursively, dispatches each source file by extension to
// the matching importer and writes .hasset files into <output_dir>, mirroring
// the source directory layout. A file is skipped when EVERY .hasset that import
// produces — the primary one plus its sidecars (material, textures, animation
// clips) — is present and newer than the source (pass --force to re-import
// everything).
//
// Textures are flagged sRGB (colour) or linear (data) by file name
// (Importer::suggestTextureSrgb: *_normal, *_orm, *_rough, *_mask … → linear);
// a texture whose .hasset already exists keeps the flag it has.

#include "../AssetImporter/AnimationClipImporter.h"
#ifdef HE_HAVE_ASSIMP
#include "../AssetImporter/AssimpMeshImport.h"   // Importer::isAssimpSource
#endif
#include "../AssetImporter/AudioImporter.h"
#include "../AssetImporter/FontImporter.h"
#include "../AssetImporter/ImporterCommon.h"
#include "../AssetImporter/MaterialImporter.h"
#include "../AssetImporter/MeshImporter.h"
#include "../AssetImporter/SkeletalMeshImporter.h"
#include "../AssetImporter/TextureImporter.h"
#include "ClusterBuild.h"

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <iostream>
#include <string>
#include <vector>

namespace fs = std::filesystem;

namespace
{
	enum class SourceKind { None, Texture, Mesh, SkeletalMesh, Material, Audio, Font };

	SourceKind classify(const fs::path& file)
	{
		std::string ext = file.extension().string();
		std::transform(ext.begin(), ext.end(), ext.begin(),
		               [](unsigned char c) { return static_cast<char>(std::tolower(c)); });

		if (ext == ".png" || ext == ".jpg" || ext == ".jpeg" || ext == ".tga" ||
		    ext == ".bmp" || ext == ".psd" || ext == ".hdr")
			return SourceKind::Texture;
		// A glTF carrying a skin has to go to SkeletalMeshImporter: MeshImporter
		// ignores JOINTS_0/WEIGHTS_0 and the skeleton, so a rigged character would
		// import as bind-pose geometry registered as a StaticMesh — with a success
		// message and no way to ever pick it as a SkeletalMesh.
		if (ext == ".gltf" || ext == ".glb")
			return Importer::gltfHasSkin(file) ? SourceKind::SkeletalMesh : SourceKind::Mesh;
#ifdef HE_HAVE_ASSIMP
		// FBX / OBJ / COLLADA: always the static path (AssimpMeshImport imports a
		// rigged file as its bind pose and says so).
		if (Importer::isAssimpSource(file))
			return SourceKind::Mesh;
#endif
		if (ext == ".hmat")
			return SourceKind::Material;
		if (AudioImporter::isSupportedSource(file))
			return SourceKind::Audio;
		if (ext == ".ttf" || ext == ".otf")
			return SourceKind::Font;
		return SourceKind::None;
	}

	// The .hasset an importer writes first — the timestamp probe below starts
	// from it. Only SkeletalMeshImporter deviates from "<stem>.hasset".
	fs::path primaryOutput(SourceKind kind, const fs::path& source)
	{
		const std::string stem = source.stem().string();
		return (kind == SourceKind::SkeletalMesh) ? stem + "_skeletal.hasset"
		                                          : stem + ".hasset";
	}

	// The outputs BESIDES the primary one, relative to the output root. The
	// material and its textures are read off the primary itself
	// (Importer::importOutputsUpToDate does that), so only the animation clips a
	// rigged glTF produces have to be named here.
	std::vector<std::string> extraOutputs(SourceKind kind, const fs::path& source,
	                                      const fs::path& relOut)
	{
		if (kind != SourceKind::SkeletalMesh)
			return {};
		return AnimationClipImporter::outputPaths(source, relOut);
	}
}

int main(int argc, char** argv)
{
	// Cluster LOD DAG (gpu-driven step 11) for meshes already in a content folder:
	//   asset_compiler --clusters <content_root> <mesh.hasset>...
	if (argc >= 2 && std::string(argv[1]) == "--clusters")
	{
		if (argc < 4)
		{
			std::cerr << "Usage: asset_compiler --clusters <content_root> <mesh.hasset>...\n";
			return 1;
		}
		int failures = 0;
		for (int i = 3; i < argc; ++i)
		{
			std::string err;
			if (ClusterBuild::writeToFile(argv[2], argv[i], &err)) std::cout << "clusters: " << argv[i] << "\n";
			else { std::cerr << "asset_compiler: " << err << "\n"; ++failures; }
		}
		return failures ? 1 : 0;
	}

	bool force = false;
	std::vector<std::string> args;
	for (int i = 1; i < argc; ++i)
	{
		if (std::string(argv[i]) == "--force") force = true;
		else args.emplace_back(argv[i]);
	}

	if (args.size() != 2)
	{
		std::cerr << "Usage: asset_compiler <source_dir> <output_dir> [--force]\n";
		return 1;
	}

	const fs::path sourceDir = args[0];
	const fs::path outputDir = args[1];

	if (!fs::is_directory(sourceDir))
	{
		std::cerr << "asset_compiler: not a directory: " << sourceDir << "\n";
		return 1;
	}
	fs::create_directories(outputDir);

	int imported = 0, skipped = 0, failed = 0;

	for (const auto& entry : fs::recursive_directory_iterator(sourceDir))
	{
		if (!entry.is_regular_file())
			continue;

		const SourceKind kind = classify(entry.path());
		if (kind == SourceKind::None)
			continue;

		const fs::path relDir  = fs::relative(entry.path().parent_path(), sourceDir);
		const fs::path relOut  = (relDir == ".") ? fs::path{} : relDir;
		const fs::path primary = outputDir / relOut / primaryOutput(kind, entry.path());

		// Every output of this import has to be present, not just the primary
		// one: a deleted sidecar (the base-color texture, its material, one of
		// the animation clips) used to be regenerated only with --force.
		if (!force && Importer::importOutputsUpToDate(
				entry.path(), outputDir, primary, extraOutputs(kind, entry.path(), relOut)))
		{
			++skipped;
			continue;
		}

		bool ok = false;
		switch (kind)
		{
		case SourceKind::Texture:
		{
			// Colour or data: an output that already exists keeps the flag it
			// carries (someone may have set it in the editor since, and --force
			// must not undo that), a new one takes the name guess. This used to
			// be the struct default, i.e. every texture linear, albedo included.
			TextureImporter::ImportSettings settings;
			settings.srgb = Importer::textureSrgbOf(primary)
			                    .value_or(Importer::suggestTextureSrgb(entry.path()));
			ok = TextureImporter::import(entry.path(), outputDir, relOut, settings) != nullptr;
			break;
		}
		case SourceKind::Mesh:     ok = MeshImporter::import(entry.path(), outputDir, relOut)    != nullptr; break;
		case SourceKind::Material: ok = MaterialImporter::import(entry.path(), outputDir, relOut)!= nullptr; break;
		case SourceKind::Audio:    ok = AudioImporter::import(entry.path(), outputDir, relOut)   != nullptr; break;
		case SourceKind::Font:     ok = FontImporter::import(entry.path(), outputDir, relOut)    != nullptr; break;
		case SourceKind::SkeletalMesh:
		{
			ok = SkeletalMeshImporter::import(entry.path(), outputDir, relOut) != nullptr;
			// A rigged glTF normally ships its animations in the same file; the
			// clips are separate assets the AnimatorStateMachine references.
			if (ok)
			{
				const auto clips = AnimationClipImporter::importAndWrite(entry.path(), outputDir, relOut);
				imported += clips.written;
				failed   += clips.failed;
			}
			break;
		}
		case SourceKind::None:     break;
		}

		ok ? ++imported : ++failed;
		if (!ok)
			std::cerr << "asset_compiler: import failed: " << entry.path() << "\n";
	}

	std::cout << "asset_compiler: " << imported << " imported, "
	          << skipped << " up-to-date, " << failed << " failed\n";
	return failed == 0 ? 0 : 2;
}
