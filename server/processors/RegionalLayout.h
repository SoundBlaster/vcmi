/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include "../../lib/mapping/MapTopology.h"
#include "../../lib/mapping/RegionalTerrain.h"
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdlib>
#include <map>
#include <optional>
#include <vector>

namespace RegionalExploration
{
inline const std::array<int3, 4> directions{int3(0, -1, 0), int3(1, 0, 0), int3(0, 1, 0), int3(-1, 0, 0)};
inline constexpr int districtSide = 36;
inline constexpr int water = 8;
inline constexpr int sand = 4;
inline constexpr int roadHistoryApproach = 6;
inline constexpr std::array<int, 3> roadHistoryDistances{12, 24, 36};
enum class Encounter { None, Cache, Campfire };

uint32_t coordinateHash(uint32_t seed, int x, int y);

class Layout
{
	uint32_t seed;
	int width;
	int height;
	int riverAxis;
	std::vector<int> riverCourse;
	bool toroidal;
	MapTopology topology;
	std::optional<RegionalTerrain::Grid> plan;
	std::map<int3, uint8_t> roads;
	std::map<int3, Encounter> encounters;
	std::vector<int3> fords;
	std::optional<int3> townEntry;
	mutable std::vector<int3> roadAnchors;

	int drift(int position, int salt, int stride, int amplitude, int period) const;
	void planRiver();
	void connect(const int3 & a, const int3 & b);
	void line(int3 a, const int3 & b);
	bool lake(const int3 & pos) const;
	bool riverTile(const int3 & pos) const;
	void indexRoadAnchors() const;
	void linkEastBank(const std::vector<int3> & eastJoints);

public:
	Layout(int width, int height, uint32_t seed, bool planTown, std::string_view regionalTerrain, bool wrap = false);
	bool wraps() const { return toroidal; }
	int preferredLand(const int3 & pos) const;
	bool ridge(const int3 & pos) const;
	int riverX(int y) const;
	int road(const int3 & pos) const;
	int terrain(const int3 & pos) const;
	int districtType(const int3 & pos, const std::array<float, 3> & probabilities) const;
	Encounter encounter(const int3 & pos) const;
	bool reserved(const int3 & pos) const;
	bool townSite(const int3 & pos) const;
	std::optional<int3> roadAnchor(const int3 & pos) const;
	std::map<int3, int> roadDistances(const int3 & start, int limit) const;
	const std::optional<int3> & destinationTown() const { return townEntry; }
	const std::vector<int3> & crossings() const { return fords; }
	const std::map<int3, uint8_t> & routes() const { return roads; }
	const std::map<int3, Encounter> & objectives() const { return encounters; }
};
}
