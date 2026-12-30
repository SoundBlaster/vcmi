/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "StdInc.h"

#include "mock/GameHandlerTestServer.h"
#include "mock/TinyH3MBuilder.h"
#include "mock/TinyMapGameTest.h"
#include "lib/StartInfo.h"
#include "lib/CCreatureHandler.h"
#include "lib/mapObjects/CGTownInstance.h"
#include "lib/mapping/CMap.h"
#include "lib/mapObjects/CGHeroInstance.h"
#include "lib/mapObjects/CGResource.h"
#include "lib/mapObjects/CRewardableObject.h"
#include "lib/mapObjects/MiscObjects.h"
#include "lib/networkPacks/SetScriptVariable.h"
#include "lib/networkPacks/PacksForServer.h"
#include "server/CGameHandler.h"
#include "server/processors/SharedWorldPilot.h"

namespace
{
class WorldServer : public GameHandlerTestServer
{
public:
	using GameHandlerTestServer::GameHandlerTestServer;
	std::map<GameConnectionID, int> balances;
	std::vector<GameConnectionID> notices;
	std::map<GameConnectionID, std::vector<QuestionID>> questions;
	std::map<GameConnectionID, std::vector<QuestionID>> levels;
	std::map<GameConnectionID, int> reservedSeconds;

	void sendPack(CPackForClient & pack, GameConnectionID connection) override
	{
		if(const auto * dialog = dynamic_cast<const BlockingDialog *>(&pack))
			questions[connection].push_back(dialog->questionID);
		if(const auto * update = dynamic_cast<const SetScriptVariable *>(&pack); update && update->name == SharedWorld::levelKey)
			levels[connection].emplace_back(update->value["question"].Integer());
		if(const auto * update = dynamic_cast<const SetScriptVariable *>(&pack); update && update->name == SharedWorld::statusKey)
			reservedSeconds[connection] = update->value["reservedSeconds"].Integer();
		if(const auto * wallet = dynamic_cast<const SetResources *>(&pack))
			balances[connection] = wallet->res[EGameResID::GOLD];
		if(const auto * message = dynamic_cast<const InfoWindow *>(&pack))
		{
			EXPECT_EQ(message->type, EInfoWindowMode::NOTIFICATION);
			notices.push_back(connection);
		}
	}
};

class SharedWorldTest : public TinyMapGameTest
{
protected:
	LobbyState lobby;
	std::vector<CGHeroInstance *> heroes;
	CGMine * mine = nullptr;
	std::unique_ptr<WorldServer> server;
	std::unique_ptr<CGameHandler> handler;
	SharedWorldPilot::Clock::time_point epoch{};
	const GameConnectionID first{101};
	const GameConnectionID fourth{104};
	const GameConnectionID ninth{109};

	void SetUp() override
	{
		TinyMapGameTest::SetUp();
		lobby.si = std::make_shared<StartInfo>();
		TinyH3M::TinyH3MBuilder builder(EMapFormat::SOD);
		builder.size(36, false);
		for(int i = 0; i < 3; ++i)
		{
			lobby.si->playerInfos.try_emplace(PlayerColor(i));
			builder.playerActive(PlayerColor(i));
		}
		for(int i = 0; i < 9; ++i)
		{
			lobby.playerNames[static_cast<PlayerConnectionID>(11 + i)].connection = static_cast<GameConnectionID>(101 + i);
			builder.hero(int3(4 + 3 * i, 8, 0), HeroTypeID(i), PlayerColor(i % 3)).heroGarrison({{CreatureID(0), 20}});
		}
		builder.mine(int3(15, 16, 0), GameResID::GOLD);
		builder.town(int3(16, 25, 0), FactionID::FORTRESS, PlayerColor::NEUTRAL);
		startWithMap(std::move(builder));
		heroes = map()->getObjects<CGHeroInstance>();
		ASSERT_EQ(heroes.size(), 9);
		mine = findFirst<CGMine>();
		ASSERT_NE(mine, nullptr);
		map()->instanceNames["worldmine_1"] = map()->objects.at(mine->id.getNum());
		for(size_t i = 0; i < heroes.size(); ++i)
			map()->instanceNames["world_" + std::to_string(i + 1)] = map()->objects.at(heroes.at(i)->id.getNum());

		SharedWorldPilot::bindPlayers(lobby);
		server = std::make_unique<WorldServer>(gameState());
		handler = std::make_unique<CGameHandler>(*server, gameState());
		handler->sharedWorld = std::make_unique<SharedWorldPilot>(*handler, lobby, std::chrono::seconds(10));
		handler->sharedWorld->start(epoch);
	}

	void TearDown() override
	{
		handler.reset();
		server.reset();
		TinyMapGameTest::TearDown();
	}

	CRewardableObject & chest(const int3 & tile)
	{
		auto object = handler->createNewObject(tile, Obj::TREASURE_CHEST, 0);
		handler->newObject(object, PlayerColor::NEUTRAL);
		auto & result = dynamic_cast<CRewardableObject &>(*object);
		auto & config = result.configuration;
		config.selectMode = Rewardable::SELECT_PLAYER;
		config.canRefuse = false;
		config.info.clear();
		auto & gold = config.info.emplace_back();
		gold.visitType = Rewardable::EEventType::EVENT_FIRST_VISIT;
		gold.reward.resources[EGameResID::GOLD] = 1000;
		gold.reward.removeObject = true;
		auto & experience = config.info.emplace_back();
		experience.visitType = Rewardable::EEventType::EVENT_FIRST_VISIT;
		experience.reward.heroExperience = 1500;
		experience.reward.removeObject = true;
		return result;
	}

	QuestionAnswer reply(QuestionID question, int choice)
	{
		QuestionAnswer result(question, choice);
		result.player = heroes.at(0)->getOwner();
		return result;
	}

	CGTownInstance & fortress(TQuantity guards)
	{
		auto & town = *findFirst<CGTownInstance>();
		town.clearSlots();
		town.addToSlot(SlotID(0), CreatureID(0), guards);
		return town;
	}

	void approach(const CGHeroInstance & hero, const int3 & pos)
	{
		ChangeObjPos reposition;
		reposition.objid = hero.id;
		reposition.nPos = hero.convertFromVisitablePos(pos);
		gameState()->apply(reposition);
	}

