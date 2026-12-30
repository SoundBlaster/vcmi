/*
 * CMapEditManagerTest.cpp, part of VCMI engine
 *
 * Authors: listed in file AUTHORS in main folder
 *
 * License: GNU General Public License v2.0 or later
 * Full text of license available in license.txt file, in main folder
 *
 */

#include "StdInc.h"

#include "../../lib/filesystem/ResourcePath.h"
#include "../../lib/mapping/CMapService.h"
#include "../../lib/mapping/CMap.h"
#include "../../lib/mapping/MapTopology.h"
#include "../../lib/TerrainHandler.h"
#include "../../lib/mapping/CMapEditManager.h"
#include "../../lib/mapping/GeneratedMapState.h"
#include "../../lib/mapping/CMapOperation.h"
#include "../../lib/int3.h"
#include "../../lib/CRandomGenerator.h"
#include "../../lib/GameLibrary.h"
#include "../../lib/callback/EditorCallback.h"
#include "../../mapeditor/TerrainViewTopology.h"


TEST(MapManager, UndoRedoLimit_ZeroKeepsNothing)
{
	auto map = std::make_unique<CMap>(nullptr);
	CRandomGenerator rand;
	map->width = 52;
	map->height = 52;
	map->initTerrain();
	auto editManager = map->getEditManager();
	editManager->clearTerrain(&rand);

	editManager->getUndoManager().setUndoRedoLimit(0);
	editManager->getTerrainSelection().select(int3(5, 5, 0));
	editManager->drawTerrain(ETerrainId::GRASS, 10, &rand);

	EXPECT_EQ(editManager->getUndoManager().getUndoRedoLimit(), 0);
	EXPECT_EQ(editManager->getUndoManager().peekUndo(), nullptr);
}

TEST(MapManager, UndoRedoLimit_OneKeepsLatest)
{
	auto map = std::make_unique<CMap>(nullptr);
	CRandomGenerator rand;
	map->width = 52;
	map->height = 52;
	map->initTerrain();
	auto editManager = map->getEditManager();
	editManager->clearTerrain(&rand);

	editManager->getUndoManager().setUndoRedoLimit(1);
	editManager->getTerrainSelection().select(int3(5, 5, 0));
	editManager->drawTerrain(ETerrainId::GRASS, 10, &rand);
	editManager->getTerrainSelection().select(int3(8, 8, 0));
	editManager->drawTerrain(ETerrainId::LAVA, 10, &rand);
	editManager->getUndoManager().undo();

	EXPECT_EQ(editManager->getUndoManager().peekUndo(), nullptr);
}

