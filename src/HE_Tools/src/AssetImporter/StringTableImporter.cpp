#include "StringTableImporter.h"
#include "Diagnostics/Logger.h"
#include "Localization/Localization.h"
#include <algorithm>
#include <cctype>
#include <fstream>
#include <iterator>

bool StringTableImporter::isStringTable(const std::filesystem::path& sourcePath)
{
	std::ifstream in(sourcePath, std::ios::binary);
	std::string head(16, '\0');
	in.read(head.data(), static_cast<std::streamsize>(head.size()));
	head.resize(static_cast<size_t>(in.gcount()));
	if (head.rfind("\xEF\xBB\xBF", 0) == 0) head.erase(0, 3);
	head.erase(std::remove(head.begin(), head.end(), '"'), head.end());
	std::transform(head.begin(), head.end(), head.begin(),
	               [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
	return head.size() > 3 && head.compare(0, 3, "key") == 0 && (head[3] == ',' || head[3] == ';' || head[3] == '\t');
}

std::unique_ptr<StringTableAsset> StringTableImporter::import(
	const std::filesystem::path&   sourcePath,
	const std::filesystem::path&   contentRoot,
	const std::filesystem::path&   relativeOutputDir,
	const Importer::OutputTargets& outputs)
{
	std::ifstream in(sourcePath, std::ios::binary);
	if (!in)
	{
		HE_LOG_ERROR(Tool, "StringTableImporter: cannot open %s", sourcePath.string().c_str());
		return nullptr;
	}
	const std::string csv{ std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>() };
	std::string error;
	const auto table = HE::loc::tableFromCsv(csv, &error);
	if (!table)
	{
		HE_LOG_ERROR(Tool, "StringTableImporter: %s is not a string table: %s", sourcePath.string().c_str(), error.c_str());
		return nullptr;
	}

	const auto out = Importer::resolveOutput(outputs.asset, relativeOutputDir,
	                                         sourcePath.stem().string());
	auto asset = std::make_unique<StringTableAsset>();
	asset->type = HE::AssetType::StringTable;
	asset->name = out.name;
	asset->path = out.path;
	asset->json = HE::loc::tableToJson(*table);
	if (!Importer::writeAsset(*asset, contentRoot, sourcePath))
		return nullptr;

	// How much is still to translate, said where the file is touched.
	std::string missing;
	for (size_t l = 0; l < table->languages.size(); ++l)
	{
		const auto n = std::count_if(table->rows.begin(), table->rows.end(), [&](const auto& r) { return r.second[l].empty(); });
		if (n) missing += (missing.empty() ? "; without a text: " : ", ") + table->languages[l] + " " + std::to_string(n);
	}
	HE_LOG_INFO(Tool, "StringTableImporter: %s -> %s (%zu texts in %zu languages%s)", sourcePath.filename().string().c_str(),
	            asset->path.c_str(), table->rows.size(), table->languages.size(), missing.c_str());
	return asset;
}