	void approachPassage(const CGHeroInstance & hero, const int3 & start)
	{
		ChangeObjPos reposition;
		reposition.objid = hero.id;
		reposition.nPos = start;
		gameState()->apply(reposition);
		FoWChange sight;
		sight.player = hero.getOwner();
		sight.mode = ETileVisibility::REVEALED;
		for(const auto & delta : {int3(1, 0, 0), int3(-1, 0, 0), int3(0, 1, 0), int3(0, -1, 0)})
			if(map()->isInTheMap(start + delta))
				sight.tiles.insert(start + delta);
		sight.tiles.insert(start);
		gameState()->apply(sight);
		ASSERT_EQ(hero.visitablePos(), start);
		ASSERT_GE(hero.movementPointsRemaining(), 100);
	}

	SharedWorldOrder order(int number, const int3 & tile)
	{
		const auto * hero = heroes.at(number - 1);
		SharedWorldOrder result;
		result.player = hero->getOwner();
		result.hero = hero->id;
		result.requestID = 1;
		result.day = gameState()->day;
		result.origin = hero->visitablePos();
		result.destination = tile;
		return result;
	}
};
}

TEST_F(SharedWorldTest, toroidalStepsCrossEdgesAndCornerAtNormalRoadCost)
{
	map()->setToroidalAndRebuild(true);
	auto & world = *handler->sharedWorld;
	const auto * hero = heroes.front();
	const int3 origin(0, 0, 0);
	approachPassage(*hero, origin);
	unsigned request = 0;
	for(const auto & invalid : {int3(-1, 0, 0), int3(34, 0, 0), int3(35, 0, 1)})
	{
		auto step = order(1, invalid);
		step.requestID = ++request;
		EXPECT_FALSE(world.handle(first, step));
	}
	for(const auto & tile : {origin, int3(35, 0, 0), int3(0, 35, 0), int3(35, 35, 0)})
		map()->getTile(tile).roadType = RoadId::COBBLESTONE_ROAD;
	for(const auto & tile : {int3(35, 0, 0), origin, int3(0, 35, 0), origin, int3(35, 35, 0), origin})
	{
		auto step = order(1, tile);
		step.requestID = ++request;
		const bool diagonal = step.origin.x != tile.x && step.origin.y != tile.y;
		const auto before = hero->movementPointsRemaining();
		ASSERT_TRUE(world.handle(first, step));
		EXPECT_EQ(hero->visitablePos(), tile);
		EXPECT_TRUE(gameState()->isVisibleFor(tile, hero->getOwner()));
		EXPECT_EQ(before - hero->movementPointsRemaining(), diagonal ? 70 : 50);
	}
}

TEST_F(SharedWorldTest, tradingPassagesChargeOneStepAndSupportRoundTrips)
{
	auto & world = *handler->sharedWorld;
	JsonNode lanes;
	lanes["ew"].Integer() = 10;
	lanes["ns"].Integer() = 20;
	map()->getScriptVariables().set(SharedWorld::scope, SharedWorld::passagesKey, lanes);
	const auto * hero = heroes.front();
	unsigned request = 0;
	for(const auto & gate : {int3(0, 10, 0), int3(35, 10, 0), int3(20, 0, 0), int3(20, 35, 0)})
	{
		const bool horizontal = gate.y == 10;
		const int3 opposite = horizontal ? int3(map()->width - 1 - gate.x, gate.y, 0) : int3(gate.x, map()->height - 1 - gate.y, 0);
		const int3 inward(horizontal ? (gate.x == 0 ? 1 : -1) : 0, horizontal ? 0 : (gate.y == 0 ? 1 : -1), 0);
		for(const auto & tile : {gate, opposite, gate + inward, opposite - inward})
			map()->getTile(tile).roadType = RoadId::COBBLESTONE_ROAD;
		approachPassage(*hero, gate + inward);
		ASSERT_TRUE(gameState()->isVisibleFor(gate, hero->getOwner()));
		ASSERT_FALSE(map()->getTile(gate).blocked());
		ASSERT_FALSE(map()->getTile(opposite).blocked());
		auto step = order(1, gate);
		step.requestID = ++request;
		const auto before = hero->movementPointsRemaining();
		ASSERT_TRUE(world.handle(first, step));
		EXPECT_EQ(hero->visitablePos(), opposite);
		EXPECT_TRUE(gameState()->isVisibleFor(opposite, hero->getOwner()));
		const auto after = hero->movementPointsRemaining();
		EXPECT_LT(after, before);
		ASSERT_TRUE(world.handle(first, step));
		EXPECT_EQ(hero->movementPointsRemaining(), after);
		auto leave = order(1, opposite - inward);
		leave.requestID = ++request;
		ASSERT_TRUE(world.handle(first, leave));
		EXPECT_EQ(hero->visitablePos(), opposite - inward);
		EXPECT_EQ(before - after, after - hero->movementPointsRemaining());
	}
}

TEST_F(SharedWorldTest, tradingPassagesRequireOptInAndVacantRoadOnOtherSide)
{
	auto & world = *handler->sharedWorld;
	const int3 gate(0, 10, 0);
	const int3 start(1, 10, 0);
	const int3 landing(map()->width - 1, 10, 0);
	auto * hero = heroes.front();
	approachPassage(*hero, start);
	map()->getTile(gate).roadType = RoadId::DIRT_ROAD;
	map()->getTile(landing).roadType = RoadId::DIRT_ROAD;
	ASSERT_TRUE(world.handle(first, order(1, gate)));
	EXPECT_EQ(hero->visitablePos(), gate);
	approachPassage(*hero, start);
	JsonNode lanes;
	lanes["ew"].Integer() = 10;
	lanes["ns"].Integer() = 20;
	map()->getScriptVariables().set(SharedWorld::scope, SharedWorld::passagesKey, lanes);
	const auto remaining = hero->movementPointsRemaining();
	auto step = order(1, gate);
	step.requestID = 2;
	map()->getTile(landing).roadType = RoadId::NO_ROAD;
	EXPECT_FALSE(world.handle(first, step));
	map()->getTile(landing).roadType = RoadId::DIRT_ROAD;
	approachPassage(*heroes.at(3), landing);
	++step.requestID;
	EXPECT_FALSE(world.handle(first, step));
	EXPECT_EQ(hero->visitablePos(), start);
	EXPECT_EQ(hero->movementPointsRemaining(), remaining);
	auto remote = order(1, landing);
	remote.requestID = 4;
	EXPECT_FALSE(world.handle(first, remote));
}

