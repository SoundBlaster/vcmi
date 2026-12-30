/*
 * CMap.cpp, part of VCMI engine
 *
 * Authors: listed in file AUTHORS in main folder
 *
 * License: GNU General Public License v2.0 or later
 * Full text of license available in license.txt file, in main folder
 *
 */
#include "StdInc.h"
#include "MapTopology.h"
#include "CMap.h"
#include "GeneratedMapState.h"
#include "RegionalTerrain.h"

#include "CMapEditManager.h"
#include "CMapOperation.h"
#include "CCastleEvent.h"

#include "../CCreatureHandler.h"
#include "../CRandomGenerator.h"
#include "../CSkillHandler.h"
#include "../GameLibrary.h"
#include "../GameSettings.h"
#include "../MapLayerHandler.h"
#include "../RiverHandler.h"
#include "../RoadHandler.h"
#include "../TerrainHandler.h"

#include "../bonuses/Limiters.h"
#include "../callback/IGameInfoCallback.h"
#include "../entities/artifact/CArtHandler.h"
#include "../entities/hero/CHeroHandler.h"
#include "../gameState/CGameState.h"
#include "../mapObjects/CGHeroInstance.h"
#include "../mapObjects/CGTownInstance.h"
#include "../mapObjects/MiscObjects.h"
#include "../mapObjects/Quest.h"
#include "../mapObjects/ObjectTemplate.h"
#include "../serializer/JsonSerializeFormat.h"
#include "../spells/CSpellHandler.h"
#include "../texts/CGeneralTextHandler.h"

#include <vstd/RNG.h>

const CGHeroPlaceholder * CMap::findHeroPlaceholder(const int3 & position) const
{
	for(const auto * placeholder : getObjects<CGHeroPlaceholder>())
	{
		if(placeholder->coveringAt(position))
			return placeholder;
	}

	return nullptr;
}

const CGHeroPlaceholder * CMap::isHeroPlaceholderObjective(const EventCondition & condition) const
{
	if((condition.condition != EventCondition::CONTROL &&
		condition.condition != EventCondition::CONTROL_CURRENT &&
		condition.condition != EventCondition::DESTROY) ||
		condition.objectType.as<MapObjectID>() != Obj::HERO)
		return nullptr;

	return findHeroPlaceholder(condition.position);
}

void CMap::resolveHeroPlaceholderObjectives()
{
	for(TriggeredEvent & event : triggeredEvents)
	{
		auto patcher = [this, &event](EventCondition cond) -> EventExpression::Variant
		{
			if(const auto * placeholder = isHeroPlaceholderObjective(cond))
			{
				const std::string placeholderName = placeholder->heroType.has_value() ?
					placeholder->heroType->toHeroType()->getNameTranslated() :
					placeholder->instanceName;
				cond.objectType = MapObjectID(Obj::HERO_PLACEHOLDER);
				logGlobal->warn("Objective '%s': hero objective at %s points to hero placeholder '%s'; condition will remain unresolved until placeholder replacement is supported for normal maps",
					event.identifier, cond.position.toString(), placeholderName);
			}

			return cond;
		};

		event.trigger = event.trigger.morph(patcher);
	}
}

void Rumor::serializeJson(JsonSerializeFormat & handler)
{
	handler.serializeString("name", name);
	handler.serializeStruct("text", text);
}

CMapEvent::CMapEvent()
	: humanAffected(false)
	, computerAffected(false)
	, firstOccurrence(0)
	, nextOccurrence(0)
{

}

bool CMapEvent::occursToday(int currentDay) const
{
	if (disabled)
		return false;

	if (currentDay == firstOccurrence + 1)
		return true;

	if (nextOccurrence == 0)
		return false;

	if (currentDay < firstOccurrence)
		return false;

	return (currentDay - firstOccurrence - 1) % nextOccurrence == 0;
}

bool CMapEvent::affectsDifficulty(EMapDifficulty difficulty) const
{
	return affectedDifficulties.contains(difficulty);
}

bool CMapEvent::affectsPlayer(PlayerColor color, bool isHuman) const
{
	if (players.count(color) == 0)
		return false;

	if (!isHuman && !computerAffected)
		return false;

	if (isHuman && !humanAffected)
		return false;

	return true;
}

void CMapEvent::serializeJson(JsonSerializeFormat & handler)
{
	handler.serializeString("name", name);
	handler.serializeStruct("message", message);
	if (!handler.saving && handler.getCurrent()["players"].isNumber())
	{
		// compatibility for old maps
		int playersMask = 0;
		handler.serializeInt("players", playersMask);
		for (int i = 0; i < 8; ++i)
			if ((playersMask & (1 << i)) != 0)
				players.insert(PlayerColor(i));
	}
	else
	{
		handler.serializeIdArray("players", players);
	}
	handler.serializeInt("humanAffected", humanAffected);
	handler.serializeInt("computerAffected", computerAffected);
	handler.serializeInt("firstOccurrence", firstOccurrence);
	handler.serializeInt("nextOccurrence", nextOccurrence);
	resources.serializeJson(handler, "resources");

	auto deletedObjects = handler.enterArray("deletedObjectsInstances");
	deletedObjects.serializeArray(deletedObjectsInstances);
}

void CCastleEvent::serializeJson(JsonSerializeFormat & handler)
{
	CMapEvent::serializeJson(handler);
	handler.serializeBool("neutralAffected", neutralAffected, false);

	// TODO: handler.serializeIdArray("buildings", buildings);
	{
		std::vector<BuildingID> temp(buildings.begin(), buildings.end());
		auto a = handler.enterArray("buildings");
		a.syncSize(temp);
		for(int i = 0; i < temp.size(); ++i)
		{
			int buildingID = temp[i].getNum();
			a.serializeInt(i, buildingID);
			buildings.insert(buildingID);
		}
	}

	{
		auto a = handler.enterArray("creatures");
		a.syncSize(creatures);
		for(int i = 0; i < creatures.size(); ++i)
			a.serializeInt(i, creatures[i]);
	}
}

TerrainTile::TerrainTile():
	riverType(River::NO_RIVER),
	roadType(Road::NO_ROAD),
	terView(0),
	riverDir(0),
	roadDir(0),
	extTileFlags(0)
{
}

