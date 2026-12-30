/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "StdInc.h"
#include "TownGateActivity.h"

#include "ActivityProcessor.h"
#include "../CGameHandler.h"
#include "../TurnTimerHandler.h"
#include "../../lib/CPlayerState.h"
#include "../../lib/gameState/CGameState.h"
#include "../../lib/mapObjects/CGHeroInstance.h"
#include "../../lib/mapObjects/CGTownInstance.h"
#include "../../lib/mapping/CMap.h"
#include "../../lib/mapping/TownDiplomacy.h"
#include "../../lib/mapping/MapTopology.h"
#include "../../lib/networkPacks/PacksForClient.h"
#include "../../lib/networkPacks/PacksForServer.h"

namespace
{
using namespace TownDiplomacy;

void saveState(CGameHandler & handler, const GateState & state)
{
	handler.setScriptVariable(scope, gateStateKey, state.toJson());
}

void notice(CGameHandler & handler, PlayerColor player, const std::string & textID, const CGTownInstance * town = nullptr, const CGHeroInstance * hero = nullptr)
{
	InfoWindow message;
	message.type = EInfoWindowMode::NOTIFICATION;
	message.player = player;
	message.text.appendTextID(textID);
	if(hero)
		message.text.replaceTextID(hero->getNameTextID());
	if(town)
		message.text.replaceTextID(town->getNameTextID());
	handler.showInfoDialog(&message);
}

bool activePlayer(const CGameState & gs, PlayerColor color)
{
	const auto * player = color.isValidPlayer() ? gs.getPlayerState(color) : nullptr;
	return player && player->status == EPlayerStatus::INGAME;
}

void closeMarket(CGameHandler & handler, ObjectInstanceID object)
{
	for(const auto & [player, state] : handler.gameState().players)
		if(player.isValidPlayer())
			if(auto * gate = handler.activities->findSoleActivity<TownGateActivity>(player); gate && gate->protects(object))
				gate->finish();
}
}

TownGateActivity::TownGateActivity(CGameHandler * owner, const CGHeroInstance & hero, const CGTownInstance & town)
	: TownGateActivity(owner, {hero.id, town.id, hero.getOwner(), town.getOwner(), hero.visitablePos()}, Stage::Choice)
{
}

TownGateActivity::TownGateActivity(CGameHandler * owner, Target target, Stage stage)
	: DialogActivity(owner, TYPE), target(target), stage(stage)
{
	addPlayer(target.visitor);
}

bool TownGateActivity::targetStillValid() const
{
	const auto & gs = gh->gameState();
	const auto * hero = gs.getHero(target.hero);
	const auto * town = gs.getTown(target.town);
	return hero && town && activePlayer(gs, target.visitor) && activePlayer(gs, target.host)
		&& gs.isPlayerMakingTurn(target.visitor)
		&& hero->getOwner() == target.visitor && town->getOwner() == target.host
		&& target.visitor != target.host
		&& !hero->inBoat() && !hero->isGarrisoned() && hero->visitablePos() == target.approach
		&& int3(0, 0, 0).areNeighbours(gs.getMap().getTopology().displacement(target.approach, town->visitablePos()));
}

bool TownGateActivity::canAttack() const
{
	return gh->gameState().getPlayerRelations(target.visitor, target.host) == PlayerRelations::ENEMIES;
}

bool TownGateActivity::acceptsAnswerFrom(PlayerColor player) const
{
	return player == target.visitor;
}

bool TownGateActivity::acceptsAnswer(int32_t value) const
{
	if(stage == Stage::Market)
		return value == 0;
	return value >= 0 && value <= (stage == Stage::Choice && canAttack() ? 2 : 1);
}

