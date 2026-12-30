/*
 * CMapOperation.cpp, part of VCMI engine
 *
 * Authors: listed in file AUTHORS in main folder
 *
 * License: GNU General Public License v2.0 or later
 * Full text of license available in license.txt file, in main folder
 *
 */

#include "StdInc.h"
#include "CMapOperation.h"

#include "../GameLibrary.h"
#include "../TerrainHandler.h"
#include "../MapLayerHandler.h"
#include "../mapObjects/CGObjectInstance.h"
#include "../mapObjects/CGTownInstance.h"
#include "../mapObjects/CGHeroInstance.h"
#include "CMap.h"
#include "GeneratedMapState.h"
#include "../CRandomGenerator.h"
#include "MapTopology.h"
#include "MapEditUtils.h"

#include <vstd/RNG.h>

CMapOperation::CMapOperation(CMap* map) : map(map)
{

}

std::string CMapOperation::getLabel() const
{
	return "";
}

MapRect CMapOperation::extendTileAround(const int3 & centerPos) const
{
	return MapRect(int3(centerPos.x - 1, centerPos.y - 1, centerPos.z), 3, 3);
}

MapRect CMapOperation::extendTileAroundSafely(const int3& centerPos) const
{
	return extendTileAround(centerPos) & MapRect(int3(0, 0, centerPos.z), map->width, map->height);
}

CComposedOperation::CComposedOperation(CMap* map) : CMapOperation(map)
{

}

void CComposedOperation::execute()
{
	// FIXME: Only reindex objects at the end of composite operation

	for(auto & operation : operations)
	{
		operation->execute();
	}
}

void CComposedOperation::undo()
{
	//reverse order
	for(auto operation = operations.rbegin(); operation != operations.rend(); operation++)
	{
		operation->get()->undo();
	}
}

void CComposedOperation::redo()
{
	for(auto & operation : operations)
	{
		operation->redo();
	}
}

std::string CComposedOperation::getLabel() const
{
	std::string ret = "Composed operation: ";
	for(const auto & operation : operations)
	{
		ret.append(operation->getLabel() + ";");
	}
	return ret;
}

void CComposedOperation::addOperation(std::unique_ptr<CMapOperation>&& operation)
{
	operations.push_back(std::move(operation));
}

CDrawTerrainOperation::CDrawTerrainOperation(CMap * map, CTerrainSelection terrainSel, TerrainId terType, int decorationsPercentage, vstd::RNG * gen):
	CMapOperation(map),
	terrainSel(std::move(terrainSel)),
	extendedSel(CTerrainSelection(terrainSel.getMap())),
	terType(terType),
	decorationsPercentage(decorationsPercentage),
	gen(gen)
{

}

void CDrawTerrainOperation::execute()
{
	for(const auto & pos : terrainSel.getSelectedItems())
	{
		saveTileState(pos);
		expandInvalidatedTileList(pos);
	}
	changeTerrainType(terrainSel, terType);
	expandSelection(terrainSel);
	updateTerrainViews();
}

void CDrawTerrainOperation::changeTerrainType(CTerrainSelection selection, TerrainId terrainType)
{
	for(const auto & pos : selection.getSelectedItems())
	{
		auto & tile = map->getTile(pos);
		tile.terrainType = terrainType;
	}
}

void CDrawTerrainOperation::undo()
{
	for (auto const& typeToSelection : formerState)
	{
		changeTerrainType(typeToSelection.second, typeToSelection.first);
	}
	updateTerrainViews();
}

void CDrawTerrainOperation::redo()
{
	changeTerrainType(extendedSel, terType);
	updateTerrainViews();
}

void CDrawTerrainOperation::saveTileState(int3 tile)
{
	if(extendedSel.getSelectedItems().contains(tile))	//tile is being changed a second time
		return;

	extendedSel.select(tile);

	auto terrainType = map->getTile(tile).terrainType;
	if (!formerState.contains(terrainType))
		formerState.insert({terrainType, CTerrainSelection(terrainSel.getMap())});
	formerState.at(terrainType).select(tile);
}

