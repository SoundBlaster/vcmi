/*
 * CAdventureMapWidget.cpp, part of VCMI engine
 *
 * Authors: listed in file AUTHORS in main folder
 *
 * License: GNU General Public License v2.0 or later
 * Full text of license available in license.txt file, in main folder
 *
 */
#include "StdInc.h"
#include "AdventureMapWidget.h"

#include "AdventureMapShortcuts.h"
#include "CInfoBar.h"
#include "CList.h"
#include "CMinimap.h"
#include "CResDataBar.h"
#include "AdventureState.h"

#include "../GameEngine.h"
#include "../GameInstance.h"
#include "../gui/Shortcut.h"
#include "../mapView/MapView.h"
#include "../mapView/mapHandler.h"
#include "../windows/TownDiplomacyWindow.h"
#include "render/AssetGenerator.h"
#include "render/IImage.h"
#include "render/IRenderHandler.h"
#include "../widgets/Buttons.h"
#include "../widgets/Images.h"
#include "../widgets/TextControls.h"

#include "../CPlayerInterface.h"
#include "../PlayerLocalState.h"

#include "../../lib/GameLibrary.h"
#include "../../lib/callback/CCallback.h"
#include "../../lib/constants/StringConstants.h"
#include "../../lib/mapping/CMapHeader.h"
#include "../../lib/mapping/CMap.h"
#include "../../lib/mapping/TownDiplomacy.h"
#include "../../lib/filesystem/ResourcePath.h"
#include "../../lib/entities/ResourceTypeHandler.h"
#include "../../lib/MapLayerHandler.h"

#include "render/Canvas.h"
#include "render/Colors.h"
#include "render/EFont.h"
#include "render/IFont.h"
#include "../gui/TextAlignment.h"
#include "../../lib/networkPacks/SharedWorldOrder.h"
#include "../../lib/mapObjects/CGHeroInstance.h"

namespace
{
class WorldPanel final : public CIntObject
{
public:
	WorldPanel() : CIntObject(LCLICK, Point(13, 13))
	{
		pos.w = 356;
		pos.h = 108;
	}

	void clickReleased(const Point & cursor, bool lastActivated) override
	{
		if(!lastActivated || GAME->interface()->isHeroMoving())
			return;
		const auto & towns = GAME->interface()->localState->getOwnedTowns();
		if(!towns.empty() && cursor.y >= pos.y + 108 && cursor.y < pos.y + 134)
			GAME->interface()->openTownWindow(towns.front());
		else if(cursor.x >= pos.x + 224 && cursor.y < pos.y + 79 && !GAME->interface()->worldStatus()["bought"].Bool())
			GAME->interface()->sendWorldOrder(std::nullopt);
	}

	void show(Canvas & to) override
	{
		showAll(to);
	}

