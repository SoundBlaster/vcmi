/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "../StdInc.h"
#include "SharedWorldPilot.h"
#include "NewTurnProcessor.h"
#include "../../lib/entities/building/CBuilding.h"
#include "../../lib/entities/faction/CTown.h"
#include "../CGameHandler.h"
#include "../IGameServer.h"
#include "../activities/VisitActivities.h"
#include "../activities/MapActivities.h"
#include "../../lib/CCreatureHandler.h"
#include "../../lib/GameLibrary.h"
#include "../../lib/CRandomGenerator.h"
#include "../../lib/mapping/GeneratedMapState.h"
#include "../../lib/callback/Calendar.h"
#include "../../lib/mapObjects/CGTownInstance.h"
#include "../../lib/mapObjects/army/CStackInstance.h"
#include "../../lib/networkPacks/PacksForClientBattle.h"
#include "../../lib/StartInfo.h"
#include "../../lib/ScopeGuard.h"
#include "../../lib/TerrainHandler.h"
#include "../../lib/gameState/CGameState.h"
#include "../../lib/mapping/CMap.h"
#include "../../lib/mapping/CMapOperation.h"
#include "../../lib/mapping/MapTopology.h"
#include "../../lib/mapObjects/CGHeroInstance.h"
#include "../../lib/mapObjects/CGPandoraBox.h"
#include "../../lib/mapObjects/CGResource.h"
#include "../../lib/mapObjects/CRewardableObject.h"
#include "../../lib/mapObjects/MiscObjects.h"
#include "../../lib/networkPacks/SetScriptVariable.h"
#include "../../lib/networkPacks/StackLocation.h"
#include "../../lib/networkPacks/PacksForClient.h"
#include "../../lib/networkPacks/PacksForServer.h"
#include "../../lib/pathfinder/CPathfinder.h"
#include "../../lib/pathfinder/PathfinderOptions.h"

namespace
{
constexpr int answerAction = 2;
constexpr int reserveAction = 3;
constexpr int resumeAction = 4;
constexpr int expireAction = 5;
constexpr int buildAction = 6;
constexpr int recruitAction = 7;
constexpr int guildAction = 8;
constexpr int transferAction = 9;
constexpr auto reservationGrace = std::chrono::seconds(60);

class WorldOffer final : public BlockingDialogActivity
{
	std::function<void(bool)> resolve;

public:
	WorldOffer(CGameHandler * owner, const BlockingDialog & dialog, std::function<void(bool)> resolve)
		: BlockingDialogActivity(owner, dialog), resolve(std::move(resolve))
	{
	}

	void notifyObjectAboutRemoval(const IObjectInterface *, const CGHeroInstance *, const JsonNode &) const override
	{
		resolve(answer.value() == 1);
	}
};

void refreshCamps(CGameHandler & game)
{
	// Rotate gold-only recruits without consuming random numbers from the world journal.
	std::vector<CreatureID> recruits;
	for(const auto & id : LIBRARY->creh->getDefaultAllowed())
	{
		const auto * unit = id.toCreature();
		auto cost = unit->getFullRecruitCost();
		if(unit->excludeFromRandomization || unit->getGrowth() <= 0 || cost[EGameResID::GOLD] <= 0)
			continue;
		cost[EGameResID::GOLD] = 0;
		if(cost.empty())
			recruits.push_back(id);
	}
	if(recruits.empty())
		return;
	const auto week = (game.gameState().day - 1) / game.gameInfo().getCalendar().getDaysInWeek();
	for(const auto * camp : game.gameState().getMap().getObjects<CGDwelling>())
	{
		if(camp->ID != Obj::REFUGEE_CAMP || game.activities->findVisit(camp->id))
			continue;
		const auto id = recruits.at((camp->id.getNum() + week) % recruits.size());
		game.setObjPropertyID(camp->id, ObjProperty::AVAILABLE_CREATURE, id);
		SetAvailableCreatures stock;
		stock.tid = camp->id;
		stock.creatures = camp->creatures;
		stock.creatures.at(0).first = id.toCreature()->getGrowth();
		game.sendAndApply(stock);
	}
}

bool personalLimiter(const Rewardable::Limiter & limiter)
{
	const auto personal = [](const auto & child){ return child && personalLimiter(*child); };
	return limiter.resources.empty() && limiter.players.empty() && limiter.requiredKeys.empty() && limiter.destroyedObjects.empty()
		&& std::ranges::all_of(limiter.allOf, personal) && std::ranges::all_of(limiter.anyOf, personal) && std::ranges::all_of(limiter.noneOf, personal);
}

std::optional<int3> passageExit(const CMap & map, const int3 & entrance)
{
	if(entrance.z != 0 || map.toroidal)
		return std::nullopt;
	const auto & passages = SharedWorld::read(map, SharedWorld::passagesKey);
	if(passages.isNull())
		return std::nullopt;
	if((entrance.x == 0 || entrance.x == map.width - 1) && entrance.y == passages["ew"].Integer())
		return int3(map.width - 1 - entrance.x, entrance.y, 0);
	if((entrance.y == 0 || entrance.y == map.height - 1) && entrance.x == passages["ns"].Integer())
		return int3(entrance.x, map.height - 1 - entrance.y, 0);
	return std::nullopt;
}

bool supportsVisit(const CGObjectInstance & object)
{
	if(object.asQuestSource() || !object.getVisitScriptHandler().empty())
		return false;
	if(object.ID == Obj::REFUGEE_CAMP)
	{
		const auto * camp = dynamic_cast<const CGDwelling *>(&object);
		return camp && !camp->stacksCount();
	}
	if(const auto * town = dynamic_cast<const CGTownInstance *>(&object))
		return town->getOwner() == PlayerColor::NEUTRAL && !town->getVisitingHero() && !town->getGarrisonHero();
	if(const auto * resource = dynamic_cast<const CGResource *>(&object))
		return resource->stacksCount() == 0;
	const auto * rewardable = dynamic_cast<const CRewardableObject *>(&object);
	if(!rewardable || rewardable->stacksCount() || dynamic_cast<const CGEvent *>(&object))
		return false;

	// Player-scoped predicates read the banner's state. Only hero and object
	// predicates are valid until they can read the participant's state.
	const auto & config = rewardable->configuration;
	if(config.visitMode == Rewardable::VISIT_PLAYER || config.visitMode == Rewardable::VISIT_PLAYER_GLOBAL
		|| config.resetParameters.visitors || !personalLimiter(config.visitLimiter))
		return false;

	return std::ranges::all_of(config.info, [](const Rewardable::VisitInfo & entry) {
		const auto & reward = entry.reward;
		return personalLimiter(entry.limiter) && reward.guards.empty() && reward.playerBonuses.empty()
			&& reward.spellCast.first == SpellID::NONE && !reward.revealTiles
			&& reward.creatures.empty() && reward.takenCreatures.empty() && reward.creaturesChange.empty()
			&& std::ranges::none_of(reward.resources, [](const auto & item){ return item.second < 0; });
	});
}
}

