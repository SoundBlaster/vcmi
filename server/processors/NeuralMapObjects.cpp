/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "../StdInc.h"
#include "NeuralMapObjects.h"
#include "NeuralExploration.h"
#include "RegionalLayout.h"

#include "../../lib/CCreatureHandler.h"
#include "../../lib/CRandomGenerator.h"
#include "../../lib/entities/faction/CTownHandler.h"
#include "../../lib/filesystem/Filesystem.h"
#include "../../lib/mapObjectConstructors/AObjectTypeHandler.h"
#include "../../lib/mapObjectConstructors/CObjectClassesHandler.h"
#include "../../lib/mapObjects/CGCreature.h"
#include "../../lib/mapObjects/CGTownInstance.h"
#include "../../lib/mapObjects/ObjectTemplate.h"
#include "../../lib/mapObjects/army/CStackInstance.h"
#include "../../lib/mapping/CMap.h"
#include "../../lib/mapping/CMapEditManager.h"
#include "../../lib/spells/CSpellHandler.h"

namespace RegionalExploration
{
namespace
{
struct Cell
{
	int distance = -1;
	int3 towardRoad = int3(-1);
	bool occupied = false;
	bool reserved = false;
};

class MapPopulation
{
	CMap & map;
	const Layout & layout;
	const MapTopology topology;
	const uint32_t seed;
	CRandomGenerator random;
	const std::set<MapObjectID> types = LIBRARY->objtypeh->knownObjects();
	std::vector<Cell> cells;
	std::vector<int3> land;
	std::vector<int3> towns;
	std::set<FactionID> usedFactions;
	std::vector<int3> approaches;
	std::map<std::pair<MapObjectID, TerrainId>, std::vector<Scenery>> sites;

	Cell & cell(const int3 & pos)
	{
		return cells.at(pos.y * map.width + pos.x);
	}

	int3 neighbor(const int3 & pos, const int3 & offset) const
	{
		return topology.canonicalize(pos + offset).value();
	}

	int distance(const int3 & a, const int3 & b) const
	{
		const auto delta = topology.displacement(a, b);
		return std::max(std::abs(delta.x), std::abs(delta.y));
	}

	void indexRoads()
	{
		for(const auto & [pos, mask] : layout.routes())
			if(mask && map.getTile(pos).hasRoad() && map.getTile(pos).isLand())
			{
				cell(pos).distance = 0;
				cell(pos).reserved = true;
				land.push_back(pos);
			}
		for(size_t i = 0; i < land.size(); ++i)
		{
			const auto current = land[i];
			for(const auto & delta : directions)
			{
				const auto next = neighbor(current, delta);
				auto & tile = cell(next);
				if(tile.distance >= 0 || !map.getTile(next).entrableTerrain(true, false))
					continue;
				tile.distance = cell(current).distance + 1;
				tile.towardRoad = current;
				land.push_back(next);
			}
		}
		for(size_t i = land.size(); i > 1; --i)
			std::swap(land[i - 1], land[random.nextInt(static_cast<int>(i) - 1)]);
	}

	// Reserve the entire sprite and an approach from the south to a through road.
	// Every subsequent object and obstacle must leave the approach open.
	bool reserve(const ObjectTemplate & shape, const int3 & anchor, bool homogeneous)
	{
		if(!map.isInTheMap(anchor))
			return false;
		std::vector<int3> footprint;
		for(int y = 0; y < static_cast<int>(shape.getHeight()); ++y)
			for(int x = 0; x < static_cast<int>(shape.getWidth()); ++x)
			{
				if(!shape.isVisibleAt(x,y) && !shape.isBlockedAt(x,y) && !shape.isVisitableAt(x,y))
					continue;
				const auto pos = anchor - int3(x,y,0);
				if(!map.isInTheMap(pos) || cell(pos).reserved || cell(pos).distance < 0)
					return false;
				if(homogeneous && map.getTile(pos).getTerrainID() != map.getTile(anchor).getTerrainID())
					return false;
				footprint.push_back(pos);
			}
		if(shape.isVisitable())
		{
			const int3 south(0,1,0);
			if(!shape.visitableFromOffset(south).value_or(true))
				return false;
			const auto entry = anchor - shape.getVisitableOffset();
			auto step = neighbor(entry, south);
			std::vector<int3> path;
			while(true)
			{
				const auto & tile = cell(step);
				if(tile.distance < 0 || tile.occupied || std::find(footprint.begin(), footprint.end(), step) != footprint.end())
					return false;
				if(tile.reserved)
					break;
				path.push_back(step);
				step = tile.towardRoad;
			}
			if(shape.id == Obj::TOWN)
			{
				approaches.insert(approaches.end(), path.begin(), path.end());
				approaches.push_back(entry);
			}
			for(const auto & pos : path)
				cell(pos).reserved = true;
		}
		for(const auto & pos : footprint)
		{
			cell(pos).occupied = true;
			cell(pos).reserved = true;
		}
		return true;
	}

