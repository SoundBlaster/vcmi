/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include "../../lib/networkPacks/SharedWorldOrder.h"
#include "../../lib/ResourceSet.h"
#include "../../lib/serializer/GameConnectionID.h"
#include "../activities/ActivityProcessor.h"

class CGameHandler;
class CGObjectInstance;
class CGHeroInstance;
struct LobbyState;
struct InfoWindow;

/// A legacy player color carries the flag and shared sight.
class SharedWorldPilot
{
public:
	using Clock = std::chrono::steady_clock;

	static void bindPlayers(LobbyState & lobby);
	SharedWorldPilot(CGameHandler & game, const LobbyState & lobby, std::chrono::seconds interval);
	void start(Clock::time_point now);
	void advance(Clock::time_point now);
	bool handle(GameConnectionID connection, const CPackForServer & pack);
	void disconnect(GameConnectionID connection, Clock::time_point now = Clock::now());
	void reconnect(GameConnectionID connection);
	void restore(const std::string & directory);
	bool beginOffer(const CGObjectInstance & object, const CGHeroInstance & hero);
	const ResourceSet & visitorResources(PlayerColor player) const;
	bool creditVisitor(PlayerColor player, const ResourceSet & resources);
	bool notifyVisitor(InfoWindow & message);
	bool routeVisitPack(CPackForClient & pack);

private:
	struct Receipt
	{
		SharedWorldOrder::Action action;
		int3 origin;
		int3 destination;
		bool accepted;
	};

	struct Transfer
	{
		bool heroFirst;
		SlotID first;
		SlotID second;
		bool operator==(const Transfer &) const = default;
	};

	struct TownOrder
	{
		int action;
		ObjectInstanceID town;
		int subject;
		int amount = 0;
		int level = -1;
		std::optional<Transfer> transfer = std::nullopt;
		bool operator==(const TownOrder &) const = default;
	};

	struct Account
	{
		int number = 0;
		GameConnectionID connection = GameConnectionID::INVALID;
		ActivityProcessor::Participant activities;
		std::shared_ptr<CPackForClient> prompt;
		PlayerColor banner;
		ObjectInstanceID hero;
		ResourceSet resources;
		ResourceSet townIncome;
		std::optional<ObjectInstanceID> restTown;
		std::string visit;
		bool unavailable = false;
		int busyOwner = 0;
		bool expired = false;
		std::optional<Clock::time_point> deadline;
		bool bought = false;
		bool blocked = false;
		bool online = true;
		std::map<uint32_t, Receipt> receipts;
		std::map<uint32_t, TownOrder> townReceipts;
	};

	CGameHandler & game;
	std::map<int, Account> accounts;
	std::map<GameConnectionID, int> participants;
	ObjectInstanceID mine;
	int mineOwner = 0;
	std::chrono::seconds interval;
	Clock::time_point next;
	Clock::time_point current;
	int secondsLeft = 0;
	bool started = false;
	std::ofstream journal;
	Account * visitor = nullptr;

	void updateTownIncome();
	void dawn();
	void reserveOffline(Account & account, Clock::time_point now);
	void expireVisit(Account & account);
	void clearWaiters(const Account & owner);
	void recordReservation(const Account & account, int action, int64_t value);
	void publish(GameConnectionID recipient = GameConnectionID::INVALID) const;
	void wallet(const Account & account) const;
	bool manageTown(Account & account, const TownOrder & order);
	bool execute(Account & account, const SharedWorldOrder & order);
	bool answer(Account & account, QuestionID question, int32_t choice);
	template<typename F> auto duringVisit(Account & account, F action);
};
