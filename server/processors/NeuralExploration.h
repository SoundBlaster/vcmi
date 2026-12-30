/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include "../../lib/constants/EntityIdentifiers.h"

class ObjectTemplate;
class CGameHandler;
class CMap;
class int3;

void loadExplorationModel();
void generateSight(CGameHandler & game, const int3 & center, const std::set<int3> & sight, bool starting);
void benchmarkExploration(CGameHandler & game, CMap & map, const int3 & start, int sightRadius, const std::string & filename);
void recordExplorationCheckpoint(const CMap & map, const char * event);

namespace RegionalExploration
{
enum class Cover { Forest, Stone, Mountain };

struct Scenery
{
	MapObjectID type;
	MapObjectSubID subtype;
	std::shared_ptr<const ObjectTemplate> shape;
};

std::vector<Scenery> scenery(Cover cover, TerrainId terrain, const std::set<MapObjectID> & objectTypes);
}