	void placeTown(int index, bool capital)
	{
		std::vector<std::pair<int, int3>> candidates;
		for(const auto & pos : land)
		{
			if(cell(pos).reserved || cell(pos).distance > 7 || pos.y <= 3 || pos.y >= map.height - 2
				|| pos.x < 4 || pos.x >= map.width - 4)
				continue;
			if(cell(pos + int3(0,1,0)).distance != cell(pos).distance - 1)
				continue;
			int separation = map.width;
			for(const auto & town : towns)
				separation = std::min(separation, distance(pos, town));
			int open = 0;
			topology.forEachTileInRectangle(pos, 5, 5, [&](const int3 & tile)
			{
				if(cell(tile).distance > 0 && !cell(tile).reserved)
					++open;
			});
			const int score = separation * 8 - cell(pos).distance - std::max(0, 90 - open);
			candidates.emplace_back(score, pos);
		}
		std::stable_sort(candidates.begin(), candidates.end(), [](const auto & a, const auto & b){ return a.first > b.first; });
		for(const auto & candidate : candidates)
		{
			const auto & pos = candidate.second;
			const auto terrain = map.getTile(pos).getTerrainID();
			std::vector<FactionID> factions;
			for(const auto id : LIBRARY->townh->getDefaultAllowed())
				if(!LIBRARY->isDemoData() || id == FactionID::CASTLE)
					factions.push_back(id);
			const auto preference = [&](FactionID faction)
			{
				return 2 * !usedFactions.contains(faction) + faction.toFaction()->isNativeTerrain(terrain);
			};
			std::stable_sort(factions.begin(), factions.end(), [&](auto a, auto b){ return preference(a) > preference(b); });
			for(const auto faction : factions)
			{
				const auto & handler = LIBRARY->objtypeh->getHandlerFor(Obj::TOWN, faction);
				auto town = std::dynamic_pointer_cast<CGTownInstance>(handler.create(map.cb, nullptr));
				town->addBuilding(BuildingID::DEFAULT);
				if(capital)
					town->addBuilding(BuildingID::FORT);
				town->appearance = handler.getOverride(terrain, town.get());
				if(!town->appearance || !town->appearance->isVisitable())
					continue;
				const auto anchor = pos + town->appearance->getVisitableOffset();
				if(!reserve(*town->appearance, anchor, false))
					continue;
				town->setAnchorPos(anchor);
				town->tempOwner = PlayerColor::NEUTRAL;
				for(const auto spell : LIBRARY->spellh->getDefaultAllowed())
					town->possibleSpells.push_back(spell);
				if(capital)
				{
					town->tempOwner = PlayerColor(index);
					auto & player = map.players.at(index);
					player.allowedFactions = {faction};
					player.canHumanPlay = true;
					player.canComputerPlay = true;
					player.hasMainTown = true;
					player.posOfMainTown = anchor;
					player.generateHeroAtMainTown = true;
					player.team = TeamID(index);
				}
				map.getEditManager()->insertObject(town);
				towns.push_back(pos);
				usedFactions.insert(faction);
				return;
			}
		}
		throw std::runtime_error("No free town site along the road network");
	}

	const std::vector<Scenery> & templates(MapObjectID type, TerrainId terrain)
	{
		const auto [it, added] = sites.try_emplace(std::make_pair(type, terrain));
		if(added && types.contains(type))
			for(const auto sub : LIBRARY->objtypeh->knownSubObjects(type))
				for(const auto & shape : LIBRARY->objtypeh->getHandlerFor(type, sub).getMostSpecificTemplates(terrain))
					if(shape->isVisitable() && CResourceHandler::get()->existsResource(shape->animationFile.addPrefix("SPRITES/")))
						it->second.push_back({type, sub, shape});
		return it->second;
	}