void SharedWorldPilot::bindPlayers(LobbyState & lobby)
{
	if(lobby.playerNames.size() != SharedWorld::playerCount || !lobby.si || lobby.si->playerInfos.size() != SharedWorld::bannerCount)
		throw std::runtime_error("World preview requires nine connections and three banners");

	lobby.si->extraOptionsInfo.cheatsAllowed = false;
	std::set<GameConnectionID> connections;
	for(const auto & [id, client] : lobby.playerNames)
		if(client.connection == GameConnectionID::INVALID || !connections.insert(client.connection).second)
			throw std::runtime_error("World preview requires one player per connection");

	for(int i = 0; i < SharedWorld::bannerCount; ++i)
		lobby.si->playerInfos.at(PlayerColor(i)).connectedPlayerIDs.clear();
	int index = 0;
	for(const auto & [id, client] : lobby.playerNames)
		lobby.si->playerInfos.at(PlayerColor(index++ % SharedWorld::bannerCount)).connectedPlayerIDs.insert(id);
}

SharedWorldPilot::SharedWorldPilot(CGameHandler & game, const LobbyState & lobby, std::chrono::seconds interval)
	: game(game), interval(interval)
{
	auto & map = game.gs->getMap();
	if(interval.count() <= 0 || map.getHeroesOnMap().size() != SharedWorld::playerCount)
		throw std::runtime_error("Invalid world preview interval or hero count");
	const auto * gold = dynamic_cast<const CGMine *>(map.instanceNames.at("worldmine_1").get());
	if(!gold || gold->getOwner() != PlayerColor::NEUTRAL || gold->stacksCount() || gold->producedResource != GameResID::GOLD || gold->producedQuantity != 1000)
		throw std::runtime_error("World preview requires an unguarded neutral gold mine");
	mine = gold->id;

	// The regional snapshot was painted with bounded neighbours. Terrain patterns can look two tiles away.
	if(map.toroidal)
	{
		std::set<int3> rim;
		for(int y = 0; y < map.height; ++y)
			for(int x = 0; x < map.width; ++x)
				if(x < 2 || y < 2 || x >= map.width - 2 || y >= map.height - 2)
					rim.emplace(x, y, 0);
		CDrawTerrainOperation::refreshGeneratedViews(map, rim);
	}

	// Materialized worlds may lack spell pools. Keep guild rolls independent of journal replay RNG.
	for(const auto townID : map.getAllTowns())
	{
		auto * town = game.gs->getTown(townID);
		if(town->obligatorySpells.empty() && std::ranges::all_of(town->spells, [](const auto & level) { return level.empty(); }))
		{
			town->possibleSpells.assign(map.allowedSpells.begin(), map.allowedSpells.end());
			CRandomGenerator guildRandom(GeneratedMapState::seed(map) ^ townID.getNum());
			game.gs->initTownSpells(*town, guildRandom);
		}
	}

	SetScriptVariable roster;
	roster.scope = SharedWorld::scope;
	roster.name = SharedWorld::rosterKey;
	int number = 0;
	for(const auto & [id, client] : lobby.playerNames)
	{
		auto & account = accounts[number + 1];
		account.connection = client.connection;
		participants.emplace(client.connection, number + 1);
		account.banner = PlayerColor(number % SharedWorld::bannerCount);
		account.number = ++number;
		account.resources[EGameResID::GOLD] = 20000;
		const auto * hero = dynamic_cast<const CGHeroInstance *>(map.instanceNames.at("world_" + std::to_string(number)).get());
		if(!hero || hero->isGarrisoned() || hero->getOwner() != account.banner || !lobby.si->playerInfos.at(account.banner).connectedPlayerIDs.count(id))
			throw std::runtime_error("World preview hero does not match lobby slot");
		account.hero = hero->id;
		auto & slot = roster.value[std::to_string(static_cast<int>(id))];
		slot["hero"].Integer() = hero->id.getNum();
		slot["number"].Integer() = number;
		logGlobal->info("WORLD bind number=%d connection=%d hero=%d banner=%d", number, static_cast<int>(client.connection), hero->id.getNum(), account.banner.getNum());
	}
	game.gs->apply(roster);
}

void SharedWorldPilot::wallet(const Account & account) const
{
	// Project the personal balance into the native resource bar of this client only.
	SetResources update;
	update.player = account.banner;
	update.res = account.resources;
	game.gameServer().sendPack(update, account.connection);
}

