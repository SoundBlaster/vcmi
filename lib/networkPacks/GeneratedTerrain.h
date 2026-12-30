/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include "NetPacksBase.h"
#include "../int3.h"

struct GeneratedCell
{
	int3 pos;
	uint8_t land = 0; ///< HeroesMaps terrain token
	uint8_t road = 0; ///< NESW connections in the low nibble and access trails in the high nibble
	uint8_t mark = 0; ///< Original object class, retained after collection
	uint8_t view = 0;

	uint8_t modelRoadMask() const { return road & 15; }
	uint8_t renderedRoadMask() const { return modelRoadMask() | (road >> 4); }
	void addTrailEdges(uint8_t edges) { road |= edges << 4; }

	template<typename Handler> void serialize(Handler & h)
	{
		h & pos & land & road & mark & view;
	}
};

struct DLL_LINKAGE GeneratedTerrain : public CPackForClient
{
	std::vector<GeneratedCell> cells;
	void visitTyped(ICPackVisitor & visitor) override;
	template<typename Handler> void serialize(Handler & h) { h & cells; }
};