TEST(MapManager, DrawTerrain_Type)
{
	try
	{
		auto map = std::make_unique<CMap>(nullptr);
		CRandomGenerator rand;
		map->width = 52;
		map->height = 52;
		map->initTerrain();
		auto editManager = map->getEditManager();
		editManager->clearTerrain(&rand);

		// 1x1 explosion
		editManager->getTerrainSelection().select(int3(5, 5, 0));
		editManager->drawTerrain(ETerrainId::GRASS, 10, &rand);
		static const int3 squareCheck[] = { int3(5,5,0), int3(5,4,0), int3(4,4,0), int3(4,5,0) };
		for(const auto & tile : squareCheck)
		{
			EXPECT_EQ(map->getTile(tile).getTerrainID(), ETerrainId::GRASS);
		}

		// Concat to square
		editManager->getTerrainSelection().select(int3(6, 5, 0));
		editManager->drawTerrain(ETerrainId::GRASS, 10, &rand);
		EXPECT_EQ(map->getTile(int3(6, 4, 0)).getTerrainID(), ETerrainId::GRASS);
		editManager->getTerrainSelection().select(int3(6, 5, 0));
		editManager->drawTerrain(ETerrainId::LAVA, 10, &rand);
		EXPECT_EQ(map->getTile(int3(4, 4, 0)).getTerrainID(), ETerrainId::GRASS);
		EXPECT_EQ(map->getTile(int3(7, 4, 0)).getTerrainID(), ETerrainId::LAVA);

		// Special case water,rock
		editManager->getTerrainSelection().selectRange(MapRect(int3(10, 10, 0), 10, 5));
		editManager->drawTerrain(ETerrainId::GRASS, 10, &rand);
		editManager->getTerrainSelection().selectRange(MapRect(int3(15, 17, 0), 10, 5));
		editManager->drawTerrain(ETerrainId::GRASS, 10, &rand);
		editManager->getTerrainSelection().select(int3(21, 16, 0));
		editManager->drawTerrain(ETerrainId::GRASS, 10, &rand);
		EXPECT_EQ(map->getTile(int3(20, 15, 0)).getTerrainID(), ETerrainId::GRASS);

		// Special case non water,rock
		static const int3 diagonalCheck[] = { int3(31,42,0), int3(32,42,0), int3(32,43,0), int3(33,43,0), int3(33,44,0),
											int3(34,44,0), int3(34,45,0), int3(35,45,0), int3(35,46,0), int3(36,46,0),
											int3(36,47,0), int3(37,47,0)};
		for(const auto & tile : diagonalCheck)
		{
			editManager->getTerrainSelection().select(tile);
		}
		editManager->drawTerrain(ETerrainId::GRASS, 10, &rand);
		EXPECT_EQ(map->getTile(int3(35, 44, 0)).getTerrainID(), ETerrainId::WATER);

		// Rock case
		editManager->getTerrainSelection().selectRange(MapRect(int3(1, 1, 1), 15, 15));
		editManager->drawTerrain(ETerrainId::SUBTERRANEAN, 10, &rand);
		std::vector<int3> vec({ int3(6, 6, 1), int3(7, 6, 1), int3(8, 6, 1), int3(5, 7, 1), int3(6, 7, 1), int3(7, 7, 1),
								int3(8, 7, 1), int3(4, 8, 1), int3(5, 8, 1), int3(6, 8, 1)});
		editManager->getTerrainSelection().setSelection(vec);
		editManager->drawTerrain(ETerrainId::ROCK, 10, &rand);
		EXPECT_TRUE(!map->getTile(int3(5, 6, 1)).getTerrain()->isPassable() || !map->getTile(int3(7, 8, 1)).getTerrain()->isPassable());

		//todo: add checks here and enable, also use smaller size
		#if 0

		// next check
		auto map2 = make_unique<CMap>();
		map2->width = 128;
		map2->height = 128;
		map2->initTerrain();
		auto editManager2 = map2->getEditManager();

		editManager2->getTerrainSelection().selectRange(MapRect(int3(0, 0, 1), 128, 128));
		editManager2->drawTerrain(CTerrainType("subterra"));

		std::vector<int3> selection({ int3(95, 43, 1), int3(95, 44, 1), int3(94, 45, 1), int3(95, 45, 1), int3(96, 45, 1),
									int3(93, 46, 1), int3(94, 46, 1), int3(95, 46, 1), int3(96, 46, 1), int3(97, 46, 1),
									int3(98, 46, 1), int3(99, 46, 1)});
		editManager2->getTerrainSelection().setSelection(selection);
		editManager2->drawTerrain(CTerrainType("rock"));
		#endif // 0

	}
	catch(const std::exception & e)
	{
		FAIL()<<e.what();
		throw;
	}
}

TEST(MapManager, ToroidalTerrainBrushTreatsCornerAsInterior)
{
	constexpr int size = 20;
	auto makeMap = []
	{
		auto map = std::make_unique<CMap>(nullptr);
		map->width = size;
		map->height = size;
		map->toroidal = true;
		map->initTerrain();
		CRandomGenerator random;
		map->getEditManager()->clearTerrain(&random);
		return map;
	};
	auto interior = makeMap();
	auto corner = makeMap();
	CRandomGenerator random;
	auto paint = [&](CMap & map, int3 position)
	{
		auto * editor = map.getEditManager();
		editor->getTerrainSelection().select(position);
		editor->drawTerrain(ETerrainId::GRASS, 0, &random);
	};
	paint(*interior, int3(10, 10, 0));
	paint(*corner, int3(0, 0, 0));

	for(int x = -3; x <= 3; ++x)
		for(int y = -3; y <= 3; ++y)
		{
			const int3 offset(x, y, 0);
			const auto wrapped = corner->getTopology().canonicalize(offset);
			ASSERT_TRUE(wrapped);
			EXPECT_EQ(corner->getTile(*wrapped).getTerrainID(), interior->getTile(int3(10, 10, 0) + offset).getTerrainID()) << offset.toString();
			if(std::abs(x) <= 1 && std::abs(y) <= 1)
				EXPECT_EQ(corner->getTile(*wrapped).extTileFlags & 3, interior->getTile(int3(10, 10, 0) + offset).extTileFlags & 3) << offset.toString();
		}

	const auto beforeUndo = corner->getTile(int3(size - 1, 0, 0)).getTerrainID();
	EXPECT_EQ(beforeUndo, ETerrainId::GRASS);
	corner->getEditManager()->getUndoManager().undo();
	EXPECT_EQ(corner->getTile(int3(size - 1, 0, 0)).getTerrainID(), ETerrainId::WATER);
	corner->getEditManager()->getUndoManager().redo();
	EXPECT_EQ(corner->getTile(int3(size - 1, 0, 0)).getTerrainID(), beforeUndo);
}

