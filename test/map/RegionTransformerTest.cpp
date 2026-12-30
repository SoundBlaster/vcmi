/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "StdInc.h"

#include "../../lib/mapping/RegionalTerrain.h"
#include "../../server/processors/RegionTransformer.h"

TEST(RegionTransformer, MatchesReferencePlanWithRegionsCrossingTheSeams)
{
	// PyTorch reference using the native integer sampler in tools/region_transformer/verify.py.
	const std::string expected =
		"snsnsngrgrgrgrgrgrdtsnsn"
		"rgrgrggrgrgrgrgrdtdtdtsn"
		"rgrgrgrggrgrgrdtdtdtdtrg"
		"rgrgrgrgswswswdtdtdtdtdt"
		"rgrgrgrgswswswswdtdtdtdt"
		"rgrgrgswswswswswswdtdtdt"
		"rgrgrgrgswswswswswlvdtdt"
		"rgrgrgrgrgswlvlvlvlvlvsn"
		"snrgrgrgrglvlvlvlvlvlvsn"
		"snsnrgrgrglvlvlvlvlvsnsn"
		"snsnsnrggrgrgrlvlvlvsnsn"
		"snsnsngrgrgrgrgrgrsnsnsn";
	EXPECT_EQ(RegionalExploration::generateTerrainPlan(1), expected);
}

TEST(RegionTransformer, IndependentSeedsProduceRepeatableNativeSurfaceGrids)
{
	const auto first = RegionalExploration::generateTerrainPlan(0);
	const auto second = RegionalExploration::generateTerrainPlan(UINT32_MAX);
	EXPECT_NE(first, second);
	EXPECT_EQ(first, RegionalExploration::generateTerrainPlan(0));
	EXPECT_EQ(second, RegionalExploration::generateTerrainPlan(UINT32_MAX));

	for(const auto plan : {std::string_view(first), std::string_view(second)})
	{
		const auto grid = RegionalTerrain::decode(plan);
		std::array<size_t, 7> counts{};
		for(auto terrain : grid)
			++counts.at(terrain);
		EXPECT_GE(std::count_if(counts.begin(), counts.end(), [](size_t n) { return n >= 9; }), 5);
		EXPECT_LE(*std::max_element(counts.begin(), counts.end()), grid.size() / 3);
	}
}
