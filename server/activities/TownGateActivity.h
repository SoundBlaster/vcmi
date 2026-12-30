/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include "Activity.h"
#include "../../lib/int3.h"

#include <chrono>

class CGTownInstance;
struct TradeOnMarketplace;
struct TownGateAction;

/// A visit or confirmed assault at the gate of a player-owned town.
class TownGateActivity final : public DialogActivity
{
public:
	static constexpr ActivityType TYPE = ActivityType::TownGate;
	enum class Stage { Choice, ConfirmAttack, Market };

	TownGateActivity(CGameHandler * owner, const CGHeroInstance & hero, const CGTownInstance & town);
	bool acceptsAnswerFrom(PlayerColor player) const override;
	bool acceptsAnswer(int32_t value) const override;
	bool blocksPack(const CPackForServer * pack) const override;
	void onAdded() override;
	void onRemoval() override;

	bool permitsTrade(const TradeOnMarketplace & pack) const;
	bool protects(ObjectInstanceID object) const;
	void expireIfDue();

	static bool handleAction(CGameHandler & handler, const TownGateAction & pack);
	static void expireInvitations(CGameHandler & handler);
	static void invalidateObject(CGameHandler & handler, ObjectInstanceID object);
	static bool isProtected(CGameHandler & handler, ObjectInstanceID object);

private:
	struct Target
	{
		ObjectInstanceID hero;
		ObjectInstanceID town;
		PlayerColor visitor;
		PlayerColor host;
		int3 approach;
	};

	TownGateActivity(CGameHandler * owner, Target target, Stage stage);
	Target target;
	Stage stage;
	std::chrono::steady_clock::time_point deadline;
	bool previousTimer = false;

	bool targetStillValid() const;
	bool canAttack() const;
	void askNext(Stage next);
	void requestVisit();
	void notifyVisitor(const std::string & textID) const;
};
