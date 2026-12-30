/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "../StdInc.h"
#include "SharedWorldOrder.h"
#include "../mapping/CMap.h"
#include "../mapping/MapTopology.h"
#include "../mapObjects/CGHeroInstance.h"
#include "../mapObjects/CGTownInstance.h"

bool SharedWorld::atGate(const CMap & map, const CGHeroInstance & hero, const CGTownInstance & town)
{
	const auto from = hero.visitablePos();
	const auto gate = town.visitablePos();
	return hero.getOwner() == town.getOwner() && from.z == gate.z
		&& int3(0, 0, 0).areNeighbours(map.getTopology().displacement(from, gate))
		&& map.checkForVisitableDir(from, &map.getTile(gate), gate);
}

const JsonNode & SharedWorld::read(const CMap & map, const std::string & key)
{
	return map.getScriptVariables().get(scope, key);
}

int SharedWorld::townOwner(const CMap & map, ObjectInstanceID town)
{
	return read(map, townsKey)[std::to_string(town.getNum())].Integer();
}

std::vector<std::byte> SharedWorld::readTicket(const std::string & path)
{
	std::ifstream input(path, std::ios::binary);
	std::vector<std::byte> result(32);
	if(!input.read(reinterpret_cast<char *>(result.data()), result.size()) || input.peek() != std::char_traits<char>::eof())
		throw std::runtime_error("Invalid world ticket file");
	return result;
}
