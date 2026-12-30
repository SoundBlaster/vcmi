/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "../StdInc.h"
#include "WorldSessions.h"
#include "SharedWorldPilot.h"
#include "../CVCMIServer.h"
#include "../CGameHandler.h"
#include "../../lib/gameState/CGameState.h"
#include "../../lib/mapping/CMapInfo.h"
#include "../../lib/networkPacks/LobbyTopologyCapability.h"
#include "../../lib/serializer/GameConnection.h"

WorldSessions::WorldSessions(CVCMIServer & server, const std::string & directory)
	: server(server)
{
	server.si->mode = EStartMode::NEW_GAME;
	for(int number = 1; number <= SharedWorld::playerCount; ++number)
	{
		const auto slot = static_cast<GameConnectionID>(number);
		const auto player = static_cast<PlayerConnectionID>(number);
		auto ticket = SharedWorld::readTicket(directory + "/seat-" + std::to_string(number));
		if(std::any_of(tickets.begin(), tickets.end(), [&](const auto & entry){ return entry.second == ticket; }))
			throw std::runtime_error("Duplicate world ticket");
		tickets.emplace(slot, std::move(ticket));
		server.playerNames.emplace(player, ClientPlayer{slot, "Explorer " + std::to_string(number)});
	}
	auto info = std::make_shared<CMapInfo>();
	info->mapInit("Maps/WorldNine");
	server.updateStartInfoOnMapChange(info);
	if(!server.prepareToStartGame() || !server.gh->sharedWorld)
		throw std::runtime_error("Failed to initialize WorldNine");
	for(const auto & [slot, ticket] : tickets)
		server.gh->sharedWorld->disconnect(slot);
	server.startGameImmediately();
	server.gh->sharedWorld->restore(directory);
}

void WorldSessions::accept(const NetworkConnectionPtr & socket)
{
	if(pending.size() >= SharedWorld::playerCount)
	{
		socket->close();
		return;
	}
	pending.emplace(socket, Pending{GameConnectionID::INVALID, std::chrono::steady_clock::now() + std::chrono::seconds(10)});
}

void WorldSessions::expire()
{
	for(auto it = pending.begin(); it != pending.end();)
	{
		if(it->second.until > std::chrono::steady_clock::now())
			++it;
		else
		{
			it->first->close();
			it = pending.erase(it);
		}
	}
}

bool WorldSessions::handshake(const NetworkConnectionPtr & socket, const std::vector<std::byte> & data)
{
	auto it = pending.find(socket);
	if(it == pending.end())
		return false;
	const auto reject = [&](){
		logNetwork->warn("WORLD rejected login");
		pending.erase(it);
		socket->close();
		return true;
	};

	// The first frame never enters VCMI serialization or lobby broadcasts.
	if(it->second.slot == GameConnectionID::INVALID)
	{
		for(const auto & [id, ticket] : tickets)
			if(data == ticket)
			{
				it->second.slot = id;
				return true;
			}
		return reject();
	}
	const auto slot = it->second.slot;
	for(const auto & other : server.activeConnections)
		if(other->connectionID == slot)
			return reject();

	auto link = std::make_shared<GameConnection>(socket);
	std::unique_ptr<CPack> packet;
	try
	{
		packet = link->retrievePack(data);
	}
	catch(const std::exception &)
	{
		return reject();
	}
	auto * hello = dynamic_cast<LobbyClientConnected *>(packet.get());
	if(!hello || hello->mode != EStartMode::NEW_GAME || hello->names.size() != 1
		|| hello->version != LobbyTopologyCapability::encode(ESerializationVersion::CURRENT))
		return reject();

	pending.erase(it);
	auto & world = *server.gh->sharedWorld;
	world.advance(SharedWorldPilot::Clock::now());
	link->uuid = hello->uuid;
	link->connectionID = slot;
	link->setSerializationVersion(ESerializationVersion::CURRENT);
	link->setToroidalTopologySupported(true);
	hello->clientId = slot;
	hello->hostClientId = GameConnectionID::INVALID;
	link->sendPack(*hello);
	link->enableFramedPackets();

	LobbyUpdateMapInfo map;
	map.mapInfo = server.mi;
	link->sendPack(map);
	LobbyUpdateState lobby;
	lobby.state = static_cast<const LobbyState &>(server);
	link->sendPack(lobby);
	link->sendPack(LobbyPrepareStartGame{});
	LobbyStartGame start;
	start.initializedStartInfo = std::make_shared<StartInfo>(*server.gh->gameState().getStartInfo());
	start.initializedStartInfo->mode = EStartMode::NEW_GAME;
	start.initializedGameState = server.gh->gs;
	link->sendPack(start);
	link->setCallback(server.gh->gameInfo());
	server.activeConnections.push_back(link);
	world.reconnect(slot);
	return true;
}

void WorldSessions::leave(const NetworkConnectionPtr & socket)
{
	pending.erase(socket);
	auto & links = server.activeConnections;
	auto found = std::find_if(links.begin(), links.end(), [&](const auto & c){ return c->isMyConnection(socket); });
	if(found == links.end())
		return;
	const auto slot = (*found)->connectionID;
	links.erase(found);
	server.gh->sharedWorld->disconnect(slot);
	logNetwork->info("WORLD online=%d", links.size());
}