bool SharedWorldPilot::beginOffer(const CGObjectInstance & object, const CGHeroInstance & hero)
{
	if(!visitor || visitor->hero != hero.id)
		return false;

	BlockingDialog dialog(true, false);
	dialog.player = hero.getOwner();
	auto ask = [&](std::function<void(bool)> resolve)
	{
		auto activity = std::make_shared<WorldOffer>(&game, dialog, std::move(resolve));
		game.activities->addActivity(activity);
		dialog.questionID = activity->askQuestion();
		game.sendAndApply(dialog);
	};

	if(object.ID == Obj::REFUGEE_CAMP)
	{
		const auto & camp = dynamic_cast<const CGDwelling &>(object);
		if(camp.creatures.empty() || !camp.creatures.front().first || camp.creatures.front().second.empty())
		{
			visitor->visit = "vcmi.world.emptyCamp";
			return true;
		}
		const auto & stock = camp.creatures.front();
		const auto id = stock.second.front();
		const auto * unit = id.toCreature();
		const auto count = std::min<int>(stock.first, unit->maxAmount(visitor->resources));
		const auto slot = hero.getSlotFor(id);
		if(count <= 0 || !slot.validSlot())
		{
			visitor->visit = count <= 0 ? "vcmi.world.noGold" : "vcmi.world.noSlot";
			return true;
		}

		const auto price = unit->getFullRecruitCost() * count;
		dialog.text.appendTextID("vcmi.world.hire");
		dialog.text.replaceNumber(count);
		dialog.text.replaceNumber(price[EGameResID::GOLD]);
		dialog.components.emplace_back(ComponentType::CREATURE, id, count);
		ask([this, &camp, &hero, slot, id, count, price](bool accepted)
		{
			if(!accepted)
			{
				visitor->visit = "vcmi.world.declined";
				return;
			}
			const auto & offer = camp.creatures.at(0);
			if(offer.second.at(0) != id || offer.first < static_cast<ui32>(count) || !visitor->resources.canAfford(price)
				|| hero.getSlotFor(id) != slot)
			{
				visitor->visit = "vcmi.world.changed";
				return;
			}
			if(!game.addToSlot(StackLocation(hero.id, slot), id.toCreature(), count))
				throw std::logic_error("Unable to place reserved camp recruits");
			game.giveResources(hero.getOwner(), -price);
			SetAvailableCreatures stock;
			stock.tid = camp.id;
			stock.creatures = camp.creatures;
			stock.creatures.at(0).first -= count;
			game.sendAndApply(stock);
			visitor->visit = "vcmi.world.recruited";
		});
		return true;
	}

	const auto * town = dynamic_cast<const CGTownInstance *>(&object);
	if(!town)
		return false;

	const auto attack = hero.estimateCombatValue(static_cast<int>(town->fortLevel()));
	const auto defense = town->estimateCombatValue();
	const bool victory = attack > defense;
	// A retreat costs half of each stack. A win scales losses by the garrison's strength.
	constexpr uint64_t retreatLossPercent = 50;
	const auto lossPercent = victory ? retreatLossPercent * defense / attack : retreatLossPercent;
	std::map<SlotID, TQuantity> losses;
	int64_t total = 0;
	for(const auto & [slot, stack] : hero.Slots())
	{
		const auto lost = stack->getCount() * lossPercent / 100;
		if(lost)
		{
			losses.emplace(slot, lost);
			total += lost;
		}
	}
	for(const auto & [slot, stack] : town->Slots())
		dialog.components.emplace_back(ComponentType::CREATURE, stack->getCreatureID(), stack->getCount());
	dialog.text.appendTextID(victory ? "vcmi.world.assaultWin" : "vcmi.world.assaultLoss");
	dialog.text.replaceNumber(attack);
	dialog.text.replaceNumber(defense);
	dialog.text.replaceNumber(total);
	ask([this, town, &hero, victory, losses](bool accepted)
	{
		if(!accepted || !supportsVisit(*town))
		{
			visitor->visit = accepted ? "vcmi.world.changed" : "vcmi.world.declined";
			return;
		}
		for(const auto & [slot, lost] : losses)
			game.changeStackCount(StackLocation(hero.id, slot), -lost, ChangeValueMode::RELATIVE);
		if(victory)
		{
			// Publish the participant before the native owner pack updates town lists.
			SetScriptVariable owners;
			owners.scope = SharedWorld::scope;
			owners.name = SharedWorld::townsKey;
			owners.value = SharedWorld::read(game.gameState().getMap(), owners.name);
			owners.value[std::to_string(town->id.getNum())].Integer() = visitor->number;
			game.sendAndApply(owners);
			BattleResult result;
			result.winner = BattleSide::ATTACKER;
			town->battleFinished(game, &hero, result);
			updateTownIncome();
			visitor->visit = "vcmi.world.captured";
		}
		else
		{
			game.setMovePoints(hero.id, 0);
			visitor->visit = "vcmi.world.retreated";
		}
	});
	return true;
}

const ResourceSet & SharedWorldPilot::visitorResources(PlayerColor player) const
{
	if(!visitor || visitor->banner != player)
		throw std::logic_error("Missing world participant for town purchase");
	return visitor->resources;
}

bool SharedWorldPilot::creditVisitor(PlayerColor player, const ResourceSet & resources)
{
	if(!visitor)
		return false;
	auto & account = *visitor;
	if(player != account.banner)
		throw std::logic_error("World reward does not belong to visitor");
	account.resources += resources;
	if(account.online)
		wallet(account);
	return true;
}

bool SharedWorldPilot::notifyVisitor(InfoWindow & message)
{
	if(!visitor)
		return false;
	if(visitor->online)
	{
		message.type = EInfoWindowMode::NOTIFICATION;
		game.gameServer().sendPack(message, visitor->connection);
	}
	return true;
}

