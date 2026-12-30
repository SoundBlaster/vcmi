/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "StdInc.h"
#include "NeuralMapWindow.h"

#include "../gui/Shortcut.h"
#include "../widgets/Buttons.h"
#include "../widgets/CTextInput.h"
#include "../widgets/Images.h"
#include "../widgets/GraphicalPrimitiveCanvas.h"
#include "../widgets/TextControls.h"

#include "../../lib/CRandomGenerator.h"
#include "../../lib/GameLibrary.h"
#include "../../lib/ScopeGuard.h"
#include "../../lib/VCMIDirs.h"
#include "../../lib/callback/EditorCallback.h"
#include "../../lib/filesystem/CMemoryBuffer.h"
#include "../../lib/filesystem/ResourcePath.h"
#include "../../lib/mapping/CMap.h"
#include "../../lib/mapping/CMapService.h"
#include "../../lib/mapping/MapFormatJson.h"
#include "../../lib/texts/CGeneralTextHandler.h"
#include "../../server/processors/NeuralMapGenerator.h"

#include <boost/filesystem/fstream.hpp>
#include <charconv>

namespace
{
void verifyMap(CMemoryBuffer & buffer, const CMap & map)
{
	EditorCallback reloadedCallback(nullptr);
	const auto & bytes = buffer.getBuffer();
	const auto reloaded = CMapService().loadMap(reinterpret_cast<const uint8_t *>(bytes.data()), static_cast<int>(buffer.getSize()), "neural.vmap", "", "", &reloadedCallback);
	if(!reloaded || !reloaded->toroidal || reloaded->width != map.width || reloaded->height != map.height)
		throw std::runtime_error("Invalid neural map after serialization");
}

std::string saveMap(CMemoryBuffer & buffer, uint32_t seed, int players)
{
	const auto & bytes = buffer.getBuffer();
	const auto directory = VCMIDirs::get().userDataPath() / "Maps" / "NeuralMaps";
	boost::filesystem::create_directories(directory);
	const auto temporary = directory / boost::filesystem::unique_path("%%%%-%%%%-%%%%-%%%%.tmp");
	const auto cleanup = vstd::makeScopeGuard([&temporary]()
	{
		boost::system::error_code error;
		boost::filesystem::remove(temporary, error);
		if(error)
			logGlobal->warn("Failed to remove %s: %s", temporary.string(), error.message());
	});
	boost::filesystem::ofstream output(temporary, std::ios::binary);
	output.exceptions(std::ios::failbit | std::ios::badbit);
	output.write(reinterpret_cast<const char *>(bytes.data()), buffer.getSize());
	output.close();

	const auto baseName = "Neural-" + std::to_string(seed) + "-" + std::to_string(players) + "P";
	for(int index = 1; ; ++index)
	{
		const auto fileName = baseName + (index == 1 ? "" : "-" + std::to_string(index)) + ".vmap";
		const auto destination = directory / fileName;
		if(boost::filesystem::copy_file(temporary, destination, boost::filesystem::copy_options::skip_existing))
			return ResourcePath("Maps/NeuralMaps/" + fileName, EResType::MAP).getName();
	}
}
}