bool TerrainTile::isClear(const TerrainTile * from) const
{
	return entrableTerrain(from) && !blocked();
}

ObjectInstanceID TerrainTile::topVisitableObj(bool excludeTop) const
{
	if(visitableObjects.empty() || (excludeTop && visitableObjects.size() == 1))
		return {};

	if(excludeTop)
		return visitableObjects[visitableObjects.size()-2];

	return visitableObjects.back();
}

ObjectInstanceID TerrainTile::objectVisitedBy(ObjectInstanceID heroID) const
{
	return topVisitableObj(topVisitableObj() == heroID);
}

EDiggingStatus TerrainTile::getDiggingStatus(const bool excludeTop) const
{
	if(isWater() || !getTerrain()->isPassable())
		return EDiggingStatus::WRONG_TERRAIN;

	int allowedBlocked = excludeTop ? 1 : 0;
	if(blockingObjects.size() > allowedBlocked || topVisitableObj(excludeTop).hasValue())
		return EDiggingStatus::TILE_OCCUPIED;
	else
		return EDiggingStatus::CAN_DIG;
}

CMap::CMap(IGameInfoCallback * cb)
	: GameCallbackHolder(cb)
	, grailPos(-1, -1, -1)
	, grailRadius(0)
	, waterMap(false)
	, uidCounter(0)
{
	heroesPool.resize(LIBRARY->heroh->size());
	allowedAbilities = LIBRARY->skillh->getDefaultAllowed();
	allowedArtifact = LIBRARY->arth->getDefaultAllowed();
	allowedSpells = LIBRARY->spellh->getDefaultAllowed();

	gameSettings = std::make_unique<GameSettings>();
	gameSettings->loadBase(LIBRARY->settingsHandler->getFullConfig());
}

CMap::~CMap()
{
	// Workaround for destruction order - parts are not "aware" of their composite artifact
	// As result, destruction of part of a composite artifact leads to a hanging pointer in combined artifact
	// Force-detach everything before executing actual deletion. Parts are attached only once loading
	// has finished, so detach from actual parents instead of the parts listed in artifact
	for (const auto & artifact : artInstances)
		if (artifact && artifact->hasParts())
			artifact->detachFromAll();
}

void CMap::addHolePosition(const int3 & position)
{
	const int3 dimensions(width, height, levels());
	if(holePositions.empty())
	{
		holeIndexDimensions = dimensions;
		holeIndexValid = true;
		outsideHolePositions.clear();
	}
	else if(holeIndexDimensions != dimensions)
		holeIndexValid = false;
	if(holePositions.insert(position).second && holeIndexValid && !isInTheMap(position))
		outsideHolePositions.insert(position);
}

void CMap::removeHolePosition(const int3 & position)
{
	if(holeIndexDimensions != int3(width, height, levels()))
		holeIndexValid = false;
	holePositions.erase(position);
	if(holeIndexValid)
		outsideHolePositions.erase(position);
	if(holePositions.empty())
	{
		outsideHolePositions.clear();
		holeIndexValid = true;
	}
}

bool CMap::isHoleAt(const int3 & pos) const
{
	if(!toroidal)
		return holePositions.contains(pos);
	const auto topology = getTopology();
	const auto tile = topology.canonicalize(pos);
	if(!tile)
		return false;
	if(holePositions.contains(*tile))
		return true;
	// Canonical in-bounds anchors were already checked by contains(). Only
	// outside anchors can wrap onto another tile. If dimensions changed since
	// indexing, use the original complete scan until the index is rebuilt.
	const auto & candidates = holeIndexValid && holeIndexDimensions == int3(width, height, levels())
		? outsideHolePositions : holePositions;
	return std::ranges::any_of(candidates, [&](const int3 & hole)
	{
		return topology.canonicalize(hole) == tile;
	});
}

bool CMap::hasStaticFootprintAcrossToroidalSeam(const CGObjectInstance & object) const
{
	if(!toroidal || object.ID == Obj::HERO || object.ID == Obj::BOAT)
		return false;

	for(int fx = 0; fx < object.getWidth(); ++fx)
		for(int fy = 0; fy < object.getHeight(); ++fy)
		{
			const int3 tile = object.anchorPos() - int3(fx, fy, 0);
			if(!isInTheMap(tile) && (object.coveringAt(tile) || object.blockingAt(tile) || object.visitableAt(tile)))
				return true;
		}
	return false;
}

bool CMap::hasUnindexedShownObjects() const
{
	return !unindexedShownObjects.empty();
}

void CMap::restoreUnindexedShownObjects(const std::vector<ObjectInstanceID> & ids)
{
	unindexedShownObjects.clear();
	for(const auto & id : ids)
	{
		if(!id.hasValue() || id.getNum() >= objects.size() || !objects.at(id.getNum()))
			throw std::runtime_error("Invalid unindexed shown object ID in saved map");
		const auto * object = objects.at(id.getNum()).get();
		if(object->id != id || !unindexedShownObjects.insert(object).second)
			throw std::runtime_error("Duplicate or inconsistent unindexed shown object ID in saved map");
		bool hasOccupancy = false;
		for(int fx = 0; fx < object->getWidth(); ++fx)
			for(int fy = 0; fy < object->getHeight(); ++fy)
			{
				const int3 footprint = object->anchorPos() - int3(fx, fy, 0);
				if(object->visitableAt(footprint) || object->blockingAt(footprint))
				{
					hasOccupancy = true;
					if(getTopology().canonicalize(footprint))
						throw std::runtime_error("Indexed object listed as unindexed in saved map");
				}
			}
		if(!hasOccupancy)
			throw std::runtime_error("Object without occupancy listed as unindexed in saved map");
	}
}