TEST(MapManager, ToroidalRoadAndRiverBrushConnectAcrossEdge)
{
	for(const bool road : {true, false})
	for(const bool verticalSeam : {false, true})
	{
		auto map = std::make_unique<CMap>(nullptr);
		map->width = 20;
		map->height = 20;
		map->toroidal = true;
		map->initTerrain();
		CRandomGenerator random;
		auto * editor = map->getEditManager();
		editor->clearTerrain(&random);
		const auto paint = [&](const int3 & tile)
		{
			editor->getTerrainSelection().select(tile);
			if(road)
				editor->drawRoad(RoadId::DIRT_ROAD, &random);
			else
				editor->drawRiver(RiverId::WATER_RIVER, &random);
		};
		const int3 center = verticalSeam ? int3(5, 0, 0) : int3(0, 5, 0);
		const int3 perpendicular = verticalSeam ? int3(6, 0, 0) : int3(0, 6, 0);
		const int3 across = verticalSeam ? int3(5, 19, 0) : int3(19, 5, 0);
		paint(center);
		paint(perpendicular);
		paint(across);
		const auto & corner = map->getTile(center);
		if(road)
			EXPECT_LE(corner.roadDir, 1);
		else
			EXPECT_LE(corner.riverDir, 3);

		editor->getUndoManager().undo();
		if(road)
			EXPECT_EQ(corner.roadDir, verticalSeam ? 15 : 14);
		else
			EXPECT_GE(corner.riverDir, 9);
		editor->getUndoManager().redo();
		if(road)
			EXPECT_LE(corner.roadDir, 1);
		else
			EXPECT_LE(corner.riverDir, 3);
	}
}

TEST(MapManager, SquareBrushSelectionPaintsAndUndoesRoadAcrossCorner)
{
	for(const bool toroidal : {false, true})
	{
		auto map = std::make_unique<CMap>(nullptr);
		map->width = 20;
		map->height = 20;
		map->toroidal = toroidal;
		map->initTerrain();
		CRandomGenerator random;
		auto * editor = map->getEditManager();
		editor->clearTerrain(&random);
		const auto selection = TerrainViewTopology::brushSelection(map->getTopology(), {19, 19, 0}, 0, 2, toroidal);
		editor->getTerrainSelection().setSelection(selection);
		editor->drawRoad(RoadId::DIRT_ROAD, &random);
		const std::vector<int3> corners{{19, 19, 0}, {0, 19, 0}, {19, 0, 0}, {0, 0, 0}};
		for(size_t i = 0; i < corners.size(); ++i)
			EXPECT_EQ(map->getTile(corners[i]).roadType == RoadId::DIRT_ROAD, toroidal || i == 0);
		editor->getUndoManager().undo();
		for(const auto & corner : corners)
			EXPECT_NE(map->getTile(corner).roadType, RoadId::DIRT_ROAD);
		editor->getUndoManager().redo();
		for(size_t i = 0; i < corners.size(); ++i)
			EXPECT_EQ(map->getTile(corners[i]).roadType == RoadId::DIRT_ROAD, toroidal || i == 0);
	}
}