std::string CDrawTerrainOperation::getLabel() const
{
	return "Draw Terrain";
}

void CDrawTerrainOperation::expandSelection(CTerrainSelection selection)
{
	auto positions = selection.getSelectedItems();
	while(!positions.empty())
	{
		const auto & centerPos = *(positions.begin());
		auto centerTile = map->getTile(centerPos);
		//logGlobal->debug("Set terrain tile at pos '%s' to type '%s'", centerPos, centerTile.terType);
		auto tiles = getInvalidTiles(centerPos);
		auto updateTerrainType = [&](const int3& pos)
		{
			saveTileState(pos);
			map->getTile(pos).terrainType = centerTile.terrainType;
			positions.insert(pos);
			expandInvalidatedTileList(pos);
			//logGlobal->debug("Set additional terrain tile at pos '%s' to type '%s'", pos, centerTile.terType);
		};

		// Fill foreign invalid tiles
		for(const auto & tile : tiles.foreignTiles)
		{
			updateTerrainType(tile);
		}

		tiles = getInvalidTiles(centerPos);
		if(tiles.nativeTiles.find(centerPos) != tiles.nativeTiles.end())
		{
			// Explosion
			std::set<int3> suitableTiles;
			int invalidForeignTilesCnt = std::numeric_limits<int>::max();
			int invalidNativeTilesCnt = 0;
			bool centerPosValid = false;
			for(const auto & posToTest : tilesAround(centerPos))
				{
					auto & terrainTile = map->getTile(posToTest);
					if(centerTile.getTerrain() != terrainTile.getTerrain())
					{
						const auto formerTerType = terrainTile.terrainType;
						terrainTile.terrainType = centerTile.terrainType;
						auto testTile = getInvalidTiles(posToTest);

						int nativeTilesCntNorm = testTile.nativeTiles.empty() ? std::numeric_limits<int>::max() : static_cast<int>(testTile.nativeTiles.size());

						bool putSuitableTile = false;
						bool addToSuitableTiles = false;
						if(testTile.centerPosValid)
						{
							if(!centerPosValid)
							{
								centerPosValid = true;
								putSuitableTile = true;
							}
							else
							{
								if(testTile.foreignTiles.size() < invalidForeignTilesCnt)
								{
									putSuitableTile = true;
								}
								else
								{
									addToSuitableTiles = true;
								}
							}
						}
						else if(!centerPosValid)
						{
							if((nativeTilesCntNorm > invalidNativeTilesCnt) ||
								(nativeTilesCntNorm == invalidNativeTilesCnt && testTile.foreignTiles.size() < invalidForeignTilesCnt))
							{
								putSuitableTile = true;
							}
							else if(nativeTilesCntNorm == invalidNativeTilesCnt && testTile.foreignTiles.size() == invalidForeignTilesCnt)
							{
								addToSuitableTiles = true;
							}
						}

						if(putSuitableTile)
						{
							//if(!suitableTiles.empty())
							//{
							//	logGlobal->debug("Clear suitables tiles.");
							//}

							invalidNativeTilesCnt = nativeTilesCntNorm;
							invalidForeignTilesCnt = static_cast<int>(testTile.foreignTiles.size());
							suitableTiles.clear();
							addToSuitableTiles = true;
						}

						if(addToSuitableTiles)
						{
							suitableTiles.insert(posToTest);
						}

						terrainTile.terrainType = formerTerType;
					}
				}

			if(suitableTiles.size() == 1)
			{
				updateTerrainType(*suitableTiles.begin());
			}
			else
			{
				static const int3 directions[] = { int3(0, -1, 0), int3(-1, 0, 0), int3(0, 1, 0), int3(1, 0, 0),
											int3(-1, -1, 0), int3(-1, 1, 0), int3(1, 1, 0), int3(1, -1, 0) };
				for(const auto & direction : directions)
				{
					const auto neighbor = map->getTopology().canonicalize(centerPos + direction);
					auto it = neighbor ? suitableTiles.find(*neighbor) : suitableTiles.end();
					if (it != suitableTiles.end())
					{
						updateTerrainType(*it);
						break;
					}
				}
			}
		}
		else
		{
			// add invalid native tiles which are not in the positions list
			for(const auto & nativeTile : tiles.nativeTiles)
			{
				if (positions.find(nativeTile) == positions.end())
				{
					positions.insert(nativeTile);
				}
			}

			positions.erase(centerPos);
		}
	}
}