void CMap::setToroidalAndRebuild(bool enabled, TopologyRebuildObjects objectScope)
{
	if(toroidal == enabled)
		return;

	std::set<ObjectInstanceID> shownObjects;
	using TileOrder = std::pair<std::vector<ObjectInstanceID>, std::vector<ObjectInstanceID>>;
	std::map<int3, TileOrder> previousOrder;
	for(int z = 0; z < levels(); ++z)
		for(int x = 0; x < width; ++x)
			for(int y = 0; y < height; ++y)
			{
				const int3 position(x, y, z);
				auto & tile = getTile(position);
				shownObjects.insert(tile.blockingObjects.begin(), tile.blockingObjects.end());
				shownObjects.insert(tile.visitableObjects.begin(), tile.visitableObjects.end());
				if(tile.blockingObjects.size() > 1 || tile.visitableObjects.size() > 1)
					previousOrder.emplace(position, TileOrder{tile.blockingObjects, tile.visitableObjects});
				tile.blockingObjects.clear();
				tile.visitableObjects.clear();
			}
	for(const auto & object : objects)
		if(object && (objectScope == TopologyRebuildObjects::AllMapObjects || unindexedShownObjects.contains(object.get())))
			shownObjects.insert(object->id);
	toroidal = enabled;
	for(const auto & id : shownObjects)
		showObject(objects.at(id).get());
	const auto restoreOrder = [](auto & current, const auto & previous)
	{
		std::stable_sort(current.begin(), current.end(), [&](const auto & lhs, const auto & rhs)
		{
			return std::find(previous.begin(), previous.end(), lhs) < std::find(previous.begin(), previous.end(), rhs);
		});
	};
	for(const auto & [position, order] : previousOrder)
	{
		auto & tile = getTile(position);
		restoreOrder(tile.blockingObjects, order.first);
		restoreOrder(tile.visitableObjects, order.second);
	}
	calculateGuardingGreaturePositions();
}

void CMap::hideObject(CGObjectInstance * obj)
{
	unindexedShownObjects.erase(obj);
	if(obj->ID == Obj::HOLE)
		removeHolePosition(obj->anchorPos());

	const int zVal = obj->anchorPos().z;
	for(int fx = 0; fx < obj->getWidth(); ++fx)
	{
		int xVal = obj->anchorPos().x - fx;
		for(int fy = 0; fy < obj->getHeight(); ++fy)
		{
			const int yVal = obj->anchorPos().y - fy;
			const auto tile = getTopology().canonicalize(int3(xVal, yVal, zVal));
			if(tile)
			{
				TerrainTile & curt = getTile(*tile);
				curt.visitableObjects -= obj->id;
				curt.blockingObjects -= obj->id;
			}
		}
	}
}

void CMap::showObject(CGObjectInstance * obj)
{
	if(obj->ID == Obj::HOLE)
		addHolePosition(obj->anchorPos());

	bool hasOccupancy = false;
	bool indexed = false;
	const int zVal = obj->anchorPos().z;
	for(int fx = 0; fx < obj->getWidth(); ++fx)
	{
		int xVal = obj->anchorPos().x - fx;
		for(int fy = 0; fy < obj->getHeight(); ++fy)
		{
			const int yVal = obj->anchorPos().y - fy;
			const int3 footprint(xVal, yVal, zVal);
			const bool visitable = obj->visitableAt(footprint);
			const bool blocking = obj->blockingAt(footprint);
			hasOccupancy |= visitable || blocking;
			const auto tile = getTopology().canonicalize(footprint);
			if(tile)
			{
				TerrainTile & curt = getTile(*tile);
				indexed |= visitable || blocking;
				if(visitable)
				{
					const bool duplicate = vstd::contains(curt.visitableObjects, obj->id);
					assert(!duplicate || (toroidal && (obj->getWidth() > width || obj->getHeight() > height)));
					if(!duplicate)
						curt.visitableObjects.push_back(obj->id);
				}

				if(blocking)
				{
					const bool duplicate = vstd::contains(curt.blockingObjects, obj->id);
					assert(!duplicate || (toroidal && (obj->getWidth() > width || obj->getHeight() > height)));
					if(!duplicate)
						curt.blockingObjects.push_back(obj->id);
				}
			}
		}
	}
	if(hasOccupancy && !indexed)
		unindexedShownObjects.insert(obj);
	else
		unindexedShownObjects.erase(obj);
}


void CMap::calculateGuardingGreaturePositions()
{
	calculateGuardingGreaturePositions(int3(0,0,0), int3(width, height, levels()));
}

void CMap::calculateGuardingGreaturePositions(int3 topleft, int3 bottomright)
{
	if(toroidal)
	{
		const auto topology = getTopology();
		for(int z = std::max(0, topleft.z); z <= std::min<int>(levels() - 1, bottomright.z); ++z)
			for(int x = topleft.x; x <= std::min(bottomright.x, topleft.x + width - 1); ++x)
				for(int y = topleft.y; y <= std::min(bottomright.y, topleft.y + height - 1); ++y)
				{
					const auto tile = topology.canonicalize(int3(x, y, z));
					assert(tile);
					guardingCreaturePositions[*tile] = guardingCreaturePosition(*tile);
				}
		return;
	}

	int3 topleftReal = {
		std::max(0, topleft.x),
		std::max(0, topleft.y),
		std::max(0, topleft.z)
	};

	int3 bottomrightReal = {
		std::min(width,    bottomright.x + 1),
		std::min(height,   bottomright.y + 1),
		std::min<int>(levels(), bottomright.z + 1)
	};

	for(int z = topleftReal.z; z < bottomrightReal.z; z++)
	{
		for(int x = topleftReal.x; x < bottomrightReal.x; x++)
		{
			for(int y = topleftReal.y; y < bottomrightReal.y; y++)
			{
				guardingCreaturePositions[int3(x,y,z)] = guardingCreaturePosition(int3(x, y, z));
			}
		}
	}
}

CGHeroInstance * CMap::getHero(HeroTypeID heroID)
{
	for (const auto & objectID : heroesOnMap)
	{
		const auto hero = std::dynamic_pointer_cast<CGHeroInstance>(objects.at(objectID.getNum()));

		if (hero->getHeroTypeID() == heroID)
			return hero.get();
	}
	return nullptr;
}

const CGHeroInstance * CMap::getHero(HeroTypeID heroID) const
{
	for (const auto & objectID : heroesOnMap)
	{
		const auto hero = std::dynamic_pointer_cast<CGHeroInstance>(objects.at(objectID.getNum()));

		if (hero->getHeroTypeID() == heroID)
			return hero.get();
	}
	return nullptr;
}