TEST(MapManager, RedrawingRiverReplacesOnlyRiverRotationFlags)
{
	for(const bool toroidal : {false, true})
	{
		auto map = std::make_unique<CMap>(nullptr);
		map->width = 20;
		map->height = 20;
		map->toroidal = toroidal;
		map->initTerrain();
		CRandomGenerator random;
		auto * editor = map->getEditManager();
		editor->clearTerrain(&random);
		const int3 position = toroidal ? int3(0, 0, 0) : int3(10, 10, 0);
		auto & tile = map->getTile(position);
		// A previous river orientation and unrelated tile flags are all set.
		tile.extTileFlags = 0b11111111;
		editor->getTerrainSelection().select(position);
		editor->drawRiver(RiverId::WATER_RIVER, &random);
		// An isolated river uses the unflipped fallback sprite.
		EXPECT_EQ(tile.riverDir, 9);
		EXPECT_EQ(tile.extTileFlags, 0b11110011) << "toroidal=" << toroidal;
	}
}

TEST(MapManager, StreamedSingleTileLakeKeepsGameplayAndDrawsFourCoastCorners)
{
	CMap map(nullptr);
	map.width = map.height = 12;
	map.initTerrain();
	GeneratedMapState::setSeed(map,42);
	const int3 center(6,6,0);
	const std::set<int3> centerOnly{center};
	GeneratedCell c;
	c.pos = center;
	c.land = 8;
	auto & lake = map.getTile(center);
	lake.terrainType = ETerrainId::WATER;
	lake.extTileFlags = 0xbc;
	GeneratedMapState::recordCell(map,c);
	CDrawTerrainOperation::refreshGeneratedViews(map,centerOnly);
	// An unexplored neighbour must not create a fake coastline.
	EXPECT_EQ(GeneratedMapState::viewQuarters(map,center),0u);
	GeneratedTerrain rim;
	for(const auto & delta : int3::getDirs())
	{
		c.pos = center + delta;
		c.land = 1;
		map.getTile(c.pos).terrainType = ETerrainId::GRASS;
		GeneratedMapState::recordCell(map,c);
		rim.cells.push_back(c);
	}
	const auto affected = GeneratedMapState::viewNeighborhood(map,rim);
	ASSERT_TRUE(affected.count(center));
	CDrawTerrainOperation::refreshGeneratedViews(map,affected);
	const auto first = GeneratedMapState::viewQuarters(map,center);
	ASSERT_NE(first,0u);
	std::set<uint64_t> corners;
	for(int q=0; q<4; ++q)
		corners.insert(((first-1) >> (10*q)) & 1023);
	EXPECT_GT(corners.size(),1u);
	CDrawTerrainOperation::refreshGeneratedViews(map,affected);
	EXPECT_EQ(GeneratedMapState::viewQuarters(map,center),first);
	EXPECT_EQ(lake.getTerrainID(),ETerrainId::WATER);
	EXPECT_EQ(lake.extTileFlags & 0xfc,0xbc);
	EXPECT_EQ(GeneratedMapState::token(map,center),8);
}