TEST_F(SharedWorldTest, identitiesShareBannersButCannotSpendOrMoveForOneAnother)
{
	auto & world = *handler->sharedWorld;
	ASSERT_EQ(server->balances.size(), 9);
	ASSERT_EQ(heroes.at(0)->getOwner(), heroes.at(3)->getOwner());
	ASSERT_EQ(lobby.si->playerInfos.at(PlayerColor(0)).connectedPlayerIDs.size(), 3);
	auto buy = order(1, heroes.at(0)->visitablePos());
	buy.action = SharedWorldOrder::Action::BuyMarch;
	EXPECT_FALSE(world.handle(fourth, buy));
	EXPECT_TRUE(world.handle(first, buy));
	EXPECT_TRUE(world.handle(first, buy));
	++buy.requestID;
	EXPECT_FALSE(world.handle(first, buy));
	EXPECT_EQ(server->balances.at(first), 19500);
	EXPECT_EQ(server->balances.at(fourth), 20000);
	EXPECT_EQ(heroes.at(0)->movementPointsRemaining(), 1800);
	EXPECT_EQ(heroes.at(3)->movementPointsRemaining(), 1500);

	auto step = order(4, heroes.at(3)->visitablePos() + int3(0, 1, 0));
	EXPECT_FALSE(world.handle(first, step));
	EXPECT_FALSE(world.handle(first, MoveHero()));
	ASSERT_TRUE(world.handle(fourth, step));
	const int remaining = heroes.at(3)->movementPointsRemaining();
	EXPECT_LT(remaining, 1500);
	EXPECT_TRUE(world.handle(fourth, step));
	step.destination = step.origin;
	EXPECT_FALSE(world.handle(fourth, step));
	EXPECT_EQ(heroes.at(3)->movementPointsRemaining(), remaining);
}

TEST_F(SharedWorldTest, nineTownlessHeroesKeepTheirDayWhenOneDisconnects)
{
	auto & world = *handler->sharedWorld;
	auto stale = order(4, heroes.at(3)->visitablePos());
	stale.action = SharedWorldOrder::Action::BuyMarch;
	const auto day = gameState()->day;
	world.disconnect(first);
	world.advance(epoch + std::chrono::seconds(79));
	EXPECT_EQ(gameState()->day, day + 7);
	world.advance(epoch + std::chrono::seconds(80));
	world.advance(epoch + std::chrono::seconds(80));
	EXPECT_EQ(gameState()->day, day + 8);
	EXPECT_FALSE(world.handle(fourth, stale));
	EXPECT_FALSE(world.handle(first, order(1, heroes.at(0)->visitablePos() + int3(0, 1, 0))));
	EXPECT_TRUE(world.handle(fourth, order(4, heroes.at(3)->visitablePos() + int3(0, 1, 0))));
	EXPECT_EQ(map()->getHeroesOnMap().size(), 9);
	EXPECT_EQ(server->balances.at(fourth), 20000);
}

TEST_F(SharedWorldTest, firstValidArrivalOwnsMineEvenAfterLeavingAndEarnsOncePerDawn)
{
	auto & world = *handler->sharedWorld;
	const auto target = mine->visitablePos();
	for(int i : {0, 8})
	{
		ChangeObjPos reposition;
		reposition.objid = heroes.at(i)->id;
		reposition.nPos = target + int3(i ? 1 : -1, 1, 0);
		gameState()->apply(reposition);
	}
	auto late = order(1, target);
	auto winner = order(9, target);
	ASSERT_TRUE(world.handle(ninth, winner));
	EXPECT_FALSE(world.handle(first, late));
	EXPECT_EQ(heroes.at(0)->visitablePos(), late.origin);
	EXPECT_EQ(heroes.at(0)->movementPointsRemaining(), 1500);
	EXPECT_EQ(mine->getOwner(), heroes.at(8)->getOwner());
	auto leave = order(9, winner.origin);
	leave.requestID = 2;
	ASSERT_TRUE(world.handle(ninth, leave));
	++late.requestID;
	EXPECT_FALSE(world.handle(first, late));
	EXPECT_EQ(server->balances.at(ninth), 20000);
	world.advance(epoch + std::chrono::seconds(10));
	world.advance(epoch + std::chrono::seconds(10));
	for(const auto & [id, gold] : server->balances)
		EXPECT_EQ(gold, id == ninth ? 21000 : 20000);
	EXPECT_EQ(heroes.at(8)->movementPointsRemaining(), 1500);
}

TEST_F(SharedWorldTest, returningDuringSameDayKeepsHeroWalletAndPurchase)
{
	auto & world = *handler->sharedWorld;
	const auto origin = heroes.at(0)->visitablePos();
	auto buy = order(1, origin);
	buy.action = SharedWorldOrder::Action::BuyMarch;
	ASSERT_TRUE(world.handle(first, buy));
	world.disconnect(first);
	EXPECT_FALSE(world.handle(first, order(1, origin + int3(0, 1, 0))));
	world.reconnect(first);
	EXPECT_THROW(world.reconnect(first), std::logic_error);
	EXPECT_EQ(server->balances.at(first), 19500);
	EXPECT_EQ(heroes.at(0)->movementPointsRemaining(), 1800);

	auto step = order(1, origin + int3(0, 1, 0));
	ASSERT_EQ(step.requestID, buy.requestID);
	ASSERT_TRUE(world.handle(first, step));
	EXPECT_EQ(heroes.at(0)->visitablePos(), step.destination);
	auto secondBuy = order(1, step.destination);
	secondBuy.action = SharedWorldOrder::Action::BuyMarch;
	secondBuy.requestID = 2;
	EXPECT_FALSE(world.handle(first, secondBuy));
	EXPECT_EQ(server->balances.at(first), 19500);
	EXPECT_EQ(server->balances.at(fourth), 20000);
}

TEST_F(SharedWorldTest, emptyWorldPaysMineOwnerOncePerDawn)
{
	auto & world = *handler->sharedWorld;
	ChangeObjPos reposition;
	reposition.objid = heroes.at(8)->id;
	reposition.nPos = mine->visitablePos() + int3(1, 1, 0);
	gameState()->apply(reposition);
	ASSERT_TRUE(world.handle(ninth, order(9, mine->visitablePos())));
	const auto day = gameState()->day;
	for(int player = 1; player <= SharedWorld::playerCount; ++player)
		world.disconnect(static_cast<GameConnectionID>(100 + player));
	world.advance(epoch + std::chrono::seconds(32));
	ASSERT_EQ(gameState()->day, day + 3);
	EXPECT_EQ(server->balances.at(ninth), 20000);
	world.reconnect(ninth);
	EXPECT_EQ(server->balances.at(ninth), 23000);
	EXPECT_EQ(heroes.at(8)->visitablePos(), mine->visitablePos());
	EXPECT_EQ(heroes.at(8)->movementPointsRemaining(), 1500);
	world.disconnect(ninth);
	world.reconnect(ninth);
	EXPECT_EQ(server->balances.at(ninth), 23000);
	world.reconnect(first);
	EXPECT_EQ(server->balances.at(first), 20000);
}

