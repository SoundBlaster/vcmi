/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "../StdInc.h"
#include "NeuralMapGenerator.h"
#include "NeuralMapObjects.h"
#include "RegionTransformer.h"
#include "RegionalLayout.h"

#include "../../lib/CRandomGenerator.h"
#include "../../lib/ScopeGuard.h"
#include "../../lib/callback/EditorCallback.h"
#include "../../lib/json/JsonNode.h"
#include "../../lib/mapping/CMapEditManager.h"
#include "../../lib/mapping/GeneratedMapState.h"
#include "../../lib/mapping/MapFormat.h"
#include "../../lib/texts/MetaString.h"

namespace RegionalExploration
{
namespace
{
constexpr int side = 3 * districtSide;

void drawLandscape(CMap & map, const Layout & layout, uint32_t seed)
{
	CRandomGenerator random(static_cast<int>(seed));
	auto * editor = map.getEditManager();
	editor->getUndoManager().setUndoRedoLimit(0);
	editor->clearTerrain(&random);
	map.setToroidalAndRebuild(true);

	std::map<TerrainId, std::vector<int3>> regions;
	std::vector<int3> roads;
	for(int y = 0; y < map.height; ++y)
		for(int x = 0; x < map.width; ++x)
		{
			const int3 pos(x, y, 0);
			const int overlay = layout.terrain(pos);
			const int land = overlay >= 0 ? overlay : layout.preferredLand(pos);
			const TerrainId terrain(GeneratedMapState::terrainIds.at(land));
			regions[terrain].push_back(pos);
			if(layout.road(pos))
				roads.push_back(pos);
		}

	// Core terrain IDs put dirt and sand first and restore coastlines last.
	for(const auto & [terrain, tiles] : regions)
	{
		editor->getTerrainSelection().setSelection(tiles);
		editor->drawTerrain(terrain, 10, &random);
	}

	// Shoreline expansion can flood a one-tile ford or a road along a lake.
	std::vector<int3> flooded;
	for(const auto & pos : roads)
		if(map.getTile(pos).isWater())
			flooded.push_back(pos);
	if(!flooded.empty())
	{
		editor->getTerrainSelection().setSelection(flooded);
		editor->drawTerrain(ETerrainId::SAND, 10, &random);
	}
	editor->getTerrainSelection().setSelection(roads);
	editor->drawRoad(RoadId::DIRT_ROAD, &random);
}
}

std::unique_ptr<CMap> generateNeuralMap(IGameInfoCallback * callback, uint32_t seed, int players)
{
	if(!callback)
		throw std::invalid_argument("A map callback is required");
	if(players < 2 || players > PlayerColor::PLAYER_LIMIT_I)
		throw std::invalid_argument("Invalid player count for neural map generation");

	const Layout layout(side, side, seed, false, generateTerrainPlan(seed), true);
	auto map = std::make_unique<CMap>(callback);
	map->version = EMapFormat::VCMI;
	map->creationDateTime = 0;
	map->width = side;
	map->height = side;
	map->mapLayers = {MapLayerId::SURFACE};
	map->initTerrain();
	const std::string world = std::to_string(seed) + " (" + std::to_string(players) + ")";
	auto & english = map->translations.Struct()["english"].Struct();
	auto & russian = map->translations.Struct()["russian"].Struct();
	english["header.name"].String() = "Neural Atlas " + world;
	russian["header.name"].String() = "Нейроатлас " + world;
	english["header.description"].String() = "A toroidal world for " + std::to_string(players) + " players. Seed " + std::to_string(seed) + ".";
	russian["header.description"].String() = "Тороидальный мир. Игроков " + std::to_string(players) + ". Зерно генерации " + std::to_string(seed) + ".";
	map->registerMapStrings();
	map->name = MetaString::createFromTextID("header.name");
	map->description = MetaString::createFromTextID("header.description");

	drawLandscape(*map, layout, seed);
	auto * editor = dynamic_cast<EditorCallback *>(callback);
	const auto * previousMap = editor ? dynamic_cast<const CMap *>(editor->tryGetMapHeader()) : nullptr;
	auto restoreOnError = vstd::makeScopeGuard([&]
	{
		if(editor)
			editor->setMap(previousMap);
	});
	if(editor)
		editor->setMap(map.get());
	populateNeuralMap(*map, layout, seed, players);
	map->calculateGuardingGreaturePositions();
	map->calculateWaterContent();
	editor = nullptr;
	return map;
}
}
