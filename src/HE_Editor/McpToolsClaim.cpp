#include "McpToolHooks.h"

#include "McpAssetClaims.h"
#include "McpToolCommon.h"

#include <memory>
#include <string>

// ─── Claims and asset_finish ─────────────────────────────────────────────────
// See McpClaimHooks in McpToolHooks.h for what a claim is and who takes it.

namespace HE::Ed
{

using nlohmann::json;

namespace
{
std::string clientName(McpClientId c) { return "MCP client #" + std::to_string(c); }
} // namespace

void registerClaimTools(McpToolRegistry& registry, ContentManager& content,
                        McpAssetClaims& claims, McpClaimHooks hooksIn)
{
	auto h = std::make_shared<McpClaimHooks>(std::move(hooksIn));
	McpToolRegistry* reg = &registry;
	McpAssetClaims*  book = &claims;
	ContentManager*  cm = &content;

	// Asked by refuseAssetWrite once nothing else refused the write.
	setAssetClaimGate([reg, book, h](const PathCheck& p) -> std::optional<ToolResult> {
		const McpClientId caller = reg->callingClient();
		if (const McpAssetClaim* c = book->find(p.rel))
		{
			if (c->client == caller)
			{
				// Find-or-push again: the human may have closed the marked tab.
				McpAssetClaim again = *c;
				bool opened = false;
				if (h->openTab) again.tabPath = h->openTab(p.rel, p.abs, opened);
				again.openedTab = again.openedTab || opened;
				book->put(p.rel, std::move(again));
				return std::nullopt;
			}
			return ToolResult::fail("claimed_by_other",
				"'" + p.rel + "' is being worked on by " + clientName(c->client) +
				" (its tab is marked in the editor). Wait until it calls asset_finish "
				"or disconnects, or work on something else.");
		}
		McpAssetClaim c;
		c.client = caller;
		if (h->openTab) c.tabPath = h->openTab(p.rel, p.abs, c.openedTab);
		book->put(p.rel, std::move(c));
		return std::nullopt;
	});

	// Drop the claim on `rel`; close the tab the claim opened if nothing in it
	// is unsaved, and give the session lock back.
	auto letGo = [book, h](const std::string& rel, const McpAssetClaim& c, bool close) {
		book->release(rel);
		bool closed = false;
		if (close && c.openedTab && !c.tabPath.empty() &&
		    !(h->isDirty && h->isDirty(c.tabPath)) && h->closeTab)
			closed = h->closeTab(c.tabPath);
		if (h->releaseLock) h->releaseLock(rel);
		return closed;
	};

	registry.addClientGoneHook([book, letGo](McpClientId client) {
		// No save: nobody is left to say the work was finished.
		for (const auto& [rel, c] : book->takeClient(client)) letGo(rel, c, /*close=*/true);
	});

	McpTool t;
	t.name        = "asset_finish";
	t.description =
		"Finish working on an asset: save its editor tab if it has unsaved edits, release "
		"the claim and the collaboration lock, and close the tab if the claim opened it. "
		"Any asset tool that writes (widget_*, material_*, input_*, type_*, particle_*, "
		"animator_*, clip_*, sequence_*) claims the asset for this client: its tab opens "
		"in the background marked as being worked on, other MCP clients are refused with "
		"'claimed_by_other', and in a collaboration session peers cannot take it. Call "
		"this when done with an asset; disconnecting releases claims without saving.";
	t.mutates     = true;
	t.inputSchema = objectSchema(json{
		{ "path",  stringProp("Content-relative path of the asset, as the write used it.") },
		{ "save",  json{ { "type", "boolean" },
		                 { "description", "Save unsaved edits in its tab first (default true)." } } },
		{ "close", json{ { "type", "boolean" },
		                 { "description", "Close the tab if the claim opened it and it is not "
		                                  "the one in front (default true)." } } },
	}, { "path" });
	t.handler = [reg, book, cm, h, letGo](const json& args) -> ToolResult {
		const PathCheck p = checkPath(*cm, strArg(args, "path"), /*mustExist=*/false, "path");
		if (!p.ok) return p.failure;
		const McpAssetClaim* found = book->find(p.rel);
		json out = json::object();
		out["path"] = p.rel;
		if (!found)
		{
			out["claimed"] = false;
			out["message"] = "'" + p.rel + "' was not claimed — nothing to release.";
			return ToolResult::ok(std::move(out));
		}
		if (found->client != reg->callingClient())
			return ToolResult::fail("claimed_by_other",
				"'" + p.rel + "' is claimed by " + clientName(found->client) +
				", not by this client.");
		const McpAssetClaim c = *found;   // letGo erases the entry

		bool saved = false;
		if (boolArg(args, "save", true) && !c.tabPath.empty() && h->isDirty && h->isDirty(c.tabPath))
		{
			if (!h->save || !h->save(c.tabPath))
				return ToolResult::fail("failed",
					"Could not save '" + p.rel + "' — the claim is kept. A read-only file "
					"or a full disk is the usual cause; the editor log carries the reason.");
			saved = true;
		}
		out["claimed"] = true;
		out["saved"]   = saved;
		out["closed"]  = letGo(p.rel, c, boolArg(args, "close", true));
		out["dirty"]   = !c.tabPath.empty() && h->isDirty && h->isDirty(c.tabPath);
		return ToolResult::ok(std::move(out));
	};
	registry.add(std::move(t));
}

} // namespace HE::Ed