TEST_F(SharedWorldTest, idolGrantsOneHeroBonusAndOnlyNotifiesTheVisitor)
{
	auto & world = *handler->sharedWorld;
	auto * hero = heroes.at(0);
	const auto origin = hero->visitablePos();
	const auto target = origin + int3(0, -1, 0);
	handler->newObject(handler->createNewObject(target, Obj::IDOL_OF_FORTUNE, 0), PlayerColor::NEUTRAL);
	const auto luck = hero->luckVal();
	const auto otherLuck = heroes.at(3)->luckVal();
	auto step = order(1, target);
	ASSERT_TRUE(world.handle(first, step));
	EXPECT_EQ(hero->visitablePos(), target);
	EXPECT_EQ(hero->luckVal(), luck + 1);
	EXPECT_EQ(heroes.at(3)->luckVal(), otherLuck);
	EXPECT_EQ(server->notices, std::vector<GameConnectionID>{first});
	ASSERT_TRUE(world.handle(first, step));
	EXPECT_EQ(server->notices.size(), 1);
	auto back = order(1, origin);
	back.requestID = 2;
	ASSERT_TRUE(world.handle(first, back));
	world.disconnect(first);
	world.reconnect(first);
	ASSERT_TRUE(world.handle(first, step));
	EXPECT_EQ(hero->luckVal(), luck + 1);
	EXPECT_EQ(server->notices.size(), 2);
}

TEST_F(SharedWorldTest, idolUsesWeekdayAndSundayRewards)
{
	auto & world = *handler->sharedWorld;
	for(int number : {1, 4})
	{
		auto * hero = heroes.at(number - 1);
		const auto target = hero->visitablePos() + int3(0, -1, 0);
		handler->newObject(handler->createNewObject(target, Obj::IDOL_OF_FORTUNE, 0), PlayerColor::NEUTRAL);
		const auto luck = hero->luckVal();
		const auto morale = hero->moraleVal();
		world.advance(epoch + std::chrono::seconds(number == 1 ? 10 : 60));
		ASSERT_TRUE(world.handle(static_cast<GameConnectionID>(100 + number), order(number, target)));
		EXPECT_EQ(hero->luckVal(), luck + (number == 4 ? 1 : 0));
		EXPECT_EQ(hero->moraleVal(), morale + 1);
	}
}

TEST_F(SharedWorldTest, unguardedPickupIsPersonalAndRemovedOnlyOnce)
{
	auto & world = *handler->sharedWorld;
	const auto origin = heroes.at(0)->visitablePos();
	const auto target = origin + int3(0, -1, 0);
	auto object = handler->createNewObject(target, Obj::RESOURCE, GameResID::GOLD);
	auto * gold = dynamic_cast<CGResource *>(object.get());
	ASSERT_NE(gold, nullptr);
	gold->setAmount(500);
	handler->newObject(object, PlayerColor::NEUTRAL);
	const auto pickup = order(1, target);
	ASSERT_TRUE(world.handle(first, pickup));
	EXPECT_EQ(heroes.at(0)->visitablePos(), origin);
	EXPECT_FALSE(map()->getTile(target).visitable());
	EXPECT_EQ(server->balances.at(first), 20500);
	EXPECT_EQ(server->balances.at(fourth), 20000);
	EXPECT_EQ(server->notices, std::vector<GameConnectionID>{first});
	ASSERT_TRUE(world.handle(first, pickup));
	world.disconnect(first);
	world.reconnect(first);
	EXPECT_EQ(server->balances.at(first), 20500);
	ASSERT_TRUE(world.handle(first, pickup));
	EXPECT_EQ(heroes.at(0)->visitablePos(), target);
	EXPECT_EQ(server->balances.at(first), 20500);
}

TEST_F(SharedWorldTest, twoHeroesUnderOneBannerResolveTheirOwnChestsAcrossDawn)
{
	auto & world = *handler->sharedWorld;
	const auto left = heroes.at(0)->visitablePos() + int3(0, -1, 0);
	const auto right = heroes.at(3)->visitablePos() + int3(0, -1, 0);
	const auto leftID = chest(left).id;
	const auto rightID = chest(right).id;
	ASSERT_TRUE(world.handle(first, order(1, left)));
	ASSERT_TRUE(world.handle(fourth, order(4, right)));
	ASSERT_EQ(server->questions.size(), 2);
	const auto a = server->questions.at(first).at(0);
	const auto b = server->questions.at(fourth).at(0);
	EXPECT_NE(a, b);
	EXPECT_TRUE(handler->isObjectBeingVisited(leftID));
	EXPECT_TRUE(handler->isObjectBeingVisited(rightID));
	EXPECT_FALSE(world.handle(fourth, reply(a, 1)));
	EXPECT_FALSE(world.handle(first, reply(a, 3)));
	EXPECT_FALSE(world.handle(first, reply(a, 0)));
	auto missing = reply(a, 1);
	missing.reply.reset();
	EXPECT_FALSE(world.handle(first, missing));
	auto wrongBanner = reply(a, 1);
	wrongBanner.player = heroes.at(1)->getOwner();
	EXPECT_FALSE(world.handle(first, wrongBanner));
	auto march = order(1, heroes.at(0)->visitablePos());
	march.action = SharedWorldOrder::Action::BuyMarch;
	march.requestID = 3;
	EXPECT_FALSE(world.handle(first, march));
	auto move = order(1, heroes.at(0)->visitablePos() + int3(0, 1, 0));
	move.requestID = 2;
	EXPECT_FALSE(world.handle(first, move));

	world.disconnect(first);
	EXPECT_FALSE(world.handle(first, reply(a, 1)));
	ASSERT_TRUE(world.handle(fourth, reply(b, 1)));
	EXPECT_FALSE(world.handle(fourth, reply(b, 1)));
	EXPECT_FALSE(handler->isObjectBeingVisited(rightID));
	EXPECT_FALSE(map()->getTile(right).visitable());
	EXPECT_EQ(server->balances.at(fourth), 21000);
	EXPECT_EQ(server->balances.at(first), 20000);
	world.advance(epoch + std::chrono::seconds(20));
	world.reconnect(first);
	EXPECT_EQ(server->questions.at(first), (std::vector<QuestionID>{a, a}));
	ASSERT_TRUE(world.handle(first, reply(a, 1)));
	EXPECT_FALSE(handler->isObjectBeingVisited(leftID));
	EXPECT_EQ(server->balances.at(first), 21000);
	EXPECT_TRUE(world.handle(first, order(1, left)));
	EXPECT_EQ(server->balances.at(first), 21000);
}