	void showAll(Canvas & to) override
	{
		const auto * player = GAME->interface();
		if(!player || !player->worldNumber)
			return;
		const auto & status = player->worldStatus();
		const auto label = [](const std::string & key){ return GAME->translator().translate("vcmi.world." + key); };
		const auto number = std::to_string(player->worldNumber);
		const auto online = std::to_string(status["online"].Integer());
		const auto owner = status["owner"].Integer();
		const bool hasTown = !player->localState->getOwnedTowns().empty();
		const auto & passage = status["passage"].String();
		pos.h = (hasTown ? 140 : 108) + (passage.empty() ? 0 : 24);
		const auto pos0 = pos.topLeft();
		const auto gold = ColorRGBA(247, 204, 110);
		to.drawColor(pos, ColorRGBA(24, 26, 35));
		to.drawBorder(pos, ColorRGBA(150, 117, 68), 2);
		to.drawText(pos0 + Point(10, 6), FONT_SMALL, gold, ETextAlignment::TOPLEFT,
			label("player") + " " + number + "    " + label("online") + " " + online + "/" + std::to_string(SharedWorld::playerCount));
		to.drawText(pos0 + Point(10, 25), FONT_SMALL, Colors::WHITE, ETextAlignment::TOPLEFT,
			label("dawn") + " " + std::to_string(status["seconds"].Integer()) + " " + label("seconds"));
		to.drawText(pos0 + Point(10, 44), FONT_SMALL, Colors::WHITE, ETextAlignment::TOPLEFT,
			(owner ? label("mine") + " " + std::to_string(owner) : label("free")));
		if(const auto * hero = player->localState->getCurrentHero())
		{
			const bool blocked = status["blocked"].Bool();
			const bool busy = blocked && status["busy"].Bool();
			const bool unavailable = busy || (blocked && status["unavailable"].Bool());
			const auto & visit = status["visit"].String();
			const auto warning = ColorRGBA(255, 166, 127);
			to.drawText(pos0 + Point(10, 63), FONT_SMALL, blocked && !unavailable ? warning : Colors::WHITE, ETextAlignment::TOPLEFT,
				label(blocked && !unavailable ? "blocked" : "moves") + " " + std::to_string(hero->movementPointsRemaining()));
			to.drawColor(Rect(pos.x + 6, pos.y + 82, 344, 1), ColorRGBA(102, 84, 60));
			if(unavailable || status["expired"].Bool())
			{
				const auto seconds = status["reservedSeconds"].Integer();
				auto message = label(unavailable ? "unavailable" : "expired");
				if(busy)
					message = seconds > 0 ? label("reserved") + " " + std::to_string(seconds) + " " + label("seconds") : label("busy");
				to.drawText(pos0 + Point(10, 85), FONT_SMALL, warning, ETextAlignment::TOPLEFT, message);
			}
			else
			{
				const auto & font = ENGINE->renderHandler().loadFont(FONT_SMALL);
				const auto stats = visit == "vcmi.world.guildVisit" || visit == "vcmi.world.rested"
					? label("mana") + " " + std::to_string(hero->mana) + "/" + std::to_string(hero->manaLimit())
					: label("luck") + " " + std::to_string(hero->luckVal()) + "   " + label("morale") + " " + std::to_string(hero->moraleVal());
				const auto name = visit.empty() ? std::string() : GAME->translator().translate(visit);
				const int statsX = pos.w - 10 - static_cast<int>(font->getStringWidth(stats));
				if(!name.empty())
					to.drawText(pos0 + Point(10, 85), FONT_SMALL, gold, ETextAlignment::TOPLEFT, name);
				if(static_cast<int>(font->getStringWidth(name)) + 16 < statsX)
					to.drawText(pos0 + Point(statsX, 85), FONT_SMALL, Colors::WHITE, ETextAlignment::TOPLEFT, stats);
			}
		}
		if(!passage.empty())
			to.drawText(pos0 + Point(10, pos.h - 22), FONT_SMALL, gold, ETextAlignment::TOPLEFT, label("passage") + " " + passage);
		if(hasTown)
		{
			const Rect townButton(pos.x + 6, pos.y + 108, pos.w - 12, 26);
			to.drawColor(townButton, ColorRGBA(46, 63, 77));
			to.drawBorder(townButton, gold);
			to.drawText(pos0 + Point(15, 112), FONT_SMALL, Colors::WHITE, ETextAlignment::TOPLEFT, label("enterTown"));
			const auto income = "+" + std::to_string(status["townGold"].Integer()) + " " + label("perDay");
			const auto & font = ENGINE->renderHandler().loadFont(FONT_SMALL);
			const int left = pos.w - 15 - static_cast<int>(font->getStringWidth(income));
			to.drawText(pos0 + Point(left, 112), FONT_SMALL, gold, ETextAlignment::TOPLEFT, income);
		}
		const bool bought = status["bought"].Bool();
		const Rect button(pos.x + 224, pos.y + 6, 126, 73);
		to.drawColor(button, bought ? ColorRGBA(49, 53, 54) : ColorRGBA(32, 84, 68));
		to.drawBorder(button, bought ? ColorRGBA(115, 110, 99) : gold);
		to.drawText(pos0 + Point(287, 32), FONT_SMALL, Colors::WHITE, ETextAlignment::CENTER, label("march") + " +" + std::to_string(SharedWorld::extraMovement));
		to.drawText(pos0 + Point(287, 52), FONT_SMALL, gold, ETextAlignment::CENTER, bought ? label("bought") : std::to_string(SharedWorld::marchPrice) + " " + label("gold"));
	}
};
}

