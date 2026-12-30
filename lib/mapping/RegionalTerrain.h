/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <string_view>

namespace RegionalTerrain
{
inline constexpr char key[] = "regionalTerrainV1";
inline constexpr char expeditionsKey[] = "regionalExpeditionsV1";
inline constexpr char toroidalKey[] = "regionalTerrainToroidalV1";
inline constexpr int side = 12;
using Grid = std::array<uint8_t, side * side>;

inline Grid decode(std::string_view data)
{
	// Indices follow the surface entries in GeneratedMapState::terrainIds.
	constexpr std::array<std::string_view, 7> codes{"dt", "gr", "rg", "sn", "sa", "sw", "lv"};
	Grid grid;
	if(data.size() != grid.size() * 2)
		throw std::runtime_error("regionalTerrainV1 requires 144 two-letter terrain codes");
	for(size_t i = 0; i < grid.size(); ++i)
	{
		const auto it = std::find(codes.begin(), codes.end(), data.substr(2 * i, 2));
		if(it == codes.end())
			throw std::runtime_error("Invalid regionalTerrainV1 surface at cell " + std::to_string(i));
		grid[i] = static_cast<uint8_t>(it - codes.begin());
	}
	return grid;
}
}