TEST_F(SharedWorldTest, reservedChestCostsTheOtherHeroNothing)
{
	auto & world = *handler->sharedWorld;
	const auto target = heroes.at(0)->visitablePos() + int3(0, -1, 0);
	chest(target);
	ChangeObjPos reposition;
	reposition.objid = heroes.at(3)->id;
	reposition.nPos = target + int3(1, 1, 0);
	gameState()->apply(reposition);
	ASSERT_TRUE(world.handle(first, order(1, target)));
	world.disconnect(first);
	EXPECT_FALSE(world.handle(fourth, order(4, target)));
	EXPECT_EQ(heroes.at(3)->movementPointsRemaining(), 1500);
	auto step = order(4, target + int3(1, 0, 0));
	step.requestID = 2;
	EXPECT_TRUE(world.handle(fourth, step));
}

TEST_F(SharedWorldTest, experienceChoiceResumesOnlyTheSkillPromptAndGrantsOneLevel)
{
	auto & world = *handler->sharedWorld;
	auto * hero = heroes.at(0);
	const auto target = hero->visitablePos() + int3(0, -1, 0);
	const auto initialLevel = hero->level;
	const auto id = chest(target).id;
	ASSERT_TRUE(world.handle(first, order(1, target)));
	const auto question = server->questions.at(first).at(0);
	ASSERT_TRUE(world.handle(first, reply(question, 2)));
	ASSERT_EQ(server->levels.size(), 1);
	const auto skill = server->levels.at(first).at(0);
	EXPECT_NE(question, skill);
	EXPECT_EQ(hero->level, initialLevel + 1);
	EXPECT_TRUE(handler->isObjectBeingVisited(id));
	EXPECT_FALSE(world.handle(first, reply(question, 1)));
	EXPECT_FALSE(world.handle(fourth, reply(skill, 0)));
	world.disconnect(first);
	world.reconnect(first);
	EXPECT_EQ(server->levels.at(first), (std::vector<QuestionID>{skill, skill}));
	EXPECT_EQ(server->questions.at(first).size(), 1);
	ASSERT_TRUE(world.handle(first, reply(skill, 0)));
	EXPECT_FALSE(world.handle(first, reply(skill, 0)));
	EXPECT_FALSE(handler->isObjectBeingVisited(id));
	EXPECT_FALSE(map()->getTile(target).visitable());
	EXPECT_EQ(server->balances.at(first), 20000);
	EXPECT_EQ(hero->level, initialLevel + 1);
}

TEST_F(SharedWorldTest, arenaUsesTheSameVisitAndOnlyImprovesTheSelectedSkillOnce)
{
	auto & world = *handler->sharedWorld;
	auto * hero = heroes.at(0);
	const auto origin = hero->visitablePos();
	const auto target = origin + int3(0, -1, 0);
	handler->newObject(handler->createNewObject(target, Obj::ARENA, 0), PlayerColor::NEUTRAL);
	const auto attack = hero->getPrimSkillLevel(PrimarySkill::ATTACK);
	const auto defense = hero->getPrimSkillLevel(PrimarySkill::DEFENSE);
	ASSERT_TRUE(world.handle(first, order(1, target)));
	ASSERT_EQ(server->questions.size(), 1);
	ASSERT_TRUE(world.handle(first, reply(server->questions.at(first).front(), 1)));
	EXPECT_EQ(hero->getPrimSkillLevel(PrimarySkill::ATTACK), attack + 2);
	EXPECT_EQ(hero->getPrimSkillLevel(PrimarySkill::DEFENSE), defense);
	if(hero->visitablePos() != origin)
	{
		auto back = order(1, origin);
		back.requestID = 2;
		ASSERT_TRUE(world.handle(first, back));
	}
	auto again = order(1, target);
	again.requestID = 3;
	ASSERT_TRUE(world.handle(first, again));
	EXPECT_EQ(server->questions.at(first).size(), 1);
	EXPECT_EQ(hero->getPrimSkillLevel(PrimarySkill::ATTACK), attack + 2);
}

TEST_F(SharedWorldTest, sharedPlayerLimitersCannotSpendThePersonalBalance)
{
	const auto origin = heroes.at(0)->visitablePos();
	const auto target = origin + int3(0, -1, 0);
	auto & object = chest(target);
	object.configuration.info.at(0).limiter.resources[EGameResID::GOLD] = 10;
	EXPECT_FALSE(handler->sharedWorld->handle(first, order(1, target)));
	EXPECT_EQ(heroes.at(0)->visitablePos(), origin);
	EXPECT_EQ(heroes.at(0)->movementPointsRemaining(), 1500);
	EXPECT_TRUE(server->questions.empty());
}

TEST_F(SharedWorldTest, unclaimedRewardExpiresWhileOfflineAndAnotherHeroCanClaimItOnce)
{
	using namespace std::chrono_literals;
	auto & world = *handler->sharedWorld;
	const auto target = heroes.at(0)->visitablePos() + int3(0, -1, 0);
	const auto id = chest(target).id;
	ChangeObjPos reposition;
	reposition.objid = heroes.at(3)->id;
	reposition.nPos = target + int3(1, 1, 0);
	gameState()->apply(reposition);
	ASSERT_TRUE(world.handle(first, order(1, target)));
	const auto old = server->questions.at(first).front();
	world.advance(epoch + 95s);
	ASSERT_TRUE(handler->isObjectBeingVisited(id));
	world.disconnect(first, epoch + 95s);
	world.advance(epoch + 100s);
	EXPECT_FALSE(world.handle(fourth, order(4, target)));
	EXPECT_EQ(server->reservedSeconds.at(fourth), 55);
	world.advance(epoch + 120s);
	world.disconnect(first, epoch + 120s);
	EXPECT_EQ(server->reservedSeconds.at(fourth), 35);
	world.advance(epoch + 155s - 1ms);
	EXPECT_TRUE(handler->isObjectBeingVisited(id));
	EXPECT_FALSE(world.handle(fourth, order(4, target)));
	world.advance(epoch + 155s);
	EXPECT_EQ(server->reservedSeconds.at(fourth), 0);
	EXPECT_FALSE(handler->isObjectBeingVisited(id));
	ASSERT_TRUE(map()->getTile(target).visitable());
	auto retry = order(4, target);
	retry.requestID = 2;
	ASSERT_TRUE(world.handle(fourth, retry));
	const auto fresh = server->questions.at(fourth).front();
	EXPECT_NE(old, fresh);
	world.reconnect(first);
	EXPECT_EQ(server->questions.at(first).size(), 1);
	EXPECT_FALSE(world.handle(first, reply(old, 1)));
	EXPECT_FALSE(world.handle(first, reply(fresh, 1)));
	ASSERT_TRUE(world.handle(fourth, reply(fresh, 1)));
	EXPECT_FALSE(world.handle(fourth, reply(fresh, 1)));
	EXPECT_EQ(server->balances.at(first), 20000);
	EXPECT_EQ(server->balances.at(fourth), 21000);
	EXPECT_FALSE(map()->getTile(target).visitable());
	EXPECT_TRUE(world.handle(first, order(1, target)));
}

