/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

class CGameHandler;
class CGHeroInstance;
class int3;

void tryPlaceFogMine(CGameHandler & game, const CGHeroInstance & hero, const int3 & destination, const std::set<int3> & revealed);
