/* SPDX-License-Identifier: GPL-2.0-or-later */
// Standalone numerical probe compiled by verify.py.
#include "../../server/processors/RegionTransformer.cpp"
#include <iomanip>
#include <iostream>

int main(int argc, char ** argv)
{
	using namespace RegionalExploration;
	if(argc > 1)
	{
		for(int i = 1; i < argc; ++i)
			std::cout << generateTerrainPlan(static_cast<uint32_t>(std::stoul(argv[i]))) << '\n';
		return 0;
	}
	std::cout << std::setprecision(17);
	const auto print = [](const auto & values)
	{
		for(double value : values)
			std::cout << value << ' ';
		std::cout << '\n';
	};

	Decoder decoder;
	int center, terrain, target;
	while(std::cin >> center >> terrain >> target)
	{
		const auto logits = decoder.step(center, terrain);
		print(position(center));
		print(decoder.hidden);
		print(logits);
		print(decoder.colors(target));
	}
}