bool SharedWorldPilot::routeVisitPack(CPackForClient & pack)
{
	if(!visitor)
		return false;
	if(dynamic_cast<HeroVisit *>(&pack) || dynamic_cast<QuestionResolved *>(&pack))
	{
		if(visitor->online)
			game.gameServer().sendPack(pack, visitor->connection);
		return true;
	}

	// A level pack increments the level on every client. Reconnecting must
	// only replay the choice, since the snapshot already includes that level.
	const auto levelChoice = [this](const auto & level) {
		if(level.heroId != visitor->hero || level.player != visitor->banner)
			throw std::logic_error("World level does not belong to visitor");
		auto state = level;
		state.questionID = QuestionID::NONE;
		state.skills.clear();
		game.gameServer().applyPack(state);
		auto prompt = std::make_shared<SetScriptVariable>();
		prompt->scope = SharedWorld::scope;
		prompt->name = SharedWorld::levelKey;
		prompt->value["hero"].Integer() = level.heroId.getNum();
		prompt->value["question"].Integer() = level.questionID.getNum();
		prompt->value["more"].Bool() = level.moreLevelsFollow;
		return prompt;
	};

	if(const auto * dialog = dynamic_cast<const BlockingDialog *>(&pack))
		visitor->prompt = std::make_shared<BlockingDialog>(*dialog);
	else if(const auto * level = dynamic_cast<const HeroLevelUp *>(&pack))
	{
		auto prompt = levelChoice(*level);
		prompt->value["primary"].Integer() = level->primskill.getNum();
		for(auto skill : level->skills)
			prompt->value["skills"].Vector().emplace_back(skill.getNum());
		visitor->prompt = prompt;
	}
	else if(const auto * commander = dynamic_cast<const CommanderLevelUp *>(&pack))
	{
		auto prompt = levelChoice(*commander);
		prompt->value["commander"].Bool() = true;
		for(auto skill : commander->skills)
			prompt->value["skills"].Vector().emplace_back(skill);
		visitor->prompt = prompt;
	}
	else
		return false;

	if(visitor->online)
		game.gameServer().sendPack(*visitor->prompt, visitor->connection);
	return true;
}

void SharedWorldPilot::publish(GameConnectionID recipient) const
{
	SetScriptVariable status;
	status.scope = SharedWorld::scope;
	status.name = SharedWorld::statusKey;
	status.value["online"].Integer() = std::count_if(accounts.begin(), accounts.end(), [](const auto & e){ return e.second.online; });
	status.value["seconds"].Integer() = secondsLeft;
	status.value["owner"].Integer() = mineOwner;
	for(const auto & [number, account] : accounts)
		if(account.online && (recipient == GameConnectionID::INVALID || recipient == account.connection))
		{
			const auto & map = game.gameState().getMap();
			const auto & passages = SharedWorld::read(map, SharedWorld::passagesKey);
			status.value["passage"].String().clear();
			if(!passages.isNull())
			{
				const auto here = game.gameInfo().getHero(account.hero)->visitablePos();
				for(const auto & gate : {int3(0, passages["ew"].Integer(), 0), int3(map.width-1, passages["ew"].Integer(), 0),
					int3(passages["ns"].Integer(), 0, 0), int3(passages["ns"].Integer(), map.height-1, 0)})
				{
					if(here.dist2dSQ(gate) > 36)
						continue;
					if(const auto exit = passageExit(map, gate))
					{
						status.value["passage"].String() = std::to_string(gate.x) + ", " + std::to_string(gate.y)
							+ " -> " + std::to_string(exit->x) + ", " + std::to_string(exit->y);
						break;
					}
				}
			}
			status.value["blocked"].Bool() = account.blocked;
			status.value["bought"].Bool() = account.bought;
			status.value["townGold"].Integer() = account.townIncome[EGameResID::GOLD];
			status.value["visit"].String() = account.visit;
			status.value["unavailable"].Bool() = account.unavailable;
			status.value["busy"].Bool() = account.busyOwner != 0;
			status.value["expired"].Bool() = account.expired;
			const auto deadline = account.busyOwner ? accounts.at(account.busyOwner).deadline : std::nullopt;
			const auto remaining = deadline && *deadline > current
				? std::chrono::ceil<std::chrono::seconds>(*deadline - current) : std::chrono::seconds::zero();
			status.value["reservedSeconds"].Integer() = std::min(remaining, reservationGrace).count();
			status.value["pending"].Integer() = account.activities.stack.empty() ? 0 : account.activities.stack.back()->getActiveQuestionID().getNum();
			game.gameServer().sendPack(status, account.connection);
		}
}

void SharedWorldPilot::updateTownIncome()
{
	for(auto & [number, account] : accounts)
		account.townIncome = ResourceSet();
	const auto & map = game.gameState().getMap();
	for(const auto townID : map.getAllTowns())
	{
		const int owner = SharedWorld::townOwner(map, townID);
		if(!owner)
			continue;
		const auto * town = game.gameInfo().getTown(townID);
		auto & account = accounts.at(owner);
		if(town->getOwner() != account.banner)
			throw std::logic_error("World town owner and banner disagree");
		account.townIncome += town->dailyIncome();
	}
}

void SharedWorldPilot::dawn()
{
	NewTurn turn;
	turn.day = game.gameState().day + 1;
	const bool newWeek = game.gameInfo().getCalendar().nextDay().getDayOfWeek() == 1;
	if(newWeek)
	{
		for(const auto townID : game.gameState().getMap().getAllTowns())
		{
			const auto * town = game.gameInfo().getTown(townID);
			turn.availableCreatures.push_back(game.newTurnProcessor->generateTownGrowth(town, EWeekType::NORMAL, CreatureID::NONE, turn.day == 1, 0));
		}
	}
	updateTownIncome();
	for(auto & [number, account] : accounts)
	{
		turn.heroesMovement.emplace_back(account.hero, 1500);
		if(account.restTown)
		{
			const auto & map = game.gameState().getMap();
			const auto * town = game.gameInfo().getTown(*account.restTown);
			const auto * hero = game.gameInfo().getHero(account.hero);
			if(hero && town && SharedWorld::townOwner(map, town->id) == number
				&& town->hasBuilt(BuildingID::MAGES_GUILD_1) && SharedWorld::atGate(map, *hero, *town)
				&& hero->mana < hero->manaLimit())
			{
				turn.heroesMana.emplace_back(hero->id, hero->manaLimit(), ChangeValueMode::ABSOLUTE);
				account.visit = "vcmi.world.rested";
			}
			else if(account.visit == "vcmi.world.guildVisit")
				account.visit.clear();
			account.restTown.reset();
		}
		account.receipts.clear();
		account.bought = false;
		account.unavailable = false;
		account.blocked = account.busyOwner != 0;
		if(account.number == mineOwner)
			account.resources[EGameResID::GOLD] += 1000;
		account.resources += account.townIncome;
		account.resources.amin(GameConstants::PLAYER_RESOURCES_CAP);
		if(account.online)
			wallet(account);
	}
	game.sendAndApply(turn);
	if(newWeek)
		refreshCamps(game);
	const auto online = std::count_if(accounts.begin(), accounts.end(), [](const auto & e){ return e.second.online; });
	logGlobal->info("WORLD dawn day=%d owner=%d players=%d online=%d", turn.day, mineOwner, accounts.size(), online);
}