bool CMap::isCoastalTile(const int3 & pos) const
{
	//todo: refactoring: extract neighbour tile iterator and use it in GameState
	static const int3 dirs[] = { int3(0,1,0),int3(0,-1,0),int3(-1,0,0),int3(+1,0,0),
					int3(1,1,0),int3(-1,1,0),int3(1,-1,0),int3(-1,-1,0) };

	if(!isInTheMap(pos))
	{
		logGlobal->error("Coastal check outside of map: %s", pos.toString());
		return false;
	}

	if(getTile(pos).isWater())
		return false;

	for(const auto & dir : dirs)
	{
		const auto hlp = getTopology().canonicalize(pos + dir);
		if(!hlp)
			continue;
		const TerrainTile &hlpt = getTile(*hlp);
		if(hlpt.isWater())
			return true;
	}

	return false;
}

bool CMap::canMoveBetween(const int3 &src, const int3 &dst) const
{
	const TerrainTile * dstTile = &getTile(dst);
	const TerrainTile * srcTile = &getTile(src);
	return checkForVisitableDir(src, dstTile, dst) && checkForVisitableDir(dst, srcTile, src);
}

bool CMap::checkForVisitableDir(const int3 & src, const TerrainTile * pom, const int3 & dst) const
{
	if (!pom->entrableTerrain()) //rock is never accessible
		return false;
	for(const auto & objID : pom->visitableObjects) //checking destination tile
	{
		if(!vstd::contains(pom->blockingObjects, objID)) //this visitable object is not blocking, ignore
			continue;

		const int3 offset = toroidal && src.z == dst.z && isInTheMap(src) && isInTheMap(dst)
			? getTopology().displacement(dst, src) : src - dst;
		const auto object = getObject(objID);
		const auto directionalOverride = toroidal ? object->appearance->visitableFromOffset(offset) : std::nullopt;
		if (directionalOverride ? !*directionalOverride : offset.y < 0 && !object->isVisitableFromTop())
			return false;
	}
	return true;
}

int3 CMap::guardingCreaturePosition (int3 pos) const
{
	const int3 originalPos = pos;
	// Give monster at position priority.
	if (!isInTheMap(pos))
		return int3(-1, -1, -1);
	const TerrainTile &posTile = getTile(pos);
	if (posTile.visitable())
	{
		for (const auto & objID : posTile.visitableObjects)
		{
			const auto * object = getObject(objID);
			if (object->ID == Obj::MONSTER)
				return pos;
		}
	}

	// See if there are any monsters adjacent.
	bool water = posTile.isWater();

	pos -= int3(1, 1, 0); // Start with top left.
	for (int dx = 0; dx < 3; dx++)
	{
		for (int dy = 0; dy < 3; dy++)
		{
			const auto neighbor = getTopology().canonicalize(pos);
			if (neighbor)
			{
				const auto & tile = getTile(*neighbor);
				if (tile.visitable() && (tile.isWater() == water))
				{
					for (const auto & objID : tile.visitableObjects)
					{
						const auto * object = getObject(objID);
						if (object->ID == Obj::MONSTER  &&  checkForVisitableDir(*neighbor, &posTile, originalPos)) // Monster being able to attack investigated tile
							return *neighbor;
					}
				}
			}

			pos.y++;
		}
		pos.y -= 3;
		pos.x++;
	}

	return int3(-1, -1, -1);
}

const CGObjectInstance * CMap::getHeroAtTownEntrance(const CGTownInstance & town) const
{
	for(const auto & objectID : getTile(town.visitablePos()).visitableObjects)
	{
		const auto * object = getObject(objectID);
		if(object->ID == Obj::HERO || object->ID == Obj::RANDOM_HERO)
			return object;
	}
	return nullptr;
}

const CGObjectInstance * CMap::getObjectiveObjectFrom(const int3 & pos, Obj type)
{
	const auto topology = getTopology();
	const auto tile = topology.canonicalize(pos);
	if(!tile)
		return nullptr;
	for(const auto & objID : getTile(*tile).visitableObjects)
	{
		const auto * object = getObject(objID);
		if (object->ID == type)
			return object;
	}

	for(const auto & object : objects)
	{
		if(object && object->ID == type && topology.canonicalize(object->anchorPos()) == tile)
			return object.get();
	}

	logGlobal->error("Failed to find object of type %d at %s", type.getNum(), pos.toString());
	return nullptr;
}