	void insert(const Scenery & item, const int3 & anchor)
	{
		const auto & handler = LIBRARY->objtypeh->getHandlerFor(item.type, item.subtype);
		auto object = handler.create(map.cb, item.shape);
		object->setAnchorPos(anchor);
		if(item.type == Obj::MINE)
			object->setOwner(PlayerColor::NEUTRAL);
		if(item.type == Obj::MONSTER)
		{
			auto guard = std::dynamic_pointer_cast<CGCreature>(object);
			guard->initialCharacter = CGCreature::Character::HOSTILE;
			const CreatureID creature(item.subtype.getNum());
			const int strength = 2000 + random.nextInt(4000);
			const int count = std::clamp(strength / creature.toEntity(LIBRARY)->getAIValue(), 3, 90);
			guard->putStack(SlotID(0), std::make_unique<CStackInstance>(map.cb, creature, count));
		}
		map.getEditManager()->insertObject(object);
	}

	bool site(const int3 & pos, MapObjectID type, std::optional<MapObjectSubID> subtype = {})
	{
		if(cell(pos).reserved || cell(pos).distance < 0)
			return false;
		const auto & choices = templates(type, map.getTile(pos).getTerrainID());
		if(choices.empty())
			return false;
		const size_t start = random.nextInt(static_cast<int>(choices.size()) - 1);
		for(size_t i = 0; i < choices.size(); ++i)
		{
			const auto & variant = choices.at((start + i) % choices.size());
			if(subtype && variant.subtype != *subtype)
				continue;
			const auto anchor = pos + variant.shape->getVisitableOffset();
			if(reserve(*variant.shape, anchor, false))
			{
				insert(variant, anchor);
				return true;
			}
		}
		return false;
	}

	void settlements(int players)
	{
		map.howManyTeams = players;
		map.areAnyPlayers = true;
		for(int i = 0; i < std::max(8, players + 2); ++i)
			placeTown(i, i < players);

		auto * editor = map.getEditManager();
		editor->getTerrainSelection().setSelection(approaches);
		editor->drawRoad(RoadId::DIRT_ROAD, &random);

		for(int i = 0; i < players; ++i)
		{
			const auto start = towns.at(i);
			std::vector<int3> nearby;
			topology.forEachTileInRectangle(start, 14, 14, [&](const int3 & pos)
			{
				if(cell(pos).distance > 0)
					nearby.push_back(pos);
			});
			const auto score = [&](const int3 & pos)
			{
				return std::abs(distance(start, pos) - 5) * 4 + cell(pos).distance + coordinateHash(seed, pos.x, pos.y) % 5;
			};
			std::stable_sort(nearby.begin(), nearby.end(), [&](const auto & a, const auto & b){ return score(a) < score(b); });
			for(const auto resource : {GameResID::WOOD, GameResID::ORE})
				for(const auto & pos : nearby)
					if(site(pos, Obj::MINE, MapObjectSubID(resource)))
						break;
			for(const auto resource : {GameResID::WOOD, GameResID::ORE, GameResID::GOLD})
				for(const auto & pos : nearby)
					if(site(pos, Obj::RESOURCE, MapObjectSubID(resource)))
						break;
			for(const auto type : {Obj::TREASURE_CHEST, Obj::CAMPFIRE, Obj::LEARNING_STONE})
				for(const auto & pos : nearby)
					if(site(pos, type))
						break;
		}
	}