TEST_F(SharedWorldTest, returningBeforeExpiryCancelsOnlyThisParticipantsDeadline)
{
	using namespace std::chrono_literals;
	auto & world = *handler->sharedWorld;
	const auto a = heroes.at(0)->visitablePos() + int3(0, -1, 0);
	const auto b = heroes.at(3)->visitablePos() + int3(0, -1, 0);
	const auto firstChest = chest(a).id;
	const auto fourthChest = chest(b).id;
	ASSERT_TRUE(world.handle(first, order(1, a)));
	ASSERT_TRUE(world.handle(fourth, order(4, b)));
	const auto question = server->questions.at(first).front();
	world.disconnect(first, epoch);
	world.disconnect(fourth, epoch);
	world.advance(epoch + 59999ms);
	world.reconnect(first);
	world.advance(epoch + 120s);
	ASSERT_TRUE(handler->isObjectBeingVisited(firstChest));
	EXPECT_FALSE(handler->isObjectBeingVisited(fourthChest));
	EXPECT_EQ(server->questions.at(first), (std::vector<QuestionID>{question, question}));
	EXPECT_TRUE(world.handle(first, reply(question, 1)));
	EXPECT_EQ(server->balances.at(first), 21000);
}

TEST_F(SharedWorldTest, offlineLevelUpFreesConsumedChestAndKeepsTheSkillChoice)
{
	using namespace std::chrono_literals;
	auto & world = *handler->sharedWorld;
	auto * hero = heroes.at(0);
	const auto target = hero->visitablePos() + int3(0, -1, 0);
	const auto id = chest(target).id;
	ASSERT_TRUE(world.handle(first, order(1, target)));
	ASSERT_TRUE(world.handle(first, reply(server->questions.at(first).front(), 2)));
	const auto skill = server->levels.at(first).front();
	const auto level = hero->level;
	const auto experience = hero->exp;
	world.disconnect(first, epoch);
	world.advance(epoch + 60s);
	EXPECT_FALSE(handler->isObjectBeingVisited(id));
	EXPECT_FALSE(map()->getTile(target).visitable());
	world.advance(epoch + 120s);
	world.reconnect(first);
	EXPECT_EQ(server->levels.at(first), (std::vector<QuestionID>{skill, skill}));
	world.disconnect(first, epoch + 120s);
	world.advance(epoch + 200s);
	world.reconnect(first);
	EXPECT_TRUE(world.handle(first, reply(skill, 0)));
	EXPECT_FALSE(world.handle(first, reply(skill, 0)));
	EXPECT_EQ(hero->level, level);
	EXPECT_EQ(hero->exp, experience);
	EXPECT_EQ(server->balances.at(first), 20000);
	EXPECT_TRUE(world.handle(first, order(1, target)));
}

TEST_F(SharedWorldTest, campKeepsOfferAcrossDawnAndChargesOnlyTheRecruiter)
{
	auto & world = *handler->sharedWorld;
	auto & hero = *heroes.at(0);
	const auto tile = hero.visitablePos() + int3(0, -1, 0);
	auto object = handler->createNewObject(tile, Obj::REFUGEE_CAMP, 0);
	handler->newObject(object, PlayerColor::NEUTRAL);
	const auto & camp = dynamic_cast<const CGDwelling &>(*object);
	world.advance(epoch + std::chrono::seconds(70));
	ASSERT_FALSE(camp.creatures.empty());
	const auto id = camp.creatures.front().second.at(0);
	const auto count = camp.creatures.front().first;
	ASSERT_GT(count, 0);
	const auto slot = hero.getSlotFor(id);
	const int before = hero.getStackCount(slot);
	const auto price = id.toCreature()->getFullRecruitCost()[EGameResID::GOLD];
	auto visit = order(1, tile);
	ASSERT_TRUE(world.handle(first, visit));
	ASSERT_EQ(server->questions[first].size(), 1);
	const auto question = server->questions[first].back();
	EXPECT_FALSE(world.handle(fourth, reply(question, 1)));
	ASSERT_TRUE(world.handle(first, reply(question, 0)));
	EXPECT_EQ(server->balances.at(first), 20000);
	EXPECT_EQ(camp.creatures.front().first, count);
	++visit.requestID;
	ASSERT_TRUE(world.handle(first, visit));
	ASSERT_EQ(server->questions[first].size(), 2);
	world.advance(epoch + std::chrono::seconds(140));
	const auto accept = reply(server->questions[first].back(), 1);
	ASSERT_TRUE(world.handle(first, accept));
	EXPECT_FALSE(world.handle(first, accept));
	EXPECT_EQ(hero.visitablePos(), visit.origin);
	EXPECT_EQ(server->balances.at(first), 20000 - price * count);
	EXPECT_EQ(server->balances.at(fourth), 20000);
	EXPECT_EQ(hero.getStackCount(slot), before + count);
	EXPECT_EQ(camp.creatures.front().first, 0);
	world.advance(epoch + std::chrono::seconds(210));
	EXPECT_GT(camp.creatures.front().first, 0);
}