void CMap::checkForObjectives()
{
	// NOTE: probably should be moved to MapFormatH3M.cpp
	for(TriggeredEvent & event : triggeredEvents)
	{
		auto patcher = [&](EventCondition cond) -> EventExpression::Variant
		{
			switch(cond.condition)
			{
				case EventCondition::HAVE_ARTIFACT:
					event.onFulfill.replaceTextID(cond.objectType.as<ArtifactID>().toEntity(LIBRARY)->getNameTextID());
					break;

				case EventCondition::HAVE_CREATURES:
					event.onFulfill.replaceTextID(cond.objectType.as<CreatureID>().toEntity(LIBRARY)->getNameSingularTextID());
					event.onFulfill.replaceNumber(cond.value);
					break;

				case EventCondition::HAVE_RESOURCES:
					event.onFulfill.replaceName(cond.objectType.as<GameResID>());
					event.onFulfill.replaceNumber(cond.value);
					break;

				case EventCondition::HAVE_BUILDING:
					if (getTopology().canonicalize(cond.position))
					{
						if(const auto * object = getObjectiveObjectFrom(cond.position, Obj::TOWN))
							cond.objectID = object->id;
						else
							logGlobal->warn("Objective '%s': failed to resolve town target for building objective at %s", event.identifier, cond.position.toString());
					}
					break;

				case EventCondition::CONTROL:
					if(event.effect.type == EventEffect::VICTORY)
						cond.condition = EventCondition::CONTROL_CURRENT;
					[[fallthrough]];
				case EventCondition::CONTROL_CURRENT:
					if(getTopology().canonicalize(cond.position))
					{
						const auto & type = cond.objectType.as<MapObjectID>();
						if(const auto * object = getObjectiveObjectFrom(cond.position, type))
						{
							cond.objectID = object->id;
						}
						else if (type == MapObjectID::HERO)	//HotA maps can put event conditions on an imprisoned hero
						{
							const CGObjectInstance * prison = getObjectiveObjectFrom(cond.position, MapObjectID::PRISON);
							if (prison)
								cond.objectID = prison->id;
						}
					}

					if(cond.objectID != ObjectInstanceID::NONE)
					{
						const auto * town = dynamic_cast<const CGTownInstance *>(objects[cond.objectID].get());
						if(town)
							event.onFulfill.replaceTextID(town->getNameTextID());
						const auto * hero = dynamic_cast<const CGHeroInstance *>(objects[cond.objectID].get());
						if(hero)
							event.onFulfill.replaceTextID(hero->getNameTextID());
					}
					break;

				case EventCondition::DESTROY:
					// Placeholder-targeted "defeat hero" objectives stay unresolved until normal-map placeholder replacement is supported.
					if(cond.objectType.as<MapObjectID>() == Obj::HERO_PLACEHOLDER)
						break;

					if(getTopology().canonicalize(cond.position))
					{
						if(const auto * object = getObjectiveObjectFrom(cond.position, cond.objectType.as<MapObjectID>()))
							cond.objectID = object->id;
						else
							logGlobal->warn("Objective '%s': failed to resolve destroy target of type %d at %s",
								event.identifier,
								cond.objectType.as<MapObjectID>().getNum(),
								cond.position.toString());
					}

					if(cond.objectID != ObjectInstanceID::NONE)
					{
						const auto * hero = dynamic_cast<const CGHeroInstance *>(objects[cond.objectID].get());
						if(hero)
							event.onFulfill.replaceTextID(hero->getNameTextID());
					}
					break;
				case EventCondition::TRANSPORT:
					if(const auto * object = getObjectiveObjectFrom(cond.position, Obj::TOWN))
						cond.objectID = object->id;
					else
						logGlobal->warn("Objective '%s': failed to resolve town target for transport objective at %s", event.identifier, cond.position.toString());
					break;
				//break; case EventCondition::DAYS_PASSED:
				//break; case EventCondition::IS_HUMAN:
				//break; case EventCondition::DAYS_WITHOUT_TOWN:
				//break; case EventCondition::STANDARD_WIN:
			}
			return cond;
		};
		event.trigger = event.trigger.morph(patcher);
	}
}

void CMap::eraseArtifactInstance(ArtifactInstanceID art)
{
	//TODO: handle for artifacts removed in map editor
	artInstances[art.getNum()] = nullptr;
}

void CMap::moveArtifactInstance(
	CArtifactSet & srcSet, const ArtifactPosition & srcSlot,
	CArtifactSet & dstSet, const ArtifactPosition & dstSlot)
{
	auto art = srcSet.getArt(srcSlot);
	removeArtifactInstance(srcSet, srcSlot);
	putArtifactInstance(dstSet, art->getId(), dstSlot);
}

void CMap::putArtifactInstance(CArtifactSet & set, ArtifactInstanceID artID, const ArtifactPosition & slot)
{
	auto artifact = artInstances.at(artID.getNum());

	artifact->addPlacementMap(set.putArtifact(slot, artifact.get()));
}

void CMap::removeArtifactInstance(CArtifactSet & set, const ArtifactPosition & slot)
{
	ArtifactInstanceID artID = set.getArtID(slot);
	auto artifact = artInstances.at(artID.getNum());
	assert(artifact);
	set.removeArtifact(slot);
	CArtifactSet::ArtPlacementMap partsMap;
	for(auto & part : artifact->getPartsInfo())
	{
		if(part.slot != ArtifactPosition::PRE_FIRST)
			partsMap.try_emplace(part.getArtifact(), ArtifactPosition::PRE_FIRST);
	}
	artifact->addPlacementMap(partsMap);
}

void CMap::generateUniqueInstanceName(CGObjectInstance * target)
{
	//this gives object unique name even if objects are removed later
	auto uid = uidCounter++;

	boost::format fmt("%s_%d");
	fmt % target->getTypeName() % uid;
	target->instanceName = fmt.str();
}

void CMap::addNewObject(std::shared_ptr<CGObjectInstance> obj)
{
	if (!obj->id.hasValue())
		obj->id = ObjectInstanceID(objects.size());

	if(obj->id != ObjectInstanceID(objects.size()) && objects.at(obj->id.getNum()) != nullptr)
		throw std::runtime_error("Invalid object instance id");

	if(obj->instanceName.empty())
		throw std::runtime_error("Object instance name missing");

	if (vstd::contains(instanceNames, obj->instanceName))
		throw std::runtime_error("Object instance name duplicated: "+obj->instanceName);

	if(const auto * teleport = dynamic_cast<const CGTeleport *>(obj.get()))
		teleport->warnIfNotVisitable();

	if (obj->id == ObjectInstanceID(objects.size()))
		objects.emplace_back(obj);
	else
		objects[obj->id.getNum()] = obj;

	instanceNames[obj->instanceName] = obj;
	showObject(obj.get());

	//TODO: how about defeated heroes recruited again?

	obj->afterAddToMap(this);
}

void CMap::moveObject(ObjectInstanceID target, const int3 & dst)
{
	auto obj = objects.at(target).get();
	hideObject(obj);
	obj->setAnchorPos(dst);
	showObject(obj);
}

bool CMap::adjustToMapBounds(CGObjectInstance * obj)
{
	if(!obj || !obj->isVisitable())
		return false;

	const auto oldVisitablePos = obj->visitablePos();
	if(isInTheMap(oldVisitablePos))
		return false;

	int3 newVisitablePos = oldVisitablePos;
	newVisitablePos.x = std::clamp(newVisitablePos.x, 0, width - 1);
	newVisitablePos.y = std::clamp(newVisitablePos.y, 0, height - 1);

	if(!isInTheMap(newVisitablePos))
		return false;

	// Keep object shape unchanged by translating anchor with the clamped visitable tile delta.
	const int3 newAnchorPos = obj->anchorPos() + (newVisitablePos - oldVisitablePos);
	if(obj->id.hasValue() && obj->id.getNum() < objects.size() && objects.at(obj->id.getNum()).get() == obj)
		moveObject(obj->id, newAnchorPos);
	else
		obj->setAnchorPos(newAnchorPos);

	return true;
}

