/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "StdInc.h"

#include "../../lib/callback/EditorCallback.h"
#include "../../lib/filesystem/CMemoryBuffer.h"
#include "../../lib/mapping/CMapService.h"
#include "../../lib/mapping/GeneratedMapState.h"
#include "../../lib/mapping/MapFormatJson.h"
#include "../../server/processors/NeuralMapGenerator.h"
#include "../../server/processors/RegionTransformer.h"
#include "../../server/processors/RegionalLayout.h"

#include <cstdlib>
#include <filesystem>
#include <fstream>

namespace
{
using RegionalExploration::generateNeuralMap;

void checkScenario(const CMap & map, uint32_t seed, int players)
{
	ASSERT_EQ(map.width, 108);
	ASSERT_EQ(map.height, 108);
	ASSERT_EQ(map.levels(), 1);
	ASSERT_TRUE(map.toroidal);
	EXPECT_FALSE(GeneratedMapState::enabled(map));
	EXPECT_FALSE(GeneratedMapState::regionsEnabled(map));
	EXPECT_FALSE(map.battleOnly);
	EXPECT_NE(map.name.toString(map.texts.get()).find(std::to_string(seed)), std::string::npos);
	ASSERT_EQ(map.triggeredEvents.size(), 2u);
	for(const auto effect : {EventEffect::VICTORY, EventEffect::DEFEAT})
		EXPECT_EQ(std::ranges::count_if(map.triggeredEvents, [effect](const auto & event){ return event.effect.type == effect; }), 1);

	const RegionalExploration::Layout layout(map.width, map.height, seed, false, RegionalExploration::generateTerrainPlan(seed), true);
	ASSERT_FALSE(layout.crossings().empty());
	for(const auto & pos : layout.crossings())
	{
		ASSERT_TRUE(map.getTile(pos).hasRoad()) << pos.toString();
		ASSERT_TRUE(map.getTile(pos).isLand()) << pos.toString();
	}
	for(const auto & [pos, mask] : layout.routes())
	{
		ASSERT_TRUE(map.getTile(pos).hasRoad()) << pos.toString();
		ASSERT_FALSE(map.getTile(pos).isWater()) << pos.toString();
	}

	const auto topology = map.getTopology();
	std::vector<int3> pending{layout.crossings().front()};
	std::set<int3> reached{pending.front()};
	for(size_t index = 0; index < pending.size(); ++index)
	{
		const auto from = pending.at(index);
		for(const auto & direction : RegionalExploration::directions)
		{
			const auto to = topology.canonicalize(from + direction);
			if(!to || reached.contains(*to) || map.getTile(*to).blocked() || !map.getTile(*to).isLand())
				continue;
			if(map.canMoveBetween(from, *to))
			{
				reached.insert(*to);
				pending.push_back(*to);
			}
		}
	}

	std::set<TeamID> teams;
	for(int color = 0; color < PlayerColor::PLAYER_LIMIT_I; ++color)
	{
		const auto & info = map.players.at(color);
		ASSERT_EQ(info.canAnyonePlay(), color < players);
		if(!info.canAnyonePlay())
			continue;
		EXPECT_TRUE(info.canComputerPlay);
		EXPECT_TRUE(info.hasMainTown);
		EXPECT_TRUE(info.generateHeroAtMainTown);
		EXPECT_FALSE(info.allowedFactions.empty());
		EXPECT_NE(info.team, TeamID::NO_TEAM);
		EXPECT_TRUE(teams.insert(info.team).second);

		const auto & towns = map.getAllTowns();
		const auto mainTown = std::ranges::find_if(towns, [&](const auto & id)
		{
			const auto * town = map.getObject(id);
			return town && town->anchorPos() == info.posOfMainTown && town->getOwner() == PlayerColor(color);
		});
		ASSERT_NE(mainTown, towns.end()) << color;
		const int3 entrance = map.getObject(*mainTown)->visitablePos();
		ASSERT_TRUE(map.isInTheMap(entrance));
		const auto approach = topology.canonicalize(entrance + int3(0, 1, 0));
		ASSERT_TRUE(approach);
		EXPECT_TRUE(reached.contains(*approach)) << entrance.toString();
		EXPECT_TRUE(map.canMoveBetween(*approach, entrance)) << entrance.toString();
	}
	EXPECT_TRUE(map.players.front().canHumanPlay);
	EXPECT_EQ(map.howManyTeams, players);
}
}