bool TownGateActivity::permitsTrade(const TradeOnMarketplace & pack) const
{
	if(stage != Stage::Market || isFinished() || pack.player != target.visitor || pack.heroId != target.hero
		|| pack.marketId != target.town || pack.mode != EMarketMode::RESOURCE_RESOURCE)
		return false;
	return targetStillValid() && gh->gameState().getTown(target.town)->allowsTrade(EMarketMode::RESOURCE_RESOURCE);
}

bool TownGateActivity::blocksPack(const CPackForServer * pack) const
{
	if(const auto * trade = dynamic_cast<const TradeOnMarketplace *>(pack); trade && permitsTrade(*trade))
		return false;
	return DialogActivity::blocksPack(pack);
}

bool TownGateActivity::protects(ObjectInstanceID object) const
{
	return stage == Stage::Market && !isFinished() && (object == target.hero || object == target.town);
}

bool TownGateActivity::isProtected(CGameHandler & handler, ObjectInstanceID object)
{
	for(const auto & [player, state] : handler.gameState().players)
		if(player.isValidPlayer())
			if(auto * gate = handler.activities->findSoleActivity<TownGateActivity>(player); gate && gate->protects(object))
				return true;
	return false;
}

void TownGateActivity::onAdded()
{
	const auto & gs = gh->gameState();
	const auto * hero = gs.getHero(target.hero);
	const auto * town = gs.getTown(target.town);
	assert(hero && town);
	deadline = std::chrono::steady_clock::now() + std::chrono::seconds(stage == Stage::Market ? 120 : 60);

	logGlobal->info("Town gate stage %d: hero=%d town=%d visitor=%s host=%s", static_cast<int>(stage), target.hero.getNum(), target.town.getNum(), target.visitor.toString(), target.host.toString());
	if(stage == Stage::Market)
	{
		previousTimer = gh->turnTimerHandler->isTimerEnabled(target.visitor);
		gh->turnTimerHandler->setTimerEnabled(target.visitor, false);
		notice(*gh, target.host, "vcmi.townGate.guestTrading");
		OpenWindow pack;
		pack.window = EOpenWindowMode::GUEST_MARKET_WINDOW;
		pack.object = town->id;
		pack.visitor = hero->id;
		pack.questionID = askQuestion();
		gh->sendAndApply(pack);
		return;
	}

	BlockingDialog dialog(true, stage == Stage::Choice);
	dialog.flags |= BlockingDialog::TOWN_GATE;
	dialog.player = target.visitor;
	if(stage == Stage::Choice)
	{
		const GateState state(gs.getMap());
		const auto access = state.access(*hero, *town, gs.getPlayerRelations(target.visitor, target.host), gs.day);
		dialog.text.appendTextID("vcmi.townGate.choicePolicy");
		dialog.text.replaceTextID(town->getNameTextID());
		dialog.text.replaceTextID(policyTextID(state.policy(*town)));
		const char * description = "vcmi.townGate.choiceRequest";
		switch(access)
		{
			case GateAccess::Allowed: description = "vcmi.townGate.choiceAllowed"; break;
			case GateAccess::Pending: description = "vcmi.townGate.choicePending"; break;
			case GateAccess::Denied: description = "vcmi.townGate.choiceDenied"; break;
			case GateAccess::Request: break;
		}
		dialog.text.replaceTextID(description);
		dialog.components.emplace_back(ComponentType::RESOURCE, GameResID(GameResID::GOLD));
		if(canAttack())
			dialog.components.emplace_back(ComponentType::PRIM_SKILL, PrimarySkill::ATTACK);
	}
	else
	{
		dialog.text.appendTextID("vcmi.townGate.confirmAttack");
		dialog.text.replaceTextID(town->getNameTextID());
	}
	dialog.questionID = askQuestion();
	gh->sendAndApply(dialog);
}

void TownGateActivity::notifyVisitor(const std::string & textID) const
{
	notice(*gh, target.visitor, textID);
}

void TownGateActivity::askNext(Stage next)
{
	owner->addActivity(ActivityPtr(new TownGateActivity(gh, target, next)));
}