TEST_F(SharedWorldTest, onlyConfirmedAssaultCanCaptureNeutralTown)
{
	auto & world = *handler->sharedWorld;
	auto & hero = *heroes.at(0);
	auto & town = fortress(4);
	const auto tile = town.visitablePos();
	approach(hero, tile + int3(0, 1, 0));
	auto visit = order(1, tile);
	ASSERT_TRUE(world.handle(first, visit));
	ASSERT_EQ(server->questions[first].size(), 1);
	const auto question = server->questions[first].back();
	EXPECT_FALSE(world.handle(fourth, reply(question, 1)));
	EXPECT_FALSE(world.handle(first, reply(question, 2)));
	ASSERT_TRUE(world.handle(first, reply(question, 0)));
	EXPECT_EQ(town.getOwner(), PlayerColor::NEUTRAL);
	EXPECT_EQ(town.getStackCount(SlotID(0)), 4);
	EXPECT_EQ(hero.getStackCount(SlotID(0)), 20);
	++visit.requestID;
	ASSERT_TRUE(world.handle(first, visit));
	ASSERT_EQ(server->questions[first].size(), 2);
	ASSERT_TRUE(world.handle(first, reply(server->questions[first].back(), 1)));
	EXPECT_EQ(town.getOwner(), hero.getOwner());
	EXPECT_EQ(town.stacksCount(), 0);
	EXPECT_EQ(hero.visitablePos(), visit.origin);
	EXPECT_EQ(hero.getStackCount(SlotID(0)), 18);
	++visit.requestID;
	EXPECT_FALSE(world.handle(first, visit));
}

TEST_F(SharedWorldTest, failedAssaultLeavesTownNeutralAndHeroAlive)
{
	auto & world = *handler->sharedWorld;
	auto & hero = *heroes.at(0);
	auto & town = fortress(100);
	const auto tile = town.visitablePos();
	approach(hero, tile + int3(0, 1, 0));
	ASSERT_TRUE(world.handle(first, order(1, tile)));
	ASSERT_EQ(server->questions[first].size(), 1);
	ASSERT_TRUE(world.handle(first, reply(server->questions[first].back(), 1)));
	EXPECT_EQ(hero.getStackCount(SlotID(0)), 10);
	EXPECT_EQ(hero.movementPointsRemaining(), 0);
	EXPECT_EQ(town.getOwner(), PlayerColor::NEUTRAL);
	EXPECT_EQ(town.getStackCount(SlotID(0)), 100);
}

TEST_F(SharedWorldTest, abandonedAssaultReleasesTownWithoutCombat)
{
	auto & world = *handler->sharedWorld;
	auto & town = fortress(4);
	const auto tile = town.visitablePos();
	approach(*heroes.at(0), tile + int3(0, 1, 0));
	approach(*heroes.at(3), tile + int3(1, 1, 0));
	ASSERT_TRUE(world.handle(first, order(1, tile)));
	const auto question = server->questions.at(first).at(0);
	world.disconnect(first, epoch);
	EXPECT_FALSE(world.handle(fourth, order(4, tile)));
	EXPECT_EQ(heroes.at(3)->movementPointsRemaining(), 1500);
	world.advance(epoch + std::chrono::seconds(61));
	world.reconnect(first);
	EXPECT_FALSE(world.handle(first, reply(question, 1)));
	EXPECT_EQ(heroes.at(0)->getStackCount(SlotID(0)), 20);
	EXPECT_EQ(town.getOwner(), PlayerColor::NEUTRAL);
	EXPECT_EQ(town.getStackCount(SlotID(0)), 4);
	EXPECT_FALSE(handler->isObjectBeingVisited(town.id));
	approach(*heroes.at(0), tile + int3(0, 2, 0));
	approach(*heroes.at(3), tile + int3(0, 1, 0));
	ASSERT_TRUE(world.handle(fourth, order(4, tile)));
	ASSERT_TRUE(world.handle(fourth, reply(server->questions.at(fourth).at(0), 1)));
	EXPECT_EQ(town.getOwner(), heroes.at(3)->getOwner());
}

TEST_F(SharedWorldTest, townConstructionAndOfflineIncomeArePersonal)
{
	auto & world = *handler->sharedWorld;
	auto & hero = *heroes.at(0);
	auto & town = fortress(1);
	if(!town.hasBuilt(BuildingID::TAVERN))
		town.addBuilding(BuildingID::TAVERN);
	approach(hero, town.visitablePos() + int3(0, 1, 0));
	BuildStructure build(town.id, BuildingID::TOWN_HALL);
	build.player = hero.getOwner();
	build.requestID = 2;
	EXPECT_FALSE(world.handle(first, build));
	ASSERT_TRUE(world.handle(first, order(1, town.visitablePos())));
	ASSERT_TRUE(world.handle(first, reply(server->questions.at(first).back(), 1)));
	ASSERT_EQ(SharedWorld::townOwner(*map(), town.id), 1);
	EXPECT_FALSE(world.handle(fourth, build));
	ASSERT_TRUE(world.handle(first, build));
	EXPECT_TRUE(world.handle(first, build));
	EXPECT_TRUE(town.hasBuilt(BuildingID::TOWN_HALL));
	EXPECT_EQ(server->balances.at(first), 17500);
	EXPECT_EQ(server->balances.at(fourth), 20000);
	EXPECT_EQ(town.dailyIncome()[EGameResID::GOLD], 1000);
	build.bid = BuildingID::MARKETPLACE;
	EXPECT_FALSE(world.handle(first, build));
	++build.requestID;
	EXPECT_FALSE(world.handle(first, build));
	world.disconnect(first, epoch);
	world.advance(epoch + std::chrono::seconds(31));
	world.reconnect(first);
	EXPECT_EQ(server->balances.at(first), 20500);
	EXPECT_EQ(server->balances.at(fourth), 20000);
	EXPECT_EQ(town.built, 0);
	EXPECT_FALSE(world.handle(first, build));
	const auto supplies = hero.visitablePos() + int3(0, 1, 0);
	auto & reward = chest(supplies).configuration.info.front().reward;
	reward.resources[EGameResID::GOLD] = 0;
	reward.resources[EGameResID::WOOD] = 10;
	ASSERT_TRUE(world.handle(first, order(1, supplies)));
	ASSERT_TRUE(world.handle(first, reply(server->questions.at(first).back(), 1)));
	++build.requestID;
	EXPECT_TRUE(world.handle(first, build));
	EXPECT_EQ(server->balances.at(first), 20000);
}