void SharedWorldPilot::start(Clock::time_point now)
{
	started = true;
	current = now;
	next = now + interval;
	secondsLeft = interval.count();
	dawn();
	publish();
	for(int i = 0; i < SharedWorld::bannerCount; ++i)
	{
		PlayerStartsTurn turn;
		turn.player = PlayerColor(i);
		game.sendAndApply(turn);
	}
}

void SharedWorldPilot::advance(Clock::time_point now)
{
	if(!started)
		return;
	current = now;
	bool changed = false;
	while(now >= next)
	{
		dawn();
		next += interval;
		changed = true;
	}
	for(auto & [number, account] : accounts)
	{
		if(account.deadline && now >= *account.deadline)
		{
			recordReservation(account, expireAction, 0);
			expireVisit(account);
			changed = true;
		}
	}
	const int remaining = std::chrono::ceil<std::chrono::seconds>(next - now).count();
	if(changed || remaining != secondsLeft)
	{
		secondsLeft = remaining;
		publish();
	}
}

void SharedWorldPilot::restore(const std::string & directory)
{
	using namespace std::chrono;
	const std::string path = directory + "/world.log";
	std::ifstream input(path);
	std::string format;
	int secondsPerDay = 0;
	int64_t startMs = 0;
	if(!(input >> format >> secondsPerDay >> startMs) || format != "WorldNine-v1" || secondsPerDay != interval.count())
		throw std::runtime_error("World journal or day interval mismatch");

	const auto restoredAt = Clock::now();
	const auto nowMs = duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count();
	if(startMs <= 0 || startMs > nowMs)
		throw std::runtime_error("Invalid world start time");

	const auto elapsed = milliseconds(nowMs - startMs);
	const auto targetDay = 1 + elapsed / interval;
	std::string line;
	if(!std::getline(input, line) || input.eof() || !line.empty())
		throw std::runtime_error("Incomplete world journal header");
	size_t count = 0;
	while(std::getline(input, line))
	{
		std::istringstream row(line);
		uint32_t day;
		int number, action, x;
		int64_t value;
		std::string extra;
		int amount = 0;
		int level = -1;
		bool heroFirst = false;
		int first = 0, second = 0;
		if(input.eof() || !(row >> day >> number >> action >> x >> value)
			|| (action == recruitAction && !(row >> amount >> level))
			|| (action == transferAction && !(row >> amount >> heroFirst >> first >> second))
			|| row >> extra || day < game.gameState().day
			|| day > targetDay || number < 1 || number > SharedWorld::playerCount || action < 0 || action > transferAction)
			throw std::runtime_error("Invalid world journal entry " + std::to_string(count + 1));
		while(game.gameState().day < day)
			dawn();

		auto & account = accounts.at(number);
		if(action >= buildAction)
		{
			if(value < 0 || value > std::numeric_limits<int>::max())
				throw std::runtime_error("Invalid world town subject at entry " + std::to_string(count + 1));
			TownOrder command{action, ObjectInstanceID(x), static_cast<int>(value), amount, level};
			if(action == transferAction)
				command.transfer = Transfer{heroFirst, SlotID(first), SlotID(second)};
			if(!manageTown(account, command))
				throw std::runtime_error("World town order diverged at entry " + std::to_string(count + 1));
			++count;
			continue;
		}
		// Replay explicit reservation transitions in journal order. Wall time
		// only applies to the final outstanding deadlines after replay.
		if(action >= reserveAction)
		{
			const auto & stack = account.activities.stack;
			const bool validDeadline = value >= startMs && value <= nowMs + duration_cast<milliseconds>(reservationGrace).count();
			const bool validTransition = action == reserveAction ? !account.deadline && validDeadline : account.deadline && value == 0;
			if(!validTransition || !account.prompt || stack.empty() || stack.front()->getType() != ActivityType::MapObjectVisit
				|| stack.back()->getActiveQuestionID() != QuestionID(x))
				throw std::runtime_error("World reservation diverged at entry " + std::to_string(count + 1));
			if(action == reserveAction)
				account.deadline = restoredAt + milliseconds(std::max<int64_t>(0, value - nowMs));
			else if(action == resumeAction)
				account.deadline.reset();
			else
				expireVisit(account);
			++count;
			continue;
		}
		if(account.deadline || value < std::numeric_limits<int32_t>::min() || value > std::numeric_limits<int32_t>::max())
			throw std::runtime_error("Invalid world order at entry " + std::to_string(count + 1));
		const auto y = static_cast<int32_t>(value);
		if(action == answerAction)
		{
			if(!answer(account, QuestionID(x), y))
				throw std::runtime_error("World answer diverged at entry " + std::to_string(count + 1));
			++count;
			continue;
		}
		SharedWorldOrder order;
		order.action = static_cast<SharedWorldOrder::Action>(action);
		order.origin = game.gameInfo().getHero(account.hero)->visitablePos();
		order.destination = int3(x, y, 0);
		if(order.destination.x != x || order.destination.y != y || !game.gameState().getMap().isInTheMap(order.destination)
			|| !execute(account, order))
			throw std::runtime_error("World journal diverged at entry " + std::to_string(count + 1));
		++count;
	}
	if(input.bad())
		throw std::runtime_error("Unable to read world journal");
	input.close();
	while(game.gameState().day < targetDay)
		dawn();
	const auto remaining = interval - elapsed % duration_cast<milliseconds>(interval);
	next = restoredAt + remaining;
	secondsLeft = ceil<seconds>(remaining).count();
	journal.exceptions(std::ios::badbit | std::ios::failbit);
	journal.open(path, std::ios::app);
	// A crash can leave a pending dialog without a disconnect record.
	for(auto & [number, account] : accounts)
		if(!account.deadline)
			reserveOffline(account, Clock::now());
	advance(Clock::now());
	logGlobal->info("WORLD restored day=%d orders=%d owner=%d online=0", game.gameState().day, count, mineOwner);
}