AdventureMapWidget::AdventureMapWidget( std::shared_ptr<AdventureMapShortcuts> shortcuts )
	: shortcuts(shortcuts)
	, mapLevel(0)
{
	pos.x = pos.y = 0;
	pos.w = ENGINE->screenDimensions().x;
	pos.h = ENGINE->screenDimensions().y;

	REGISTER_BUILDER("adventureInfobar",            &AdventureMapWidget::buildInfobox             );
	REGISTER_BUILDER("adventureMapImage",           &AdventureMapWidget::buildMapImage            );
	REGISTER_BUILDER("adventureMapButton",          &AdventureMapWidget::buildMapButton           );
	REGISTER_BUILDER("adventureMapContainer",       &AdventureMapWidget::buildMapContainer        );
	REGISTER_BUILDER("adventureMapGameArea",        &AdventureMapWidget::buildMapGameArea         );
	REGISTER_BUILDER("adventureMapHeroList",        &AdventureMapWidget::buildMapHeroList         );
	REGISTER_BUILDER("adventureMapIcon",            &AdventureMapWidget::buildMapIcon             );
	REGISTER_BUILDER("adventureMapTownList",        &AdventureMapWidget::buildMapTownList         );
	REGISTER_BUILDER("adventureMinimap",            &AdventureMapWidget::buildMinimap             );
	REGISTER_BUILDER("adventureResourceDateBar",    &AdventureMapWidget::buildResourceDateBar     );
	REGISTER_BUILDER("adventureStatusBar",          &AdventureMapWidget::buildStatusBar           );
	REGISTER_BUILDER("adventurePlayerTexture",      &AdventureMapWidget::buildTexturePlayerColored);
	REGISTER_BUILDER("adventureResourceAdditional", &AdventureMapWidget::buildResourceAdditional  );

	for (const auto & entry : shortcuts->getShortcuts())
		addShortcut(entry.shortcut, entry.callback);

	const JsonNode config(JsonPath::builtin(pos.w < pos.h && settings["video"]["allowPortrait"].Bool() ? "config/widgets/adventureMapPortrait.json" : "config/widgets/adventureMap.json"));

	for(const auto & entry : config["options"]["imagesPlayerColored"].Vector())
		playerColoredImages.push_back(ImagePath::fromJson(entry));

	build(config);
	addUsedEvents(KEYBOARD);

	if(GAME->interface() && GAME->interface()->worldNumber)
	{
		OBJECT_CONSTRUCTION;
		worldPanel = std::make_shared<WorldPanel>();
	}
	else if(TownDiplomacy::enabled(*GAME->map().getMap()))
	{
		OBJECT_CONSTRUCTION;
		townDiplomacyOverlay = std::make_shared<CAdventureMapOverlayWidget>();
		{
			OBJECT_CONSTRUCTION_TARGETED(townDiplomacyOverlay.get());
			townDiplomacyButton = std::make_shared<CButton>(Point(16, 16), AnimationPath::builtin("settingsWindow/button80"),
				CButton::tooltip(GAME->translator().translate("vcmi.townGate.diplomacyTitle")), showTownDiplomacy);
		}
		updateTownDiplomacyButton();
	}

	updateMapLayerButtonIcon();
	updateMapLayerButtonsHelp();
}

void AdventureMapWidget::onMapViewMoved(const Rect & visibleArea, int newMapLevel)
{
	if(mapLevel == newMapLevel)
		return;

	mapLevel = newMapLevel;
	updateActiveState();
}

Rect AdventureMapWidget::readSourceArea(const JsonNode & source, const JsonNode & sourceCommon)
{
	const auto & input = source.isNull() ? sourceCommon : source;

	return readArea(input, Rect(Point(0, 0), Point(800, 600)));
}

