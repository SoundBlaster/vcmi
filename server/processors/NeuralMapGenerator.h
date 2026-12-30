/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include <cstdint>
#include <memory>

class CMap;
class IGameInfoCallback;

namespace RegionalExploration
{
std::unique_ptr<CMap> generateNeuralMap(IGameInfoCallback * callback, uint32_t seed, int players);
}
