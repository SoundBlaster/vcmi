/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include "../../lib/network/NetworkInterface.h"
#include "../../lib/serializer/GameConnectionID.h"

class CVCMIServer;

/// Private WorldNine roster. Each account keeps a stable slot across transports.
class WorldSessions
{
	struct Pending
	{
		GameConnectionID slot = GameConnectionID::INVALID;
		std::chrono::steady_clock::time_point until;
	};
	CVCMIServer & server;
	std::map<GameConnectionID, std::vector<std::byte>> tickets;
	std::map<NetworkConnectionPtr, Pending> pending;

public:
	WorldSessions(CVCMIServer & server, const std::string & directory);
	void accept(const NetworkConnectionPtr & socket);
	bool handshake(const NetworkConnectionPtr & socket, const std::vector<std::byte> & data);
	void leave(const NetworkConnectionPtr & socket);
	void expire();
};
