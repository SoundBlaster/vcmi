/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include "../windows/CWindowObject.h"

class CLabel;
class CTextInput;
class CButton;

class NeuralMapWindow final : public CWindowObject
{
	std::vector<std::shared_ptr<CIntObject>> widgets;
	std::shared_ptr<CTextInput> seedInput;
	std::shared_ptr<CLabel> playerCount;
	std::shared_ptr<CLabel> status;
	std::shared_ptr<CButton> previous;
	std::shared_ptr<CButton> next;
	std::function<void(const std::string &)> onGenerated;

	int players = 2;
	uint32_t seed = 0;
	bool waitingForRedraw = false;

	void setPlayers(int count);
	void randomizeSeed();
	void generate();
	void tick(uint32_t msPassed) override;

public:
	explicit NeuralMapWindow(std::function<void(const std::string &)> onGenerated);
};
