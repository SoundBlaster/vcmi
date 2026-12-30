/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include <cstdint>
#include <string>

namespace RegionalExploration
{
/// Generate a 12x12 toroidal regionalTerrainV1 grid in row-major order.
std::string generateTerrainPlan(uint32_t seed);
}