Rect AdventureMapWidget::readTargetArea(const JsonNode & source)
{
	if(subwidgetSizes.empty())
		return readArea(source, pos);
	return readArea(source, subwidgetSizes.back());
}

Rect AdventureMapWidget::readArea(const JsonNode & source, const Rect & boundingBox)
{
	const auto & object = source.Struct();

	if(object.count("left") + object.count("width") + object.count("right") != 2)
		logGlobal->error("Invalid area definition in widget! Unable to load width!");

	if(object.count("top") + object.count("height") + object.count("bottom") != 2)
		logGlobal->error("Invalid area definition in widget! Unable to load height!");

	int left = source["left"].Integer();
	int width = source["width"].Integer();
	int right = source["right"].Integer();

	int top = source["top"].Integer();
	int height = source["height"].Integer();
	int bottom = source["bottom"].Integer();

	Point topLeft(left, top);
	Point dimensions(width, height);

	if(source["left"].isNull())
		topLeft.x = boundingBox.w - right - width;

	if(source["width"].isNull())
		dimensions.x = boundingBox.w - right - left;

	if(source["top"].isNull())
		topLeft.y = boundingBox.h - bottom - height;

	if(source["height"].isNull())
		dimensions.y = boundingBox.h - bottom - top;

	return Rect(topLeft + boundingBox.topLeft(), dimensions);
}

std::shared_ptr<CIntObject> AdventureMapWidget::buildInfobox(const JsonNode & input)
{
	Rect area = readTargetArea(input["area"]);
	infoBar = std::make_shared<CInfoBar>(area);
	return infoBar;
}

std::shared_ptr<CIntObject> AdventureMapWidget::buildMapImage(const JsonNode & input)
{
	Rect targetArea = readTargetArea(input["area"]);
	Rect sourceArea = readSourceArea(input["sourceArea"], input["area"]);
	ImagePath path = ImagePath::fromJson(input["image"]);

	if (vstd::contains(playerColoredImages, path))
		return std::make_shared<FilledTexturePlayerIndexed>(path, targetArea, sourceArea);
	else
		return std::make_shared<CFilledTexture>(path, targetArea, sourceArea);
}

std::shared_ptr<CIntObject> AdventureMapWidget::buildMapButton(const JsonNode & input)
{
	auto position = readTargetArea(input["area"]);
	auto image = AnimationPath::fromJson(input["image"]);
	auto help = readHintText(input["help"]);
	bool playerColored = input["playerColored"].Bool();
	// Store default image path for buttonLayerOther (used to restore when no custom icon is set)
	if (input["name"].String() == "buttonLayerOther")
	{
		defaultLayerOtherImage = input["image"].String();
		defaultLayerOtherGenerateSmall = input["generateSmall"].Bool();
	}
	if(!input["generateFromBaseImage"].isNull())
	{
		bool small = input["generateSmall"].Bool();
		auto assetGenerator = ENGINE->renderHandler().getAssetGenerator();
		auto layout = assetGenerator->createAdventureMapButton(ImagePath::fromJson(input["generateFromBaseImage"]), small);
		assetGenerator->addAnimationFile(AnimationPath::builtin("SPRITES/" + input["image"].String()), layout);
		ENGINE->renderHandler().updateGeneratedAssets();
	}

	auto button = std::make_shared<CButton>(position.topLeft(), image, help, 0, EShortcut::NONE, playerColored);

	loadButtonBorderColor(button, input["borderColor"]);
	loadButtonHotkey(button, input["hotkey"]);

	return button;
}