	void adventures()
	{
		for(const auto & [pos, encounter] : layout.objectives())
			site(pos, encounter == Encounter::Campfire ? Obj::CAMPFIRE : Obj::TREASURE_CHEST);

		const std::array<MapObjectID, 16> landmarks{
			Obj::MERCENARY_CAMP, Obj::MARLETTO_TOWER, Obj::STABLES, Obj::STAR_AXIS,
			Obj::SCHOOL_OF_WAR, Obj::GARDEN_OF_REVELATION, Obj::SCHOOL_OF_MAGIC, Obj::TEMPLE,
			Obj::MAGIC_WELL, Obj::FOUNTAIN_OF_YOUTH, Obj::WINDMILL, Obj::LEARNING_STONE,
			Obj::TRADING_POST, Obj::MYSTICAL_GARDEN, Obj::IDOL_OF_FORTUNE, Obj::HILL_FORT
		};
		for(const auto & pos : land)
		{
			if(cell(pos).reserved || std::ranges::any_of(towns, [&](const auto & town){ return distance(pos, town) < 7; }))
				continue;
			const auto roll = random.nextInt(99);
			if(roll < 1)
				site(pos, Obj::MINE, MapObjectSubID(random.nextInt(GameResID::GOLD)));
			else if(roll < 4)
				site(pos, landmarks.at(random.nextInt(static_cast<int>(landmarks.size()) - 1)));
			else if(roll < 6)
				site(pos, Obj::TREASURE_CHEST);
			else if(roll < 7)
				site(pos, Obj::CAMPFIRE);
			else if(roll < 10)
				site(pos, Obj::RESOURCE);
		}
	}

	void guards()
	{
		const auto monsters = LIBRARY->objtypeh->knownSubObjects(Obj::MONSTER);
		std::vector<MapObjectSubID> creatures;
		for(const auto & creature : LIBRARY->creh->getObjects())
			if(!creature->special && creature->getAIValue() >= 50 && creature->getAIValue() < 1000 && monsters.contains(creature->getId()))
				creatures.push_back(creature->getId());
		if(creatures.empty())
			return;
		int remaining = static_cast<int>(land.size()) / 150;
		for(const auto & pos : land)
		{
			if(!remaining)
				break;
			if(cell(pos).reserved || cell(pos).distance < 3)
				continue;
			if(std::ranges::any_of(towns, [&](const auto & town){ return distance(pos, town) < 9; }))
				continue;
			bool reward = false;
			bool clear = true;
			for(const auto & offset : int3::getDirs())
			{
				const auto & tile = map.getTile(neighbor(pos, offset));
				if(tile.hasRoad() || (tile.visitable() && map.getObject(tile.topVisitableObj())->ID == Obj::MONSTER))
					clear = false;
				else if(tile.visitable())
					reward = true;
			}
			if(clear && reward && site(pos, Obj::MONSTER, creatures.at(random.nextInt(static_cast<int>(creatures.size()) - 1))))
				--remaining;
		}
	}

	void landscape()
	{
		std::map<std::pair<Cover, TerrainId>, std::vector<Scenery>> palettes;
		for(const auto & pos : land)
		{
			if(cell(pos).reserved)
				continue;
			const auto terrain = map.getTile(pos).getTerrainID();
			const bool ridge = layout.ridge(pos);
			const int grove = static_cast<int>(coordinateHash(seed, pos.x / 6, pos.y / 6) % 100);
			const int roll = random.nextInt(99);
			if(roll > (grove < 45 ? 75 : 32))
				continue;
			const auto cover = ridge && roll < 20 ? Cover::Mountain : roll < 29 && grove > 42 ? Cover::Stone : Cover::Forest;
			const auto [it, added] = palettes.try_emplace(std::make_pair(cover, terrain));
			if(added)
			{
				it->second = scenery(cover, terrain, types);
				std::erase_if(it->second, [](const auto & variant)
				{
					return !CResourceHandler::get()->existsResource(variant.shape->animationFile.addPrefix("SPRITES/"));
				});
			}
			const auto & palette = it->second;
			if(palette.empty())
				continue;
			for(int trial = 0; trial < 5; ++trial)
			{
				const auto & item = palette.at(random.nextInt(static_cast<int>(palette.size()) - 1));
				const auto anchor = pos - *item.shape->getBlockedOffsets().begin();
				if(reserve(*item.shape, anchor, true))
				{
					insert(item, anchor);
					break;
				}
			}
		}
	}

public:
	MapPopulation(CMap & map, const Layout & layout, uint32_t seed)
		: map(map), layout(layout), topology(map.getTopology()), seed(seed), random(static_cast<int>(seed)), cells(map.width * map.height)
	{
	}

	void populate(int players)
	{
		indexRoads();
		settlements(players);
		adventures();
		guards();
		landscape();
	}
};
}

void populateNeuralMap(CMap & map, const Layout & layout, uint32_t seed, int players)
{
	MapPopulation(map, layout, seed).populate(players);
}
}