void CDrawTerrainOperation::updateTerrainViews()
{
	for(const auto & pos : invalidatedTerViews)
		updateTerrainView(pos);
}

void CDrawTerrainOperation::refreshGeneratedViews(CMap & map, const std::set<int3> & positions)
{
	const uint32_t seed = GeneratedMapState::seed(map);
	CRandomGenerator local(0);
	CDrawTerrainOperation painter(&map, CTerrainSelection(&map), TerrainId::NONE, 0, &local);
	painter.generatingViews = true;
	int composite = 0, simplified = 0;
	for(const auto & pos : positions)
	{
		// Stable variant when a neighbour arrives and the matching pattern stays the same.
		const uint32_t hash = seed ^ (uint32_t(pos.x) * 0x9e3779b9u) ^ (uint32_t(pos.y) * 0x85ebca6bu);
		local.setSeed(static_cast<int>(hash & 0x7fffffffu));
		uint64_t quarters = 0;
		if(!painter.updateTerrainView(pos))
		{
			quarters = painter.paintQuarters(pos,simplified);
			++composite;
		}
		GeneratedMapState::setViewQuarters(map,pos,quarters);
	}
	logGlobal->debug("GENERATE terrain views %d composite %d simplified corners %d", positions.size(), composite, simplified);
}

uint64_t CDrawTerrainOperation::paintQuarters(const int3 & pos, int & simplified)
{
	// Stock tiles do not cover every one-cell island or narrow neck. Select each
	// corner from the same stock patterns by extending its own neighbourhood.
	auto & tile = map->getTile(pos);
	uint64_t result = 0;
	quadrantOrigin = pos;
	for(int q = 0; q < 4; ++q)
	{
		quadrant = q;
		if(!updateTerrainView(pos))
		{
			++simplified;
			// Prefer the axial seam when three incompatible borders meet.
			quadrant = q + 4;
			if(!updateTerrainView(pos))
			{
				quadrant = q + 8;
				updateTerrainView(pos);
			}
		}
		const uint64_t frame = tile.terView | ((tile.extTileFlags & 3) << 8);
		result |= frame << (10*q);
	}
	quadrant = -1;
	return result + 1;
}

bool CDrawTerrainOperation::updateTerrainView(const int3 & pos)
{
	const auto & patterns = LIBRARY->terviewh->getTerrainViewPatterns(map->getTile(pos).getTerrainID());

	// Detect a pattern which fits best
	int bestPattern = -1;
	ValidationResult valRslt(false);
	for(int k = 0; k < patterns.size(); ++k)
	{
		const auto & pattern = patterns[k];
		//(ETerrainGroup::ETerrainGroup terGroup, const std::string & id)
		valRslt = validateTerrainView(pos, &pattern);
		if (valRslt.result)
		{
			bestPattern = k;
			break;
		}
	}
	//assert(bestPattern != -1);
	if(bestPattern == -1)
	{
		// This shouldn't be the case
		if(generatingViews)
			return false;
		logGlobal->warn("No pattern detected at pos '%s'.", pos.toString());
		CTerrainViewPatternUtils::printDebuggingInfoAboutTile(map, pos);
		return false;
	}

	// Get mapping
	const TerrainViewPattern& pattern = patterns[bestPattern][valRslt.flip];
	std::pair<int, int> mapping;

	mapping = pattern.mapping[0];

	if(pattern.decoration)
	{
		if (pattern.mapping.size() < 2 || gen->nextInt(100) > decorationsPercentage)
			mapping = pattern.mapping[0];
		else
			mapping = pattern.mapping[1];
	}

	if (!valRslt.transitionReplacement.empty())
		mapping = valRslt.transitionReplacement == TerrainViewPattern::RULE_DIRT ? pattern.mapping[0] : pattern.mapping[1];

	// Set terrain view
	auto & tile = map->getTile(pos);
	if(!pattern.diffImages)
	{
		tile.terView = gen->nextInt(mapping.first, mapping.second);
		tile.extTileFlags = (tile.extTileFlags & 0b11111100) | valRslt.flip;
	}
	else
	{
		const int framesPerRot = (mapping.second - mapping.first + 1) / pattern.rotationTypesCount;
		int flip = (pattern.rotationTypesCount == 2 && valRslt.flip == 2) ? 1 : valRslt.flip;
		int firstFrame = mapping.first + flip * framesPerRot;
		tile.terView = gen->nextInt(firstFrame, firstFrame + framesPerRot - 1);
		// The terrain rotation is encoded in the selected image frame.
		// Preserve the independent river, road and tile-state flags.
		tile.extTileFlags &= 0b11111100;
	}
	return true;
}