NeuralMapWindow::NeuralMapWindow(std::function<void(const std::string &)> onGenerated)
	: CWindowObject(BORDERED)
	, onGenerated(std::move(onGenerated))
{
	OBJECT_CONSTRUCTION;

	pos.w = 408;
	pos.h = 260;
	updateShadow();
	center();

	const auto & texts = *LIBRARY->generaltexth;
	auto texture = std::make_shared<FilledTexturePlayerColored>(Rect(0, 0, pos.w, pos.h));
	texture->setPlayerColor(PlayerColor(1));
	widgets.push_back(texture);
	widgets.push_back(std::make_shared<CLabel>(204, 23, FONT_BIG, ETextAlignment::CENTER, Colors::YELLOW, texts.translate("vcmi.lobby.neuralMap.title")));
	widgets.push_back(std::make_shared<CLabel>(204, 49, FONT_MEDIUM, ETextAlignment::CENTER, Colors::WHITE, texts.translate("vcmi.lobby.neuralMap.size")));

	widgets.push_back(std::make_shared<CLabel>(22, 89, FONT_MEDIUM, ETextAlignment::CENTERLEFT, Colors::WHITE, texts.translate("vcmi.lobby.neuralMap.seed")));
	widgets.push_back(std::make_shared<TransparentFilledRectangle>(Rect(114, 75, 134, 28), ColorRGBA(0, 0, 0, 144), ColorRGBA(128, 128, 128, 128)));
	seedInput = std::make_shared<CTextInput>(Rect(118, 77, 126, 24), FONT_MEDIUM, ETextAlignment::CENTER, true);
	seedInput->setFilterCustom([](std::string & text, const std::string & oldText)
	{
		if(text.size() > 10 || text.find_first_not_of("0123456789") != std::string::npos)
			text = oldText;
	}, true);
	randomizeSeed();
	auto randomButton = std::make_shared<CButton>(Point(256, 78), AnimationPath::builtin("GSPBUT2"), CButton::tooltip(), [this](){ randomizeSeed(); });
	randomButton->setTextOverlay(texts.translate("vcmi.lobby.neuralMap.random"), FONT_SMALL, Colors::WHITE);
	widgets.push_back(randomButton);

	widgets.push_back(std::make_shared<CLabel>(22, 133, FONT_MEDIUM, ETextAlignment::CENTERLEFT, Colors::WHITE, texts.translate("vcmi.lobby.neuralMap.players")));
	previous = std::make_shared<CButton>(Point(114, 125), AnimationPath::builtin("SCNRBLF.DEF"), CButton::tooltip(), [this](){ setPlayers(players - 1); });
	next = std::make_shared<CButton>(Point(232, 125), AnimationPath::builtin("SCNRBRT.DEF"), CButton::tooltip(), [this](){ setPlayers(players + 1); });
	playerCount = std::make_shared<CLabel>(181, 133, FONT_MEDIUM, ETextAlignment::CENTER, Colors::YELLOW);
	setPlayers(players);

	status = std::make_shared<CLabel>(204, 178, FONT_SMALL, ETextAlignment::CENTER, Colors::WHITE, texts.translate("vcmi.lobby.neuralMap.hint"), pos.w - 24);

	auto createButton = std::make_shared<CButton>(Point(61, 215), AnimationPath::builtin("GSPBUT2"), CButton::tooltip(), [this](){ generate(); }, EShortcut::GLOBAL_ACCEPT);
	createButton->setTextOverlay(texts.translate("vcmi.lobby.neuralMap.generate"), FONT_SMALL, Colors::YELLOW);
	widgets.push_back(createButton);
	auto cancelButton = std::make_shared<CButton>(Point(217, 215), AnimationPath::builtin("GSPBUT2"), CButton::tooltip(), [this](){ close(); }, EShortcut::GLOBAL_CANCEL);
	cancelButton->setTextOverlay(texts.translate("vcmi.controllerPrompt.cancel"), FONT_SMALL, Colors::WHITE);
	widgets.push_back(cancelButton);
}

void NeuralMapWindow::setPlayers(int count)
{
	players = count;
	playerCount->setText(std::to_string(players));
	previous->block(players <= 2);
	next->block(players >= PlayerColor::PLAYER_LIMIT_I);
}

void NeuralMapWindow::randomizeSeed()
{
	seedInput->setText(std::to_string(CRandomGenerator::getDefault().nextInt64(std::numeric_limits<uint32_t>::max())));
}

void NeuralMapWindow::generate()
{
	const auto & text = seedInput->getText();
	const auto result = std::from_chars(text.data(), text.data() + text.size(), seed);
	if(result.ec != std::errc() || result.ptr != text.data() + text.size())
	{
		status->setText(LIBRARY->generaltexth->translate("vcmi.lobby.neuralMap.invalidSeed"));
		return;
	}

	status->setText(LIBRARY->generaltexth->translate("vcmi.lobby.neuralMap.generating"));
	for(auto * child : children)
		child->setInputEnabled(false);
	waitingForRedraw = true;
	addUsedEvents(TIME);
}

void NeuralMapWindow::tick(uint32_t)
{
	if(waitingForRedraw)
	{
		waitingForRedraw = false;
		return;
	}
	removeUsedEvents(TIME);

	std::string fileURI;
	std::string errorID = "vcmi.lobby.neuralMap.failed";
	try
	{
		EditorCallback callback(nullptr);
		auto map = RegionalExploration::generateNeuralMap(&callback, seed, players);
		errorID = "vcmi.lobby.neuralMap.invalidMap";
		CMemoryBuffer buffer;
		{
			CMapSaverJson saver(&buffer);
			saver.saveMap(map);
		}
		verifyMap(buffer, *map);
		errorID = "vcmi.lobby.neuralMap.saveFailed";
		fileURI = saveMap(buffer, seed, players);
	}
	catch(const std::exception & error)
	{
		logGlobal->error("Neural map generation failed for seed %u and %d players: %s", seed, players, error.what());
		status->setText(LIBRARY->generaltexth->translate(errorID));
		for(auto * child : children)
			child->setInputEnabled(true);
		return;
	}

	close();
	onGenerated(fileURI);
}