std::shared_ptr<CIntObject> AdventureMapWidget::buildMapContainer(const JsonNode & input)
{
	auto position = readTargetArea(input["area"]);
	std::shared_ptr<CAdventureMapContainerWidget> result;

	if (!input["exists"].isNull())
	{
		if (!input["exists"]["heightMin"].isNull() && input["exists"]["heightMin"].Integer() >= pos.h)
			return nullptr;
		if (!input["exists"]["heightMax"].isNull() && input["exists"]["heightMax"].Integer() < pos.h)
			return nullptr;
		if (!input["exists"]["widthMin"].isNull() && input["exists"]["widthMin"].Integer() >= pos.w)
			return nullptr;
		if (!input["exists"]["widthMax"].isNull() && input["exists"]["widthMax"].Integer() < pos.w)
			return nullptr;
	}

	if (input["overlay"].Bool())
		result = std::make_shared<CAdventureMapOverlayWidget>();
	else
		result = std::make_shared<CAdventureMapContainerWidget>();

	result->disableCondition = input["hideWhen"].String();

	result->moveBy(position.topLeft());
	subwidgetSizes.push_back(position);
	for(const auto & entry : input["items"].Vector())
	{
		auto widget = buildWidget(entry);

		addWidget(entry["name"].String(), widget);
		result->ownedChildren.push_back(widget);

		// FIXME: remove cast and replace it with better check
		if (std::dynamic_pointer_cast<CLabel>(widget) || std::dynamic_pointer_cast<CLabelGroup>(widget))
			result->addChild(widget.get(), true);
		else
			result->addChild(widget.get(), false);
	}
	subwidgetSizes.pop_back();

	return result;
}

std::shared_ptr<CIntObject> AdventureMapWidget::buildMapGameArea(const JsonNode & input)
{
	Rect area = readTargetArea(input["area"]);
	mapView = std::make_shared<MapView>(area.topLeft(), area.dimensions());
	return mapView;
}

std::shared_ptr<CIntObject> AdventureMapWidget::buildMapHeroList(const JsonNode & input)
{
	Rect area = readTargetArea(input["area"]);
	subwidgetSizes.push_back(area);

	Rect item = readTargetArea(input["item"]);

	Point itemOffset(input["itemsOffset"]["x"].Integer(), input["itemsOffset"]["y"].Integer());
	int itemsCount = input["itemsCount"].Integer();

	auto result = std::make_shared<CHeroList>(itemsCount, area, item.topLeft() - area.topLeft(), itemOffset, GAME->interface()->localState->getWanderingHeroes().size());


	if(!input["scrollUp"].isNull())
		result->setScrollUpButton(std::dynamic_pointer_cast<CButton>(buildMapButton(input["scrollUp"])));

	if(!input["scrollDown"].isNull())
		result->setScrollDownButton(std::dynamic_pointer_cast<CButton>(buildMapButton(input["scrollDown"])));

	subwidgetSizes.pop_back();

	heroList = result;
	return result;
}

std::shared_ptr<CIntObject> AdventureMapWidget::buildMapIcon(const JsonNode & input)
{
	Rect area = readTargetArea(input["area"]);
	size_t index = input["index"].Integer();
	size_t perPlayer = input["perPlayer"].Integer();

	return std::make_shared<CAdventureMapIcon>(area.topLeft(), AnimationPath::fromJson(input["image"]), index, perPlayer);
}

std::shared_ptr<CIntObject> AdventureMapWidget::buildMapTownList(const JsonNode & input)
{
	Rect area = readTargetArea(input["area"]);
	subwidgetSizes.push_back(area);

	Rect item = readTargetArea(input["item"]);
	Point itemOffset(input["itemsOffset"]["x"].Integer(), input["itemsOffset"]["y"].Integer());
	int itemsCount = input["itemsCount"].Integer();

	auto result = std::make_shared<CTownList>(itemsCount, area, item.topLeft() - area.topLeft(), itemOffset, GAME->interface()->localState->getOwnedTowns().size());


	if(!input["scrollUp"].isNull())
		result->setScrollUpButton(std::dynamic_pointer_cast<CButton>(buildMapButton(input["scrollUp"])));

	if(!input["scrollDown"].isNull())
		result->setScrollDownButton(std::dynamic_pointer_cast<CButton>(buildMapButton(input["scrollDown"])));

	subwidgetSizes.pop_back();

	townList = result;
	return result;
}