CDrawTerrainOperation::ValidationResult CDrawTerrainOperation::validateTerrainView(const int3& pos, const std::vector<TerrainViewPattern>* pattern, int recDepth) const
{
	for(int flip = 0; flip < 4; ++flip)
	{
		auto valRslt = validateTerrainViewInner(pos, pattern->at(flip), recDepth);
		if(valRslt.result)
		{
			valRslt.flip = flip;
			return valRslt;
		}
	}
	return ValidationResult(false);
}

CDrawTerrainOperation::ValidationResult CDrawTerrainOperation::validateTerrainViewInner(const int3& pos, const TerrainViewPattern& pattern, int recDepth) const
{
	const auto * centerTerType = map->getTile(pos).getTerrain();
	int totalPoints = 0;
	std::string transitionReplacement;

	for(int i = 0; i < 9; ++i)
	{
		// The center, middle cell can be skipped
		if(i == 4)
		{
			continue;
		}

		// Get terrain group of the current cell
		int cx = pos.x + (i % 3) - 1;
		int cy = pos.y + (i / 3) - 1;
		int3 currentPos(cx, cy, pos.z);
		if(quadrant >= 0)
		{
			const auto & o = quadrantOrigin;
			currentPos.x = quadrant & 1 ? std::max(cx,o.x) : std::min(cx,o.x);
			currentPos.y = quadrant & 2 ? std::max(cy,o.y) : std::min(cy,o.y);
			if(quadrant >= 4) currentPos.y = o.y;
			if(quadrant >= 8) currentPos.x = o.x;
		}
		if(map->toroidal)
			currentPos = *map->getTopology().canonicalize(currentPos);
		bool isAlien = false;
		const TerrainType * terType = nullptr;
		const bool unexplored = generatingViews && GeneratedMapState::enabled(*map) && GeneratedMapState::token(*map,currentPos) < 0;
		if(unexplored)
			terType = centerTerType;
		else if(!map->isInTheMap(currentPos))
		{
			// position is not in the map, so take the ter type from the neighbor tile
			bool widthTooHigh = currentPos.x >= map->width;
			bool widthTooLess = currentPos.x < 0;
			bool heightTooHigh = currentPos.y >= map->height;
			bool heightTooLess = currentPos.y < 0;

			if((widthTooHigh && heightTooHigh) || (widthTooHigh && heightTooLess) || (widthTooLess && heightTooHigh) || (widthTooLess && heightTooLess))
			{
				terType = centerTerType;
			}
			else if(widthTooHigh)
			{
				terType = map->getTile(int3(currentPos.x - 1, currentPos.y, currentPos.z)).getTerrain();
			}
			else if(heightTooHigh)
			{
				terType = map->getTile(int3(currentPos.x, currentPos.y - 1, currentPos.z)).getTerrain();
			}
			else if(widthTooLess)
			{
				terType = map->getTile(int3(currentPos.x + 1, currentPos.y, currentPos.z)).getTerrain();
			}
			else if(heightTooLess)
			{
				terType = map->getTile(int3(currentPos.x, currentPos.y + 1, currentPos.z)).getTerrain();
			}
		}
		else
		{
			terType = map->getTile(currentPos).getTerrain();
			if(terType != centerTerType && (terType->isPassable() || centerTerType->isPassable()))
			{
				isAlien = true;
			}
		}

		// Validate all rules per cell
		int topPoints = -1;
		for(const auto & elem : pattern.data[i])
		{
			TerrainViewPattern::WeightedRule rule = elem;
			if(!rule.isStandardRule())
			{
				if(recDepth == 0 && !unexplored && map->isInTheMap(currentPos))
				{
					if(centerTerType->getId() == terType->getId() || (centerTerType->getId() == ETerrainId::DIRT && !terType->isTransitionRequired()))
					{
						const auto patternForRule = LIBRARY->terviewh->getTerrainViewPatternsById(terType->getId(), rule.name);
						if(auto p = patternForRule)
						{
							auto rslt = validateTerrainView(currentPos, &(p->get()), 1);
							if(rslt.result) topPoints = std::max(topPoints, rule.points);
						}
					}
					continue;
				}
				else
				{
					rule.setNative();
				}
			}

			auto applyValidationRslt = [&](bool rslt)
			{
				if(rslt)
				{
					topPoints = std::max(topPoints, rule.points);
				}
			};

			// Validate cell with the ruleset of the pattern
			bool nativeTestOk = false;
			bool nativeTestStrongOk = false;
			nativeTestOk = nativeTestStrongOk = (rule.isNativeStrong() || rule.isNativeRule()) && !isAlien;

			if(centerTerType->getId() == ETerrainId::DIRT)
			{
				nativeTestOk = rule.isNativeRule() && !terType->isTransitionRequired();
				bool sandTestOk = (rule.isSandRule() || rule.isTransition())
					&& terType->isTransitionRequired();
				applyValidationRslt(rule.isAnyRule() || sandTestOk || nativeTestOk || nativeTestStrongOk);
			}
			else if(centerTerType->getId() == ETerrainId::SAND)
			{
				applyValidationRslt(true);
			}
			else if(centerTerType->isTransitionRequired()) //water, rock and some special terrains require sand transition
			{
				bool sandTestOk = (rule.isSandRule() || rule.isTransition())
					&& isAlien;
				applyValidationRslt(rule.isAnyRule() || sandTestOk || nativeTestOk);
			}
			else
			{
				bool dirtTestOk = (rule.isDirtRule() || rule.isTransition())
					&& isAlien && !terType->isTransitionRequired();
				bool sandTestOk = (rule.isSandRule() || rule.isTransition())
					&& terType->isTransitionRequired();

				if(transitionReplacement.empty() && rule.isTransition()
					&& (dirtTestOk || sandTestOk))
				{
					transitionReplacement = dirtTestOk ? TerrainViewPattern::RULE_DIRT : TerrainViewPattern::RULE_SAND;
				}
				if(rule.isTransition())
				{
					applyValidationRslt((dirtTestOk && transitionReplacement != TerrainViewPattern::RULE_SAND) ||
						(sandTestOk && transitionReplacement != TerrainViewPattern::RULE_DIRT));
				}
				else
				{
					applyValidationRslt(rule.isAnyRule() || dirtTestOk || sandTestOk || nativeTestOk);
				}
			}
		}

		if(topPoints == -1)
		{
			return ValidationResult(false);
		}
		else
		{
			totalPoints += topPoints;
		}
	}

	// The stock s1 water sprite paints beach on two sides. The editor
	// accepts a single sand neighbour because it can reshape the terrain.
	// On published water, that would paint across a connected inlet.
	// Require both scored sides before using this corner in a streamed view.
	if(generatingViews && centerTerType->getId() == ETerrainId::WATER && pattern.id == "s1" && totalPoints < 2)
		return ValidationResult(false);

	if(totalPoints >= pattern.minPoints && totalPoints <= pattern.maxPoints)
	{
		return ValidationResult(true, transitionReplacement);
	}
	else
	{
		return ValidationResult(false);
	}
}