void SharedWorldPilot::reconnect(GameConnectionID connection)
{
	auto & account = accounts.at(participants.at(connection));
	if(account.online)
		throw std::logic_error("Duplicate world connection");
	if(account.deadline)
	{
		recordReservation(account, resumeAction, 0);
		account.deadline.reset();
	}
	// A new client starts its request sequence at one. A purchase lasts until dawn.
	account.receipts.clear();
	// Native town packets carry a connection request ID without a day.
	account.townReceipts.clear();
	account.blocked = false;
	account.online = true;
	wallet(account);
	publish();
	PlayerStartsTurn turn;
	turn.player = account.banner;
	game.gameServer().sendPack(turn, connection);
	if(account.prompt)
		game.gameServer().sendPack(*account.prompt, connection);
	logGlobal->info("WORLD connected number=%d hero=%d day=%d gold=%d owner=%d",
		account.number, account.hero.getNum(), game.gameState().day, account.resources[EGameResID::GOLD], mineOwner);
}

void SharedWorldPilot::recordReservation(const Account & account, int action, int64_t value)
{
	if(journal.is_open())
		journal << game.gameState().day << ' ' << account.number << ' ' << action << ' '
			<< account.activities.stack.back()->getActiveQuestionID().getNum() << ' ' << value << std::endl;
}

void SharedWorldPilot::reserveOffline(Account & account, Clock::time_point now)
{
	using namespace std::chrono;
	const auto & stack = account.activities.stack;
	if(account.online || !account.prompt || stack.empty() || stack.front()->getType() != ActivityType::MapObjectVisit)
		return;
	account.deadline = now + reservationGrace;
	const auto until = duration_cast<milliseconds>(system_clock::now().time_since_epoch() + reservationGrace);
	recordReservation(account, reserveAction, until.count());
}

void SharedWorldPilot::clearWaiters(const Account & owner)
{
	for(auto & [number, other] : accounts)
		if(other.busyOwner == owner.number)
		{
			other.busyOwner = 0;
			other.blocked = false;
		}
}

void SharedWorldPilot::disconnect(GameConnectionID connection, Clock::time_point now)
{
	auto it = participants.find(connection);
	if(it == participants.end())
		return;
	auto & account = accounts.at(it->second);
	if(!account.online)
		return;
	account.online = false;
	if(started)
		reserveOffline(account, now);
	logGlobal->info("WORLD offline number=%d", it->second);
	if(started)
		publish();
}

bool SharedWorldPilot::handle(GameConnectionID connection, const CPackForServer & pack)
{
	const auto it = participants.find(connection);
	if(!started || it == participants.end())
		return false;
	auto & account = accounts.at(it->second);
	if(!account.online || pack.player != account.banner)
		return false;
	if(const auto * reply = dynamic_cast<const QuestionAnswer *>(&pack))
	{
		if(!reply->reply || !answer(account, reply->questionID, *reply->reply))
			return false;
		if(journal.is_open())
			journal << game.gameState().day << ' ' << account.number << ' ' << answerAction << ' '
				<< reply->questionID.getNum() << ' ' << *reply->reply << std::endl;
		logGlobal->info("WORLD answer number=%d question=%d choice=%d gold=%d", account.number, reply->questionID.getNum(), *reply->reply, account.resources[EGameResID::GOLD]);
		publish();
		return true;
	}
	std::optional<TownOrder> townOrder;
	if(typeid(pack) == typeid(BuildStructure))
	{
		const auto & build = static_cast<const BuildStructure &>(pack);
		townOrder = TownOrder{buildAction, build.tid, build.bid.getNum()};
	}
	else if(const auto * recruit = dynamic_cast<const RecruitCreatures *>(&pack))
	{
		if(recruit->dst != recruit->tid || recruit->amount > std::numeric_limits<int>::max())
			return false;
		townOrder = TownOrder{recruitAction, recruit->tid, recruit->crid.getNum(), static_cast<int>(recruit->amount), recruit->level};
	}
	else if(const auto * visit = dynamic_cast<const VisitTownBuilding *>(&pack))
		townOrder = TownOrder{guildAction, visit->tid, visit->bid.getNum()};
	else if(const auto * exchange = dynamic_cast<const ArrangeStacks *>(&pack))
	{
		const bool heroFirst = exchange->id1 == account.hero;
		if(heroFirst == (exchange->id2 == account.hero))
			return false;
		townOrder = TownOrder{transferAction, heroFirst ? exchange->id2 : exchange->id1, exchange->what, exchange->val};
		townOrder->transfer = Transfer{heroFirst, exchange->p1, exchange->p2};
	}
	if(townOrder)
	{
		const auto & command = *townOrder;
		if(account.receipts.contains(pack.requestID))
			return false;
		if(auto it = account.townReceipts.find(pack.requestID); it != account.townReceipts.end())
			return it->second == command;
		if(!manageTown(account, command))
			return false;
		account.townReceipts.emplace(pack.requestID, command);
		if(journal.is_open())
		{
			journal << game.gameState().day << ' ' << account.number << ' ' << command.action << ' '
				<< command.town.getNum() << ' ' << command.subject;
			if(command.action == recruitAction)
				journal << ' ' << command.amount << ' ' << command.level;
			if(command.transfer)
				journal << ' ' << command.amount << ' ' << command.transfer->heroFirst
					<< ' ' << command.transfer->first.getNum() << ' ' << command.transfer->second.getNum();
			journal << std::endl;
		}
		publish(connection);
		return true;
	}
	if(account.townReceipts.contains(pack.requestID))
		return false;
	const auto * order = dynamic_cast<const SharedWorldOrder *>(&pack);
	if(!order || order->hero != account.hero || order->day != game.gameState().day)
		return false;

	auto [receipt, inserted] = account.receipts.try_emplace(order->requestID, Receipt{order->action, order->origin, order->destination, false});
	auto & previous = receipt->second;
	if(!inserted)
		return previous.accepted && previous.action == order->action && previous.origin == order->origin && previous.destination == order->destination;

	const int previousOwner = mineOwner;
	account.unavailable = false;
	account.busyOwner = 0;
	previous.accepted = execute(account, *order);
	if(previous.accepted && journal.is_open())
	{
		const int3 & tile = order->action == SharedWorldOrder::Action::BuyMarch ? order->origin : order->destination;
		journal << order->day << ' ' << account.number << ' ' << static_cast<int>(order->action) << ' '
			<< tile.x << ' ' << tile.y << std::endl;
	}
	account.blocked = !previous.accepted && order->action == SharedWorldOrder::Action::Step;
	logGlobal->info("WORLD order number=%d day=%d request=%d action=%d dest=%s accepted=%d gold=%d owner=%d",
		account.number, order->day, order->requestID, static_cast<int>(order->action), order->destination.toString(), previous.accepted, account.resources[EGameResID::GOLD], mineOwner);
	if(previous.accepted && order->action == SharedWorldOrder::Action::BuyMarch)
		wallet(account);
	publish(previousOwner == mineOwner ? connection : GameConnectionID::INVALID);
	return previous.accepted;
}