std::shared_ptr<CGObjectInstance> CMap::removeObject(ObjectInstanceID oldObject)
{
	auto obj = objects.at(oldObject);

	hideObject(obj.get());
	instanceNames.erase(obj->instanceName);
	obj->afterRemoveFromMap(this);

	//update indices

	auto iter = std::next(objects.begin(), obj->id.getNum());
	iter = objects.erase(iter);

	for(int i = obj->id.getNum(); iter != objects.end(); ++i, ++iter)
		(*iter)->id = ObjectInstanceID(i);

	for (auto & town : towns)
		if (town.getNum() >= obj->id)
			town = ObjectInstanceID(town.getNum()-1);

	for (auto & hero : heroesOnMap)
		if (hero.getNum() >= obj->id)
			hero = ObjectInstanceID(hero.getNum()-1);

	for(auto & tile : terrain)
	{
		for (auto & objectID : tile.blockingObjects)
			if (objectID.getNum() >= obj->id)
				objectID = ObjectInstanceID(objectID.getNum()-1);

		for (auto & objectID : tile.visitableObjects)
			if (objectID.getNum() >= obj->id)
				objectID = ObjectInstanceID(objectID.getNum()-1);
	}

	//TODO: Clean artifact instances (mostly worn by hero?) and quests related to this object
	//This causes crash with undo/redo in editor

	return obj;
}

std::shared_ptr<CGObjectInstance> CMap::replaceObject(ObjectInstanceID oldObjectID, const std::shared_ptr<CGObjectInstance> & newObject)
{
	auto oldObject = objects.at(oldObjectID.getNum());

	if(oldObject)
	{
		hideObject(oldObject.get());
		instanceNames.erase(oldObject->instanceName);
		oldObject->afterRemoveFromMap(this);
	}

	newObject->id = oldObjectID;
	objects.at(oldObjectID.getNum()) = newObject;
	showObject(newObject.get());
	instanceNames[newObject->instanceName] = newObject;

	newObject->afterAddToMap(this);

	return oldObject;
}

std::shared_ptr<CGObjectInstance> CMap::eraseObject(ObjectInstanceID oldObjectID)
{
	auto oldObject = objects.at(oldObjectID.getNum());

	instanceNames.erase(oldObject->instanceName);
	objects.at(oldObjectID) = nullptr;
	hideObject(oldObject.get());
	oldObject->afterRemoveFromMap(this);

	return oldObject;
}

bool CMap::isHeroOnMap(const ObjectInstanceID &heroId) const {
	return vstd::contains(heroesOnMap, heroId);
}

void CMap::heroAddedToMap(const CGHeroInstance * hero)
{
	assert(!vstd::contains(heroesOnMap, hero->id));
	heroesOnMap.push_back(hero->id);
}

void CMap::heroRemovedFromMap(const CGHeroInstance * hero)
{
	assert(vstd::contains(heroesOnMap, hero->id));
	vstd::erase(heroesOnMap, hero->id);
}

void CMap::townAddedToMap(const CGTownInstance * town)
{
	assert(!vstd::contains(towns, town->id));
	towns.push_back(town->id);
}

void CMap::townRemovedFromMap(const CGTownInstance * town)
{
	assert(vstd::contains(towns, town->id));
	vstd::erase(towns, town->id);
}

bool CMap::isWaterMap() const
{
	return waterMap;
}

bool CMap::calculateWaterContent()
{
	size_t totalTiles = height * width * levels();
	size_t waterTiles = 0;

	for(auto & tile : terrain)
	{
		if (tile.isWater())
		{
			waterTiles++;
		}
	}

	if (waterTiles >= totalTiles / 100) //At least 1% of area is water
	{
		waterMap = true;
	}
	else
	{
		waterMap = false;
	}

	return waterMap;
}

void CMap::banWaterContent()
{
	banWaterHeroes(isWaterMap());
	banWaterArtifacts();
	banWaterSpells();
	banWaterSkills();
}

void CMap::banWaterSpells()
{
	vstd::erase_if(allowedSpells, [&](SpellID spell)
	{
		return spell.toSpell()->onlyOnWaterMap && !isWaterMap();
	});
}

void CMap::banWaterArtifacts()
{
	vstd::erase_if(allowedArtifact, [&](ArtifactID artifact)
	{
		return artifact.toArtifact()->onlyOnWaterMap && !isWaterMap();
	});
}

void CMap::banWaterSkills()
{
	vstd::erase_if(allowedAbilities, [&](SecondarySkill skill)
	{
		return skill.toSkill()->isOnlyOnWaterMap() && !isWaterMap();
	});
}

void CMapHeader::banWaterHeroes(bool isWaterMap)
{
	vstd::erase_if(allowedHeroes, [&](HeroTypeID hero)
	{
		return hero.toHeroType()->onlyOnWaterMap && !isWaterMap;
	});

	vstd::erase_if(allowedHeroes, [&](HeroTypeID hero)
	{
		return hero.toHeroType()->onlyOnMapWithoutWater && isWaterMap;
	});
}

void CMap::banHero(const HeroTypeID & id)
{
	if (!vstd::contains(allowedHeroes, id))
		logGlobal->warn("Attempt to ban hero %s, who is already not allowed", id.encode(id));
	allowedHeroes.erase(id);
}

void CMap::unbanHero(const HeroTypeID & id)
{
	if (vstd::contains(allowedHeroes, id))
		logGlobal->warn("Attempt to unban hero %s, who is already allowed", id.encode(id));
	allowedHeroes.insert(id);
}

void CMap::initTerrain()
{
	terrain = MapTilesStorage<TerrainTile>(int3(width, height, levels()));
	guardingCreaturePositions = MapTilesStorage<int3>(int3(width, height, levels()));
}

std::set<int3> GeneratedMapState::viewNeighborhood(const CMap & map, const GeneratedTerrain & pack)
{
	std::set<int3> positions;
	// An empty publication refreshes the visuals of an existing saved world.
	if(pack.cells.empty())
	{
		for(int y=0; y<map.height; ++y)
			for(int x=0; x<map.width; ++x)
				if(token(map,int3(x,y,0)) >= 0) positions.emplace(x,y,0);
		return positions;
	}
	// Some editor patterns look up another pattern one tile away.
	for(const auto & cell : pack.cells)
		for(int dy = -2; dy <= 2; ++dy)
			for(int dx = -2; dx <= 2; ++dx)
			{
				const int3 pos = cell.pos + int3(dx, dy, 0);
				if(map.isInTheMap(pos))
					positions.insert(pos);
			}
	std::erase_if(positions, [&](const int3 & pos){ return token(map,pos) < 0; });
	return positions;
}