void TownGateActivity::requestVisit()
{
	const auto & gs = gh->gameState();
	const auto & map = gs.getMap();
	const auto & hero = *gs.getHero(target.hero);
	const auto & town = *gs.getTown(target.town);
	if(map.isInTheMap(gs.guardingCreaturePosition(town.visitablePos())))
	{
		notifyVisitor("vcmi.townGate.visitGuarded");
		return;
	}
	if(isProtected(*gh, town.id))
	{
		notifyVisitor("vcmi.townGate.busy");
		return;
	}

	GateState state(map);
	switch(state.access(hero, town, gs.getPlayerRelations(target.visitor, target.host), gs.day))
	{
		case GateAccess::Allowed:
		{
			if(const auto * invitation = state.find(hero, town, gs.day); invitation && invitation->approved)
			{
				const auto id = invitation->id;
				std::erase_if(state.invitations, [id](const Invitation & entry){ return entry.id == id; });
				saveState(*gh, state);
			}
			if(town.allowsTrade(EMarketMode::RESOURCE_RESOURCE))
				askNext(Stage::Market);
			else
				notifyVisitor("vcmi.townGate.visitNoMarket");
			break;
		}
		case GateAccess::Denied:
			notifyVisitor("vcmi.townGate.policyDenied");
			break;
		case GateAccess::Pending:
			notifyVisitor("vcmi.townGate.requestPending");
			break;
		case GateAccess::Request:
		{
			if(!gs.getPlayerState(target.host)->human)
			{
				notifyVisitor("vcmi.townGate.ownerUnavailable");
				break;
			}
			if(state.lastInvitationID == std::numeric_limits<int32_t>::max())
				throw std::runtime_error("Town gate invitation ID limit reached");
			const int day = gs.day;
			std::erase_if(state.invitations, [&](const Invitation & entry){ return !entry.isCurrent(map, day); });
			state.invitations.push_back({++state.lastInvitationID, target.town, target.hero, target.host, target.visitor, day + invitationDays, false});
			saveState(*gh, state);
			notice(*gh, target.host, independent(map, target.visitor) ? "vcmi.townGate.newIndependentRequest" : "vcmi.townGate.newRequest", &town, &hero);
			notifyVisitor("vcmi.townGate.requestPending");
			break;
		}
	}
}

void TownGateActivity::onRemoval()
{
	if(stage == Stage::Market)
		gh->turnTimerHandler->setTimerEnabled(target.visitor, previousTimer);

	gh->sendQuestionResolved(getActiveQuestionID());
	logGlobal->info("Town gate stage %d resolved: hero=%d town=%d answer=%d", static_cast<int>(stage), target.hero.getNum(), target.town.getNum(), answer ? static_cast<int>(*answer) : -1);
	if(!answer)
	{
		if(stage == Stage::Market)
			notifyVisitor("vcmi.townGate.marketEnded");
		return;
	}
	if(stage == Stage::Market || *answer == 0)
		return;

	if(!targetStillValid())
	{
		notifyVisitor("vcmi.townGate.gateChanged");
		return;
	}
	if(stage == Stage::Choice && *answer == 1)
	{
		requestVisit();
		return;
	}
	if(!canAttack())
	{
		notifyVisitor("vcmi.townGate.gateChanged");
		return;
	}
	if(stage == Stage::Choice && *answer == 2)
	{
		askNext(Stage::ConfirmAttack);
		return;
	}
	if(stage == Stage::ConfirmAttack && *answer == 1)
	{
		const auto * hero = gh->gameState().getHero(target.hero);
		const auto * town = gh->gameState().getTown(target.town);
		gh->moveHeroInternal(target.hero, hero->convertFromVisitablePos(town->visitablePos()), EMovementMode::STANDARD, false, target.visitor, EPathfindingLayer::LAND, target.town);
	}
}

