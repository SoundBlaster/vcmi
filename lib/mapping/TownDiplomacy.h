/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include "../constants/EntityIdentifiers.h"
#include "../constants/Enumerations.h"
#include "../int3.h"

class CMap;
class CGHeroInstance;
class CGTownInstance;
class JsonNode;

namespace TownDiplomacy
{
inline constexpr char key[] = "townDiplomacy";
inline constexpr char scope[] = "vcmi.townDiplomacy";
inline constexpr char gateStateKey[] = "gates";
inline constexpr int invitationDays = 2;

enum class GatePolicy : uint8_t { Open, Invitation, AlliesOnly, Closed };
enum class GateCommand : uint8_t { SetPolicy, Accept, Decline, Cancel };
enum class GateAccess : uint8_t { Allowed, Request, Pending, Denied };

struct DLL_LINKAGE Invitation
{
	int32_t id = 0;
	ObjectInstanceID town;
	ObjectInstanceID hero;
	PlayerColor host;
	PlayerColor visitor;
	int expiresOnDay = 0;
	bool approved = false;

	bool isCurrent(const CMap & map, int day) const;
};

struct DLL_LINKAGE GateState
{
	struct PolicySetting
	{
		PlayerColor owner;
		GatePolicy policy;
	};

	int32_t lastInvitationID = 0;
	std::map<ObjectInstanceID, PolicySetting> policies;
	std::vector<Invitation> invitations;

	explicit GateState(const CMap & map);
	JsonNode toJson() const;
	GatePolicy policy(const CGTownInstance & town) const;
	const Invitation * find(const CGHeroInstance & hero, const CGTownInstance & town, int day) const;
	GateAccess access(const CGHeroInstance & hero, const CGTownInstance & town, PlayerRelations relation, int day) const;
};

DLL_LINKAGE std::string policyTextID(GatePolicy policy);

const JsonNode & configuration(const CMap & map);
DLL_LINKAGE bool enabled(const CMap & map);
DLL_LINKAGE bool independent(const CMap & map, PlayerColor player);
DLL_LINKAGE void configure(CMap & map, const JsonNode & config);
DLL_LINKAGE const CGTownInstance * playerTownAt(const CMap & map, const int3 & position);
}