uint64_t GeneratedMapState::viewQuarters(const CMap & map, const int3 & pos)
{
	const auto & node = map.getScriptVariables().get("vcmi.generatedTerrainViews",pos.toString());
	return node.isNull() ? 0 : static_cast<uint64_t>(node.Integer());
}

void GeneratedMapState::setViewQuarters(CMap & map, const int3 & pos, uint64_t quarters)
{
	if(quarters || viewQuarters(map,pos))
		map.getScriptVariables().set("vcmi.generatedTerrainViews",pos.toString(),JsonNode(static_cast<int64_t>(quarters)));
}

bool GeneratedMapState::enabled(const CMap & map)
{
	return map.getScriptVariables().has(scope,"seed");
}

int GeneratedMapState::seed(const CMap & map)
{
	return static_cast<int>(map.getScriptVariables().get(scope,"seed").Integer());
}

void GeneratedMapState::setSeed(CMap & map, int value)
{
	map.getScriptVariables().set(scope,"seed",JsonNode(value));
}

bool GeneratedMapState::regionsEnabled(const CMap & map)
{
	return map.getScriptVariables().get(scope, "regions").Bool();
}

bool GeneratedMapState::toroidalTerrainEnabled(const CMap & map)
{
	return map.getScriptVariables().get(scope, RegionalTerrain::toroidalKey).Bool();
}

bool GeneratedMapState::expeditionsEnabled(const CMap & map)
{
	return map.getScriptVariables().get(scope, RegionalTerrain::expeditionsKey).Bool();
}

const JsonNode & GeneratedMapState::regionalTerrain(const CMap & map)
{
	const auto & plan = map.getScriptVariables().get(scope, RegionalTerrain::key);
	if(!plan.isNull() && (!plan.isString() || plan.String().empty()))
		throw std::runtime_error("Invalid regionalTerrainV1 in generated map state");
	return plan;
}

std::optional<bool> GeneratedMapState::routeTownEnabled(const CMap & map)
{
	const auto & value = map.getScriptVariables().get(scope, routeTownKey);
	return value.isNull() ? std::nullopt : std::optional(value.Bool());
}

bool GeneratedMapState::approachReserved(const CMap & map, const int3 & pos)
{
	return map.getScriptVariables().has(approachScope, pos.toString());
}

int GeneratedMapState::foundationTerrain(const CMap & map, const int3 & pos)
{
	const auto & value = map.getScriptVariables().get(foundationScope, pos.toString());
	return value.isNull() ? -2 : static_cast<int>(value.Integer());
}

void GeneratedMapState::enableRegions(CMap & map)
{
	map.getScriptVariables().set(scope, "regions", JsonNode(true));
}

void GeneratedMapState::recordCell(CMap & map, const GeneratedCell & cell)
{
	map.getScriptVariables().set(scope,cell.pos.toString(),JsonNode(cell.land | (cell.modelRoadMask()<<4) | (cell.mark<<8)));
}

int GeneratedMapState::token(const CMap & map, const int3 & p)
{
	if(!map.isInTheMap(p))
		return -1;
	const auto & node = map.getScriptVariables().get(scope,p.toString());
	return node.isNull() ? -1 : static_cast<int>(node.Integer());
}

void CMap::addLevel(const MapLayerId & layerType)
{
	terrain.addLevel();
	guardingCreaturePositions.addLevel();
	mapLayers.push_back(layerType);

	int newLevel = levels() - 1;
	getEditManager()->getTerrainSelection().selectRange(MapRect(int3(0, 0, newLevel), width, height));
	getEditManager()->drawTerrain(layerType.toEntity(LIBRARY)->getDefaultTerrain(), 0, &CRandomGenerator::getDefault());

	// newly appended tiles start default-constructed, which is not a valid "no guard" sentinel
	calculateGuardingGreaturePositions();
}

CMapEditManager * CMap::getEditManager()
{
	if(!editManager) editManager = std::make_unique<CMapEditManager>(this);
	return editManager.get();
}

void CMap::reindexObjects()
{
	// Only reindex at editor / RMG operations

	auto oldIndex = objects;

	objects.erase(std::remove(objects.begin(), objects.end(), nullptr), objects.end());

	std::sort(objects.begin(), objects.end(), [](const auto & lhs, const auto & rhs)
	{
		// Obstacles first, then visitable, at the end - removable

		if (!lhs->isVisitable() && rhs->isVisitable())
			return true;
		if (lhs->isVisitable() && !rhs->isVisitable())
			return false;

		// Special case for Windomill - draw on top of other objects
		if (lhs->ID != Obj::WINDMILL && rhs->ID == Obj::WINDMILL)
			return true;
		if (lhs->ID == Obj::WINDMILL && rhs->ID != Obj::WINDMILL)
			return false;

		if (!lhs->isRemovable() && rhs->isRemovable())
			return true;
		if (lhs->isRemovable() && !rhs->isRemovable())
			return false;

		return lhs->anchorPos().y < rhs->anchorPos().y;
	});

	// instanceNames don't change
	for (size_t i = 0; i < objects.size(); ++i)
		objects[i]->id = ObjectInstanceID(i);

	for (auto & town : towns)
		town = oldIndex.at(town.getNum())->id;

	for (auto & hero : heroesOnMap)
		hero = oldIndex.at(hero.getNum())->id;

	for(auto & tile : terrain)
	{
		for (auto & objectID : tile.blockingObjects)
			objectID = oldIndex.at(objectID.getNum())->id;

		for (auto & objectID : tile.visitableObjects)
			objectID = oldIndex.at(objectID.getNum())->id;
	}
}

const IGameSettings & CMap::getSettings() const
{
	return *gameSettings;
}

void CMap::overrideGameSetting(EGameSettings option, const JsonNode & input)
{
	return gameSettings->addOverride(option, input);
}

void CMap::overrideGameSettings(const JsonNode & input)
{
	return gameSettings->loadOverrides(input);
}

