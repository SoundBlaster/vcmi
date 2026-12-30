/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "StdInc.h"
#include "TownDiplomacy.h"
#include "CMap.h"
#include "../mapObjects/CGHeroInstance.h"
#include "../mapObjects/CGTownInstance.h"

namespace TownDiplomacy
{
bool Invitation::isCurrent(const CMap & map, int day) const
{
	if(day >= expiresOnDay || !host.isValidPlayer() || !visitor.isValidPlayer() || host == visitor)
		return false;
	const auto * townObject = dynamic_cast<const CGTownInstance *>(map.getObject(town));
	const auto * heroObject = dynamic_cast<const CGHeroInstance *>(map.getObject(hero));
	return townObject && heroObject && townObject->getOwner() == host && heroObject->getOwner() == visitor;
}

GateState::GateState(const CMap & map)
{
	const auto & state = map.getScriptVariables().get(scope, gateStateKey);
	lastInvitationID = state["lastInvitationID"].Integer();
	for(const auto & entry : state["policies"].Vector())
	{
		const auto value = entry["policy"].Integer();
		if(value < static_cast<int>(GatePolicy::Open) || value > static_cast<int>(GatePolicy::Closed))
			throw std::runtime_error("Invalid town gate policy in saved state");
		policies.emplace(ObjectInstanceID(entry["town"].Integer()), PolicySetting{PlayerColor(entry["owner"].Integer()), static_cast<GatePolicy>(value)});
	}
	for(const auto & entry : state["invitations"].Vector())
	{
		invitations.push_back({
			static_cast<int32_t>(entry["id"].Integer()),
			ObjectInstanceID(entry["town"].Integer()),
			ObjectInstanceID(entry["hero"].Integer()),
			PlayerColor(entry["host"].Integer()),
			PlayerColor(entry["visitor"].Integer()),
			static_cast<int>(entry["expiresOnDay"].Integer()),
			entry["approved"].Bool()
		});
	}
}

JsonNode GateState::toJson() const
{
	JsonNode state;
	state["lastInvitationID"].Integer() = lastInvitationID;
	for(const auto & [town, setting] : policies)
	{
		JsonNode entry;
		entry["town"].Integer() = town.getNum();
		entry["owner"].Integer() = setting.owner.getNum();
		entry["policy"].Integer() = static_cast<int>(setting.policy);
		state["policies"].Vector().push_back(std::move(entry));
	}
	for(const auto & invitation : invitations)
	{
		JsonNode entry;
		entry["id"].Integer() = invitation.id;
		entry["town"].Integer() = invitation.town.getNum();
		entry["hero"].Integer() = invitation.hero.getNum();
		entry["host"].Integer() = invitation.host.getNum();
		entry["visitor"].Integer() = invitation.visitor.getNum();
		entry["expiresOnDay"].Integer() = invitation.expiresOnDay;
		entry["approved"].Bool() = invitation.approved;
		state["invitations"].Vector().push_back(std::move(entry));
	}
	return state;
}

GatePolicy GateState::policy(const CGTownInstance & town) const
{
	auto found = policies.find(town.id);
	if(found != policies.end() && found->second.owner == town.getOwner())
		return found->second.policy;
	return GatePolicy::Invitation;
}

const Invitation * GateState::find(const CGHeroInstance & hero, const CGTownInstance & town, int day) const
{
	for(const auto & invitation : invitations)
		if(invitation.town == town.id && invitation.hero == hero.id && invitation.host == town.getOwner()
			&& invitation.visitor == hero.getOwner() && day < invitation.expiresOnDay)
			return &invitation;
	return nullptr;
}

GateAccess GateState::access(const CGHeroInstance & hero, const CGTownInstance & town, PlayerRelations relation, int day) const
{
	switch(policy(town))
	{
		case GatePolicy::Open:
			return GateAccess::Allowed;
		case GatePolicy::AlliesOnly:
			return relation == PlayerRelations::ALLIES ? GateAccess::Allowed : GateAccess::Denied;
		case GatePolicy::Closed:
			return GateAccess::Denied;
		case GatePolicy::Invitation:
			if(const auto * invitation = find(hero, town, day))
				return invitation->approved ? GateAccess::Allowed : GateAccess::Pending;
			return GateAccess::Request;
	}
	throw std::runtime_error("Unknown town gate policy");
}

std::string policyTextID(GatePolicy policy)
{
	switch(policy)
	{
		case GatePolicy::Open: return "vcmi.townGate.policy.open";
		case GatePolicy::Invitation: return "vcmi.townGate.policy.invitation";
		case GatePolicy::AlliesOnly: return "vcmi.townGate.policy.allies";
		case GatePolicy::Closed: return "vcmi.townGate.policy.closed";
	}
	throw std::runtime_error("Unknown town gate policy");
}

const JsonNode & configuration(const CMap & map)
{
	return map.getScriptVariables().get(scope, key);
}

bool enabled(const CMap & map)
{
	return configuration(map).isStruct();
}

bool independent(const CMap & map, PlayerColor player)
{
	if(!enabled(map) || !player.isValidPlayer())
		return false;
	for(const auto & color : configuration(map)["independentPlayers"].Vector())
		if(color.String() == player.toString())
			return true;
	return false;
}

void configure(CMap & map, const JsonNode & config)
{
	if(config.isNull())
		return;
	if(!config.isStruct())
		throw std::runtime_error("townDiplomacy must be an object");
	const auto & players = config["independentPlayers"];
	if(!players.isNull() && !players.isVector())
		throw std::runtime_error("townDiplomacy.independentPlayers must be an array");
	for(const auto & color : players.Vector())
		if(!color.isString() || !PlayerColor(PlayerColor::decode(color.String())).isValidPlayer())
			throw std::runtime_error("Invalid player in townDiplomacy.independentPlayers");
	map.getScriptVariables().set(scope, key, config);
}

const CGTownInstance * playerTownAt(const CMap & map, const int3 & position)
{
	if(!map.isInTheMap(position))
		return nullptr;
	for(const auto & id : map.getTile(position).visitableObjects)
		if(const auto * town = dynamic_cast<const CGTownInstance *>(map.getObject(id)); town && town->getOwner().isValidPlayer() && town->visitablePos() == position)
			return town;
	return nullptr;
}
}