std::vector<int3> CDrawTerrainOperation::tilesAround(const int3 & centerPos) const
{
	std::vector<int3> result;
	extendTileAround(centerPos).forEach([&](const int3 & pos)
		{
			const auto tile = map->getTopology().canonicalize(pos);
			if(tile && !vstd::contains(result, *tile))
				result.push_back(*tile);
		});
	return result;
}

void CDrawTerrainOperation::expandInvalidatedTileList(const int3& centerPos)
{
	for(const auto & pos : tilesAround(centerPos))
		invalidatedTerViews.insert(pos);
}

CDrawTerrainOperation::InvalidTiles CDrawTerrainOperation::getInvalidTiles(const int3& centerPos) const
{
	//TODO: this is very expensive function for RMG, needs optimization
	InvalidTiles tiles;
	const auto * centerTerType = map->getTile(centerPos).getTerrain();
	for(const auto & pos : tilesAround(centerPos))
		{
			if(map->isInTheMap(pos))
			{
				const auto * terType = map->getTile(pos).getTerrain();
				auto valid = validateTerrainView(pos, LIBRARY->terviewh->getTerrainTypePatternById("n1")).result;

				// Special validity check for rock & water
				if(valid && (terType->isWater() || !terType->isPassable()))
				{
					static const std::string patternIds[] = { "s1", "s2" };
					for(const auto & patternId : patternIds)
					{
						valid = !validateTerrainView(pos, LIBRARY->terviewh->getTerrainTypePatternById(patternId)).result;
						if(!valid) break;
					}
				}
				// Additional validity check for non rock OR water
				else if(!valid && (terType->isLand() && terType->isPassable()))
				{
					static const std::string patternIds[] = { "n2", "n3" };
					for(const auto & patternId : patternIds)
					{
						valid = validateTerrainView(pos, LIBRARY->terviewh->getTerrainTypePatternById(patternId)).result;
						if(valid) break;
					}
				}

				if(!valid)
				{
					if(terType == centerTerType) tiles.nativeTiles.insert(pos);
					else tiles.foreignTiles.insert(pos);
				}
				else if(centerPos == pos)
				{
					tiles.centerPosValid = true;
				}
			}
		}
	return tiles;
}

