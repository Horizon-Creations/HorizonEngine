#pragma once
#include <filesystem>
#include <memory>
#include "ContentManager/Assets.h"
#include "ImporterCommon.h"   // Importer::OutputTargets

// Imports a .csv into a StringTableAsset: the game's texts, a key per row and a
// language per column (HE::loc::tableFromCsv says what the file looks like). Every
// string table in the project counts at run time; nothing has to reference one.
class StringTableImporter {
public:
	// A .csv is many things. Whether this one starts with a "key" column — asked by
	// asset_compiler, which walks a whole folder and must not fail on somebody's
	// spreadsheet of level statistics.
	static bool isStringTable(const std::filesystem::path& sourcePath);

	static std::unique_ptr<StringTableAsset> import(
		const std::filesystem::path&   sourcePath,
		const std::filesystem::path&   contentRoot,
		const std::filesystem::path&   relativeOutputDir = {},
		const Importer::OutputTargets& outputs = {});
};
