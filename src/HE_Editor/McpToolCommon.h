#pragma once

// ─── What every path-taking MCP tool needs ───────────────────────────────────
// The argument readers and — the load-bearing half — the ONE confinement rule.
//
// McpToolRegistry.h promises an external client no file access. The asset tools
// and the scene tools both take paths, so that promise is only as good as
// `checkPath`, and it must be exactly one function: two copies of a boundary are
// two boundaries, and the second one is the one that quietly stops matching the
// first. This file exists because the scene tools were the second caller.
//
// Three separate refusals, because they are three different mistakes: a shape
// that is not a content-relative path at all, a path that RESOLVES outside every
// known root (which is what `..` buys), and the reserved "Engine/" namespace,
// which the Content Browser also refuses to mutate.

#include "McpToolRegistry.h"

#include <Types/Enums.h>   // AssetType, for the per-type listing below

#include <nlohmann/json.hpp>
#include <functional>
#include <optional>
#include <string>
#include <vector>

class ContentManager;

namespace HE::Ed
{

// ── Small readers ────────────────────────────────────────────────────────────
// A missing or wrongly-typed argument reads as the fallback rather than
// throwing: the schema is what tells a client the shape, and a handler that
// threw on a stray null would take the bridge's frame with it.
std::string strArg (const nlohmann::json& args, const char* key);
bool        boolArg(const nlohmann::json& args, const char* key, bool fallback = false);
int         intArg (const nlohmann::json& args, const char* key, int fallback);

// `is_number`, not `is_number_float`: a client that sends 5 where the schema
// says number means 5.0, and refusing that is a refusal nobody can debug from
// the schema. `hasArg` is the separate question of whether it was sent at all —
// which for a coordinate is not the same as "sent 0".
double numArg(const nlohmann::json& args, const char* key, double fallback);
bool   hasArg(const nlohmann::json& args, const char* key);

nlohmann::json objectSchema(nlohmann::json properties, std::vector<std::string> required);
nlohmann::json stringProp(const char* what);
nlohmann::json numberProp(const char* what);

// ── Confinement ──────────────────────────────────────────────────────────────
struct PathCheck
{
	std::string rel;              // normalised, forward slashes
	std::string abs;              // lexically normal, inside a known root
	bool        engine = false;   // under the reserved "Engine/" namespace
	bool        ok = false;
	ToolResult  failure = ToolResult::ok(nlohmann::json::object());
};

// `argName` names the offending argument in the refusal, so a client reads
// which of its fields was wrong rather than which of ours.
PathCheck checkPath(ContentManager& content, const std::string& raw, bool mustExist,
                    const char* argName);

// The reserved namespace is read-only from a project's perspective — the same
// gate the Content Browser applies (`engineLocked`), and for the same reason:
// those files are the shipped engine defaults, shared by every project on this
// machine.
ToolResult failEngineReadOnly(const std::string& rel);

// ── The write gate of an asset family ────────────────────────────────────────
// Every asset family (animator, clip, input, material, particle, sequence, type,
// widget) refuses a write for the same four reasons, and in the same order:
// the Engine/ namespace, play-in-editor, a collaboration lock held by someone
// else, unsaved edits in an open tab. The order is the refusal a client reads
// when more than one applies, so it lives here once instead of in eight copies
// (EDT-1208). The codes are the tools' contract (read_only, play_mode,
// locked_by_other, dirty) and do not change; what does differ per family is
// WHY play mode and a dirty tab are a problem, so those two texts are the
// family's own.
struct WriteGateText
{
	const char* playMode;   // the whole play_mode refusal
	// The dirty refusal after "'<rel>' ". nullptr: the family has no dirty
	// check at this point (the widget tools route a dirty tab's edit into it).
	const char* dirty;
};

// The refusal for a write to `p`, or nothing if the write may go ahead. A hook
// left empty answers "no" (not playing, not locked, not dirty), as every family
// treated it before; each hook is asked only if the ones before it let it pass.
std::optional<ToolResult> refuseAssetWrite(const PathCheck& p,
                                           const std::function<bool()>& isPlaying,
                                           const std::function<bool(const std::string&)>& lockedByOther,
                                           const std::function<bool(const std::string&)>& isDirty,
                                           const WriteGateText& text);

// What refuseAssetWrite asks LAST, once every refusal above has let a write
// through: the editor's claim on the asset (McpAssetClaims.h). It takes the
// claim for the calling client, or refuses with `claimed_by_other` when a
// different MCP client holds it. One process-wide hook rather than a ninth hook
// in every family's struct, because the answer is the same for all of them.
// Empty (the default, and every test that does not set it) = no claims.
// Whoever sets it clears it (set to {}) before what it captures goes away.
using AssetClaimGate = std::function<std::optional<ToolResult>(const PathCheck&)>;
void setAssetClaimGate(AssetClaimGate gate);
// The same claim for a writer with a gate of its own (hc_*, addressed by key).
std::optional<ToolResult> claimAsset(const PathCheck& p);

// ── Finding every asset of a type in the project ─────────────────────────────
// What the "list them all" half of a tool family needs, and the third caller is
// what put it here (input first, then material). The rules are asset_list's and
// they are all three load-bearing: dotfiles are VCS/OS bookkeeping rather than
// content anyone put there, the result is SORTED so two calls on an unchanged
// project answer identically (a client diffing its own earlier answer should see
// its changes, not the directory order), and the count is capped because MCP
// handlers run on the editor's frame thread (McpBridge.h) — a full walk of a
// large project would stall it.
//
// The type comes from `EditorAssetTypeCache`, i.e. the HAsset header sniff:
// nothing is loaded to answer this, so a question cannot change its own answer.
// Only the PROJECT's content root is walked, never the engine's.
struct ContentAsset
{
	std::string   rel;
	std::string   abs;
	HE::AssetType type = HE::AssetType::Unknown;
};

// `want` empty = every .hasset. `truncated` says the cap was reached.
std::vector<ContentAsset> walkContentAssets(ContentManager& content,
                                            const std::vector<HE::AssetType>& want,
                                            int limit, bool& truncated);

} // namespace HE::Ed