CDrawTerrainOperation::ValidationResult::ValidationResult(bool result, std::string transitionReplacement)
	: result(result)
	, transitionReplacement(std::move(transitionReplacement))
	, flip(0)
{

}

CClearTerrainOperation::CClearTerrainOperation(CMap* map, vstd::RNG* gen) : CComposedOperation(map)
{
	for (int i = 0; i < map->levels(); i++)
	{
		CTerrainSelection terrainSel(map);
		terrainSel.selectRange(MapRect(int3(0, 0, i), map->width, map->height));

		// map->mapLayers is always sized to match map->levels(), see CMapHeader::levels()
		ETerrainId defaultTerrain = map->mapLayers[i].toEntity(LIBRARY)->getDefaultTerrain();
		addOperation(std::make_unique<CDrawTerrainOperation>(map, terrainSel, defaultTerrain, 0, gen));
	}
}

std::string CClearTerrainOperation::getLabel() const
{
	return "Clear Terrain";
}

CInsertObjectOperation::CInsertObjectOperation(CMap* map, std::shared_ptr<CGObjectInstance> obj)
	: CMapOperation(map), obj(obj)
{

}

void CInsertObjectOperation::execute()
{
	map->generateUniqueInstanceName(obj.get());
	map->addNewObject(obj);
}

void CInsertObjectOperation::undo()
{
	map->removeObject(obj->id);
}

void CInsertObjectOperation::redo()
{
	execute();
}

std::string CInsertObjectOperation::getLabel() const
{
	return "Insert Object";
}