std::shared_ptr<CIntObject> AdventureMapWidget::buildMinimap(const JsonNode & input)
{
	Rect area = readTargetArea(input["area"]);
	minimap = std::make_shared<CMinimap>(area);
	return minimap;
}

std::shared_ptr<CIntObject> AdventureMapWidget::buildResourceDateBar(const JsonNode & input)
{
	Rect area = readTargetArea(input["area"]);
	auto image = ImagePath::fromJson(input["image"]);

	auto result = std::make_shared<CResDataBar>(image, area.topLeft());

	for (const auto & i : LIBRARY->resourceTypeHandler->getAllObjects())
	{
		const auto & node = input[i.toResource()->getJsonKey()];

		if(node.isNull())
			continue;

		result->setResourcePosition(i, Point(node["x"].Integer(), node["y"].Integer()));
	}

	result->setDatePosition(Point(input["date"]["x"].Integer(), input["date"]["y"].Integer()));

	return result;
}

std::shared_ptr<CIntObject> AdventureMapWidget::buildStatusBar(const JsonNode & input)
{
	Rect area = readTargetArea(input["area"]);
	auto image = ImagePath::fromJson(input["image"]);

	auto background = std::make_shared<CFilledTexture>(image, area);

	return CGStatusBar::create(background);
}

std::shared_ptr<CIntObject> AdventureMapWidget::buildTexturePlayerColored(const JsonNode & input)
{
	logGlobal->debug("Building widget CFilledTexture");
	Rect area = readTargetArea(input["area"]);
	return std::make_shared<FilledTexturePlayerColored>(area);
}

std::shared_ptr<CIntObject> AdventureMapWidget::buildResourceAdditional(const JsonNode & input)
{
	OBJECT_CONSTRUCTION;

	logGlobal->debug("Building widget ResourceAdditional");
	Rect area = readTargetArea(input["area"]);
	auto obj = std::make_shared<CIntObject>();

	int remainingSpace = area.w;
	int resElementSize = 84;
	int fitOffset = 2;
	for(const auto & resource : LIBRARY->resourceTypeHandler->getAllObjects())
	{
		if(resource.getNum() < GameConstants::RESOURCE_QUANTITY)
			continue;

		if(remainingSpace < resElementSize)
			break;

		auto res = std::make_shared<CResDataBar>(ImagePath::builtin("ResBarElement"), area.topRight() + Point(remainingSpace - area.w - resElementSize + fitOffset, 0));
		res->setResourcePosition(resource, Point(35, 3));
		addWidget("", res);
		obj->addChild(res.get());

		auto resIcon = std::make_shared<CAnimImage>(AnimationPath::builtin("SMALRES"), GameResID(resource), 0, res->pos.x + 4, res->pos.y + 2);
		addWidget("", resIcon);
		obj->addChild(resIcon.get());

		remainingSpace -= resElementSize;
	}
	
	area.w = remainingSpace + fitOffset;
	auto texture = std::make_shared<FilledTexturePlayerColored>(area);
	addWidget("", texture);
	obj->addChild(texture.get());

	return obj;
}

std::shared_ptr<CHeroList> AdventureMapWidget::getHeroList()
{
	return heroList;
}

std::shared_ptr<CTownList> AdventureMapWidget::getTownList()
{
	return townList;
}

std::shared_ptr<CMinimap> AdventureMapWidget::getMinimap()
{
	return minimap;
}

std::shared_ptr<MapView> AdventureMapWidget::getMapView()
{
	return mapView;
}

std::shared_ptr<CInfoBar> AdventureMapWidget::getInfoBar()
{
	return infoBar;
}

void AdventureMapWidget::setPlayerColor(const PlayerColor & player)
{
	setPlayerChildren(this, player);
}

