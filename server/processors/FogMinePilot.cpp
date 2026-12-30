/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "../StdInc.h"
#include "FogMinePilot.h"
#include "../CGameHandler.h"
#include "../../lib/CPlayerState.h"
#include "../../lib/GameLibrary.h"
#include "../../lib/gameState/CGameState.h"
#include "../../lib/json/JsonNode.h"
#include "../../lib/mapObjectConstructors/CObjectClassesHandler.h"
#include "../../lib/mapObjectConstructors/AObjectTypeHandler.h"
#include "../../lib/mapObjects/CGHeroInstance.h"
#include "../../lib/mapObjects/ObjectTemplate.h"
#include "../../lib/mapping/CMap.h"
#include <fstream>

namespace
{
using MineHead = std::array<std::array<double, 12>, 7>;

std::optional<MineHead> loadModel(const char * path)
{
	std::ifstream file(path, std::ios::binary | std::ios::ate);
	if(!file || file.tellg() <= 0 || file.tellg() > 16384)
		return std::nullopt;
	std::string bytes(static_cast<size_t>(file.tellg()), '\0');
	file.seekg(0);
	if(!file.read(bytes.data(), static_cast<std::streamsize>(bytes.size())))
		return std::nullopt;
	const JsonNode json(bytes.data(), bytes.size(), "fog mine weights");
	const auto & values = json["coefficients"];
	MineHead result{};
	if(!values.isVector() || values.Vector().size() != result.size())
		return std::nullopt;
	for(size_t i = 0; i < result.size(); ++i)
	{
		const auto & row = values.Vector().at(i);
		if(!row.isVector() || row.Vector().size() != result[i].size())
			return std::nullopt;
		for(size_t j = 0; j < result[i].size(); ++j)
		{
			const auto & value = row.Vector().at(j);
			if(!value.isNumber() || !std::isfinite(value.Float()))
				return std::nullopt;
			result[i][j] = value.Float();
		}
	}
	return result;
}

std::array<int, 7> rankMines(const MineHead & head, const CMap & map, const int3 & p)
{
	std::array<std::array<int, 2>, 7> neighbors{};
	bool nearTown = false;
	for(const auto & other : map.objects)
	{
		if(!other || (other->ID != Obj::TOWN && other->ID != Obj::MINE) || other->visitablePos().z != p.z)
			continue;
		const auto q = other->visitablePos();
		const auto distance = std::max(std::abs(p.x-q.x), std::abs(p.y-q.y));
		if(other->ID == Obj::TOWN && distance <= 8)
			nearTown = true;
		const auto type = other->getObjTypeIndex().getNum();
		if(other->ID == Obj::MINE && distance <= 4 && type >= 0 && type < 7)
			++neighbors[type][distance>1];
	}
	const int terrain = map.getTile(p).getTerrainID().getNum();
	std::array<double, 7> scores{};
	std::array<int, 7> order{};
	for(int i = 0; i < 7; ++i)
	{
		order[i] = i;
		scores[i] = head[i][0] + head[i][1]*nearTown + head[i][2]*std::log1p(neighbors[i][0])
			+ head[i][3]*std::log1p(neighbors[i][1]) + head[i][4+terrain];
	}
	std::stable_sort(order.begin(), order.end(), [&](int a, int b){ return scores[a] > scores[b]; });
	return order;
}

bool fits(const CMap & map, const TeamState & team, const ObjectTemplate & tpl, bool fromTop, const int3 & entry, const int3 & destination)
{
	const auto anchor = entry + tpl.getVisitableOffset();
	if(!map.isInTheMap(anchor))
		return false;
	std::set<int3> footprint;
	for(int x = 0; x < static_cast<int>(tpl.getWidth()); ++x)
		for(int y = 0; y < static_cast<int>(tpl.getHeight()); ++y)
			if(tpl.isBlockedAt(x,y) || tpl.isVisitableAt(x,y))
				footprint.insert(anchor-int3(x,y,0));
	if(!footprint.count(entry))
		return false;
	for(const auto & p : footprint)
	{
		if(!map.isInTheMap(p) || team.fogOfWarMap[p] || p == destination)
			return false;
		const auto & tile = map.getTile(p);
		if(!tile.isLand() || !tile.entrableTerrain() || tile.blocked() || tile.visitable() || tile.hasRoad())
			return false;
	}
	std::set<int3> approaches;
	for(const auto & delta : int3::getDirs())
	{
		const auto p = entry + delta;
		if(map.isInTheMap(p) && !footprint.count(p) && (delta.y >= 0 || fromTop))
		{
			const auto & t = map.getTile(p);
			if(t.entrableTerrain(true,false) && !t.blocked() && !t.visitable())
				approaches.insert(p);
		}
	}
	if(approaches.empty())
		return false;
	// Require a short walk from the hero even after the new footprint becomes solid.
	std::set<int3> seen{destination};
	std::vector<int3> frontier{destination};
	for(int depth = 0; depth <= 20 && !frontier.empty(); ++depth)
	{
		std::vector<int3> next;
		for(const auto & source : frontier)
		{
			if(approaches.count(source))
				return true;
			for(const auto & delta : int3::getDirs())
			{
				const auto p = source + delta;
				if(!map.isInTheMap(p) || footprint.count(p) || !seen.insert(p).second)
					continue;
				const auto & tile = map.getTile(p);
				if(tile.entrableTerrain(true,false) && !tile.blocked() && !tile.visitable())
					next.push_back(p);
			}
		}
		frontier.swap(next);
	}
	return false;
}
}

void tryPlaceFogMine(CGameHandler & game, const CGHeroInstance & hero, const int3 & destination, const std::set<int3> & revealed)
{
	const char * path = std::getenv("VCMI_FOG_MINE_MODEL");
	if(!path || !*path)
		return;
	const auto & state = game.gameState();
	const auto & map = state.getMap();
	const std::string name = "fog_neural_pilot_mine_1";
	if(map.toroidal || state.players.size() != 1 || map.instanceNames.count(name))
		return;
	static const auto model = loadModel(path);
	if(!model)
	{
		logGlobal->error("FOW_MODEL invalid mine checkpoint");
		return;
	}
	const auto * team = state.getPlayerTeam(hero.getOwner());
	if(!team)
		return;
	int rejected = 0;
	for(const auto & p : revealed)
	{
		const auto terrain = map.getTile(p).getTerrainID();
		if(terrain.getNum()<0 || terrain.getNum()>=8)
			continue;
		for(const int subtype : rankMines(*model,map,p))
		{
			auto & handler = LIBRARY->objtypeh->getHandlerFor(Obj::MINE, MapObjectSubID(subtype));
			for(const auto & tpl : handler.getTemplates(terrain))
			{
				if(!fits(map,*team,*tpl,handler.isVisitableFromTop(),p,destination))
				{
					if(++rejected == 256)
					{
						logGlobal->debug("FOW_MODEL deferred after %d rejected templates", rejected);
						return;
					}
					continue;
				}
				auto object = game.createNewObject(p,Obj::MINE,MapObjectSubID(subtype));
				object->appearance = tpl;
				object->setAnchorPos(p+tpl->getVisitableOffset());
				object->instanceName = name;
				game.newObject(object,PlayerColor::NEUTRAL);
				logGlobal->info("FOW_MODEL committed mine %d at %s; rejected %d templates",subtype,p.toString(),rejected);
				return;
			}
		}
	}
	logGlobal->debug("FOW_MODEL no fitting mine in %d revealed tiles; rejected %d templates",revealed.size(),rejected);
}