TEST(NeuralMapGenerator, ScenarioRoundTrip)
{
	for(const auto & [players, seed] : std::map<int, uint32_t>{{2, 52100039u}, {4, 0u}, {8, UINT32_MAX}})
	{
		SCOPED_TRACE(seed);
		EditorCallback callback(nullptr);
		auto map = generateNeuralMap(&callback, seed, players);
		ASSERT_NO_FATAL_FAILURE(checkScenario(*map, seed, players));
		CMemoryBuffer archive;
		{
			CMapSaverJson saver(&archive);
			saver.saveMap(map);
		}
		const auto & bytes = archive.getBuffer();
		ASSERT_FALSE(bytes.empty());
		const auto name = "Neural-" + std::to_string(players) + "-" + std::to_string(seed);
		EditorCallback reopenedCallback(nullptr);
		auto reopened = CMapService().loadMap(bytes.data(), static_cast<int>(bytes.size()), name, "core", "UTF-8", &reopenedCallback);
		ASSERT_TRUE(reopened);
		reopenedCallback.setMap(reopened.get());
		ASSERT_NO_FATAL_FAILURE(checkScenario(*reopened, seed, players));
		EXPECT_EQ(reopened->getAllTowns().size(), map->getAllTowns().size());
		EXPECT_EQ(reopened->objects.size(), map->objects.size());

		if(const auto * directory = std::getenv("VCMI_NEURAL_TEST_DIR"); directory && *directory)
		{
			const auto path = std::filesystem::path(directory) / (name + ".vmap");
			ASSERT_FALSE(std::filesystem::exists(path)) << path;
			std::ofstream output(path, std::ios::binary);
			output.write(reinterpret_cast<const char *>(bytes.data()), archive.getSize());
			output.close();
			ASSERT_TRUE(output.good()) << path;
		}
	}
}

TEST(NeuralMapGenerator, RepeatsTerrainRoadsAndObjects)
{
	EditorCallback first(nullptr), second(nullptr);
	auto a = generateNeuralMap(&first, 73, 3);
	auto b = generateNeuralMap(&second, 73, 3);
	for(int y = 0; y < a->height; ++y)
		for(int x = 0; x < a->width; ++x)
		{
			const int3 pos(x, y, 0);
			const auto & left = a->getTile(pos);
			const auto & right = b->getTile(pos);
			ASSERT_EQ(left.getTerrainID(), right.getTerrainID()) << pos.toString();
			ASSERT_EQ(left.terView, right.terView);
			ASSERT_EQ(left.getRoadID(), right.getRoadID());
			ASSERT_EQ(left.roadDir, right.roadDir);
			ASSERT_EQ(left.extTileFlags, right.extTileFlags);
		}
	ASSERT_EQ(a->objects.size(), b->objects.size());
	for(size_t i = 0; i < a->objects.size(); ++i)
	{
		const auto & left = a->objects.at(i);
		const auto & right = b->objects.at(i);
		ASSERT_TRUE(left && right);
		ASSERT_EQ(left->ID, right->ID);
		ASSERT_EQ(left->subID, right->subID);
		ASSERT_EQ(left->anchorPos(), right->anchorPos());
		ASSERT_EQ(left->getOwner(), right->getOwner());
	}
}

TEST(NeuralMapGenerator, RejectsInvalidArguments)
{
	EditorCallback callback(nullptr);
	EXPECT_THROW(generateNeuralMap(nullptr, 1, 2), std::invalid_argument);
	EXPECT_THROW(generateNeuralMap(&callback, 1, 1), std::invalid_argument);
	EXPECT_THROW(generateNeuralMap(&callback, 1, PlayerColor::PLAYER_LIMIT_I + 1), std::invalid_argument);
}