void AdventureMapWidget::setPlayerChildren(CIntObject * widget, const PlayerColor & player)
{
	for(auto & entry : widget->children)
	{
		auto container = dynamic_cast<CAdventureMapContainerWidget *>(entry);
		auto icon = dynamic_cast<CAdventureMapIcon *>(entry);
		auto button = dynamic_cast<CButton *>(entry);
		auto resDataBar = dynamic_cast<CResDataBar *>(entry);
		auto textureColored = dynamic_cast<FilledTexturePlayerColored *>(entry);
		auto textureIndexed = dynamic_cast<FilledTexturePlayerIndexed *>(entry);

		if(button)
			button->setPlayerColor(player);

		if(resDataBar)
			resDataBar->setPlayerColor(player);

		if(icon)
			icon->setPlayerColor(player);

		if(container)
			setPlayerChildren(container, player);

		if(textureColored)
			textureColored->setPlayerColor(player);

		if(textureIndexed)
			textureIndexed->setPlayerColor(player);

		if(entry)
			setPlayerChildren(entry, player);
	}

	redraw();
}

CAdventureMapIcon::CAdventureMapIcon(const Point & position, const AnimationPath & animation, size_t index, size_t iconsPerPlayer)
	: index(index)
	, iconsPerPlayer(iconsPerPlayer)
{
	OBJECT_CONSTRUCTION;
	pos += position;
	image = std::make_shared<CAnimImage>(animation, index);
}

void CAdventureMapIcon::setPlayerColor(const PlayerColor & player)
{
	image->setFrame(index + player.getNum() * iconsPerPlayer);
}

void CAdventureMapOverlayWidget::show(Canvas & to)
{
	CIntObject::showAll(to);
}

void AdventureMapWidget::updateActiveStateChildren(CIntObject * widget)
{
	for(auto & entry : widget->children)
	{
		auto container = dynamic_cast<CAdventureMapContainerWidget *>(entry);

		if (container)
		{
			if (container->disableCondition == "heroAwake")
				container->setEnabled(!shortcuts->optionHeroSleeping());

			if (container->disableCondition == "heroSleeping")
				container->setEnabled(shortcuts->optionHeroSleeping());

			if (container->disableCondition == "heroGround")
				container->setEnabled(!shortcuts->optionHeroBoat(EPathfindingLayer::SAIL) && !shortcuts->optionHeroBoat(EPathfindingLayer::AIR) && !shortcuts->optionHeroBoat(EPathfindingLayer::AVIATE));

			if (container->disableCondition == "heroBoat")
				container->setEnabled(shortcuts->optionHeroBoat(EPathfindingLayer::SAIL));

			if (container->disableCondition == "heroAirship")
				container->setEnabled(shortcuts->optionHeroBoat(EPathfindingLayer::AVIATE));

			if (container->disableCondition == "mapViewMode")
				container->setEnabled(shortcuts->optionInWorldView());

			if (container->disableCondition == "worldViewMode")
				container->setEnabled(!shortcuts->optionInWorldView());

			const auto & mapLayers = GAME->interface()->cb->getMapHeader()->mapLayers;
			MapLayerId currentLayer = mapLayers.at(shortcuts->optionMapLevel());

			int mapLevelNext = (shortcuts->optionMapLevel() + 1) % GAME->interface()->cb->getMapHeader()->levels();
			MapLayerId nextLayer = mapLayers.at(mapLevelNext);

			if (container->disableCondition == "mapLayerSurface")
				container->setEnabled(currentLayer == MapLayerId::SURFACE);
			else if (container->disableCondition == "mapLayerUnderground")
				container->setEnabled(nextLayer == MapLayerId::SURFACE);
			else if (container->disableCondition == "mapLayerOther")
				container->setEnabled(nextLayer != MapLayerId::SURFACE && nextLayer != MapLayerId::UNDERGROUND);

			updateActiveStateChildren(container);
		}
	}
}

void AdventureMapWidget::updateActiveState()
{
	updateMapLayerButtonIcon();
	updateActiveStateChildren(this);

	for (auto entry: shortcuts->getShortcuts())
		setShortcutBlocked(entry.shortcut, !entry.isEnabled);

	updateMapLayerButtonsHelp();
	updateTownDiplomacyButton();
}

