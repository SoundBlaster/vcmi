/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include "NetPacksBase.h"
#include "../int3.h"

class CGHeroInstance;
class CGTownInstance;
class CMap;
class JsonNode;

namespace SharedWorld
{
DLL_LINKAGE std::vector<std::byte> readTicket(const std::string & path);
DLL_LINKAGE const JsonNode & read(const CMap & map, const std::string & key);
DLL_LINKAGE bool atGate(const CMap & map, const CGHeroInstance & hero, const CGTownInstance & town);
DLL_LINKAGE int townOwner(const CMap & map, ObjectInstanceID town);
inline constexpr char passagesKey[] = "tradingPassages";
inline constexpr char townsKey[] = "townOwners";
inline constexpr int playerCount = 9;
inline constexpr int bannerCount = 3;
inline constexpr int marchPrice = 500;
inline constexpr int extraMovement = 300;
inline constexpr char scope[] = "vcmi.sharedWorld";
inline constexpr char rosterKey[] = "roster";
inline constexpr char statusKey[] = "status";
inline constexpr char levelKey[] = "levelChoice";
}

/// Single land step or a personal purchase in a loopback shared-world preview.
struct DLL_LINKAGE SharedWorldOrder final : public CPackForServer
{
	enum class Action : uint8_t { Step, BuyMarch };

	Action action = Action::Step;
	ObjectInstanceID hero;
	ui32 day = 0;
	int3 origin;
	int3 destination;

	void visitTyped(ICPackVisitor &) override {}

	template<typename Handler>
	void serialize(Handler & h)
	{
		h & static_cast<CPackForServer &>(*this);
		h & action & hero & day & origin & destination;
	}
};
