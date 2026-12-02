#pragma once
#include <string>
#include <vector>

// An entity's tags ("Coin", "Enemy"): labels a script asks about
// (World.Entity.hasTag, World.md). Exact, case-sensitive names, kept sorted
// and unique so a saved scene does not change shape with the order they were
// added in. Absent = no tags; an entity that loses its last tag loses the
// component, so a scene that never used tags never writes the key.
struct TagComponent {
	std::vector<std::string> tags;
};
