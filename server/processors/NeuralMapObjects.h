/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include <cstdint>

class CMap;

namespace RegionalExploration
{
class Layout;

void populateNeuralMap(CMap & map, const Layout & layout, uint32_t seed, int players);
}
