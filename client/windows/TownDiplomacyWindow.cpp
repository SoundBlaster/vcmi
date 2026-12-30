/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "StdInc.h"
#include "TownDiplomacyWindow.h"

#include "GUIClasses.h"
#include "InfoWindows.h"
#include "../CPlayerInterface.h"
#include "../GameEngine.h"
#include "../GameInstance.h"
#include "../PlayerLocalState.h"
#include "../gui/Shortcut.h"
#include "../gui/WindowHandler.h"
#include "../mapView/mapHandler.h"
#include "../render/Colors.h"
#include "../widgets/Buttons.h"
#include "../../lib/callback/CCallback.h"
#include "../../lib/mapping/CMap.h"
#include "../../lib/mapping/TownDiplomacy.h"
#include "../../lib/mapObjects/CGHeroInstance.h"
#include "../../lib/mapObjects/CGTownInstance.h"
#include "../../lib/networkPacks/PacksForServer.h"

namespace
{
using namespace TownDiplomacy;

std::string tr(const std::string & key)
{
	return GAME->translator().translate(key);
}

std::string counted(const std::string & key, size_t count)
{
	return tr(key) + " (" + std::to_string(count) + ")";
}

void showList(const std::vector<std::string> & entries, const std::string & title, const std::string & subtitle,
	const std::function<void(int)> & selected, size_t initial = 0, const std::function<void()> & back = {})
{
	if(entries.empty())
	{
		CInfoWindow::showInfoDialog(subtitle, {}, GAME->interface()->playerID);
		return;
	}
	auto window = std::make_shared<CObjectListWindow>(entries, nullptr, title, subtitle, selected, initial);
	window->onExit = back;
	ENGINE->windows().pushWindow(window);
}

std::vector<Invitation> playerInvitations(bool incoming)
{
	const auto & map = *GAME->map().getMap();
	const auto player = GAME->interface()->playerID;
	const auto day = GAME->interface()->cb->getCalendar().getCurrentDay();
	const GateState state(map);
	std::vector<Invitation> entries;
	for(const auto & invitation : state.invitations)
		if((incoming ? invitation.host : invitation.visitor) == player && invitation.isCurrent(map, day))
			entries.push_back(invitation);
	return entries;
}

void showPolicy(ObjectInstanceID townID)
{
	const auto & map = *GAME->map().getMap();
	const auto * town = dynamic_cast<const CGTownInstance *>(map.getObject(townID));
	if(!town || town->getOwner() != GAME->interface()->playerID)
		return;

	const GateState state(map);
	const std::array policies = {GatePolicy::Open, GatePolicy::Invitation, GatePolicy::AlliesOnly, GatePolicy::Closed};
	std::vector<std::string> labels;
	for(auto policy : policies)
		labels.push_back(tr(policyTextID(policy)));

	showList(labels, tr("vcmi.townGate.policyTitle"), tr(town->getNameTextID()), [townID, policies](int index)
	{
		TownGateAction action;
		action.command = GateCommand::SetPolicy;
		action.town = townID;
		action.policy = policies.at(index);
		GAME->interface()->cb->townGateAction(action);
	}, static_cast<size_t>(state.policy(*town)), showTownDiplomacy);
}

void showTowns()
{
	const auto & map = *GAME->map().getMap();
	const GateState state(map);
	std::vector<ObjectInstanceID> towns;
	std::vector<std::string> entries;

	for(const auto * town : GAME->interface()->localState->getOwnedTowns())
	{
		towns.push_back(town->id);
		entries.push_back(tr(town->getNameTextID()) + " — " + tr(policyTextID(state.policy(*town))));
	}

	showList(entries, tr("vcmi.townGate.myTowns"), tr(entries.empty() ? "vcmi.townGate.noTowns" : "vcmi.townGate.chooseTown"),
		[towns](int index){ showPolicy(towns.at(index)); }, 0, showTownDiplomacy);
}

void showInvitation(int32_t id, bool incoming)
{
	const auto entries = playerInvitations(incoming);
	const auto found = std::find_if(entries.begin(), entries.end(), [id](const Invitation & invitation){ return invitation.id == id; });
	if(found == entries.end())
	{
		CInfoWindow::showInfoDialog(tr("vcmi.townGate.invitationGone"), {}, GAME->interface()->playerID);
		return;
	}

	const auto invitation = *found;
	const auto & map = *GAME->map().getMap();
	const auto * town = dynamic_cast<const CGTownInstance *>(map.getObject(invitation.town));
	const auto * hero = dynamic_cast<const CGHeroInstance *>(map.getObject(invitation.hero));
	assert(town && hero);
	MetaString text;
	text.appendTextID("vcmi.townGate.invitationDetails");
	text.replaceTextID(hero->getNameTextID());
	if(independent(map, invitation.visitor))
		text.replaceTextID("vcmi.townGate.independentStatus");
	else
		text.replaceName(invitation.visitor);
	text.replaceTextID(town->getNameTextID());
	text.replaceTextID(invitation.approved ? "vcmi.townGate.statusApproved" : "vcmi.townGate.statusPending");
	text.replaceNumber(invitation.expiresOnDay);

	CInfoWindow::TButtonsInfo buttons;
	std::vector<std::string> labels;
	auto addAction = [&](GateCommand command, const std::string & label)
	{
		buttons.emplace_back(AnimationPath::builtin("settingsWindow/button80"), [invitation, command]()
		{
			TownGateAction action;
			action.command = command;
			action.town = invitation.town;
			action.invitationID = invitation.id;
			GAME->interface()->cb->townGateAction(action);
		});
		labels.push_back(tr(label));
	};

	if(incoming)
	{
		if(!invitation.approved)
			addAction(GateCommand::Accept, "vcmi.townGate.accept");
		addAction(GateCommand::Decline, invitation.approved ? "vcmi.townGate.revoke" : "vcmi.townGate.decline");
	}
	else
		addAction(GateCommand::Cancel, "vcmi.townGate.cancelRequest");

	buttons.emplace_back(AnimationPath::builtin("settingsWindow/button80"), nullptr);
	labels.push_back(tr("vcmi.townGate.close"));
	auto window = std::make_shared<CInfoWindow>(text.toString(&GAME->translator()), GAME->interface()->playerID, CInfoWindow::TCompsInfo{}, buttons);
	for(size_t i = 0; i < buttons.size(); ++i)
	{
		window->buttons.at(i)->setTextOverlay(labels.at(i), FONT_SMALL, Colors::YELLOW);
		window->buttons.at(i)->assignedKey = EShortcut::NONE;
	}
	window->buttons.back()->assignedKey = EShortcut::GLOBAL_CANCEL;
	if(incoming && !invitation.approved)
		window->buttons.front()->assignedKey = EShortcut::GLOBAL_ACCEPT;
	ENGINE->windows().pushWindow(window);
}

void showInvitations(bool incoming)
{
	const auto invitations = playerInvitations(incoming);
	const auto & map = *GAME->map().getMap();
	std::vector<std::string> entries;
	for(const auto & invitation : invitations)
	{
		const auto * hero = dynamic_cast<const CGHeroInstance *>(map.getObject(invitation.hero));
		const auto * town = dynamic_cast<const CGTownInstance *>(map.getObject(invitation.town));
		assert(hero && town);
		entries.push_back(tr(hero->getNameTextID()) + " → " + tr(town->getNameTextID())
			+ " (" + tr(invitation.approved ? "vcmi.townGate.statusApproved" : "vcmi.townGate.statusPending") + ")");
	}

	showList(entries, tr(incoming ? "vcmi.townGate.incoming" : "vcmi.townGate.outgoing"),
		tr(entries.empty() ? "vcmi.townGate.noInvitations" : "vcmi.townGate.chooseInvitation"),
		[invitations, incoming](int index){ showInvitation(invitations.at(index).id, incoming); }, 0, showTownDiplomacy);
}
}

void showTownDiplomacy()
{
	if(!GAME->interface() || !TownDiplomacy::enabled(*GAME->map().getMap()))
		return;
	const auto incoming = playerInvitations(true);
	const auto outgoing = playerInvitations(false);
	const std::vector<std::string> entries = {
		counted("vcmi.townGate.myTowns", GAME->interface()->localState->getOwnedTowns().size()),
		counted("vcmi.townGate.incoming", incoming.size()),
		counted("vcmi.townGate.outgoing", outgoing.size())
	};
	showList(entries, tr("vcmi.townGate.diplomacyTitle"), tr("vcmi.townGate.diplomacyChoose"), [](int index)
	{
		if(index == 0)
			showTowns();
		else
			showInvitations(index == 1);
	}, incoming.empty() ? 0 : 1);
}