template<typename F>
auto SharedWorldPilot::duringVisit(Account & account, F action)
{
	assert(!visitor);
	auto active = game.activities->useParticipant(account.banner, account.activities);
	visitor = &account;
	auto reset = vstd::makeScopeGuard([this]{ visitor = nullptr; });
	return action();
}

bool SharedWorldPilot::manageTown(Account & account, const TownOrder & order)
{
	if(!account.activities.stack.empty() || order.subject < 0
		|| SharedWorld::townOwner(game.gameState().getMap(), order.town) != account.number)
		return false;
	const auto * town = game.gameInfo().getTown(order.town);
	if(!town || town->getOwner() != account.banner || game.activities->findVisit(town->id))
		return false;
	if(order.action == guildAction || order.action == transferAction)
	{
		const auto * hero = game.gameInfo().getHero(account.hero);
		if(!hero || !SharedWorld::atGate(game.gameState().getMap(), *hero, *town))
			return false;
		if(order.action == guildAction)
		{
			if(BuildingID(order.subject) != BuildingID::MAGES_GUILD_1 || !town->hasBuilt(BuildingID::MAGES_GUILD_1))
				return false;
			game.giveSpells(town, hero);
			account.restTown = town->id;
			account.visit = "vcmi.world.guildVisit";
			return true;
		}

		const auto & transfer = order.transfer.value();
		if(!transfer.first.validSlot() || !transfer.second.validSlot() || order.subject < 1 || order.subject > 3)
			return false;
		const auto heroSlot = transfer.heroFirst ? transfer.first : transfer.second;
		const auto townSlot = transfer.heroFirst ? transfer.second : transfer.first;
		const auto heroCount = hero->getStackCount(heroSlot);
		const auto townCount = town->getStackCount(townSlot);
		const auto total = static_cast<int64_t>(heroCount) + townCount;
		const bool lastStack = heroCount && hero->stacksCount() == 1;
		if(!total)
			return false;
		if(order.subject == 1)
		{
			if(lastStack && !townCount)
				return false;
		}
		else
		{
			if(total > std::numeric_limits<int>::max() || !(transfer.heroFirst ? heroCount : townCount))
				return false;
			if(heroCount && townCount && hero->getCreature(heroSlot) != town->getCreature(townSlot))
				return false;
			if(order.subject == 2 && (!heroCount || !townCount))
				return false;
			// A split specifies the final size of the second stack.
			if(order.subject == 3 && (order.amount < 1 || order.amount > total))
				return false;
			if(lastStack && transfer.heroFirst && (order.subject == 2 || order.amount == total))
				return false;
		}
		return duringVisit(account, [&] {
			return game.arrangeStacks(transfer.heroFirst ? hero->id : town->id, transfer.heroFirst ? town->id : hero->id,
				order.subject, transfer.first, transfer.second, order.amount, account.banner);
		});
	}
	if(order.action == buildAction)
	{
		const BuildingID id(order.subject);
		const auto & buildings = town->getTown()->buildings;
		if(!buildings.contains(id) || buildings.at(id)->mode != CBuilding::BUILD_NORMAL)
			return false;
		if(!duringVisit(account, [&] { return game.buildStructure(town->id, id); }))
			return false;
		updateTownIncome();
		return true;
	}
	if(order.action != recruitAction || order.amount <= 0 || order.level < -1)
		return false;
	const CreatureID id(order.subject);
	for(int level = 0; level < town->creatures.size(); ++level)
	{
		const auto & stock = town->creatures.at(level);
		if((order.level != -1 && level != order.level) || !vstd::contains(stock.second, id))
			continue;
		if(order.amount > stock.first || order.amount > id.toCreature()->maxAmount(account.resources)
			|| !town->getSlotFor(id).validSlot())
			return false;
		return duringVisit(account, [&] {
			return game.recruitCreatures(town->id, town->id, id, order.amount, level, account.banner);
		});
	}
	return false;
}