TEST_F(SharedWorldTest, onlyCaptorRecruitsAvailableUnitsIntoTownGarrison)
{
	auto & world = *handler->sharedWorld;
	auto & hero = *heroes.at(0);
	auto & town = fortress(1);
	approach(hero, town.visitablePos() + int3(0, 1, 0));
	ASSERT_TRUE(world.handle(first, order(1, town.visitablePos())));
	ASSERT_TRUE(world.handle(first, reply(server->questions.at(first).back(), 1)));
	ASSERT_FALSE(town.creatures.at(0).second.empty());
	const auto unit = town.creatures.at(0).second.front();
	const auto stock = town.creatures.at(0).first;
	ASSERT_GT(stock, 2);
	const int price = unit.toCreature()->getFullRecruitCost()[EGameResID::GOLD];
	RecruitCreatures hire(town.id, town.id, unit, 2, 0);
	hire.player = hero.getOwner();
	hire.requestID = 3;
	EXPECT_FALSE(world.handle(fourth, hire));
	hire.dst = hero.id;
	EXPECT_FALSE(world.handle(first, hire));
	hire.dst = town.id;
	hire.amount = stock + 1;
	EXPECT_FALSE(world.handle(first, hire));
	hire.amount = 2;
	ASSERT_TRUE(world.handle(first, hire));
	EXPECT_TRUE(world.handle(first, hire));
	EXPECT_EQ(town.creatures.at(0).first, stock - 2);
	EXPECT_EQ(town.getStackCount(SlotID(0)), 2);
	EXPECT_EQ(server->balances.at(first), 20000 - price * 2);
	EXPECT_EQ(server->balances.at(fourth), 20000);
	world.advance(epoch + std::chrono::seconds(70));
	EXPECT_TRUE(world.handle(first, hire));
	EXPECT_EQ(town.creatures.at(0).first, stock - 2 + town.creatureGrowth(0));
	EXPECT_EQ(town.getStackCount(SlotID(0)), 2);
}

TEST_F(SharedWorldTest, personalGateTransferKeepsTheLastUnitAndReplaysOnlyOnce)
{
	auto & world = *handler->sharedWorld;
	auto & hero = *heroes.at(0);
	auto & town = fortress(1);
	approach(hero, town.visitablePos() + int3(0, 1, 0));
	ASSERT_TRUE(world.handle(first, order(1, town.visitablePos())));
	ASSERT_TRUE(world.handle(first, reply(server->questions.at(first).back(), 1)));
	const SlotID slot(0);
	const auto count = hero.getStackCount(slot);
	ASSERT_GT(count, 1);
	ArrangeStacks transfer(3, slot, slot, hero.id, town.id, count);
	transfer.player = hero.getOwner();
	transfer.requestID = 2;
	EXPECT_FALSE(world.handle(first, transfer));
	transfer.val = std::numeric_limits<int>::min();
	EXPECT_FALSE(world.handle(first, transfer));
	transfer.val = count - 1;
	EXPECT_FALSE(world.handle(fourth, transfer));
	transfer.id1 = heroes.at(3)->id;
	EXPECT_FALSE(world.handle(first, transfer));
	EXPECT_FALSE(world.handle(fourth, transfer));
	transfer.id1 = hero.id;
	ASSERT_TRUE(world.handle(first, transfer));
	EXPECT_TRUE(world.handle(first, transfer));
	EXPECT_EQ(hero.getStackCount(slot), 1);
	EXPECT_EQ(town.getStackCount(slot), count - 1);

	ArrangeStacks collect(2, slot, slot, town.id, hero.id, 0);
	collect.player = hero.getOwner();
	collect.requestID = 3;
	approach(hero, town.visitablePos() + int3(0, 2, 0));
	EXPECT_FALSE(world.handle(first, collect));
	approach(hero, town.visitablePos() + int3(0, 1, 0));
	ASSERT_TRUE(world.handle(first, collect));
	EXPECT_TRUE(town.slotEmpty(slot));
	EXPECT_EQ(hero.getStackCount(slot), count);
	EXPECT_TRUE(world.handle(first, transfer));
	EXPECT_EQ(hero.getStackCount(slot), count);
}

TEST_F(SharedWorldTest, guildTeachesAtTheGateAndRestoresManaAtDawnEvenOffline)
{
	auto & world = *handler->sharedWorld;
	auto & hero = *heroes.at(0);
	auto & town = fortress(1);
	approach(hero, town.visitablePos() + int3(0, 1, 0));
	ASSERT_TRUE(world.handle(first, order(1, town.visitablePos())));
	ASSERT_TRUE(world.handle(first, reply(server->questions.at(first).back(), 1)));
	VisitTownBuilding visit(town.id, BuildingID::MAGES_GUILD_1);
	visit.player = hero.getOwner();
	visit.requestID = 2;
	EXPECT_FALSE(world.handle(first, visit));
	town.addBuilding(BuildingID::MAGES_GUILD_1);
	ASSERT_FALSE(town.spells.at(0).empty());
	const auto spell = town.spells.at(0).front();
	ASSERT_TRUE(handler->giveHeroNewArtifact(&hero, ArtifactID(ArtifactID::SPELLBOOK), ArtifactPosition::SPELLBOOK));
	ASSERT_FALSE(hero.spellbookContainsSpell(spell));
	hero.mana = 1;
	EXPECT_FALSE(world.handle(fourth, visit));
	visit.bid = BuildingID::TAVERN;
	EXPECT_FALSE(world.handle(first, visit));
	visit.bid = BuildingID::MAGES_GUILD_1;
	approach(hero, town.visitablePos() + int3(0, 2, 0));
	EXPECT_FALSE(world.handle(first, visit));
	approach(hero, town.visitablePos() + int3(0, 1, 0));
	ASSERT_TRUE(world.handle(first, visit));
	EXPECT_TRUE(hero.spellbookContainsSpell(spell));
	EXPECT_EQ(hero.mana, 1);
	world.disconnect(first);
	world.advance(epoch + std::chrono::seconds(10));
	EXPECT_EQ(hero.mana, hero.manaLimit());
}

TEST_F(SharedWorldTest, leavingTheGateCancelsRestEvenAfterReturning)
{
	auto & world = *handler->sharedWorld;
	auto & hero = *heroes.at(0);
	auto & town = fortress(1);
	const auto gate = town.visitablePos() + int3(0, 1, 0);
	approach(hero, gate);
	ASSERT_TRUE(world.handle(first, order(1, town.visitablePos())));
	ASSERT_TRUE(world.handle(first, reply(server->questions.at(first).back(), 1)));
	town.addBuilding(BuildingID::MAGES_GUILD_1);
	hero.mana = 1;
	VisitTownBuilding visit(town.id, BuildingID::MAGES_GUILD_1);
	visit.player = hero.getOwner();
	visit.requestID = 2;
	ASSERT_TRUE(world.handle(first, visit));
	auto leave = order(1, gate + int3(0, 1, 0));
	leave.requestID = 3;
	ASSERT_TRUE(world.handle(first, leave));
	auto back = order(1, gate);
	back.requestID = 4;
	ASSERT_TRUE(world.handle(first, back));
	world.advance(epoch + std::chrono::seconds(10));
	EXPECT_EQ(hero.mana, 1);
}