void AdventureMapWidget::updateTownDiplomacyButton()
{
	if(!townDiplomacyButton || !GAME->interface() || !GAME->interface()->cb)
		return;
	const auto & map = *GAME->map().getMap();
	const auto player = GAME->interface()->playerID;
	const auto day = GAME->interface()->cb->getCalendar().getCurrentDay();
	const TownDiplomacy::GateState state(map);
	const auto count = std::count_if(state.invitations.begin(), state.invitations.end(), [&](const TownDiplomacy::Invitation & invitation)
	{
		return invitation.isCurrent(map, day) && ((invitation.host == player && !invitation.approved)
			|| (invitation.visitor == player && invitation.approved));
	});
	auto label = GAME->translator().translate("vcmi.townGate.button");
	if(count)
		label += " (" + std::to_string(count) + ")";
	if(label == townDiplomacyLabel)
		return;
	townDiplomacyLabel = label;
	townDiplomacyButton->setTextOverlay(label, FONT_SMALL, count ? Colors::YELLOW : Colors::WHITE);
	townDiplomacyButton->redraw();
}

void AdventureMapWidget::updateMapLayerButtonsHelp()
{
	if(!settings["general"]["enableUiEnhancements"].Bool())
		return;

	int mapLevelNext = (mapLevel + 1) % GAME->interface()->cb->getMapHeader()->levels();
	auto currentLevel = GAME->interface()->cb->getMapHeader()->mapLayers.at(mapLevel);
	auto nextLevel = GAME->interface()->cb->getMapHeader()->mapLayers.at(mapLevelNext);

	for (auto & widgetname : { "buttonUnderground", "buttonSurface", "buttonLayerOther" })
	{
		if (auto w = widget<CButton>(widgetname))
		{
			auto replaceText = [&](auto & text){
				text.replaceTextID(currentLevel.toEntity(LIBRARY)->getNameTextID());
				text.replaceNumber(mapLevel);
				text.replaceTextID(nextLevel.toEntity(LIBRARY)->getNameTextID());
				text.replaceNumber(mapLevelNext);
			};
			auto hoverText = MetaString::createFromTextID("vcmi.adventureMap.layer.hover");
			replaceText(hoverText);
			auto helpText = MetaString::createFromTextID("vcmi.adventureMap.layer.help");
			replaceText(helpText);
			w->setHelp({hoverText.toString(&GAME->translator()), helpText.toString(&GAME->translator())});
			
			// Refresh hover state using current cursor position so statusbar updates immediately
			Point cursor = ENGINE->getCursorPosition();
			bool inside = w->pos.isInside(cursor);
			w->hover(inside);
		}
	}
}

void AdventureMapWidget::updateMapLayerButtonIcon()
{
	int mapLevelNext = (mapLevel + 1) % GAME->interface()->cb->getMapHeader()->levels();
	auto nextLevel = GAME->interface()->cb->getMapHeader()->mapLayers.at(mapLevelNext);
	auto nextLayerType = nextLevel.toEntity(LIBRARY);
	auto layerIcon = nextLayerType->getIcon();

	for (auto & widgetName : { "buttonLayerOther", "worldViewOther" })
	{
		if (auto w = widget<CButton>(widgetName))
		{
			AnimationPath targetAnim;
			if (!layerIcon.empty())
			{
				std::string animName = "adventureLayersButton_" + layerIcon;
				targetAnim = AnimationPath::builtin(animName);
				auto assetGenerator = ENGINE->renderHandler().getAssetGenerator();
				auto animationPath = AnimationPath::builtin("SPRITES/" + animName);
				if (!assetGenerator->hasAnimationFile(animationPath))
				{
					auto layout = assetGenerator->createAdventureMapButton(ImagePath::builtin(layerIcon), defaultLayerOtherGenerateSmall);
					assetGenerator->addAnimationFile(animationPath, layout);
					ENGINE->renderHandler().updateGeneratedAssets();
				}
			}
			else if (!defaultLayerOtherImage.empty())
				targetAnim = AnimationPath::builtin(defaultLayerOtherImage);
			if (!targetAnim.empty())
				w->setImage(targetAnim, true);
		}
	}
}