CMoveObjectOperation::CMoveObjectOperation(CMap* map, CGObjectInstance * obj, const int3& targetPosition)
	: CMapOperation(map),
	obj(obj),
	initialPos(obj->anchorPos()),
	targetPos(targetPosition)
{
	if(dynamic_cast<const CGTownInstance *>(obj))
		for(size_t i = 0; i < map->players.size(); ++i)
			if(map->players[i].hasMainTown && map->players[i].posOfMainTown == initialPos)
				mainTownPlayers.push_back(i);
	const auto topology = map->getTopology();
	for(const auto & event : map->triggeredEvents)
	{
		event.trigger.morph([&](const EventCondition & condition) -> EventExpression::Variant
		{
			const auto tile = topology.canonicalize(condition.position);
			if(!tile || (!condition.objectInstanceName.empty() && condition.objectInstanceName != obj->instanceName))
				return condition;
			MapObjectID type;
			switch(condition.condition)
			{
			case EventCondition::HAVE_BUILDING:
			case EventCondition::TRANSPORT:
				type = Obj::TOWN;
				break;
			case EventCondition::CONTROL:
			case EventCondition::CONTROL_CURRENT:
			case EventCondition::DESTROY:
				type = condition.objectType.as<MapObjectID>();
				break;
			default:
				return condition;
			}
			const bool heroAlias = type == Obj::HERO && (obj->ID == Obj::PRISON || obj->ID == Obj::HERO_PLACEHOLDER);
			if(type != obj->ID && !heroAlias)
				return condition;
			if(topology.canonicalize(obj->anchorPos()) != tile && !obj->visitableAt(*tile)
				&& !(heroAlias && map->isHeroPlaceholderObjective(condition) == obj))
				return condition;
			const CGObjectInstance * resolved = nullptr;
			if(heroAlias && obj->ID == Obj::HERO_PLACEHOLDER)
				resolved = map->isHeroPlaceholderObjective(condition);
			else
				resolved = map->getObjectiveObjectFrom(condition.position, heroAlias ? Obj::PRISON : Obj(type));
			if(resolved == obj)
				objectiveReferences.push_back({event.identifier, condition, condition.position + targetPos - initialPos});
			return condition;
		});
	}
}

void CMoveObjectOperation::updateMainTownPositions(const int3 & from, const int3 & to)
{
	for(const auto player : mainTownPlayers)
	{
		auto & info = map->players.at(player);
		if(info.hasMainTown && info.posOfMainTown == from)
			info.posOfMainTown = to;
	}
}

void CMoveObjectOperation::updateObjectivePositions(bool forward)
{
	for(auto & event : map->triggeredEvents)
	{
		event.trigger = event.trigger.morph([&](EventCondition condition) -> EventExpression::Variant
		{
			for(const auto & reference : objectiveReferences)
			{
				const auto & original = reference.original;
				const auto & expectedPosition = forward ? original.position : reference.targetPosition;
				if(event.identifier == reference.eventIdentifier && condition.position == expectedPosition
					&& condition.condition == original.condition && condition.value == original.value
					&& condition.objectType == original.objectType && condition.objectID == original.objectID
					&& condition.objectInstanceName == original.objectInstanceName)
				{
					condition.position = forward ? reference.targetPosition : original.position;
					break;
				}
			}
			return condition;
		});
	}
}

void CMoveObjectOperation::execute()
{
	map->moveObject(obj->id, targetPos);
	updateMainTownPositions(initialPos, targetPos);
	updateObjectivePositions(true);
}

void CMoveObjectOperation::undo()
{
	map->moveObject(obj->id, initialPos);
	updateMainTownPositions(targetPos, initialPos);
	updateObjectivePositions(false);
}

void CMoveObjectOperation::redo()
{
	execute();
}

std::string CMoveObjectOperation::getLabel() const
{
	return "Move Object";
}

CRemoveObjectOperation::CRemoveObjectOperation(CMap* map, CGObjectInstance * obj)
	: CMapOperation(map), targetedObject(obj)
{

}

void CRemoveObjectOperation::execute()
{
	removedObject = map->eraseObject(targetedObject->id);
}

void CRemoveObjectOperation::undo()
{
	assert(removedObject != nullptr);
	map->replaceObject(removedObject->id, removedObject);
}

void CRemoveObjectOperation::redo()
{
	execute();
}

std::string CRemoveObjectOperation::getLabel() const
{
	return "Remove Object";
}