void SharedWorldPilot::expireVisit(Account & account)
{
	assert(!account.online && account.deadline);
	const auto question = account.activities.stack.back()->getActiveQuestionID();
	const bool unclaimed = account.activities.stack.back()->getType() == ActivityType::BlockingDialog;
	duringVisit(account, [&] {
		if(unclaimed)
		{
			// Only the server can decline a mandatory reward on timeout.
			if(game.activities->submitReply(question, account.banner, 0) != ReplyOutcome::Accepted)
				throw std::logic_error("Unable to expire pending world reward");
		}
		else
			game.activities->completeVisitDuringLevelUp(account.banner);
	});
	if(unclaimed)
	{
		account.prompt.reset();
		account.visit.clear();
		account.expired = true;
	}
	account.deadline.reset();
	clearWaiters(account);
	logGlobal->info("WORLD expired number=%d question=%d unclaimed=%d", account.number, question.getNum(), unclaimed);
}

bool SharedWorldPilot::answer(Account & account, QuestionID question, int32_t choice)
{
	if(!account.prompt || account.activities.stack.empty() || account.activities.stack.back()->getActiveQuestionID() != question)
		return false;
	if(const auto * dialog = dynamic_cast<const BlockingDialog *>(account.prompt.get()); dialog && !dialog->cancel() && choice == 0)
		return false;

	auto result = duringVisit(account, [&] { return game.activities->submitReply(question, account.banner, choice); });
	if(result != ReplyOutcome::Accepted)
		return false;
	if(account.activities.stack.empty())
	{
		account.prompt.reset();
		clearWaiters(account);
	}
	account.blocked = false;
	return true;
}

bool SharedWorldPilot::execute(Account & account, const SharedWorldOrder & order)
{
	if(!account.activities.stack.empty())
		return false;
	account.expired = false;
	const auto * hero = game.gameInfo().getHero(account.hero);
	if(!hero || hero->getOwner() != account.banner || hero->visitablePos() != order.origin)
		return false;
	const auto remaining = hero->movementPointsRemaining();
	if(order.action == SharedWorldOrder::Action::BuyMarch)
	{
		if(account.bought || account.resources[EGameResID::GOLD] < SharedWorld::marchPrice)
			return false;
		account.resources[EGameResID::GOLD] -= SharedWorld::marchPrice;
		account.bought = true;
		SetMovePoints points(account.hero, remaining + SharedWorld::extraMovement);
		game.sendAndApply(points);
		return true;
	}

	const auto & map = game.gameState().getMap();
	const auto & from = order.origin;
	const auto & to = order.destination;
	if(order.action != SharedWorldOrder::Action::Step || !map.isInTheMap(to) || from == to || from.z != to.z
		|| !int3(0, 0, 0).areNeighbours(map.getTopology().displacement(from, to)))
		return false;
	const auto & tile = map.getTile(to);
	if(!tile.isLand() || !tile.getTerrain()->isPassable() || game.gameState().guardingCreaturePosition(to).isValid())
		return false;

	const auto exit = passageExit(map, to);
	if(exit)
	{
		const auto & landing = map.getTile(*exit);
		if(!tile.hasRoad() || tile.blocked() || tile.visitable() || !landing.hasRoad() || !landing.isLand()
			|| !landing.getTerrain()->isPassable() || landing.blocked() || landing.visitable()
			|| game.gameState().guardingCreaturePosition(*exit).isValid())
			return false;
	}

	const CGObjectInstance * target = nullptr;
	if(tile.visitable())
	{
		if(tile.visitableObjects.size() != 1)
			return false;
		target = game.gameInfo().getObj(tile.visitableObjects.front());
		if(!target || target->visitablePos() != to || std::ranges::any_of(tile.blockingObjects, [target](auto id){ return id != target->id; }))
			return false;
		if(const auto * visit = game.activities->findVisit(target->id))
		{
			for(const auto & [number, other] : accounts)
				if(other.hero == visit->visitingHero)
				{
					account.busyOwner = number;
					break;
				}
			return false;
		}
		if(target->id == mine)
		{
			if(mineOwner)
				return false;
		}
		else if(!supportsVisit(*target))
		{
			account.unavailable = target->ID != Obj::HERO;
			return false;
		}
	}
	else if(tile.blocked())
		return false;

	CPathfinderHelper helper(game.gameState(), hero, PathfinderOptions(game.gameInfo()));
	if(!helper.canMoveBetween(from, to))
		return false;
	const int cost = helper.getMovementCost(from, to, EPathfindingLayer::LAND, remaining);
	if(cost <= 0 || cost > remaining)
		return false;

	TryMoveHero move;
	move.id = hero->id;
	const bool blocking = target && target->id != mine && (target->isBlockedVisitable()
		|| target->ID == Obj::REFUGEE_CAMP || target->ID == Obj::TOWN);
	move.result = blocking ? TryMoveHero::BLOCKING_VISIT : TryMoveHero::SUCCESS;
	if(exit)
		move.result = TryMoveHero::TELEPORTATION;
	move.start = hero->anchorPos();
	move.end = hero->convertFromVisitablePos(exit.value_or(to));
	move.movePoints = remaining - cost;
	move.movementLayer = EPathfindingLayer::LAND;
	if(!blocking)
		game.gameInfo().getTilesInRange(move.fowRevealed, exit.value_or(to), hero->getSightRadius(), ETileVisibility::HIDDEN, account.banner);
	game.sendAndApply(move);
	if(!blocking)
		account.restTown.reset();
	account.visit.clear();
	if(!target)
		return true;
	if(target->id == mine)
	{
		mineOwner = account.number;
		game.setObjPropertyID(mine, ObjProperty::OWNER, account.banner);
	}
	else
	{
		account.visit = target->getObjectNameTextID();
		duringVisit(account, [&] { game.objectVisited(target, hero); });
		if(account.online)
			logGlobal->info("WORLD visit number=%d object=%s tile=%s", account.number, account.visit, to.toString());
	}
	return true;
}
