#pragma once

// ─── Which MCP client is working on which asset ──────────────────────────────
// An asset an MCP client writes is CLAIMED by that client until it calls
// asset_finish (or hangs up). The claim is what the human sees — the asset's tab
// opens in the background and is marked "Claude" in the tab bar — what a second
// MCP client is refused by (`claimed_by_other`), and, in a collaboration
// session, what holds the asset's lock so a peer's tools are refused too
// (EditorApplication's lock sweep keeps every claimed key locked).
//
// Taken at the shared write gate of the asset families (refuseAssetWrite, via
// setAssetClaimGate in McpToolCommon.h), so every family that goes through that
// gate claims without a line of its own.
//
// Header-only and free of the editor, as McpLockBook is: the caller decides
// what opening a tab and giving a lock back mean.

#include "McpClientCameras.h"   // McpClientId

#include <map>
#include <string>
#include <utility>
#include <vector>

namespace HE::Ed
{

struct McpAssetClaim
{
	McpClientId client = 0;
	std::string tabPath;           // the tab bar's own spelling; "" = no editor tab for this type
	bool        openedTab = false; // the claim opened that tab, so finishing may close it again
};

class McpAssetClaims
{
public:
	// Keyed by content-relative path, the collaboration key of a content asset.
	const McpAssetClaim* find(const std::string& rel) const
	{
		const auto it = m_claims.find(rel);
		return it == m_claims.end() ? nullptr : &it->second;
	}

	// The claim marking a tab, for the tab bar.
	const McpAssetClaim* byTabPath(const std::string& tabPath) const
	{
		if (tabPath.empty()) return nullptr;
		for (const auto& [rel, c] : m_claims)
			if (c.tabPath == tabPath) return &c;
		return nullptr;
	}

	void put(const std::string& rel, McpAssetClaim c) { m_claims[rel] = std::move(c); }
	void release(const std::string& rel) { m_claims.erase(rel); }

	// Everything `client` holds, removed and handed back for the caller to tidy.
	std::vector<std::pair<std::string, McpAssetClaim>> takeClient(McpClientId client)
	{
		std::vector<std::pair<std::string, McpAssetClaim>> out;
		for (auto it = m_claims.begin(); it != m_claims.end(); )
		{
			if (it->second.client != client) { ++it; continue; }
			out.emplace_back(it->first, std::move(it->second));
			it = m_claims.erase(it);
		}
		return out;
	}

	const std::map<std::string, McpAssetClaim>& all() const { return m_claims; }

private:
	std::map<std::string, McpAssetClaim> m_claims;
};

} // namespace HE::Ed