TEST(MapManager, StreamedShoreKeepsNarrowInletConnectedToLake)
{
	// Actual day-five coast around (30,31). The cell above the center is
	// the tip of the inlet. The lake continues to the right and below.
	const std::array<std::string, 5> coast = {".....", "..~..", "..~~.", "~~~~~", "~~~~."};
	for(int rotation = 0; rotation < 4; ++rotation)
	{
		SCOPED_TRACE(rotation);
		CMap map(nullptr);
		map.width = map.height = 12;
		map.initTerrain();
		GeneratedMapState::setSeed(map,42);
		const int3 center(6,6,0);
		auto rotate = [rotation](int x, int y)
		{
			for(int i = 0; i < rotation; ++i)
				std::tie(x,y) = std::make_pair(-y,x);
			return int3(x,y,0);
		};
		for(int y = -2; y <= 2; ++y)
			for(int x = -2; x <= 2; ++x)
			{
				const bool water = coast[y+2][x+2] == '~';
				GeneratedCell cell;
				cell.pos = center + rotate(x,y);
				cell.land = water ? 8 : 1;
				map.getTile(cell.pos).terrainType = water ? ETerrainId::WATER : ETerrainId::GRASS;
				GeneratedMapState::recordCell(map,cell);
			}
		CDrawTerrainOperation::refreshGeneratedViews(map,{center});
		const auto quarters = GeneratedMapState::viewQuarters(map,center);
		ASSERT_NE(quarters,0u) << "A single stock tile cannot represent this junction";
		// The two halves of the shared edge need a side bank and an inset
		// corner respectively. A convex corner would draw beach across it.
		auto partAt = [&](int x, int y)
		{
			const int3 corner = rotate(x,y);
			const int index = (corner.x > 0) + 2 * (corner.y > 0);
			return int(((quarters-1) >> (10*index)) & 1023);
		};
		const int bank = partAt(-1,-1);
		const int inset = partAt(1,-1);
		const int3 landSide = rotate(-1,0);
		const int bankStart = landSide.x ? 4 : 8;
		EXPECT_GE(bank & 255,bankStart);
		EXPECT_LT(bank & 255,bankStart+4);
		const int axisBit = landSide.x ? 1 : 2;
		EXPECT_EQ((bank >> 8) & axisBit,landSide.x + landSide.y > 0 ? axisBit : 0);
		const int frame = inset & 255;
		EXPECT_TRUE((frame >= 12 && frame <= 15) || frame == 18 || frame == 19) << frame;
		const int3 diagonal = rotate(1,-1);
		EXPECT_EQ(inset >> 8,(diagonal.x < 0) + 2*(diagonal.y < 0));
	}
}

TEST(MapManager, TerrainRedrawPreservesRoadAndRiverFlags)
{
	for(const bool toroidal : {false, true})
	{
		auto map = std::make_unique<CMap>(nullptr);
		map->width = 20;
		map->height = 20;
		map->toroidal = toroidal;
		map->initTerrain();
		CRandomGenerator random;
		auto * editor = map->getEditManager();
		editor->clearTerrain(&random);

		// A subterranean patch causes neighboring rock to be redrawn using
		// separate terrain frames for its rotations. The upper bits belong to
		// roads, rivers and other tile state, not to the terrain rotation.
		for(int x = 0; x < map->width; ++x)
			for(int y = 0; y < map->height; ++y)
				map->getTile(int3(x, y, 1)).extTileFlags = 0xff;
		editor->getTerrainSelection().select(toroidal ? int3(0, 0, 1) : int3(10, 10, 1));
		editor->drawTerrain(ETerrainId::SUBTERRANEAN, 0, &random);

		const auto checkFlags = [&]
		{
			for(int x = 0; x < map->width; ++x)
				for(int y = 0; y < map->height; ++y)
					EXPECT_EQ(map->getTile(int3(x, y, 1)).extTileFlags & 0xfc, 0xfc)
						<< "toroidal=" << toroidal << " position=" << int3(x, y, 1).toString();
		};
		checkFlags();
		const auto & rock = map->getTile(toroidal ? int3(18, 0, 1) : int3(8, 10, 1));
		EXPECT_EQ(rock.getTerrainID(), ETerrainId::ROCK);
		EXPECT_EQ(rock.extTileFlags & 3, 0);
		editor->getUndoManager().undo();
		checkFlags();
		editor->getUndoManager().redo();
		checkFlags();
	}
}

