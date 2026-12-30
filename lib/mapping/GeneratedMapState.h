/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include "CMap.h"
#include "../networkPacks/GeneratedTerrain.h"

namespace GeneratedMapState
{
inline constexpr char scope[] = "vcmi.generatedMap";
inline constexpr char approachScope[] = "vcmi.settlementApproaches";
inline constexpr char foundationScope[] = "vcmi.settlementFoundations";
inline constexpr char routeTownKey[] = "routeTown";
inline constexpr std::array<int,10> terrainIds{0,2,5,3,1,4,7,6,8,9};

DLL_LINKAGE std::set<int3> viewNeighborhood(const CMap & map, const GeneratedTerrain & pack);
// Four 10-bit frame/flip pairs, plus one. Zero means a single native frame.
DLL_LINKAGE uint64_t viewQuarters(const CMap & map, const int3 & pos);
void setViewQuarters(CMap & map, const int3 & pos, uint64_t quarters);
DLL_LINKAGE bool enabled(const CMap & map);
DLL_LINKAGE bool regionsEnabled(const CMap & map);
DLL_LINKAGE bool toroidalTerrainEnabled(const CMap & map);
DLL_LINKAGE bool expeditionsEnabled(const CMap & map);
DLL_LINKAGE const JsonNode & regionalTerrain(const CMap & map);
DLL_LINKAGE std::optional<bool> routeTownEnabled(const CMap & map);
DLL_LINKAGE bool approachReserved(const CMap & map, const int3 & pos);
DLL_LINKAGE int foundationTerrain(const CMap & map, const int3 & pos);
void enableRegions(CMap & map);
DLL_LINKAGE int seed(const CMap & map);
DLL_LINKAGE void setSeed(CMap & map, int value);
DLL_LINKAGE void recordCell(CMap & map, const GeneratedCell & cell);
DLL_LINKAGE int token(const CMap & map, const int3 & p);
}