void TownGateActivity::expireIfDue()
{
	if(!isFinished() && (!targetStillValid() || std::chrono::steady_clock::now() >= deadline))
		finish();
}

bool TownGateActivity::handleAction(CGameHandler & handler, const TownGateAction & pack)
{
	const auto & gs = handler.gameState();
	const auto & map = gs.getMap();
	if(!enabled(map) || !activePlayer(gs, pack.player))
		return false;

	const auto * town = gs.getTown(pack.town);
	if(!town || !activePlayer(gs, town->getOwner()))
		return false;
	GateState state(map);

	if(pack.command == GateCommand::SetPolicy)
	{
		if(town->getOwner() != pack.player || pack.policy > GatePolicy::Closed)
			return false;
		if(state.policy(*town) == pack.policy)
			return true;

		state.policies.insert_or_assign(town->id, GateState::PolicySetting{pack.player, pack.policy});
		for(const auto & invitation : state.invitations)
			if(invitation.town == town->id && invitation.isCurrent(map, gs.day))
				notice(handler, invitation.visitor, "vcmi.townGate.policyChanged", town);
		std::erase_if(state.invitations, [&](const Invitation & invitation){ return invitation.town == town->id; });
		saveState(handler, state);
		closeMarket(handler, town->id);
		return true;
	}

	auto found = std::find_if(state.invitations.begin(), state.invitations.end(), [&](const Invitation & invitation)
	{
		return invitation.id == pack.invitationID && invitation.town == pack.town && invitation.isCurrent(map, gs.day);
	});
	if(found == state.invitations.end() || state.policy(*town) != GatePolicy::Invitation || !activePlayer(gs, found->visitor))
		return false;

	switch(pack.command)
	{
		case GateCommand::Accept:
			if(found->host != pack.player || found->approved)
				return false;
			found->approved = true;
			found->expiresOnDay = gs.day + invitationDays;
			notice(handler, found->visitor, "vcmi.townGate.invitationAccepted", town);
			break;
		case GateCommand::Decline:
			if(found->host != pack.player)
				return false;
			notice(handler, found->visitor, found->approved ? "vcmi.townGate.invitationRevoked" : "vcmi.townGate.invitationDenied", town);
			state.invitations.erase(found);
			break;
		case GateCommand::Cancel:
			if(found->visitor != pack.player)
				return false;
			notice(handler, found->host, "vcmi.townGate.invitationCancelled", town, gs.getHero(found->hero));
			state.invitations.erase(found);
			break;
		default:
			return false;
	}
	saveState(handler, state);
	return true;
}

void TownGateActivity::expireInvitations(CGameHandler & handler)
{
	const auto & gs = handler.gameState();
	const auto & map = gs.getMap();
	if(!enabled(map))
		return;

	GateState state(map);
	const auto count = state.invitations.size();
	std::erase_if(state.invitations, [&](const Invitation & invitation)
	{
		if(invitation.isCurrent(map, gs.day) && activePlayer(gs, invitation.host) && activePlayer(gs, invitation.visitor))
			return false;
		if(auto * town = gs.getTown(invitation.town); town && activePlayer(gs, invitation.visitor))
			notice(handler, invitation.visitor, "vcmi.townGate.invitationExpired", town);
		return true;
	});
	if(state.invitations.size() != count)
		saveState(handler, state);
}

void TownGateActivity::invalidateObject(CGameHandler & handler, ObjectInstanceID object)
{
	const auto & gs = handler.gameState();
	if(!enabled(gs.getMap()))
		return;

	GateState state(gs.getMap());
	const auto count = state.invitations.size();
	const auto erasedPolicy = state.policies.erase(object);
	std::erase_if(state.invitations, [object](const Invitation & invitation)
	{
		return invitation.town == object || invitation.hero == object;
	});
	if(erasedPolicy || state.invitations.size() != count)
		saveState(handler, state);
	closeMarket(handler, object);
}