TEST(MapManager, ToroidalLineBrushMatchesInteriorAtEdgesAndCorners)
{
	// Neighbourhoods cover all combinations around the center. Sprite groups
	// contain interchangeable randomly selected artwork, so compare the group
	// and orientation rather than requiring the same random variant.
	const auto spriteGroup = [](int direction, bool road)
	{
		if(road)
		{
			for(const int upper : {1, 5, 7, 9, 11, 13, 14, 15, 16})
				if(direction <= upper)
					return upper;
		}
		else
		{
			for(const int upper : {3, 4, 6, 8, 10, 12})
				if(direction <= upper)
					return upper;
		}
		return -1;
	};
	for(const bool road : {true, false})
		for(unsigned mask = 0; mask < 256; ++mask)
		for(unsigned corner = 0; corner < 4; ++corner)
		{
			auto map = std::make_unique<CMap>(nullptr);
			map->width = 12;
			map->height = 12;
			map->toroidal = true;
			map->initTerrain();
			CRandomGenerator random;
			auto * editor = map->getEditManager();
			editor->clearTerrain(&random);
			for(const int z : {0, 1})
			{
				const int x = corner & 1 ? 11 : 0;
				const int y = corner & 2 ? 11 : 0;
				const std::array<int3, 4> centers{int3(6, 6, z), int3(x, 6, z), int3(6, y, z), int3(x, y, z)};
				for(const auto & center : centers)
				{
					std::vector<int3> selection{center};
					unsigned bit = 0;
					for(int dy = -1; dy <= 1; ++dy)
						for(int dx = -1; dx <= 1; ++dx)
						{
							if(dx == 0 && dy == 0)
								continue;
							if(mask & (1u << bit))
								selection.push_back(*map->getTopology().canonicalize(center + int3(dx, dy, 0)));
							++bit;
						}
					editor->getTerrainSelection().setSelection(selection);
					if(road)
						editor->drawRoad(RoadId::DIRT_ROAD, &random);
					else
						editor->drawRiver(RiverId::WATER_RIVER, &random);
				}
				const auto & interior = map->getTile(centers[0]);
				for(size_t index = 1; index < centers.size(); ++index)
				{
					const auto & seam = map->getTile(centers[index]);
					const int expected = road ? interior.roadDir : interior.riverDir;
					const int actual = road ? seam.roadDir : seam.riverDir;
					const int flags = road ? 0b00110000 : 0b00001100;
					ASSERT_GE(spriteGroup(expected, road), 0);
					ASSERT_GE(spriteGroup(actual, road), 0);
					EXPECT_EQ(spriteGroup(actual, road), spriteGroup(expected, road))
						<< "road=" << road << " mask=" << mask << " z=" << z << " center=" << centers[index].toString();
					EXPECT_EQ(seam.extTileFlags & flags, interior.extTileFlags & flags)
						<< "road=" << road << " mask=" << mask << " z=" << z << " center=" << centers[index].toString();
				}
			}
		}
}

TEST(MapManager, DrawTerrain_View)
{
	try
	{
		const ResourcePath testMap("test/TerrainViewTest", EResType::MAP);
		// Load maps and json config
		CMapService mapService;
		EditorCallback cb(nullptr);
		const auto originalMap = mapService.loadMap(testMap, &cb);
		auto map = mapService.loadMap(testMap, &cb);

		// Validate edit manager
		auto editManager = map->getEditManager();
		CRandomGenerator gen;
		const JsonNode viewNode(JsonPath::builtin("test/terrainViewMappings"));
		const auto & mappingsNode = viewNode["mappings"].Vector();
		for (const auto & node : mappingsNode)
		{
			// Get terrain group and id
			const auto & patternStr = node["pattern"].String();
			std::vector<std::string> patternParts;
			boost::split(patternParts, patternStr, boost::is_any_of("."));
			if(patternParts.size() != 2) throw std::runtime_error("A pattern should consist of two parts, the group and the id. Continue with next pattern.");
			const auto & groupStr = patternParts[0];
			const auto & id = patternParts[1];

			// Get mapping range
			const auto & pattern = LIBRARY->terviewh->getTerrainViewPatternById(groupStr, id); 
			const auto & mapping = pattern->get().mapping;

			const auto & positionsNode = node["pos"].Vector();
			for (const auto & posNode : positionsNode)
			{
				const auto & posVector = posNode.Vector();
				if(posVector.size() != 3) throw std::runtime_error("A position should consist of three values x,y,z. Continue with next position.");
				int3 pos((si32)posVector[0].Float(), (si32)posVector[1].Float(), (si32)posVector[2].Float());
				const auto & originalTile = originalMap->getTile(pos);
				editManager->getTerrainSelection().selectRange(MapRect(pos, 1, 1));
				editManager->drawTerrain(originalTile.getTerrainID(), 10, &gen);
				const auto & tile = map->getTile(pos);
				bool isInRange = false;
				for(const auto & range : mapping)
				{
					if(tile.terView >= range.first && tile.terView <= range.second)
					{
						isInRange = true;
						break;
					}
				}
				EXPECT_TRUE(isInRange);
				if(!isInRange)
					FAIL()<<("No or invalid pattern found for current position.");
			}
		}
	}
	catch(const std::exception & e)
	{
		FAIL()<<e.what();
		throw;
	}
}