JsonNode CMap::getGameSettingsOverrides() const
{
	return gameSettings->getAllOverrides();
}

CArtifactInstance * CMap::createScroll(const SpellID & spellId)
{
	return createArtifact(ArtifactID::SPELL_SCROLL, spellId);
}

CArtifactInstance * CMap::createArtifactComponent(const ArtifactID & artId)
{
	auto art = artId.toArtifact();
	auto newArtifact = std::make_shared<CArtifactInstance>(cb, art);

	newArtifact->setId(ArtifactInstanceID(artInstances.size()));
	artInstances.push_back(newArtifact);

	for (const auto & bonus : art->instanceBonuses)
		newArtifact->addNewBonus(std::make_shared<Bonus>(*bonus, newArtifact->getId()));

	return newArtifact.get();
}

CArtifactInstance * CMap::createArtifact(const ArtifactID & artID, const SpellID & spellId)
{
	if(!artID.hasValue())
		throw std::runtime_error("Can't create empty artifact!");

	auto art = artID.toArtifact();

	auto artInst = createArtifactComponent(artID);
	if(art->isCombined() && !art->isFused())
	{
		for(const auto & part : art->getConstituents())
			artInst->addPart(createArtifact(part->getId(), spellId), ArtifactPosition::PRE_FIRST);
	}
	if(art->isGrowing())
	{
		auto bonus = std::make_shared<Bonus>();
		bonus->type = BonusType::ARTIFACT_GROWING;
		bonus->val = 0;
		artInst->addNewBonus(bonus);
	}
	if(art->isScroll())
	{
		artInst->addNewBonus(std::make_shared<Bonus>(BonusDuration::PERMANENT, BonusType::SPELL,
													 BonusSource::ARTIFACT_INSTANCE, -1, BonusSourceID(ArtifactID(ArtifactID::SPELL_SCROLL)), BonusSubtypeID(spellId)));
	}
	if(art->isCharged())
	{
		auto bonus = std::make_shared<Bonus>();
		bonus->type = BonusType::ARTIFACT_CHARGE;
		bonus->sid = artInst->getId();
		bonus->val = 0;
		artInst->addNewBonus(bonus);
		artInst->addCharges(art->getDefaultStartCharges());
	}

	return artInst;
}

CArtifactInstance * CMap::getArtifactInstance(const ArtifactInstanceID & artifactID)
{
	return artInstances.at(artifactID.getNum()).get();
}

const CArtifactInstance * CMap::getArtifactInstance(const ArtifactInstanceID & artifactID) const
{
	return artInstances.at(artifactID.getNum()).get();
}

const std::vector<ObjectInstanceID> & CMap::getAllTowns() const
{
	return towns;
}

const std::vector<ObjectInstanceID> & CMap::getHeroesOnMap() const
{
	return heroesOnMap;
}

void CMap::addToHeroPool(std::shared_ptr<CGHeroInstance> hero)
{
	assert(hero->getHeroTypeID().isValid());
	assert(!vstd::contains(heroesOnMap, hero->id));
	assert(heroesPool.at(hero->getHeroTypeID().getNum()) == nullptr);

	heroesPool.at(hero->getHeroTypeID().getNum()) = hero;

	if (!hero->id.hasValue())
	{
		// reserve ID for this new hero, if needed (but don't actually add it since hero is not present on map)
		hero->id = ObjectInstanceID(objects.size());
		objects.push_back(nullptr);
	}
}

CGHeroInstance * CMap::tryGetFromHeroPool(HeroTypeID hero)
{
	return heroesPool.at(hero.getNum()).get();
}

std::shared_ptr<CGHeroInstance> CMap::tryTakeFromHeroPool(HeroTypeID hero)
{
	auto result = heroesPool.at(hero.getNum());
	heroesPool.at(hero.getNum()) = nullptr;
	return result;
}

std::vector<HeroTypeID> CMap::getHeroesInPool() const
{
	std::vector<HeroTypeID> result;
	for (const auto & hero : heroesPool)
	{
		if (!hero)
			continue;

		result.push_back(hero->getHeroTypeID());
		assert(heroesPool.at(hero->getHeroTypeID().getNum()) == hero);
	}

	return result;
}

CGObjectInstance * CMap::getObject(ObjectInstanceID obj)
{
	if (static_cast<size_t>(obj.getNum()) < objects.size())
		return objects.at(obj).get();
	return nullptr;
}

const CGObjectInstance * CMap::getObject(ObjectInstanceID obj) const
{
	if (static_cast<size_t>(obj.getNum()) < objects.size())
		return objects.at(obj).get();
	return nullptr;
}

ObjectInstanceID CMap::allocateUniqueInstanceID()
{
	objects.push_back(nullptr);
	return ObjectInstanceID(objects.size() - 1);
}

void CMap::parseUidCounter()
{
	int max_index = -1;

	auto updateMaxIndex = [&](const std::string & key)
	{
		const size_t pos = key.find_last_of('_');

		// Validate underscore position
		if (pos == std::string::npos || pos + 1 >= key.size()) {
			logGlobal->error("Instance name '%s' is not valid.", key);
			return;
		}

		const std::string index_part = key.substr(pos + 1);
		try {
			const int current_index = std::stoi(index_part);
			max_index = std::max(max_index, current_index);
		}
		catch (const std::invalid_argument&) {
			logGlobal->error("Instance name %s contains non-numeric index part: %s", key, index_part);
		}
		catch (const std::out_of_range&) {
			logGlobal->error("Instance name %s index part is overflow.", key);
		}
	};

	for (const auto & entry : instanceNames) {
		updateMaxIndex(entry.first);
	}

	for (const auto & hero : heroesPool) {
		if (hero && !hero->instanceName.empty()) {
			updateMaxIndex(hero->instanceName);
		}
	}

	// Directly set uidCounter using simplified logic
	uidCounter = max_index + 1;  // Automatically 0 when max_index = -1
}

void CMap::deserializeHeroPool(const std::vector<std::shared_ptr<CGHeroInstance> > & poolFromSave)
{
	heroesPool.resize(LIBRARY->heroh->size());
	for (const auto & hero : poolFromSave)
		if (hero)
			heroesPool.at(hero->getHeroTypeID().getNum()) = hero;
}

