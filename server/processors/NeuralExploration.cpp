/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "../StdInc.h"
#include "NeuralExploration.h"
#include "RegionalLayout.h"
#include "../CGameHandler.h"
#include "../../lib/CConfigHandler.h"
#include "../../lib/CCreatureHandler.h"
#include "../../lib/TerrainHandler.h"
#include "../../lib/entities/faction/CFaction.h"
#include "../../lib/entities/faction/CTown.h"
#include "../../lib/filesystem/CMemoryBuffer.h"
#include "../../lib/filesystem/Filesystem.h"
#include "../../lib/gameState/CGameState.h"
#include "../../lib/mapping/GeneratedMapState.h"
#include "../../lib/mapping/MapFormatJson.h"
#include "../../lib/mapObjectConstructors/AObjectTypeHandler.h"
#include "../../lib/mapObjectConstructors/CObjectClassesHandler.h"
#include "../../lib/mapObjectConstructors/DwellingInstanceConstructor.h"
#include "../../lib/mapObjects/CGTownInstance.h"
#include "../../lib/mapObjects/ObjectTemplate.h"
#include "../../lib/mapObjects/CGResource.h"
#include "../../lib/mapObjects/MiscObjects.h"
#include "../../lib/mapObjects/army/CStackInstance.h"
#include "../../lib/spells/CSpellHandler.h"
#include <bit>
#include <chrono>
#include <fstream>
#include <random>
#include <span>

namespace
{
using Vector = std::vector<float>;
using Draft = std::map<int3, int>;
constexpr int Open = 0, Forest = 1, Stone = 2, Mountain = 3, Resource = 6, Site = 7, Mine = 8;
constexpr int waterTerrain = 8;
constexpr int roadsideSteps = 3;
constexpr int sceneApproachSteps = 6;
constexpr size_t maximumTrailSteps = 4;
constexpr size_t minimumRoadForTrail = 5;
const std::array<int3,4> cardinal{int3(0,-1,0),int3(1,0,0),int3(0,1,0),int3(-1,0,0)};

int distanceInTiles(const int3 & a, const int3 & b)
{
	return std::max(std::abs(a.x - b.x), std::abs(a.y - b.y));
}

bool blocksExploration(int mark)
{
	return mark == Forest || mark == Stone || mark == Mountain;
}

struct SiteType
{
	MapObjectID id;
	std::string name;
};
struct ExpeditionSite
{
	SiteType type;
	MapObjectSubID subtype;
	std::shared_ptr<const ObjectTemplate> shape;
	int3 entry;
	int land;
	int guards;
};

struct RegionalWorld
{
	RegionalExploration::Layout layout;
	std::vector<ExpeditionSite> sites;
};

std::vector<ExpeditionSite> planExpeditions(const RegionalExploration::Layout & layout, int width, int height, uint32_t seed);

const RegionalWorld * regionalWorld(const CMap & map)
{
	if(!GeneratedMapState::regionsEnabled(map))
		return nullptr;
	const bool routeTown = GeneratedMapState::routeTownEnabled(map).value_or(false);
	const auto & plan = GeneratedMapState::regionalTerrain(map);
	const auto seed = static_cast<uint32_t>(GeneratedMapState::seed(map));
	const bool expeditions = GeneratedMapState::expeditionsEnabled(map);
	const bool toroidal = GeneratedMapState::toroidalTerrainEnabled(map);
	const auto key = std::tuple(map.width, map.height, seed, routeTown, expeditions, toroidal);
	struct CachedLayout
	{
		decltype(key) parameters;
		std::string terrain;
		RegionalWorld world;
	};
	thread_local std::optional<CachedLayout> cached;
	if(!cached || cached->parameters != key || cached->terrain != plan.String())
	{
		RegionalWorld world{RegionalExploration::Layout(map.width, map.height, seed, routeTown, plan.String(), toroidal), {}};
		if(expeditions)
			world.sites = planExpeditions(world.layout, map.width, map.height, seed);
		cached.emplace(key, plan.String(), std::move(world));
	}
	return &cached->world;
}

const RegionalExploration::Layout * regionalLayout(const CMap & map)
{
	const auto * world = regionalWorld(map);
	return world ? &world->layout : nullptr;
}

const std::array<SiteType,10> siteTypes{{
	{Obj::MAGIC_WELL,"magicWell"}, {Obj::MARLETTO_TOWER,"marlettoTower"}, {Obj::MERCENARY_CAMP,"mercenaryCamp"},
	{Obj::SCHOOL_OF_MAGIC,"schoolOfMagic"}, {Obj::SCHOOL_OF_WAR,"schoolOfWar"}, {Obj::STABLES,"stables"},
	{Obj::STAR_AXIS,"starAxis"}, {Obj::TEMPLE,"temple"}, {Obj::GARDEN_OF_REVELATION,"gardenOfRevelation"},
	{Obj::WINDMILL,"windmill"}
}};

struct LandmarkVariant
{
	MapObjectSubID subtype;
	float score;
	std::vector<std::shared_ptr<const ObjectTemplate>> shapes;
};

struct LandmarkType
{
	SiteType type;
	Vector ground;
	Vector surroundings;
	std::map<std::string, float> neighbors;
	std::array<std::vector<LandmarkVariant>, GeneratedMapState::terrainIds.size()> variants;
	float rockyLogOdds = 0;
	bool rockyOnly = false;
	float roadNovelty = 0.f;
};

struct RoadMemory
{
	float strength;
	Vector attention;
};

constexpr int townCanopyHalfWindow = 6;

bool inTownApproach(const int3 & pos, const int3 & entry)
{
	const auto offset = pos - (entry + int3(0, 3, 0));
	return offset.z == 0 && offset.x >= -townCanopyHalfWindow && offset.x < townCanopyHalfWindow
		&& offset.y >= -townCanopyHalfWindow && offset.y < townCanopyHalfWindow;
}

bool rockyTerrain(TerrainId terrain)
{
	return terrain == ETerrainId::ROUGH || terrain == ETerrainId::LAVA || terrain == ETerrainId::SNOW;
}

float townWoodlandScale(TerrainId terrain)
{
	// Sand approaches support sparse native groves and shrubs.
	if(terrain == ETerrainId::SAND) return .65f;
	if(terrain == ETerrainId::LAVA || terrain == ETerrainId::SUBTERRANEAN) return 0.f;
	return 1.f;
}

std::string unscopedIdentifier(const std::string & name)
{
	const auto delimiter = name.rfind(':');
	return delimiter == std::string::npos ? name : name.substr(delimiter + 1);
}

Vector numbers(const JsonNode & node, size_t size)
{
	if(!node.isVector() || node.Vector().size() != size)
		throw std::runtime_error("Invalid exploration model tensor size");
	Vector result;
	result.reserve(size);
	for(const auto & n : node.Vector())
	{
		if(!n.isNumber() || !std::isfinite(n.Float()) || std::abs(n.Float()) > 1000)
			throw std::runtime_error("Invalid exploration model weight");
		result.push_back(static_cast<float>(n.Float()));
	}
	return result;
}

struct Layer
{
	Vector weights, bias;
	size_t width;
	Layer(const JsonNode & w, const std::string & key, size_t inputs, size_t outputs)
		: weights(numbers(w[key+".weight"],inputs*outputs)), bias(numbers(w[key+".bias"],outputs)), width(inputs) {}
	Vector apply(const Vector & input, bool activate=false) const
	{
		assert(input.size() == width);
		Vector out(bias);
		for(size_t row=0; row<out.size(); ++row)
		{
			double value = out[row];
			for(size_t j=0; j<width; ++j)
				value += static_cast<double>(weights[row*width+j]) * input[j];
			out[row] = activate ? std::tanh(value) : value;
		}
		return out;
	}
};

int readToken(const CMap & map, const Draft & draft, const int3 & p)
{
	const auto i = draft.find(p);
	return i == draft.end() ? GeneratedMapState::token(map,p) : i->second;
}

int terrainNeighbor(const CMap & map, const Draft & draft, const int3 & p)
{
	if(map.isInTheMap(p))
		return readToken(map, draft, p);
	const auto * layout = regionalLayout(map);
	if(!layout || !layout->wraps() || p.z != 0)
		return -1;
	const int3 tile(MapTopology::wrapCoordinate(p.x, map.width), MapTopology::wrapCoordinate(p.y, map.height), p.z);
	return readToken(map, draft, tile);
}

template<typename Legal>
int sample(Vector scores, Legal legal, std::mt19937 & rng)
{
	double largest = -std::numeric_limits<double>::infinity();
	for(size_t i=0; i<scores.size(); ++i)
		if(legal(static_cast<int>(i))) largest = std::max(largest,static_cast<double>(scores[i]));
	if(!std::isfinite(largest))
		throw std::logic_error("Exploration model has no permitted class");
	double total = 0;
	for(size_t i=0; i<scores.size(); ++i)
	{
		scores[i] = legal(static_cast<int>(i)) ? std::exp(scores[i]-largest) : 0;
		total += scores[i];
	}
	double value = (static_cast<double>(rng()) / (1.0 + std::mt19937::max())) * total;
	for(size_t i=0; i<scores.size(); ++i)
		if((value -= scores[i]) < 0) return static_cast<int>(i);
	throw std::logic_error("Invalid exploration distribution");
}

class ExplorationModel
{
	std::array<Vector,3> embeddings;
	std::vector<int3> offsets;
	Layer context, hidden, land, road, mark;
	std::array<Vector, 4> coverWeights;
	Vector coverBias, targetCover;
	std::optional<Layer> groveHidden, groveScore;
	std::array<std::vector<Vector>, 2> terrainContinuity;
	float continuityStrength = 0;
	int continuityAgreement = 1;
	float siteLogOdds = 0;
	std::optional<Vector> roadLogOdds;
public:
	std::vector<Vector> resources, mines, siteGround, siteRepeat;
	std::vector<LandmarkType> landmarkCatalog;
	std::set<MapObjectID> landmarkIds;
	bool rockyLandmarkBias = false;
	bool regionalDestinationTown = false;
	const std::set<MapObjectID> objectTypes = LIBRARY->objtypeh->knownObjects();
	std::optional<RoadMemory> roadMemory;
	float roadsideDensity = 0;
	Vector roadsideTypeBias;
	std::optional<Vector> roadsideSceneGeometry;
	std::vector<Vector> roadsideScenePairs;
	std::optional<Vector> roadsideWoodland;
	Vector settlementForestOdds;
	float settlementForestDensity = 0;
	std::optional<Vector> settlementGreenery;
	float townCanopyTarget = 0.f;
	float settlementBranchOdds = 0;
	float settlementDensity = 0;
	int settlementSpacing = 4;
	int settlementDetour = sceneApproachSteps;
	bool roadsideTrails = false;
	std::array<float, 3> motifProbabilities{.34f, .33f, .33f};
	std::array<Vector, 3> motifLand;
	std::array<Vector, 3> motifCover;
	bool noIsolatedWater = false;
	explicit ExplorationModel(const JsonNode & data)
		: context(data["weights"],"context",704,72), hidden(data["weights"],"hidden",72,64),
		  land(data["weights"],"land",64,10), road(data["weights"],"road",72,16), mark(data["weights"],"mark",78,11)
	{
		const auto & w = data["weights"];
		embeddings = {numbers(w["emb.0.weight"],11*8), numbers(w["emb.1.weight"],17*6), numbers(w["emb.2.weight"],12*8)};
		if(data["version"].Integer()!=1 || data["offsets"].Vector().size()!=32 || data["resourceScores"].Vector().size()!=10)
			throw std::runtime_error("Unsupported exploration checkpoint");
		for(const auto & entry : data["offsets"].Vector())
		{
			const auto delta=numbers(entry,2);
			offsets.emplace_back(static_cast<int>(delta[0]),static_cast<int>(delta[1]),0);
		}
		for(const auto & scores : data["resourceScores"].Vector()) resources.push_back(numbers(scores,7));
		const auto & mineScores = data["starterMineScores"];
		if(mineScores.isNull())
			mines.assign(GeneratedMapState::terrainIds.size(), Vector(7));
		else
		{
			if(mineScores.Vector().size() != GeneratedMapState::terrainIds.size())
				throw std::runtime_error("Unsupported starter mine checkpoint");
			for(const auto & scores : mineScores.Vector()) mines.push_back(numbers(scores, 7));
		}
		for(const auto & type : siteTypes)
		{
			const auto & head = data["sites"][type.name];
			siteGround.push_back(numbers(head["ground"],10));
			siteRepeat.push_back(numbers(head["repeat"],2));
		}
		const auto & cover = data["cover"];
		if(!cover.isNull())
		{
			constexpr std::array<std::string_view, 4> classes{"open", "forest", "rock", "mountain"};
			if(cover["marks"].Vector().size() != classes.size() || cover["weights"].Vector().size() != classes.size())
				throw std::runtime_error("Unsupported exploration cover model");
			for(size_t i = 0; i < classes.size(); ++i)
			{
				if(cover["marks"].Vector().at(i).String() != classes[i])
					throw std::runtime_error("Unexpected terrain cover class");
				coverWeights[i] = numbers(cover["weights"].Vector().at(i), GeneratedMapState::terrainIds.size() + 7);
			}
			coverBias = numbers(cover["bias"], classes.size());
			targetCover = numbers(cover["targetCover"], GeneratedMapState::terrainIds.size());
			if(!data["forestCoverLogOdds"].isNull())
				coverBias[Forest] += numbers(data["forestCoverLogOdds"], 1).front();
		}
		const auto & groves = data["groves"];
		if(!groves.isNull())
		{
			if(groves["version"].Integer() != 1)
				throw std::runtime_error("Unsupported grove checkpoint");
			const auto & weights = groves["weights"];
			groveHidden.emplace(weights, "hidden", GeneratedMapState::terrainIds.size() + 8, 12);
			groveScore.emplace(weights, "score", 12, 1);
			logGlobal->info("GENERATE grove checkpoint %s", groves["checkpoint"].String());
		}
		const auto & continuity = data["terrainContinuity"];
		if(!continuity.isNull())
		{
			if(continuity["version"].Integer() != 1)
				throw std::runtime_error("Unsupported terrain continuity checkpoint");
			continuityStrength = numbers(continuity["strength"], 1).front();
			if(!continuity["agreement"].isNull())
				continuityAgreement = continuity["agreement"].Integer();
			if(continuityStrength < 0 || continuityStrength > 4 || continuityAgreement < 1 || continuityAgreement > 4)
				throw std::runtime_error("Invalid terrain continuity parameters");
			const auto & tables = continuity["weights"].Vector();
			if(tables.size() != terrainContinuity.size())
				throw std::runtime_error("Invalid terrain continuity tables");
			for(size_t i = 0; i < tables.size(); ++i)
			{
				if(tables[i].Vector().size() != 8)
					throw std::runtime_error("Invalid terrain continuity classes");
				for(const auto & row : tables[i].Vector())
				{
					auto weights = numbers(row, 8);
					if(std::any_of(weights.begin(), weights.end(), [](float w){ return std::abs(w) > 2.5f; }))
						throw std::runtime_error("Invalid terrain continuity weight");
					terrainContinuity[i].push_back(std::move(weights));
				}
			}
			logGlobal->info("GENERATE terrain continuity strength %f, agreement %d", continuityStrength, continuityAgreement);
		}
		if(!data["siteLogOdds"].isNull())
			siteLogOdds = numbers(data["siteLogOdds"], 1).front();
		noIsolatedWater = data["noIsolatedWater"].Bool();
		const auto & network = data["roadNetwork"];
		if(!network.isNull())
		{
			if(network["version"].Integer() != 1)
				throw std::runtime_error("Unsupported road network checkpoint");
			roadLogOdds = numbers(network["logOdds"], 2);
			logGlobal->info("GENERATE road network start %.2f, continuation %.2f", roadLogOdds->at(0), roadLogOdds->at(1));
		}
		const auto & roadside = data["roadsideSites"];
		if(!roadside.isNull())
		{
			if(roadside["version"].Integer() != 1)
				throw std::runtime_error("Unsupported roadside placement checkpoint");
			roadsideDensity = numbers(roadside["density"], 1).front();
			if(roadsideDensity < 0 || roadsideDensity > 1)
				throw std::runtime_error("Invalid roadside site density");
			for(const auto & type : siteTypes)
				roadsideTypeBias.push_back(numbers(roadside["typeLogOdds"][type.name], 1).front());
			logGlobal->info("GENERATE roadside density %.3f", roadsideDensity);
		}
		const auto & scenes = data["roadsideScenes"];
		if(!scenes.isNull())
		{
			if(roadside.isNull() || scenes["version"].Integer() != 1)
				throw std::runtime_error("Unsupported roadside scene checkpoint");
			roadsideDensity = numbers(scenes["density"], 1).front();
			if(roadsideDensity <= 0 || roadsideDensity > 1)
				throw std::runtime_error("Invalid roadside scene density");
			roadsideSceneGeometry = numbers(scenes["geometry"], 4);
			for(const auto & nearest : siteTypes)
			{
				Vector row;
				for(const auto & type : siteTypes)
					row.push_back(numbers(scenes["pairLogOdds"][nearest.name][type.name], 1).front());
				roadsideScenePairs.push_back(std::move(row));
			}
			logGlobal->info("GENERATE roadside scenes, density %.3f", roadsideDensity);
		}
		const auto & woodland = data["roadsideWoodland"];
		if(!woodland.isNull())
		{
			if(woodland["version"].Integer() != 1 || !roadsideSceneGeometry)
				throw std::runtime_error("Unsupported roadside woodland checkpoint");
			roadsideWoodland = numbers(woodland["logOdds"], 3);
			logGlobal->info("GENERATE roadside woodland enabled");
		}
		roadsideTrails = !scenes.isNull() && data["roadsideTrails"].Bool();
		const auto & settlements = data["regionalSettlements"];
		if(!settlements.isNull())
		{
			if(!roadsideSceneGeometry || settlements["version"].Integer() != 1)
				throw std::runtime_error("Unsupported regional settlement checkpoint");
			settlementForestOdds = numbers(settlements["forestLogOdds"], 3);
			if(!settlements["forestDensityLogOdds"].isNull())
				settlementForestDensity = numbers(settlements["forestDensityLogOdds"], 1).front();
			settlementBranchOdds = numbers(settlements["branchLogOdds"], 1).front();
			settlementDensity = numbers(settlements["density"], 1).front();
			settlementSpacing = settlements["spacing"].Integer();
			settlementDetour = settlements["detour"].Integer();
			if(settlementDensity <= 0 || settlementDensity > 1 || settlementSpacing < 3 || settlementSpacing > 4
				|| settlementDetour < sceneApproachSteps || settlementDetour > 12)
				throw std::runtime_error("Invalid regional settlement density, spacing or approach distance");
		}
		regionalDestinationTown = data["regionalDestinationTown"].Bool();
		const auto & memory = data["roadMemory"];
		if(!memory.isNull())
		{
			const auto strength = numbers(memory["strength"], 1).front();
			const auto attention = memory["attention"].isNull() ? Vector{} : numbers(memory["attention"], 4);
			if(memory["version"].Integer() != 1 || strength <= 0.f || strength > 12.f
				|| std::any_of(attention.begin(), attention.end(), [](float v){ return std::abs(v) > 12.f; }))
				throw std::runtime_error("Unsupported road memory checkpoint");
			roadMemory = RoadMemory{strength, attention};
		}
		const auto & greenery = data["settlementGreenery"];
		if(!greenery.isNull())
		{
			if(greenery["version"].Integer() != 1)
				throw std::runtime_error("Unsupported settlement greenery checkpoint");
			settlementGreenery = numbers(greenery["forest"], 4);
			for(size_t i = 0; i < settlementGreenery->size(); ++i)
				if(settlementGreenery->at(i) < 0.f || settlementGreenery->at(i) > (i % 2 ? .4f : 4.f))
					throw std::runtime_error("Invalid settlement greenery weight");
			if(!greenery["townCanopyTarget"].isNull())
			{
				townCanopyTarget = numbers(greenery["townCanopyTarget"], 1).front();
				if(townCanopyTarget <= 0.f || townCanopyTarget > .55f)
					throw std::runtime_error("Invalid town canopy target");
			}
		}
		const auto & catalog = data["landmarkCatalog"];
		if(!catalog.isNull())
		{
			if(catalog["version"].Integer() != 1 || !catalog["types"].isStruct())
				throw std::runtime_error("Unsupported regional landmark catalog");
			for(const auto type : objectTypes)
			{
				const auto name = unscopedIdentifier(LIBRARY->objtypeh->getJsonKey(type));
				const auto & learned = catalog["types"][name];
				if(learned.isNull()) continue;
				LandmarkType entry{{type, name}, numbers(learned["ground"], GeneratedMapState::terrainIds.size()),
					learned["surroundings"].isNull() ? Vector(6) : numbers(learned["surroundings"], 6), {}, {}};
				if(!learned["rockyLogOdds"].isNull())
					entry.rockyLogOdds = numbers(learned["rockyLogOdds"], 1).front();
				if(roadMemory && !memory["novelty"][name].isNull())
				{
					const auto & score = memory["novelty"][name];
					if(!score.isNumber() || !std::isfinite(score.Float()) || score.Float() < 0 || score.Float() > 8.f)
						throw std::runtime_error("Invalid landmark novelty weight: " + name);
					entry.roadNovelty = score.Float();
				}
				entry.rockyOnly = type == Obj::CREATURE_GENERATOR1 && entry.rockyLogOdds != 0.f;
				for(const auto & [neighbor, value] : learned["neighbors"].Struct())
				{
					if(!value.isNumber() || !std::isfinite(value.Float()) || std::abs(value.Float()) > 100)
						throw std::runtime_error("Invalid landmark neighborhood weight");
					entry.neighbors.emplace(neighbor, static_cast<float>(value.Float()));
				}
				for(const auto subtype : LIBRARY->objtypeh->knownSubObjects(type))
				{
					const auto & handler = LIBRARY->objtypeh->getHandlerFor(type, subtype);
					const auto & placement = handler.getRMGInfo();
					if(handler.isStaticObject() || (!placement.value && !entry.rockyOnly) || placement.mapLimit) continue;
					std::vector<const CCreature *> creatures;
					if(entry.rockyOnly)
					{
						const auto * dwelling = dynamic_cast<const DwellingInstanceConstructor *>(&handler);
						if(!dwelling) continue;
						creatures = dwelling->getProducedCreatures();
						if(creatures.empty() || std::any_of(creatures.begin(), creatures.end(), [](const auto * creature)
							{ return creature->getLevel() < 1 || creature->getLevel() > 3; }))
							continue;
					}
					const auto & variant = learned["variants"][unscopedIdentifier(handler.getJsonKey())];
					const auto scores = variant.isNull() ? Vector(GeneratedMapState::terrainIds.size(), -2.f)
						: numbers(variant, GeneratedMapState::terrainIds.size());
					for(size_t land = 0; land < 8; ++land)
					{
						const TerrainId terrain(GeneratedMapState::terrainIds[land]);
						if(std::any_of(creatures.begin(), creatures.end(), [&](const auto * creature)
							{
								const auto * faction = creature->getFactionID().toFaction();
								return !faction || !faction->isNativeTerrain(terrain);
							}))
							continue;
						auto shapes = handler.getTemplates(terrain);
						std::erase_if(shapes, [](const auto & shape)
						{
							return !shape->isVisitable() || !CResourceHandler::get()->existsResource(shape->animationFile.addPrefix("SPRITES/"));
						});
						if(!shapes.empty())
							entry.variants[land].push_back({subtype, scores[land], std::move(shapes)});
					}
				}
				if(std::any_of(entry.variants.begin(), entry.variants.end(), [](const auto & variants){ return !variants.empty(); }))
				{
					landmarkIds.insert(type);
					rockyLandmarkBias |= entry.rockyLogOdds != 0.f;
					landmarkCatalog.push_back(std::move(entry));
				}
			}
			logGlobal->info("GENERATE landmark catalog %d usable types", static_cast<int>(landmarkCatalog.size()));
		}
		const auto & regional = data["regionalMotifs"];
		if(!regional.isNull())
		{
			if(regional["version"].Integer() != 1 || regional["land"].Vector().size() != 3 || regional["cover"].Vector().size() != 3)
				throw std::runtime_error("Unsupported regional motif checkpoint");
			const auto weights = numbers(regional["probabilities"], motifProbabilities.size());
			std::copy(weights.begin(), weights.end(), motifProbabilities.begin());
			for(size_t i = 0; i < motifProbabilities.size(); ++i)
			{
				motifLand[i] = numbers(regional["land"].Vector().at(i), 8);
				motifCover[i] = numbers(regional["cover"].Vector().at(i), 4);
			}
		}
		logGlobal->info("GENERATE CPU checkpoint %s",data["checkpoint"].String());
	}

	bool scoresGroves() const
	{
		return groveScore.has_value();
	}

	bool extendsStarterRoad() const
	{
		return roadLogOdds.has_value();
	}

	int siteClearance() const
	{
		return siteLogOdds > 0 ? 1 : 2;
	}

	float scoreGrove(const Vector & features) const
	{
		return groveScore ? groveScore->apply(groveHidden->apply(features, true)).front() : 0;
	}

	void embed(Vector & dest, size_t head, int token) const
	{
		const size_t width = head == 1 ? 6 : 8;
		const auto src = embeddings[head].begin() + token*width;
		dest.insert(dest.end(),src,src+width);
	}

	size_t forestContacts(const CMap & map, const Draft & draft, const int3 & pos) const
	{
		return std::count_if(cardinal.begin(), cardinal.end(), [&](const auto & delta)
		{
			const int token = readToken(map, draft, pos + delta);
			return token >= 0 && token >> 8 == Forest;
		});
	}

	bool touchesSmallStand(const CMap & map, const Draft & draft, const int3 & pos) const
	{
		constexpr size_t matureStand = 8;
		const auto forest = [&](const int3 & tile)
		{
			const int token = readToken(map, draft, tile);
			return token >= 0 && token >> 8 == Forest;
		};
		std::set<int3> visited;
		for(const auto & step : cardinal)
		{
			const auto adjacentTile = pos + step;
			if(!forest(adjacentTile) || visited.count(adjacentTile)) continue;
			std::vector<int3> stand{adjacentTile};
			visited.insert(adjacentTile);
			for(size_t i = 0; i < stand.size() && stand.size() < matureStand; ++i)
				for(const auto & delta : cardinal)
				{
					const auto next = stand[i] + delta;
					if(forest(next) && std::find(stand.begin(), stand.end(), next) == stand.end())
						stand.push_back(next);
				}
			if(stand.size() < matureStand) return true;
			visited.insert(stand.begin(), stand.end());
		}
		return false;
	}

	int restoreCover(const CMap & map, const Draft & draft, const GeneratedCell & cell, bool backdrop,
		std::span<const int3> towns, std::mt19937 & rng) const
	{
		if(coverBias.empty()) return Open;

		std::array<float, 7> features{};
		int close = 0, total = 0;
		for(int dy = -8; dy <= 8; ++dy)
			for(int dx = -8; dx <= 8; ++dx)
			{
				const int distance = dx * dx + dy * dy;
				if(distance == 0 || distance > 64) continue;
				const int token = readToken(map, draft, cell.pos + int3(dx, dy, 0));
				if(token < 0) continue;
				++total;
				const bool isNearby = distance <= 4;
				close += isNearby;
				const int kind = token >> 8;
				if(blocksExploration(kind))
				{
					features[2 + kind] += 1;
					if(isNearby) features[kind - 1] += 1;
				}
				if((token & 15) >= 8) features[6] += 1;
			}
		for(size_t i = 0; i < features.size(); ++i)
			features[i] /= std::max(1, i < 3 ? close : total);
		const auto * layout = regionalLayout(map);
		const size_t attached = roadsideWoodland ? forestContacts(map, draft, cell.pos) : 0;
		const bool settlement = layout && !settlementForestOdds.empty();
		const bool planned = settlement && layout->preferredLand(cell.pos) >= 0;
		const bool joinsStand = settlement && attached >= (planned ? 1u : 2u) && touchesSmallStand(map, draft, cell.pos);
		float greeneryOdds = 0.f, greeneryTarget = 0.f;
		if(settlement && settlementGreenery)
		{
			const bool nearTown = std::any_of(towns.begin(), towns.end(), [&](const auto & entry)
			{
				return entry.z == cell.pos.z && entry.dist2dSQ(cell.pos) <= 11 * 11;
			});
			if(nearTown || layout->roadAnchor(cell.pos))
			{
				const size_t offset = nearTown ? 0 : 2;
				greeneryOdds = settlementGreenery->at(offset);
				greeneryTarget = settlementGreenery->at(offset + 1);
			}
		}
		const TerrainId terrain(GeneratedMapState::terrainIds.at(cell.land));
		if(planned && attached && terrain != ETerrainId::SAND && terrain != ETerrainId::LAVA
			&& !(rockyTerrain(terrain) && layout->ridge(cell.pos)))
		{
			const float cover = targetCover.at(cell.land);
			if(joinsStand && total >= 8 && features[3] + features[4] + features[5] < cover)
				return Forest;
			greeneryTarget = std::max(greeneryTarget, cover);
		}
		if(greeneryTarget > 0.f && total >= 8 && terrain != ETerrainId::SAND && terrain != ETerrainId::LAVA)
		{
			const float forestDeficit = std::max(0.f, greeneryTarget - features[3]);
			const float growth = std::min(.45f, forestDeficit * (attached ? 1.65f : .60f));
			if(growth > 0.f && std::generate_canonical<float, 24>(rng) < growth)
				return Forest;
		}
		const float allowance = settlement ? .12f * features[0] + .05f * settlementForestDensity
			+ (joinsStand ? .17f : 0.f) : 0.f;
		const float localTarget = targetCover.at(cell.land) + allowance;
		const float target = greeneryTarget > 0.f ? std::min(1.f, localTarget + greeneryTarget) : localTarget;
		const float observed = features[3] + features[4] + features[5];
		if(!total || observed >= target) return Open;

		const float deficit = std::log(1 - observed / target);
		auto scores = coverBias;
		for(size_t i = 0; i < scores.size(); ++i)
		{
			const auto & weights = coverWeights[i];
			scores[i] += weights.at(cell.land) + (i ? deficit : 0);
			for(size_t j = 0; j < features.size(); ++j)
				scores[i] += features[j] * weights[GeneratedMapState::terrainIds.size() + j];
		}
		if(features[2] > 0 && terrain != ETerrainId::SAND && terrain != ETerrainId::LAVA && terrain != ETerrainId::SUBTERRANEAN)
			scores[Forest] += .65f;
		if(roadsideWoodland)
		{
			scores[Forest] += roadsideWoodland->at(1) * backdrop;
			if(settlement)
			{
				const size_t contacts = attached == 1 && features[0] >= .24f ? 2 : attached;
				scores[Forest] += settlementForestDensity + settlementForestOdds[std::min<size_t>(2, contacts)];
				if(joinsStand) scores[Forest] += settlementForestOdds[2];
			}
			else
				scores[Forest] += roadsideWoodland->at(0) * (attached != 0);
		}
		if(layout && !motifCover.front().empty())
		{
			const auto & bias = motifCover.at(layout->districtType(cell.pos, motifProbabilities));
			for(size_t i = 0; i < scores.size(); ++i)
				scores[i] += bias[i];
		}
		if(layout && rockyTerrain(terrain) && layout->ridge(cell.pos))
		{
			scores[Mountain] += 3.f;
			scores[Stone] += 2.f;
		}
		scores[Forest] += greeneryOdds;
		return sample(scores, [](int){ return true; }, rng);
	}

	Vector encodeContext(const CMap & map, const Draft & draft, const int3 & p) const
	{
		Vector inputs;
		inputs.reserve(704);
		for(const auto & offset : offsets)
		{
			const int t = terrainNeighbor(map, draft, p + offset);
			embed(inputs,0,t<0 ? 10 : (t&15));
			embed(inputs,1,t<0 ? 16 : ((t>>4)&15));
			embed(inputs,2,t<0 ? 11 : (t>>8));
		}
		return hidden.apply(context.apply(inputs, true), true);
	}

	float scoreSite(const CMap & map, const Draft & draft, const GeneratedCell & cell, int kind) const
	{
		auto h = encodeContext(map, draft, cell.pos);
		embed(h, 0, cell.land);
		embed(h, 1, cell.road);
		const auto scores = mark.apply(h);
		return scores.at(kind) - scores[Open];
	}

	template<typename Legal>
	void conditionDryTerrain(const CMap & map, const Draft & draft, const int3 & pos, Vector & scores, Legal legal) const
	{
		if(continuityStrength == 0) return;
		std::array<float, 8> correction{};
		for(size_t ring = 0; ring < terrainContinuity.size(); ++ring)
		{
			const int distance = ring == 0 ? 1 : 4;
			std::array<float, 8> totals{};
			std::array<int, 8> votes{};
			int known = 0;
			for(const auto & delta : cardinal)
			{
				const int token = terrainNeighbor(map, draft, pos + int3(delta.x * distance, delta.y * distance, 0));
				if(token < 0 || (token & 15) >= 8) continue;
				++votes[token & 15];
				const auto & weights = terrainContinuity[ring][token & 15];
				for(size_t i = 0; i < totals.size(); ++i)
					totals[i] += weights[i];
				++known;
			}
			if(ring == 0 && continuityAgreement > 1 && *std::max_element(votes.begin(), votes.end()) < continuityAgreement)
				return;
			if(known)
				for(size_t i = 0; i < totals.size(); ++i)
					correction[i] += (ring == 0 ? .65f : .35f) * totals[i] / known;
		}
		reweightDry(scores, legal, correction, continuityStrength);
	}

	template<typename Legal>
	static void reweightDry(Vector & scores, Legal legal, const std::array<float, 8> & correction, float strength)
	{
		float peak = -std::numeric_limits<float>::infinity();
		for(size_t i = 0; i < correction.size(); ++i)
			if(legal(i))
				peak = std::max(peak, scores[i]);
		if(!std::isfinite(peak)) return;
		double before = 0, after = 0;
		for(size_t i = 0; i < correction.size(); ++i)
		{
			if(!legal(i)) continue;
			before += std::exp(scores[i] - peak);
			scores[i] += strength * correction[i];
			after += std::exp(scores[i] - peak);
		}
		// Keep the dry-land probability mass separate from the learned water odds.
		const float shift = std::log(before / after);
		for(size_t i = 0; i < correction.size(); ++i)
			if(legal(i))
				scores[i] += shift;
	}

	GeneratedCell predict(const CMap & map, const Draft & draft, const int3 & p, bool clear,
		const std::map<int3,int> & foundations, std::mt19937 & rng, std::span<const int3> towns = {}) const
	{
		const auto * layout = regionalLayout(map);
		const int regionalRoad = layout ? layout->road(p) : 0;
		const int regionalTerrain = layout ? layout->terrain(p) : -1;
		const bool reservedTown = layout && layout->townSite(p);
		const bool encounter = layout && layout->encounter(p) != RegionalExploration::Encounter::None;
		const bool approach = layout && settlementDensity > 0 && GeneratedMapState::approachReserved(map, p);
		const auto f = foundations.find(p);
		const int foundation = f == foundations.end() ? -1 : f->second;
		int required=0, forbidden=0;
		for(int i=0; i<4; ++i)
		{
			const auto q = p+cardinal[i];
			const int t = readToken(map,draft,q);
			if(!map.isInTheMap(q) || foundations.count(q)) forbidden |= 1<<i;
			if(t<0)
			{
				if(layout && layout->reserved(q) && !(regionalRoad & (1 << i)))
					forbidden |= 1 << i;
				continue;
			}
			if(((t>>4)&15) & (1<<((i+2)%4))) required |= 1<<i;
			else forbidden |= 1<<i;
		}
		Vector h = encodeContext(map, draft, p);
		GeneratedCell c;
		c.pos=p;
		const bool underground = map.mapLayers.at(p.z) == MapLayerId::UNDERGROUND;
		std::array<bool, GeneratedMapState::terrainIds.size()> allowedTerrain;
		std::transform(GeneratedMapState::terrainIds.begin(), GeneratedMapState::terrainIds.end(), allowedTerrain.begin(), [&](int id)
		{
			const auto * terrain = LIBRARY->terrainTypeHandler->getById(TerrainId(id));
			return terrain->isWater() || (underground ? terrain->isUnderground() || terrain->isRock() : terrain->isSurface());
		});
		const bool keepFoundation = foundation >= 0 && allowedTerrain.at(foundation);
		const auto allowed = [&](int k)
		{
			if(regionalTerrain >= 0) return k == regionalTerrain;
			if(reservedTown) return allowedTerrain.at(k) && (keepFoundation ? k == foundation : k < 8);
			if(regionalRoad || encounter || approach) return allowedTerrain.at(k) && k < 8;
			// Periodic lakes and the river replace the bounded model's coastal prior.
			if(layout && layout->wraps()) return allowedTerrain.at(k) && (keepFoundation ? k == foundation : k < 8);
			return allowedTerrain.at(k) && (keepFoundation ? k == foundation : k < 8 || !(clear || required || foundation != -1));
		};
		auto landScores = land.apply(h);
		conditionDryTerrain(map, draft, p, landScores, allowed);
		if(layout && !motifLand.front().empty() && regionalTerrain < 0)
		{
			const auto & bias = motifLand.at(layout->districtType(p, motifProbabilities));
			for(size_t i = 0; i < bias.size(); ++i)
				landScores[i] += bias[i];
		}
		// Preserve the initial town and mine rolls around the central starting hero.
		const int distance = distanceInTiles(p, int3(map.width / 2, map.height / 2, 0));
		const int preferred = layout && regionalTerrain < 0 && !keepFoundation && distance > 6 ? layout->preferredLand(p) : -1;
		if(preferred >= 0 && allowed(preferred) && !layout->wraps())
		{
			std::array<float, 8> preference{};
			preference.at(preferred) = 1.f;
			reweightDry(landScores, allowed, preference, 5.f);
		}
		// Use the periodic regional vote directly on dry tiles. A local autoregressive
		// prior cannot see the far shore until that strip has been revealed.
		const auto landChoice = [&](int k)
		{
			if(preferred >= 0 && layout->wraps() && allowed(preferred))
				return k == preferred;
			return allowed(k);
		};
		c.land = sample(std::move(landScores), landChoice, rng);
		embed(h,0,c.land);
		auto roadScores = road.apply(h);
		if(roadLogOdds)
		{
			const bool singleEntrance = std::has_single_bit(static_cast<unsigned>(required));
			for(size_t mask = 1; mask < roadScores.size(); ++mask)
				if(required == 0 || (singleEntrance && (mask & ~required)))
					roadScores[mask] += roadLogOdds->at(singleEntrance ? 1 : 0);
		}
		if(regionalRoad)
			c.road = regionalRoad | required;
		else if(!encounter && !reservedTown)
		{
			if(layout && !required)
				for(size_t i = 1; i < roadScores.size(); ++i)
					roadScores[i] -= 1.f;
			c.road=sample(std::move(roadScores),[&](int k){return (foundation == -1 || k == 0) && (k&required)==required && !(k&forbidden) && (c.land<8 || k==0);},rng);
		}
		embed(h,1,c.road);
		auto markScores = mark.apply(h);
		markScores[Site] += siteLogOdds;
		if(layout && !settlementForestOdds.empty() && !clear && !c.road)
		{
			const auto contacts = forestContacts(map, draft, p);
			markScores[Forest] += .5f * (settlementForestDensity + settlementForestOdds.at(std::min<size_t>(2, contacts)));
			if(preferred >= 0 && c.land < waterTerrain && !approach && !reservedTown && foundation < 0 && distance > 9)
			{
				const TerrainId ground(GeneratedMapState::terrainIds.at(c.land));
				if(rockyTerrain(ground) && layout->ridge(p))
					markScores[Stone] += 2.7f;
				else if(contacts && ground != ETerrainId::SAND && ground != ETerrainId::LAVA)
				{
					markScores[Forest] += .55f;
					if(contacts == 1 && touchesSmallStand(map, draft, p))
						markScores[Forest] += .5f * (settlementForestOdds.at(2) - settlementForestOdds.at(1));
				}
			}
		}
		if(townCanopyTarget > 0.f && !clear && !c.road && c.land < waterTerrain && !approach && !reservedTown
			&& foundation < 0 && !encounter
			&& std::any_of(towns.begin(), towns.end(), [&](const auto & entry){ return inTownApproach(p, entry); }))
		{
			const float terrainScale = townWoodlandScale(TerrainId(GeneratedMapState::terrainIds[c.land]));
			const float boost = terrainScale * (6.f * townCanopyTarget + .2f * forestContacts(map, draft, p));
			const float odds = markScores[Forest] - markScores[Open];
			const auto logNormalizer = [](float x){ return std::max(0.f, x) + std::log1p(std::exp(-std::abs(x))); };
			// Keep the joint probability of open ground and forest, including when resources are eligible.
			const float shift = logNormalizer(odds + boost) - logNormalizer(odds);
			markScores[Forest] += boost - shift;
			markScores[Open] -= shift;
		}
		c.mark=sample(std::move(markScores),[&](int k){
			if(encounter) return k == Resource;
			if(regionalRoad || approach || reservedTown) return k == Open;
			if(clear || foundation != -1 || c.land>=8) return k==Open;
			return k==Open || k==Resource || (!c.road && (k==Forest || k==Stone || (k==Site && (!layout || settlementDensity == 0))));
		},rng);
		// Interior frames of the native terrain tilesets.
		const int first = c.land==0 ? 21 : c.land==4 || c.land==9 ? 0 : c.land==8 ? 20 : 49;
		c.view=first + rng()%8;
		return c;
	}
};

const ExplorationModel & model()
{
	static const ExplorationModel instance([]
	{
		if(settings["session"]["headless"].Bool() && !settings["session"]["testmap"].isNull()
			&& std::getenv("VCMI_EXPLORATION_SNAPSHOT"))
		{
			if(const char * path = std::getenv("VCMI_EXPLORATION_BENCH_MODEL"); path && *path)
			{
				std::ifstream input(path, std::ios::binary | std::ios::ate);
				const auto size = input.tellg();
				if(size <= 0 || size > 8 * 1024 * 1024)
					throw std::runtime_error("Invalid exploration benchmark checkpoint");
				std::string data(static_cast<size_t>(size), '\0');
				input.seekg(0);
				if(!input.read(data.data(), data.size()))
					throw std::runtime_error("Could not read exploration benchmark checkpoint");
				return JsonNode(data.data(), data.size(), path);
			}
		}
		return JsonNode(JsonPath::builtin("config/explorationModel.json"));
	}());
	return instance;
}

bool canContinue(const CMap & map, const Draft & draft, const int3 & hero, const std::set<int3> & occupied = {},
	std::set<int3> * witness = nullptr)
{
	const auto * layout = regionalLayout(map);
	std::set<int3> seen{hero};
	std::vector<int3> queue{hero};
	std::vector<size_t> parents;
	if(witness) parents.push_back(0);
	std::optional<size_t> roadExit;
	const auto trace = [&](size_t node)
	{
		for(; node != 0; node = parents[node])
			witness->insert(queue[node]);
		witness->insert(hero);
	};
	for(size_t i=0; i<queue.size(); ++i)
	{
		if(witness && !roadExit && layout && layout->road(queue[i]))
			roadExit = i;
		for(const auto & offset : cardinal)
		{
			const int3 p=queue[i]+offset;
			if(!map.isInTheMap(p) || occupied.count(p) || !seen.insert(p).second) continue;
			const int t=readToken(map,draft,p);
			if(t<0)
			{
				if(!map.getTile(p).blocked() && (!layout || layout->terrain(p) != waterTerrain))
				{
					if(witness)
					{
						witness->insert(p);
						trace(i);
					}
					return true;
				}
				continue;
			}
			if((t&15)>=8 || blocksExploration(t>>8)) continue;
			const auto & tile=map.getTile(p);
			if(tile.blocked() && !tile.visitable()) continue;
			queue.push_back(p);
			if(witness) parents.push_back(i);
		}
	}
	if(!roadExit) return false;
	// Fully explored pockets still need access back to the regional network.
	trace(*roadExit);
	return true;
}

using RegionalExploration::Scenery;

bool isTree(MapObjectID type)
{
	return type == Obj::TREES || type == Obj::PINE_TREES || type == Obj::OAK_TREES;
}

std::vector<Scenery> scenery(int mark, TerrainId terrain)
{
	using RegionalExploration::Cover;
	const auto cover = mark == Mountain ? Cover::Mountain : mark == Forest ? Cover::Forest : Cover::Stone;
	return RegionalExploration::scenery(cover, terrain, model().objectTypes);
}

std::set<int3> siteFootprint(const ObjectTemplate & shape, const int3 & anchor)
{
	std::set<int3> cells;
	for(int y = 0; y < shape.getHeight(); ++y)
		for(int x = 0; x < shape.getWidth(); ++x)
			if(shape.isVisibleAt(x,y) || shape.isBlockedAt(x,y) || shape.isVisitableAt(x,y))
				cells.insert(anchor - int3(x,y,0));
	return cells;
}

struct PlacedSites
{
	std::map<int3,int> foundations;
	std::vector<std::pair<MapObjectID,int3>> entrances;
	std::set<int3> townApproach;
	std::set<int3> mountainBlocks;
	std::set<int3> forestBlocks;

	void add(const CGObjectInstance & object, int land)
	{
		if(object.ID == Obj::MOUNTAIN)
			for(const auto & offset : object.appearance->getBlockedOffsets())
				mountainBlocks.insert(object.anchorPos() + offset);
		else if(isTree(object.ID))
			for(const auto & offset : object.appearance->getBlockedOffsets())
				forestBlocks.insert(object.anchorPos() + offset);
		else if(object.ID != Obj::TOWN)
			entrances.emplace_back(object.ID,object.visitablePos());
		for(const auto & p : siteFootprint(*object.appearance,object.anchorPos()))
			foundations.emplace(p,land);
	}

	explicit PlacedSites(const CMap & map)
	{
		for(const auto & object : map.getObjects())
		{
			if(!object || !object->appearance) continue;
			if(object->ID == Obj::MOUNTAIN || (isTree(object->ID) && object->appearance->getBlockedOffsets().size() > 1))
			{
				const int mark = object->ID == Obj::MOUNTAIN ? Mountain : Forest;
				for(const auto & offset : object->appearance->getBlockedOffsets())
				{
					const int token = GeneratedMapState::token(map, object->anchorPos() + offset);
					if(token >= 0 && (token >> 8) == mark)
					{
						add(*object, token & 15);
						break;
					}
				}
			}
			else if(object->ID == Obj::TOWN || object->ID == Obj::MINE
				|| std::any_of(siteTypes.begin(),siteTypes.end(),[&](const auto & type){ return type.id == object->ID; })
				|| model().landmarkIds.count(object->ID))
			{
				const int token = GeneratedMapState::token(map,object->visitablePos());
				add(*object, token >= 0 && (token & 15) < 8 ? token & 15 : GeneratedMapState::foundationTerrain(map, object->visitablePos()));
			}
		}
	}
};

struct Access
{
	std::map<int3, int3> previous;
	bool frontier = false;
};

Access reachable(const CMap & map, const int3 & hero, const std::set<int3> & occupied, const Draft & draft)
{
	Access access;
	access.previous.emplace(hero, hero);
	std::vector<int3> queue{hero};
	for(size_t i = 0; i < queue.size(); ++i)
		for(const auto & delta : cardinal)
		{
			const auto p = queue[i] + delta;
			if(!map.isInTheMap(p) || occupied.count(p) || access.previous.count(p)) continue;
			const auto & tile = map.getTile(p);
			if(tile.blocked() || tile.visitable()) continue;
			const int token = readToken(map, draft, p);
			if(token < 0) { access.frontier = true; continue; }
			const int mark = token >> 8;
			if((token & 15) >= 8 || (!draft.empty() && blocksExploration(mark))) continue;
			access.previous.emplace(p, queue[i]);
			queue.push_back(p);
		}
	return access;
}

std::vector<int3> siteApproach(const CMap & map, const ObjectTemplate & shape, bool fromTop, const int3 & entry,
	const int3 & hero, const std::set<int3> & fresh, const std::set<int3> & covered, const PlacedSites & sites,
	std::span<const int3> directions, const Draft & draft = {}, const std::set<int3> & occupied = {}, bool provenRoadAccess = false)
{
	const auto anchor = entry + shape.getVisitableOffset();
	if(!map.isInTheMap(anchor)) return {};
	auto body = siteFootprint(shape,anchor);
	for(const auto & p : body)
	{
		if(!map.isInTheMap(p) || p == hero || covered.count(p) || sites.foundations.count(p) || sites.townApproach.count(p)) return {};
		if(const auto * layout = regionalLayout(map); layout && (layout->reserved(p) || GeneratedMapState::approachReserved(map, p))) return {};
		const auto & tile = map.getTile(p);
		const int t = readToken(map, draft, p);
		// A building may extend under fog. Its footprint then conditions later predictions.
		// No square that was already published becomes occupied by a new building.
		if(t >= 0 && (!fresh.count(p) || (t & 15) >= 8 || ((t >> 4) & 15)
			|| (draft.empty() && p != entry && (t >> 8) != Open))) return {};
		if(tile.visitable() || tile.blocked()) return {};
		if(t < 0)
			for(int i = 0; i < 4; ++i)
			{
				const int n = readToken(map, draft, p + cardinal[i]);
				if(n >= 0 && ((n >> 4) & (1 << ((i+2)%4)))) return {};
			}
	}
	if(provenRoadAccess && std::none_of(body.begin(), body.end(), [&](const auto & pos){ return fresh.count(pos); }))
		return {};
	body.insert(occupied.begin(), occupied.end());
	const auto after = reachable(map, hero, body, draft);
	if(!after.frontier && reachable(map, hero, occupied, draft).frontier) return {};
	std::vector<int3> best;
	for(const auto & delta : directions)
	{
		const auto approach = entry + delta;
		if((delta.y < 0 && !fromTop) || !after.previous.count(approach)) continue;
		std::vector<int3> path{entry};
		for(auto p = approach; p != hero; p = after.previous.at(p))
			path.push_back(p);
		if(best.empty() || path.size() < best.size())
			best = std::move(path);
	}
	if(best.empty() && provenRoadAccess)
		best.push_back(entry);
	return best;
}

std::set<int3> coveredByObjects(const CMap & map)
{
	std::set<int3> covered;
	for(const auto & obj : map.getObjects())
		if(obj && obj->appearance && map.isInTheMap(obj->anchorPos()))
		{
			const auto mask = siteFootprint(*obj->appearance, obj->anchorPos());
			covered.insert(mask.begin(), mask.end());
		}
	return covered;
}

constexpr int starterTownMaxSteps = 8;

bool hasTownAt(const CMap & map, const int3 & entry)
{
	return std::any_of(map.getAllTowns().begin(), map.getAllTowns().end(), [&](const auto & id)
	{
		return map.getObject(id)->visitablePos() == entry;
	});
}

bool hasNearbyTown(const CMap & map, const int3 & hero)
{
	return std::any_of(map.getAllTowns().begin(), map.getAllTowns().end(), [&](const auto & id)
	{
		return map.getObject(id)->visitablePos().dist2dSQ(hero) <= starterTownMaxSteps * starterTownMaxSteps;
	});
}

struct StarterTown
{
	std::shared_ptr<CGTownInstance> object;
	std::vector<int3> approach;
	int land;
};

std::vector<FactionID> explorationTownFactions()
{
	std::vector<FactionID> choices;
	for(const auto subtype : LIBRARY->objtypeh->knownSubObjects(Obj::TOWN))
	{
		const FactionID faction(subtype.getNum());
		const auto * definition = faction.toFaction();
		if(definition->hasTown() && !definition->preferUndergroundPlacement && (!LIBRARY->isDemoData() || faction == FactionID::CASTLE))
			choices.push_back(faction);
	}
	return choices;
}

std::shared_ptr<CGTownInstance> explorationTownTemplate(CGameHandler & game, FactionID faction, TerrainId terrain)
{
	const auto & handler = LIBRARY->objtypeh->getHandlerFor(Obj::TOWN, faction);
	auto town = std::dynamic_pointer_cast<CGTownInstance>(handler.create(&game.gameInfo(), nullptr));
	if(!town) return nullptr;
	const auto * definition = town->getTown();
	if(definition->creatures.empty() || definition->creatures.front().empty()) return nullptr;
	for(const auto building : {BuildingID::VILLAGE_HALL, BuildingID::TAVERN, BuildingID::DWELL_LVL_1})
		if(definition->buildings.count(building)) town->addBuilding(building);
	town->appearance = handler.getOverride(terrain, town.get());
	return town->appearance && town->appearance->isVisitable() ? town : nullptr;
}

void finishExplorationTown(CGameHandler & game, CGTownInstance & town, FactionID faction, const int3 & entry, std::mt19937 & rng)
{
	town.setAnchorPos(entry + town.appearance->getVisitableOffset());
	const auto * definition = town.getTown();
	const auto nameCount = definition->getRandomNamesCount();
	if(nameCount) town.setNameTextId(definition->getRandomNameTextID(rng() % nameCount));
	town.spells.resize(GameConstants::SPELL_LEVELS);
	auto spells = LIBRARY->spellh->getDefaultAllowed();
	std::vector<SpellID> choicesOfSpell(spells.begin(), spells.end());
	std::shuffle(choicesOfSpell.begin(), choicesOfSpell.end(), rng);
	for(const auto spell : choicesOfSpell)
	{
		const auto * info = spell.toSpell();
		if(info->getLevel() > 0 && info->getLevel() <= town.spells.size() && info->getProbability(faction) > 0 && game.gameState().isAllowed(spell))
			town.spells.at(info->getLevel() - 1).push_back(spell);
	}
	town.putStack(SlotID(0), std::make_unique<CStackInstance>(&game.gameInfo(), definition->creatures.front().front(), 1));
}

std::optional<StarterTown> planStarterTown(CGameHandler & game, const GeneratedTerrain & pack, const Draft & draft,
	const int3 & hero, const PlacedSites & sites, std::mt19937 rng, bool allowOffNative)
{
	const auto & map = game.gameState().getMap();
	std::set<int3> fresh;
	std::vector<const GeneratedCell *> candidates;
	for(const auto & cell : pack.cells)
	{
		fresh.insert(cell.pos);
		const auto distance = cell.pos.dist2dSQ(hero);
		if(distance >= 9 && distance <= 36 && cell.land < 8 && !cell.road)
			candidates.push_back(&cell);
	}
	std::shuffle(candidates.begin(), candidates.end(), rng);
	std::stable_partition(candidates.begin(), candidates.end(), [](const auto * cell){ return cell->mark == Site; });
	const auto covered = coveredByObjects(map);
	auto choices = explorationTownFactions();
	std::shuffle(choices.begin(), choices.end(), rng);
	const auto tryTown = [&](const GeneratedCell & cell, bool preferNative) -> std::optional<StarterTown>
	{
		const TerrainId terrain(GeneratedMapState::terrainIds.at(cell.land));
		for(const auto faction : choices)
		{
			if(faction.toFaction()->isNativeTerrain(terrain) != preferNative) continue;
			const auto & handler = LIBRARY->objtypeh->getHandlerFor(Obj::TOWN, faction);
			auto town = explorationTownTemplate(game, faction, terrain);
			if(!town) continue;
			auto path = siteApproach(map, *town->appearance, handler.isVisitableFromTop(), cell.pos, hero, fresh, covered, sites, cardinal, draft);
			if(path.empty() || path.size() > starterTownMaxSteps
				|| !std::all_of(path.begin(), path.end(), [&](const auto & pos){ return fresh.count(pos); })) continue;

			finishExplorationTown(game, *town, faction, cell.pos, rng);
			return StarterTown{std::move(town), std::move(path), cell.land};
		}
		return std::nullopt;
	};
	for(const bool preferNative : {true, false})
	{
		if(!preferNative && !allowOffNative) break;
		for(const auto * cell : candidates)
			if(auto town = tryTown(*cell, preferNative))
				return town;
	}
	return std::nullopt;
}

std::shared_ptr<CGTownInstance> planDestinationTown(CGameHandler & game, const RegionalExploration::Layout & layout,
	const int3 & entry, int land, uint32_t seed)
{
	const auto & map = game.gameState().getMap();
	const TerrainId terrain(GeneratedMapState::terrainIds.at(land));
	auto factions = explorationTownFactions();
	std::mt19937 rng(RegionalExploration::coordinateHash(seed, entry.x, entry.y));
	std::shuffle(factions.begin(), factions.end(), rng);
	std::stable_partition(factions.begin(), factions.end(), [&](const auto faction){ return faction.toFaction()->isNativeTerrain(terrain); });
	const auto covered = coveredByObjects(map);
	for(const auto faction : factions)
	{
		auto town = explorationTownTemplate(game, faction, terrain);
		if(!town) continue;
		const auto anchor = entry + town->appearance->getVisitableOffset();
		if(!map.isInTheMap(anchor) || !layout.townSite(anchor)
			|| !town->appearance->visitableFromOffset(int3(0, 1, 0)).value_or(true)) continue;
		const auto body = siteFootprint(*town->appearance, anchor);
		if(std::any_of(body.begin(), body.end(), [&](const auto & pos)
			{ return !layout.townSite(pos) || covered.count(pos) || map.getTile(pos).blocked() || map.getTile(pos).visitable(); }))
			continue;
		finishExplorationTown(game, *town, faction, entry, rng);
		return town;
	}
	return nullptr;
}

struct StarterMine
{
	MapObjectSubID subtype;
	std::shared_ptr<const ObjectTemplate> shape;
	std::vector<int3> approach;
	int land;
};

std::optional<StarterMine> planStarterMine(const CMap & map, const GeneratedTerrain & pack, const Draft & draft,
	const StarterTown & town, const std::set<int3> & townBody, const int3 & hero, const PlacedSites & sites, std::mt19937 rng)
{
	constexpr int maxMineSteps = 8;
	auto covered = coveredByObjects(map);
	covered.insert(townBody.begin(), townBody.end());
	covered.insert(town.approach.begin(), town.approach.end());
	const auto outward = hero - town.approach.front();
	std::set<int3> fresh;
	struct Proposal
	{
		const GeneratedCell * cell;
		bool outward;
		float score;
	};
	std::vector<Proposal> proposals;
	for(const auto & cell : pack.cells)
	{
		fresh.insert(cell.pos);
		if(cell.land >= 8 || cell.road || cell.pos.dist2dSQ(hero) < 9 || covered.count(cell.pos)) continue;
		const auto delta = cell.pos - hero;
		proposals.push_back({&cell, delta.x * outward.x + delta.y * outward.y > 0,
			model().scoreSite(map, draft, cell, Mine)});
	}
	std::stable_sort(proposals.begin(), proposals.end(), [](const auto & first, const auto & second)
	{
		return std::tie(first.outward, first.score) > std::tie(second.outward, second.score);
	});
	std::array<bool, 7> available{};
	for(const auto subtype : LIBRARY->objtypeh->knownSubObjects(Obj::MINE))
		if(subtype.getNum() >= 0 && subtype.getNum() < available.size())
			available.at(subtype.getNum()) = true;
	for(const auto & proposal : proposals)
	{
		const auto & cell = *proposal.cell;
		const TerrainId terrain(GeneratedMapState::terrainIds.at(cell.land));
		auto remaining = available;
		while(std::any_of(remaining.begin(), remaining.end(), [](bool allowed){ return allowed; }))
		{
			const int type = sample(model().mines.at(cell.land), [&](int i){ return remaining.at(i); }, rng);
			remaining.at(type) = false;
			const MapObjectSubID subtype(type);
			const auto & handler = LIBRARY->objtypeh->getHandlerFor(Obj::MINE, subtype);
			for(const auto & shape : handler.getTemplates(terrain))
			{
				if(!shape->isVisitable()) continue;
				auto path = siteApproach(map, *shape, handler.isVisitableFromTop(), cell.pos,
					hero, fresh, covered, sites, cardinal, draft, townBody);
				if(path.empty() || path.size() > maxMineSteps
					|| !std::all_of(path.begin(), path.end(), [&](const auto & pos){ return fresh.count(pos); })) continue;
				return StarterMine{subtype, shape, std::move(path), cell.land};
			}
		}
	}
	return std::nullopt;
}

struct RoadContinuation
{
	std::vector<int3> path;
	std::optional<size_t> frontierSide;
};

RoadContinuation findRoadContinuation(const CMap & map, const GeneratedTerrain & pack, const Draft & draft,
	const StarterTown & town, std::set<int3> occupied, const int3 & hero, const PlacedSites & sites, bool frontierOnly)
{
	occupied.insert(town.approach.begin(), town.approach.end());
	const auto access = reachable(map, hero, occupied, draft);
	const auto outward = hero - town.approach.front();
	using Target = std::tuple<bool, bool, size_t, int3, size_t>;
	std::optional<Target> target;
	for(const auto & cell : pack.cells)
	{
		if(!access.previous.count(cell.pos)) continue;
		size_t steps = 0;
		auto pos = cell.pos;
		for(; pos != hero && draft.count(pos); pos = access.previous.at(pos))
			++steps;
		if(pos != hero) continue;
		const auto consider = [&](bool frontier, bool backtrack, size_t side)
		{
			const Target candidate{frontier, backtrack, steps, cell.pos, side};
			if(!target || candidate < *target)
				target = candidate;
		};
		if(cell.road && !frontierOnly)
			consider(false, false, 0);
		for(size_t side = 0; side < cardinal.size(); ++side)
		{
			const auto next = cell.pos + cardinal[side];
			if(!map.isInTheMap(next) || occupied.count(next) || sites.foundations.count(next) || readToken(map, draft, next) >= 0)
				continue;
			if(const auto * layout = regionalLayout(map); layout && (layout->terrain(next) == waterTerrain
				|| layout->encounter(next) != RegionalExploration::Encounter::None || layout->townSite(next)))
				continue;
			const auto & tile = map.getTile(next);
			if(!tile.blocked() && !tile.visitable())
			{
				const auto delta = next - hero;
				consider(true, delta.x * outward.x + delta.y * outward.y <= 0, side);
			}
		}
	}
	if(!target) return {};
	const auto [frontier, backtrack, steps, end, side] = *target;
	RoadContinuation route;
	for(auto pos = end; pos != hero; pos = access.previous.at(pos))
		route.path.push_back(pos);
	if(frontier)
		route.frontierSide = side;
	return route;
}

void connectRoadTiles(std::map<int3, uint8_t> & roads, const int3 & from, const int3 & to)
{
	const auto direction = std::find(cardinal.begin(), cardinal.end(), to - from);
	assert(direction != cardinal.end());
	const auto side = std::distance(cardinal.begin(), direction);
	roads[from] |= 1 << side;
	roads[to] |= 1 << ((side + 2) % cardinal.size());
}

void connectStarterRoad(const CMap & map, GeneratedTerrain & pack, Draft & draft, const StarterTown & town,
	const std::optional<StarterMine> & mine, const std::set<int3> & occupied, const int3 & hero, PlacedSites & sites)
{
	std::map<int3, uint8_t> roads;
	const auto connectApproach = [&](const std::vector<int3> & path)
	{
		for(size_t i = 1; i < path.size(); ++i)
			connectRoadTiles(roads, path[i - 1], path[i]);
		if(!path.empty())
			connectRoadTiles(roads, path.back(), hero);
	};
	connectApproach(town.approach);
	const char * destination = "mine";
	if(mine)
		connectApproach(mine->approach);
	if(!mine || model().extendsStarterRoad() || regionalLayout(map))
	{
		const auto route = findRoadContinuation(map, pack, draft, town, occupied, hero, sites, mine.has_value() && !regionalLayout(map));
		connectApproach(route.path);
		// The first unseen tile must connect back when the model generates it.
		if(route.frontierSide)
			roads[route.path.empty() ? hero : route.path.front()] |= 1 << *route.frontierSide;
		if(!mine)
			destination = route.frontierSide ? "frontier" : route.path.empty() ? "end" : "existing";
	}
	for(auto & cell : pack.cells)
	{
		const auto road = roads.find(cell.pos);
		if(road == roads.end()) continue;
		cell.road |= road->second;
		cell.mark = mine && cell.pos == mine->approach.front() ? Mine : Open;
		draft.at(cell.pos) = cell.land | (cell.road << 4) | (cell.mark << 8);
		sites.townApproach.insert(cell.pos);
	}
	logGlobal->debug("GENERATE starter road entrance %s, %d road tiles, continuation %s",
		town.approach.front().toString(), static_cast<int>(roads.size()),
		destination);
}

struct SceneryPlacement
{
	Scenery scenery;
	int3 anchor;
	int land;
};

bool canReserveUnderFog(const CMap & map, const Draft & draft, const int3 & pos)
{
	if(!map.isInTheMap(pos) || GeneratedMapState::token(map, pos) >= 0)
		return false;
	if(const auto * layout = regionalLayout(map); layout && (layout->reserved(pos) || GeneratedMapState::approachReserved(map, pos)))
		return false;
	const auto & tile = map.getTile(pos);
	if(tile.blocked() || tile.visitable())
		return false;
	for(size_t side = 0; side < cardinal.size(); ++side)
	{
		const int token = readToken(map, draft, pos + cardinal[side]);
		if(token >= 0 && ((token >> 4) & (1 << ((side + 2) % 4))))
			return false;
	}
	return true;
}

bool formsSingleTreeGrid(const CMap & map, const Draft & draft, const int3 & pos, int land, const std::set<int3> & grouped)
{
	const auto single = [&](const int3 & other)
	{
		const int token = readToken(map, draft, other);
		return token >= 0 && (token & 15) == land && (token >> 8) == Forest && !grouped.count(other);
	};
	for(int dx : {-1, 1})
		for(int dy : {-1, 1})
			if(single(pos + int3(dx, 0, 0)) && single(pos + int3(0, dy, 0)) && single(pos + int3(dx, dy, 0)))
				return true;
	return false;
}

bool bordersGrove(const int3 & pos, const std::set<int3> & grouped)
{
	return std::any_of(cardinal.begin(), cardinal.end(), [&](const auto & offset){ return grouped.count(pos + offset); });
}

void fillTownCanopy(const CMap & map, Draft & draft, std::span<const int3> towns,
	const std::map<int3, GeneratedCell *> & fresh, const std::set<int3> & reserved,
	const std::set<int3> & protectedExit, const std::set<int3> * grouped = nullptr)
{
	const auto * layout = regionalLayout(map);
	const auto seed = static_cast<uint32_t>(GeneratedMapState::seed(map));
	for(const auto & entry : towns)
	{
		if(std::none_of(fresh.begin(), fresh.end(), [&](const auto & cell){ return inTownApproach(cell.first, entry); }))
			continue;
		const auto center = entry + int3(0, 3, 0);
		std::set<int3> wooded;
		std::vector<GeneratedCell *> candidates;
		float eligibleLand = 0.f;
		for(int y = -townCanopyHalfWindow; y < townCanopyHalfWindow; ++y)
			for(int x = -townCanopyHalfWindow; x < townCanopyHalfWindow; ++x)
			{
				const auto pos = center + int3(x, y, 0);
				if(!map.isInTheMap(pos)) continue;
				const int tile = readToken(map, draft, pos);
				if(tile < 0 || (tile & 15) >= waterTerrain) continue;
				const float terrainScale = townWoodlandScale(TerrainId(GeneratedMapState::terrainIds[tile & 15]));
				eligibleLand += terrainScale;
				const auto freshCell = fresh.find(pos);
				const auto & current = map.getTile(pos);
				const bool forest = freshCell != fresh.end() ? freshCell->second->mark == Forest
					: std::any_of(current.blockingObjects.begin(), current.blockingObjects.end(), [&](const auto & id)
						{
							const auto * object = map.getObject(id);
							return object && (isTree(object->ID) || object->ID == Obj::SHRUB || object->ID == Obj::DEAD_VEGETATION);
						});
				if(forest)
				{
					wooded.insert(pos);
					continue;
				}
				if(freshCell == fresh.end() || reserved.count(pos) || protectedExit.count(pos)
					|| (layout && layout->townSite(pos)) || current.blocked() || current.visitable()) continue;
				auto * cell = freshCell->second;
				if(cell->mark == Open && !cell->road && terrainScale > 0.f)
					candidates.push_back(cell);
			}
		const size_t target = static_cast<size_t>(std::lround(eligibleLand * model().townCanopyTarget));
		while(wooded.size() < target && !candidates.empty())
		{
			const auto score = [&](const GeneratedCell * cell)
			{
				const int adjacent = std::count_if(cardinal.begin(), cardinal.end(), [&](const auto & offset)
					{ return wooded.count(cell->pos + offset); });
				const auto noise = RegionalExploration::coordinateHash(seed, cell->pos.x, cell->pos.y);
				return std::pair(adjacent, noise);
			};
			const auto selected = std::max_element(candidates.begin(), candidates.end(),
				[&](const auto * a, const auto * b){ return score(a) < score(b); });
			auto & cell = **selected;
			candidates.erase(selected);
			if(grouped && !bordersGrove(cell.pos, *grouped)
				&& formsSingleTreeGrid(map, draft, cell.pos, cell.land, *grouped)) continue;
			cell.mark = Forest;
			draft.at(cell.pos) = cell.land | (Forest << 8);
			wooded.insert(cell.pos);
		}
	}
}

std::vector<SceneryPlacement> addTerrainCover(const CMap & map, GeneratedTerrain & pack, Draft & draft,
	const int3 & hero, const PlacedSites & sites, const std::set<int3> & plannedFootprints,
	const std::set<int3> & backdrops, std::span<const int3> towns, std::mt19937 rng)
{
	const Draft original = draft;
	auto reserved = plannedFootprints;
	reserved.insert(hero);
	reserved.insert(sites.townApproach.begin(), sites.townApproach.end());
	std::map<int3, GeneratedCell *> fresh;
	for(auto & cell : pack.cells)
	{
		fresh.emplace(cell.pos, &cell);
		if(cell.mark == Site)
			// Leave a clearing for the building footprint and its entrance.
			for(int y = -model().siteClearance(); y <= model().siteClearance(); ++y)
				for(int x = -model().siteClearance(); x <= model().siteClearance(); ++x)
					reserved.insert(cell.pos + int3(x, y, 0));
	}
	std::map<int, std::vector<Scenery>> mountainPalettes;
	std::vector<SceneryPlacement> mountains;
	auto plannedBlocks = plannedFootprints;
	const auto available = [&](const int3 & pos, int land)
	{
		const auto it = fresh.find(pos);
		if(it == fresh.end() || reserved.count(pos) || sites.foundations.count(pos))
			return false;
		const auto & tile = map.getTile(pos);
		if(tile.blocked() || tile.visitable())
			return false;
		const auto & cell = *it->second;
		return cell.land == land && cell.mark == Open && !cell.road;
	};
	const auto setMark = [&](GeneratedCell & cell, int mark)
	{
		cell.mark = mark;
		draft.at(cell.pos) = cell.land | (cell.road << 4) | (mark << 8);
	};
	for(auto & cell : pack.cells)
	{
		if(cell.land >= 8 || !available(cell.pos, cell.land)) continue;
		const int mark = model().restoreCover(map, draft, cell, backdrops.count(cell.pos), towns, rng);
		if(mark == Open) continue;
		if(mark != Mountain)
		{
			setMark(cell, mark);
			continue;
		}

		const auto [entry, added] = mountainPalettes.try_emplace(cell.land);
		if(added)
			entry->second = scenery(Mountain, TerrainId(GeneratedMapState::terrainIds.at(cell.land)));
		auto & palette = entry->second;
		std::shuffle(palette.begin(), palette.end(), rng);
		for(const auto & choice : palette)
		{
			const auto & blocked = choice.shape->getBlockedOffsets();
			const auto anchor = cell.pos - *blocked.begin();
			const auto footprint = siteFootprint(*choice.shape, anchor);
			int known = 0;
			if(!map.isInTheMap(anchor) || !std::all_of(footprint.begin(), footprint.end(), [&](const auto & pos)
			{
				if(fresh.count(pos))
				{
					++known;
					return available(pos, cell.land);
				}
				return !reserved.count(pos) && !sites.foundations.count(pos) && canReserveUnderFog(map, draft, pos);
			}) || 3 * known < footprint.size())
				continue;

			for(const auto & offset : blocked)
			{
				const auto pos = anchor + offset;
				const auto it = fresh.find(pos);
				if(it != fresh.end())
					setMark(*it->second, Mountain);
				plannedBlocks.insert(pos);
			}
			reserved.insert(footprint.begin(), footprint.end());
			mountains.push_back({choice, anchor, cell.land});
			break;
		}
	}
	if(!canContinue(map, draft, hero, plannedBlocks) && canContinue(map, original, hero, plannedFootprints))
	{
		for(auto & cell : pack.cells)
			cell.mark = original.at(cell.pos) >> 8;
		draft = original;
		mountains.clear();
		plannedBlocks = plannedFootprints;
	}
	if(model().townCanopyTarget > 0.f && !towns.empty())
	{
		std::set<int3> protectedExit;
		if(canContinue(map, draft, hero, plannedBlocks, &protectedExit))
		{
			for(const auto & [pos, land] : sites.foundations)
				reserved.insert(pos);
			fillTownCanopy(map, draft, towns, fresh, reserved, protectedExit);
		}
	}
	return mountains;
}

const RegionalExploration::Layout * settlementLayout(const CMap & map)
{
	return model().settlementDensity > 0 ? regionalLayout(map) : nullptr;
}

bool roadsideWalkable(const CMap & map, const Draft & draft, const int3 & pos, const RegionalExploration::Layout * layout = nullptr)
{
	if(!map.isInTheMap(pos) || (layout && layout->townSite(pos))) return false;
	const int token = readToken(map, draft, pos);
	if(token < 0)
	{
		if(!layout || layout->terrain(pos) == waterTerrain || layout->encounter(pos) != RegionalExploration::Encounter::None)
			return false;
	}
	else if((token & 15) >= 8 || (draft.count(pos) && (blocksExploration(token >> 8) || (token >> 8) == Resource)))
		return false;
	const auto & tile = map.getTile(pos);
	return !tile.blocked() && !tile.visitable();
}

int maximumRoadDetour(const CMap & map)
{
	if(settlementLayout(map)) return model().settlementDetour;
	return model().roadsideSceneGeometry ? sceneApproachSteps : roadsideSteps;
}

std::map<int3, int> roadsideDistance(const CMap & map, const Draft & draft, const std::set<int3> & starts,
	const std::set<int3> & excluded)
{
	std::map<int3, int> distance;
	std::vector<int3> queue;
	const int maxDistance = maximumRoadDetour(map) - 1;
	const auto * layout = settlementLayout(map);
	for(const auto & start : starts)
		if(!excluded.count(start) && roadsideWalkable(map, draft, start, layout))
		{
			distance.emplace(start, 0);
			queue.push_back(start);
		}
	for(size_t i = 0; i < queue.size(); ++i)
	{
		const auto pos = queue[i];
		const auto depth = distance.at(pos);
		if(depth >= maxDistance) continue;
		for(const auto & delta : cardinal)
		{
			const auto next = pos + delta;
			if(excluded.count(next) || distance.count(next) || !roadsideWalkable(map, draft, next, layout)) continue;
			distance.emplace(next, depth + 1);
			queue.push_back(next);
		}
	}
	return distance;
}

std::vector<int3> roadApproach(const CMap & map, const Draft & draft, const ObjectTemplate & shape,
	bool fromTop, const int3 & entry, std::set<int3> occupied)
{
	std::set<int3> approaches;
	for(const auto & delta : cardinal)
		if((fromTop || delta.y >= 0) && shape.visitableFromOffset(delta).value_or(true))
			approaches.insert(entry + delta);
	const auto body = siteFootprint(shape, entry + shape.getVisitableOffset());
	occupied.insert(body.begin(), body.end());
	const auto distance = roadsideDistance(map, draft, approaches, occupied);
	std::optional<std::pair<int, int3>> road;
	const auto * layout = settlementLayout(map);
	for(const auto & [pos, value] : distance)
		if(layout ? layout->road(pos) != 0 : ((readToken(map, draft, pos) >> 4) & 15) != 0)
		{
			const auto candidate = std::make_pair(value, pos);
			if(!road || candidate < *road)
				road = candidate;
		}
	if(!road) return {};
	auto [depth, pos] = *road;
	std::vector<int3> path{pos};
	while(depth > 0)
	{
		const auto next = std::find_if(cardinal.begin(), cardinal.end(), [&](const auto & delta)
		{
			const auto it = distance.find(pos + delta);
			return it != distance.end() && it->second == depth - 1;
		});
		assert(next != cardinal.end());
		pos += *next;
		path.push_back(pos);
		--depth;
	}
	return path;
}

struct RegionTheme
{
	GameResID::Type resource;
	std::array<MapObjectID, 2> landmarks;
};

const std::array<RegionTheme, 7> themes{{
	{GameResID::ORE, {Obj::MERCENARY_CAMP, Obj::SCHOOL_OF_WAR}},
	{GameResID::WOOD, {Obj::STABLES, Obj::GARDEN_OF_REVELATION}},
	{GameResID::GEMS, {Obj::HILL_FORT, Obj::MARLETTO_TOWER}},
	{GameResID::CRYSTAL, {Obj::SCHOOL_OF_MAGIC, Obj::MAGIC_WELL}},
	{GameResID::GOLD, {Obj::OASIS, Obj::FOUNTAIN_OF_YOUTH}},
	{GameResID::MERCURY, {Obj::MYSTICAL_GARDEN, Obj::MAGIC_WELL}},
	{GameResID::SULFUR, {Obj::STAR_AXIS, Obj::LEARNING_STONE}}
}};

std::vector<ExpeditionSite> planExpeditions(const RegionalExploration::Layout & layout, int width, int height, uint32_t seed)
{
	const int3 center(width / 2, height / 2, 0);
	const auto distances = layout.roadDistances(center, width * height);
	const auto available = LIBRARY->objtypeh->knownSubObjects(Obj::MINE);
	const auto & catalog = model().landmarkCatalog;
	const auto district = [](const int3 & pos)
	{
		return std::pair(pos.x / RegionalExploration::districtSide, pos.y / RegionalExploration::districtSide);
	};
	std::vector<ExpeditionSite> sites;
	std::set<std::pair<int, int>> occupied;
	std::set<int> represented;
	const auto eligible = [&](const int3 & entry)
	{
		if(distanceInTiles(entry, center) < 16 || (std::abs(entry.y - center.y) <= 10 && std::abs(entry.x - center.x) <= 27)
			|| layout.reserved(entry) || (layout.destinationTown() && distanceInTiles(entry, *layout.destinationTown()) <= 9))
			return false;
		return std::none_of(sites.begin(), sites.end(), [&](const auto & site){ return distanceInTiles(site.entry, entry) <= 6; });
	};
	const auto fits = [&](const int3 & entry, const ObjectTemplate & shape)
	{
		const auto inside = [&](const int3 & p){ return p.x >= 0 && p.x < width && p.y >= 0 && p.y < height; };
		const auto anchor = entry + shape.getVisitableOffset();
		if(!inside(anchor)) return false;
		for(const auto & p : siteFootprint(shape, anchor))
			if(!inside(p) || layout.reserved(p) || distanceInTiles(p, center) < 12)
				return false;
		return true;
	};
	const int3 south(0, 1, 0);
	std::vector<int3> roads;
	for(const auto & [pos, steps] : distances)
		if(eligible(pos - south))
			roads.push_back(pos);
	const auto hash = [&](const int3 & p){ return RegionalExploration::coordinateHash(seed, p.x, p.y); };
	const auto support = [&](const int3 & road, int land) -> std::optional<ExpeditionSite>
	{
		const auto & landmarks = themes.at(land).landmarks;
		for(size_t i = 0; i < landmarks.size(); ++i)
		{
			const auto type = landmarks.at((i + hash(road)) % landmarks.size());
			const auto match = std::find_if(catalog.begin(), catalog.end(), [&](const auto & item){ return item.type.id == type; });
			if(match == catalog.end() || match->variants.at(land).empty()) continue;
			for(const auto & [pos, steps] : layout.roadDistances(road, 18))
			{
				const auto entry = pos - south;
				if(steps < 7 || distanceInTiles(pos, road) < 7 || !eligible(entry) || layout.preferredLand(entry) != land) continue;
				for(const auto & variant : match->variants.at(land))
					for(const auto & shape : variant.shapes)
						if(fits(entry, *shape))
							return ExpeditionSite{match->type, variant.subtype, shape, entry, land, 0};
			}
		}
		return std::nullopt;
	};

	const auto tryPair = [&](const int3 & road)
	{
		const auto entry = road - south;
		const int land = layout.preferredLand(entry);
		const MapObjectSubID subtype(themes.at(land).resource);
		if(std::find(available.begin(), available.end(), subtype) == available.end()) return;
		const auto & handler = LIBRARY->objtypeh->getHandlerFor(Obj::MINE, subtype);
		const auto shapes = handler.getTemplates(TerrainId(GeneratedMapState::terrainIds.at(land)));
		const auto shape = std::find_if(shapes.begin(), shapes.end(), [&](const auto & item)
		{
			return item->isVisitable() && CResourceHandler::get()->existsResource(item->animationFile.addPrefix("SPRITES/"))
				&& fits(entry, *item);
		});
		if(shape == shapes.end()) return;
		const auto landmark = support(road, land);
		if(!landmark) return;
		const int guards = std::clamp(distances.at(road) / 3, 6, 40);
		sites.push_back({{Obj::MINE, "mine"}, subtype, *shape, entry, land, guards});
		sites.push_back(*landmark);
		represented.insert(land);
		occupied.insert(district(entry));
	};
	// Pick a short route, cover as many different regions as possible, then fill empty districts.
	const auto first = [&](const int3 & p){ return distances.at(p) + int(hash(p) % 22); };
	std::stable_sort(roads.begin(), roads.end(), [&](const auto & a, const auto & b){ return first(a) < first(b); });
	for(const auto & road : roads)
	{
		tryPair(road);
		if(!sites.empty()) break;
	}
	std::stable_sort(roads.begin(), roads.end(), [&](const auto & a, const auto & b){ return hash(a) < hash(b); });
	for(bool unique : {true, false})
		for(const auto & road : roads)
		{
			const auto entry = road - south;
			if(occupied.count(district(entry)) || !eligible(entry)) continue;
			if(unique && represented.count(layout.preferredLand(entry))) continue;
			tryPair(road);
		}
	if(!sites.empty())
	{
		auto nearest = sites.begin();
		for(auto mine = sites.begin(); mine != sites.end(); mine += 2)
			if(distances.at(mine->entry + south) < distances.at(nearest->entry + south))
				nearest = mine;
		nearest->guards = 0;
	}
	return sites;
}

CreatureID expeditionGuard(int land)
{
	const TerrainId terrain(GeneratedMapState::terrainIds.at(land));
	for(const auto faction : explorationTownFactions())
	{
		const auto * definition = faction.toFaction();
		const auto & levels = definition->getTown()->creatures;
		if(definition->isNativeTerrain(terrain) && !levels.empty() && !levels.front().empty())
			return levels.front().front();
	}
	return CreatureID::TROGLODYTES;
}

void publishExpedition(CGameHandler & game, const ExpeditionSite & site)
{
	auto object = game.createNewObject(site.entry, site.type.id, site.subtype, site.shape);
	object->setAnchorPos(site.entry + site.shape->getVisitableOffset());
	if(GeneratedMapState::token(game.gameState().getMap(), site.entry) < 0)
		game.setScriptVariable(GeneratedMapState::foundationScope, site.entry.toString(), JsonNode(site.land));
	if(site.guards)
	{
		auto & mine = dynamic_cast<CGMine &>(*object);
		mine.putStack(SlotID(0), std::make_unique<CStackInstance>(&game.gameInfo(), expeditionGuard(site.land), site.guards));
	}
	game.newObject(object, PlayerColor::NEUTRAL);
	logGlobal->info("GENERATE expedition %s at %s land %d subtype %d guards %d", site.type.name,
		site.entry.toString(), site.land, site.subtype.getNum(), site.guards);
}

struct SitePlacement
{
	SiteType type;
	MapObjectSubID subtype;
	std::shared_ptr<const ObjectTemplate> shape;
	int3 entry;
	int land;
	std::vector<int3> roadPath;
	std::vector<int3> heroPath;
};

struct RoadHistory
{
	std::map<MapObjectID, std::array<int, RegionalExploration::roadHistoryDistances.size()>> types;
	std::array<int, RegionalExploration::roadHistoryDistances.size()> totals{};
};

RoadHistory readRoadHistory(const RegionalExploration::Layout & layout, const int3 & center, const PlacedSites & sites)
{
	RoadHistory history;
	const auto anchor = layout.roadAnchor(center);
	if(!anchor) return history;
	const auto & bins = RegionalExploration::roadHistoryDistances;
	const auto distances = layout.roadDistances(*anchor, bins.back());
	for(const auto & [type, entry] : sites.entrances)
	{
		const int delta = distanceInTiles(entry, center);
		if(entry.z != center.z || type == Obj::MINE || delta <= 6 || delta > bins.back() + 2 * RegionalExploration::roadHistoryApproach)
			continue;
		const auto parent = layout.roadAnchor(entry);
		if(!parent) continue;
		const auto found = distances.find(*parent);
		if(found == distances.end()) continue;
		const auto bin = std::lower_bound(bins.begin(), bins.end(), found->second) - bins.begin();
		++history.types[type][bin];
		++history.totals[bin];
	}
	return history;
}

float roadMemoryScore(const RoadMemory & memory, const RoadHistory & history, MapObjectID kind, float novelty)
{
	const auto type = history.types.find(kind);
	if(type == history.types.end()) return 0.f;
	const auto repetitions = type->second[0] + type->second[1] + type->second[2];
	if(memory.attention.empty())
		return -(memory.strength + novelty) * std::log1p(repetitions);
	float matched = 0.f, other = 0.f;
	for(size_t index = 0; index < history.totals.size(); ++index)
	{
		const float weight = std::exp(memory.attention[index]);
		matched += weight * type->second[index];
		other += weight * (history.totals[index] - type->second[index]);
	}
	matched *= std::exp(memory.attention.back());
	return -memory.strength * matched / (1.f + matched + other) - novelty * std::log1p(repetitions);
}

std::optional<MapObjectID> closestSceneSite(const PlacedSites & sites, const int3 & position)
{
	using Neighbor = std::tuple<int, int3, MapObjectID>;
	std::optional<Neighbor> closest;
	for(const auto & [type, entry] : sites.entrances)
	{
		if(entry.z != position.z || type == Obj::MINE) continue;
		const int distance = distanceInTiles(entry, position);
		if(distance < 4 || distance > 9) continue;
		const Neighbor neighbor{entry.dist2dSQ(position), entry, type};
		if(!closest || neighbor < *closest)
			closest = neighbor;
	}
	return closest ? std::make_optional(std::get<2>(*closest)) : std::nullopt;
}

std::array<bool, 4> landmarkEnvironment(const CMap & map, const Draft & draft, const int3 & center, const PlacedSites & sites)
{
	int forest = 0;
	bool water = false, rock = false, branch = false;
	const auto * layout = settlementLayout(map);
	for(int y = -2; y <= 2; ++y)
		for(int x = -2; x <= 2; ++x)
		{
			if(x == 0 && y == 0) continue;
			const auto position = center + int3(x, y, 0);
			const int token = readToken(map, draft, position);
			if(token < 0)
			{
				water |= layout && layout->terrain(position) == waterTerrain;
				continue;
			}
			const int mark = token >> 8;
			forest += mark == Forest || sites.forestBlocks.count(position);
			water |= (token & 15) == waterTerrain;
			rock |= mark == Stone || mark == Mountain || sites.mountainBlocks.count(position);
			branch |= layout && std::popcount(static_cast<unsigned>((token >> 4) & 15)) >= 3;
		}
	return {forest >= 2, water, rock, branch};
}

bool hasRockyLandmarkContext(const CMap & map, const Draft & draft, const GeneratedCell & cell,
	const PlacedSites & sites, const RegionalExploration::Layout & layout)
{
	int land = 0, water = 0, rockyGround = 0, swamp = 0, rocks = 0;
	for(int y = -5; y <= 5; y += 2)
		for(int x = -5; x <= 5; x += 2)
		{
			const auto pos = cell.pos + int3(x, y, 0);
			const int token = readToken(map, draft, pos);
			const int ground = token >= 0 ? token & 15 : layout.terrain(pos);
			if(ground == waterTerrain)
				++water;
			if(ground < 0 || ground >= waterTerrain) continue;
			++land;
			rockyGround += GeneratedMapState::terrainIds[ground] == ETerrainId::ROUGH;
			swamp += GeneratedMapState::terrainIds[ground] == ETerrainId::SWAMP;
			const int mark = token >= 0 ? token >> 8 : Open;
			rocks += mark == Stone || mark == Mountain || sites.mountainBlocks.count(pos);
		}
	return land >= 10 && 20 * water < 3 * (land + water) && 5 * swamp < 3 * land
		&& (GeneratedMapState::terrainIds[cell.land] == ETerrainId::ROUGH
			|| 2 * rockyGround >= land || 20 * rocks >= 3 * land
			|| (rockyGround + rocks >= 3 && layout.districtType(cell.pos, model().motifProbabilities) == 2));
}

float scenePositionScore(const CMap & map, const Draft & draft, const GeneratedCell & cell, const PlacedSites & sites)
{
	const auto & weights = model().roadsideSceneGeometry;
	if(!weights) return 0.f;
	const auto [forest, water, rock, branch] = landmarkEnvironment(map, draft, cell.pos, sites);
	return weights->at(0) * forest + weights->at(1) * water + weights->at(2) * rock
		+ weights->at(3) * closestSceneSite(sites, cell.pos).has_value() + model().settlementBranchOdds * branch;
}

std::optional<SitePlacement> planSite(const CMap & map, const Draft & draft, const GeneratedCell & cell, const int3 & hero,
	const std::set<int3> & fresh, const std::set<int3> & covered, const PlacedSites & sites, const std::set<int3> & occupied, std::mt19937 & rng)
{
	const bool roadside = !draft.empty();
	const auto * layout = settlementLayout(map);
	const int spacing = layout ? model().settlementSpacing : 4;
	const auto neighbor = roadside && model().roadsideSceneGeometry ? closestSceneSite(sites, cell.pos) : std::nullopt;
	const auto knownNeighbor = std::find_if(siteTypes.begin(), siteTypes.end(), [&](const auto & item){ return neighbor == item.id; });
	const auto & catalog = model().landmarkCatalog;
	const bool useCatalog = layout && !catalog.empty();
	const auto neighborName = useCatalog && neighbor ? unscopedIdentifier(LIBRARY->objtypeh->getJsonKey(*neighbor)) : std::string{};
	const auto environment = useCatalog ? landmarkEnvironment(map, draft, cell.pos, sites) : std::array<bool, 4>{};
	const bool rockyContext = useCatalog && model().rockyLandmarkBias && hasRockyLandmarkContext(map, draft, cell, sites, *layout);
	const auto & memory = model().roadMemory;
	const auto history = useCatalog && memory ? readRoadHistory(*layout, cell.pos, sites) : RoadHistory{};
	const TerrainId terrain(GeneratedMapState::terrainIds.at(cell.land));
	std::set<MapObjectID> repeatedTypes;
	if(layout && history.types.contains(Obj::WINDMILL) && layout->preferredLand(cell.pos) >= 0)
		repeatedTypes.insert(Obj::WINDMILL);
	std::map<MapObjectID, int> nearbyTypes;
	int nearbyBanksAndCorpses = 0;
	for(const auto & [type, entry] : sites.entrances)
	{
		if(entry.z != cell.pos.z) continue;
		const int distance = distanceInTiles(entry, cell.pos);
		if(distance < spacing) return std::nullopt;
		if(distance <= 6) repeatedTypes.insert(type);
		if(!useCatalog && entry.dist2dSQ(cell.pos) <= 64) ++nearbyTypes[type];
		if(rockyContext && distance <= 9 && (type == Obj::CREATURE_BANK || type == Obj::CORPSE))
			++nearbyBanksAndCorpses;
	}
	Vector scores;
	std::vector<bool> allowed;
	for(size_t i = 0; i < (useCatalog ? catalog.size() : siteTypes.size()); ++i)
	{
		const auto & type = useCatalog ? catalog[i].type : siteTypes[i];
		const bool eligible = !repeatedTypes.count(type.id) && (!useCatalog
			|| (!catalog[i].variants[cell.land].empty() && (!catalog[i].rockyOnly || rockyContext)));
		if(useCatalog)
		{
			const auto weight = catalog[i].neighbors.find(neighborName);
			float score = catalog[i].ground[cell.land] + (weight == catalog[i].neighbors.end() ? 0.f : weight->second);
			for(size_t feature = 0; feature < 3; ++feature)
				score += catalog[i].surroundings[2 * feature + environment[feature]];
			if(memory)
				score += roadMemoryScore(*memory, history, type.id, catalog[i].roadNovelty);
			if(rockyContext)
			{
				score += catalog[i].rockyLogOdds;
				if(type.id == Obj::CREATURE_BANK || type.id == Obj::CORPSE)
					score += std::min(0.f, catalog[i].rockyLogOdds) * std::min(nearbyBanksAndCorpses, 2);
			}
			scores.push_back(score);
		}
		else
		{
			scores.push_back(model().siteGround[i][cell.land] + (roadside ? model().roadsideTypeBias.at(i) : 0.f)
				+ (knownNeighbor != siteTypes.end() ? model().roadsideScenePairs.at(knownNeighbor - siteTypes.begin()).at(i) : 0.f)
				+ model().siteRepeat[i][1]*std::log1p(nearbyTypes[type.id]));
		}
		allowed.push_back(eligible);
	}
	while(std::find(allowed.begin(),allowed.end(),true) != allowed.end())
	{
		const int i = sample(scores,[&](int k){ return allowed[k]; },rng);
		allowed[i] = false;
		const auto & type = useCatalog ? catalog[i].type : siteTypes[i];
		const auto tryVariant = [&](MapObjectSubID sub, std::vector<std::shared_ptr<const ObjectTemplate>> shapes) -> std::optional<SitePlacement>
		{
			const auto & handler = LIBRARY->objtypeh->getHandlerFor(type.id,sub);
			std::shuffle(shapes.begin(),shapes.end(),rng);
			for(const auto & shape : shapes)
			{
				if(!shape->isVisitable()) continue;
				const bool fromTop = handler.isVisitableFromTop();
				std::vector<int3> approach;
				if(roadside)
				{
					const auto body = siteFootprint(*shape, cell.pos + shape->getVisitableOffset());
					if(std::any_of(body.begin(), body.end(), [&](const auto & pos)
					{
						const auto it = draft.find(pos);
						if(covered.count(pos)) return true;
						if(pos == cell.pos || it == draft.end()) return false;
						const int mark = it->second >> 8;
						return mark != Open && !(layout && (mark == Forest || mark == Stone));
					}))
						continue;
					approach = roadApproach(map, draft, *shape, fromTop, cell.pos, occupied);
					if(approach.empty()) continue;
				}
				auto access = siteApproach(map,*shape,fromTop,cell.pos,hero,fresh,covered,sites,int3::getDirs(),draft,occupied,
					layout && !approach.empty());
				if(access.empty()) continue;
				return SitePlacement{type, sub, shape, cell.pos, cell.land, std::move(approach), std::move(access)};
			}
			return std::nullopt;
		};
		if(useCatalog)
		{
			std::vector<std::pair<double, const LandmarkVariant *>> ranked;
			for(const auto & variant : catalog[i].variants[cell.land])
			{
				const double uniform = (1.0 + rng()) / (2.0 + std::mt19937::max());
				ranked.emplace_back(variant.score - std::log(-std::log(uniform)), &variant);
			}
			std::stable_sort(ranked.begin(), ranked.end(), [](const auto & a, const auto & b){ return a.first > b.first; });
			for(const auto & [score, variant] : ranked)
				if(auto site = tryVariant(variant->subtype, variant->shapes))
					return site;
		}
		else
		{
			for(const auto subtype : LIBRARY->objtypeh->knownSubObjects(type.id))
			{
				const auto & handler = LIBRARY->objtypeh->getHandlerFor(type.id, subtype);
				if(auto site = tryVariant(subtype, handler.getTemplates(terrain)))
					return site;
			}
		}
	}
	return std::nullopt;
}

void publishSite(CGameHandler & game, const SitePlacement & site, PlacedSites & sites)
{
	const auto & map = game.gameState().getMap();
	auto object = game.createNewObject(site.entry, site.type.id, site.subtype, site.shape);
	object->setAnchorPos(site.entry + site.shape->getVisitableOffset());
	if(GeneratedMapState::token(map, site.entry) < 0)
		game.setScriptVariable(GeneratedMapState::foundationScope, site.entry.toString(), JsonNode(site.land));
	game.newObject(object, PlayerColor::NEUTRAL);
	sites.add(*object, site.land);
	const auto mask = siteFootprint(*site.shape, object->anchorPos());
	const auto underFog = std::count_if(mask.begin(), mask.end(), [&](const auto & p){ return GeneratedMapState::token(map,p) < 0; });
	logGlobal->info("GENERATE site %s at %s footprint %d under fog %d", site.type.name, site.entry.toString(), mask.size(), underFog);
	if(!site.roadPath.empty())
		logGlobal->info("GENERATE roadside site %s at %s approach %d steps", site.type.name, site.entry.toString(), site.roadPath.size());
}

std::vector<SitePlacement> planRoadsideSites(const CMap & map, GeneratedTerrain & pack, Draft & draft, const int3 & hero,
	std::set<int3> & occupied, PlacedSites & sites, std::mt19937 rng)
{
	if(model().roadsideDensity <= 0 || pack.cells.empty()) return {};
	std::set<int3> fresh;
	auto covered = coveredByObjects(map);
	covered.insert(occupied.begin(), occupied.end());
	std::set<int3> roads;
	const int detour = maximumRoadDetour(map);
	const auto * layout = settlementLayout(map);
	const int spacing = layout ? model().settlementSpacing : 4;
	for(const auto & cell : pack.cells)
	{
		fresh.insert(cell.pos);
		for(int dy = -detour; dy <= detour; ++dy)
			for(int dx = -detour; dx <= detour; ++dx)
			{
				if(model().roadsideSceneGeometry && std::abs(dx) + std::abs(dy) > detour) continue;
				const auto pos = cell.pos + int3(dx, dy, 0);
				const bool anchor = layout ? layout->road(pos) != 0 : ((readToken(map, draft, pos) >> 4) & 15) != 0;
				if(anchor && roadsideWalkable(map, draft, pos, layout))
					roads.insert(pos);
			}
	}
	if(roads.empty()) return {};
	const float density = layout ? model().settlementDensity : model().roadsideDensity;
	const int capacity = std::lround(density * roads.size());
	if(capacity <= 0) return {};
	const auto distance = roadsideDistance(map, draft, roads, occupied);
	const int existing = std::count_if(sites.entrances.begin(), sites.entrances.end(), [&](const auto & entry)
	{
		if(entry.first == Obj::MINE) return false;
		return std::any_of(cardinal.begin(), cardinal.end(), [&](const auto & delta){ return distance.count(entry.second + delta); });
	});
	const int quota = std::min(layout ? 4 : 2, capacity - existing);
	if(quota <= 0) return {};

	std::vector<std::pair<float, GeneratedCell *>> candidates;
	const auto consider = [&](GeneratedCell & cell, bool deferred)
	{
		const bool softCover = layout && (cell.mark == Forest || cell.mark == Stone);
		if(cell.road || (cell.mark != Open && cell.mark != Site && !softCover) || cell.pos == hero || cell.land >= 8
			|| covered.count(cell.pos) || sites.foundations.count(cell.pos)
			|| (!softCover && !roadsideWalkable(map, draft, cell.pos, layout)))
			return;
		if(std::none_of(cardinal.begin(), cardinal.end(), [&](const auto & delta){ return distance.count(cell.pos + delta); }))
			return;
		if(std::any_of(sites.entrances.begin(), sites.entrances.end(), [&](const auto & entry)
		{
			return entry.second.z == cell.pos.z && distanceInTiles(entry.second, cell.pos) < spacing;
		}))
			return;
		const float score = model().scoreSite(map, draft, cell, Site) + scenePositionScore(map, draft, cell, sites);
		candidates.emplace_back(score - (deferred ? .5f : 0.f), &cell);
	};
	for(auto & cell : pack.cells)
		consider(cell, false);
	std::map<int3, GeneratedCell> deferred;
	if(layout)
		for(const auto & cell : pack.cells)
			for(int dy = -2; dy <= 2; ++dy)
				for(int dx = -2; dx <= 2; ++dx)
				{
					const auto position = cell.pos + int3(dx, dy, 0);
					if(deferred.count(position) || readToken(map, draft, position) >= 0
						|| !canReserveUnderFog(map, draft, position) || !distance.count(position))
						continue;
					std::seed_seq seed{static_cast<uint32_t>(GeneratedMapState::seed(map)), static_cast<uint32_t>(position.x), static_cast<uint32_t>(position.y)};
					std::mt19937 probe(seed);
					auto prediction = model().predict(map, draft, position, true, sites.foundations, probe);
					if(prediction.road) continue;
					auto & proposed = deferred.emplace(position, prediction).first->second;
					consider(proposed, true);
				}
	std::stable_sort(candidates.begin(), candidates.end(), [](const auto & a, const auto & b){ return a.first > b.first; });
	std::vector<SitePlacement> planned;
	auto proposedSites = sites;
	const size_t attempts = layout ? 32 : 16;
	for(size_t i = 0; i < std::min(attempts, candidates.size()) && static_cast<int>(planned.size()) < quota; ++i)
	{
		if(model().roadsideSceneGeometry && !planned.empty())
		{
			const auto rank = [&](const auto & item)
			{
				const bool gainedNeighbor = !closestSceneSite(sites, item.second->pos) && closestSceneSite(proposedSites, item.second->pos);
				return item.first + model().roadsideSceneGeometry->at(3) * gainedNeighbor;
			};
			const auto next = std::max_element(candidates.begin() + i, candidates.end(), [&](const auto & a, const auto & b)
			{
				return rank(a) < rank(b);
			});
			std::iter_swap(candidates.begin() + i, next);
		}
		auto & cell = *candidates[i].second;
		auto proposal = planSite(map, draft, cell, hero, fresh, covered, proposedSites, occupied, rng);
		if(!proposal) continue;
		const auto body = siteFootprint(*proposal->shape, proposal->entry + proposal->shape->getVisitableOffset());
		occupied.insert(body.begin(), body.end());
		covered.insert(body.begin(), body.end());
		if(layout)
			for(auto & part : pack.cells)
				if(body.count(part.pos) && (part.mark == Forest || part.mark == Stone))
				{
					part.mark = Open;
					draft.at(part.pos) = part.land;
				}
		proposedSites.entrances.emplace_back(proposal->type.id, proposal->entry);
		sites.townApproach.insert(proposal->roadPath.begin(), proposal->roadPath.end());
		proposedSites.townApproach.insert(proposal->roadPath.begin(), proposal->roadPath.end());
		if(model().roadsideWoodland)
		{
			sites.townApproach.insert(proposal->heroPath.begin() + 1, proposal->heroPath.end());
			proposedSites.townApproach.insert(proposal->heroPath.begin() + 1, proposal->heroPath.end());
		}
		cell.mark = Site;
		if(const auto it = draft.find(cell.pos); it != draft.end())
			it->second = cell.land | (Site << 8);
		planned.push_back(std::move(*proposal));
	}
	return planned;
}

std::set<int3> woodlandBackdrops(const std::vector<SitePlacement> & sites)
{
	std::set<int3> backdrops;
	if(!model().roadsideWoodland) return backdrops;
	for(const auto & site : sites)
	{
		const auto outward = site.entry - site.roadPath.back();
		for(int y = -5; y <= 5; ++y)
			for(int x = -5; x <= 5; ++x)
			{
				const int forward = x * outward.x + y * outward.y;
				const int side = std::abs(x * outward.y - y * outward.x);
				if(forward >= 1 && side <= 3 && forward + side >= 2 && forward + side <= 5)
					backdrops.insert(site.entry + int3(x, y, 0));
			}
	}
	return backdrops;
}

bool hasRoadForTrail(const CMap & map, const Draft & draft, const int3 & start)
{
	std::vector<int3> queue{start};
	std::set<int3> seen{start};
	for(size_t i = 0; i < queue.size() && queue.size() < minimumRoadForTrail; ++i)
	{
		const auto mask = (readToken(map, draft, queue[i]) >> 4) & 15;
		for(size_t side = 0; side < cardinal.size(); ++side)
		{
			if(!(mask & (1 << side))) continue;
			const auto next = queue[i] + cardinal[side];
			const auto neighbor = readToken(map, draft, next);
			if(neighbor >= 0 && (neighbor & (1 << (4 + (side + 2) % cardinal.size()))) && seen.insert(next).second)
				queue.push_back(next);
		}
	}
	return queue.size() >= minimumRoadForTrail;
}

void addRoadsideTrail(const CMap & map, GeneratedTerrain & pack, const Draft & draft, const std::vector<SitePlacement> & sites)
{
	if(!model().roadsideTrails) return;
	const bool settlements = settlementLayout(map) != nullptr;
	const size_t maxSteps = settlements ? sceneApproachSteps : maximumTrailSteps;
	int remaining = settlements ? 2 : 1;
	for(const auto & site : sites)
	{
		const auto & path = site.roadPath;
		if(path.size() < 2 || path.size() > maxSteps || !draft.count(site.entry)
			|| std::any_of(path.begin(), path.end(), [&](const auto & pos){ return !draft.count(pos); }))
			continue;
		const auto mask = static_cast<unsigned>((draft.at(path.front()) >> 4) & 15);
		if(std::popcount(mask) > 2 || !hasRoadForTrail(map, draft, path.front())) continue;

		std::map<int3, uint8_t> roads;
		for(size_t i = 1; i < path.size(); ++i)
			connectRoadTiles(roads, path[i - 1], path[i]);
		connectRoadTiles(roads, path.back(), site.entry);
		for(auto & cell : pack.cells)
		{
			const auto edge = roads.find(cell.pos);
			if(edge == roads.end()) continue;
			cell.addTrailEdges(edge->second);
		}
		logGlobal->info("GENERATE roadside trail %s from %s to %s, %d steps", site.type.name,
			path.front().toString(), site.entry.toString(), path.size());
		if(--remaining == 0) return;
	}
}

Vector groveFeatures(const CMap & map, const Draft & draft, const SceneryPlacement & candidate,
	const std::set<int3> & footprint, const std::set<int3> & blocked)
{
	Vector features(GeneratedMapState::terrainIds.size() + 8);
	features.at(candidate.land) = 1;
	auto geometry = features.begin() + GeneratedMapState::terrainIds.size();
	geometry[0] = blocked.size() / 12.f;
	geometry[1] = footprint.size() / 24.f;
	geometry[2] = std::count_if(footprint.begin(), footprint.end(), [&](const auto & pos)
	{
		return readToken(map, draft, pos) >= 0;
	}) / static_cast<float>(footprint.size());
	geometry[3] = std::count_if(blocked.begin(), blocked.end(), [&](const auto & pos)
	{
		const int token = readToken(map, draft, pos);
		return token >= 0 && token >> 8 == Forest;
	}) / static_cast<float>(blocked.size());

	std::set<int3> ring;
	for(const auto & pos : blocked)
		for(int dy = -1; dy <= 1; ++dy)
			for(int dx = -1; dx <= 1; ++dx)
				ring.insert(pos + int3(dx, dy, 0));
	int known = 0;
	for(const auto & pos : ring)
	{
		if(footprint.count(pos)) continue;
		const int token = readToken(map, draft, pos);
		if(token < 0) continue;
		++known;
		const int mark = token >> 8;
		geometry[4] += mark == Forest;
		geometry[5] += mark == Mountain;
		geometry[6] += (token & 15) == 8;
		geometry[7] += ((token >> 4) & 15) != 0;
	}
	for(int i = 4; i < 8; ++i)
		geometry[i] /= std::max(1, known);
	return features;
}

std::vector<SceneryPlacement> planForestGroups(const CMap & map, GeneratedTerrain & pack, Draft & draft, const int3 & hero,
	const PlacedSites & sites, const std::set<int3> & plannedFootprints, const std::vector<SceneryPlacement> & mountains,
	const std::set<int3> & backdrops, std::mt19937 rng)
{
	std::map<int3, GeneratedCell *> fresh;
	auto reserved = plannedFootprints;
	auto futureBlocks = plannedFootprints;
	reserved.insert(hero);
	reserved.insert(sites.townApproach.begin(), sites.townApproach.end());
	for(const auto & mountain : mountains)
	{
		const auto & shape = *mountain.scenery.shape;
		const auto area = siteFootprint(shape, mountain.anchor);
		reserved.insert(area.begin(), area.end());
		for(const auto & offset : shape.getBlockedOffsets())
			futureBlocks.insert(mountain.anchor + offset);
	}
	for(auto & cell : pack.cells)
	{
		fresh.emplace(cell.pos, &cell);
		if(cell.mark == Site)
			for(int y = -model().siteClearance(); y <= model().siteClearance(); ++y)
				for(int x = -model().siteClearance(); x <= model().siteClearance(); ++x)
					reserved.insert(cell.pos + int3(x, y, 0));
	}
	const bool hadExit = canContinue(map, draft, hero, futureBlocks);
	std::map<TerrainId, std::vector<Scenery>> palettes;
	std::map<const ObjectTemplate *, std::set<int3>> seen;
	struct Candidate
	{
		SceneryPlacement placement;
		std::set<int3> footprint;
		std::vector<GeneratedCell *> fill;
		std::vector<int3> hiddenBlocks;
		float score;
	};
	std::vector<Candidate> candidates;
	const auto * layout = settlementLayout(map);
	const int requiredContacts = layout && layout->preferredLand(hero) >= 0 ? 1 : 2;
	for(const auto & cell : pack.cells)
	{
		if(cell.mark != Forest || reserved.count(cell.pos) || map.getTile(cell.pos).blocked())
			continue;
		const TerrainId terrain(GeneratedMapState::terrainIds.at(cell.land));
		const auto [it, added] = palettes.try_emplace(terrain);
		auto & palette = it->second;
		if(added)
		{
			palette = scenery(Forest, terrain);
			std::erase_if(palette, [](const auto & variant)
			{
				return !isTree(variant.type) || variant.shape->getBlockedOffsets().size() < 2;
			});
		}
		if(!model().scoresGroves())
		{
			std::shuffle(palette.begin(), palette.end(), rng);
			std::stable_sort(palette.begin(), palette.end(), [](const auto & first, const auto & second)
			{
				return first.shape->getBlockedOffsets().size() > second.shape->getBlockedOffsets().size();
			});
		}
		for(const auto & variant : palette)
		{
			const auto & blocks = variant.shape->getBlockedOffsets();
			for(const auto & offset : blocks)
			{
				const auto anchor = cell.pos - offset;
				if(!map.isInTheMap(anchor) || !seen[variant.shape.get()].insert(anchor).second) continue;
				const auto inBackdrop = std::count_if(blocks.begin(), blocks.end(),
					[&](const auto & p){ return backdrops.count(anchor + p); });
				const bool framing = inBackdrop * 2 >= static_cast<int>(blocks.size()) && blocks.size() >= 3;
				const bool extendsStand = layout && blocks.size() >= 3
					&& std::count_if(blocks.begin(), blocks.end(), [&](const auto & p)
					{
						return std::any_of(cardinal.begin(), cardinal.end(), [&](const auto & step)
						{
							if(blocks.count(p + step)) return false;
							const auto pos = anchor + p + step;
							const int token = readToken(map, draft, pos);
							return sites.forestBlocks.count(pos) || (token >= 0 && token >> 8 == Forest);
						});
					}) >= requiredContacts;
				std::vector<GeneratedCell *> fill;
				std::vector<int3> hiddenBlocks;
				if(!std::all_of(blocks.begin(), blocks.end(), [&](const auto & block)
				{
					const auto pos = anchor + block;
					const auto found = fresh.find(pos);
					if(found == fresh.end())
					{
						hiddenBlocks.push_back(pos);
						return true;
					}
					const auto mark = found->second->mark;
					if(mark == Open) fill.push_back(found->second);
					return mark == Forest || mark == Open;
				}))
					continue;
				const auto unsupported = fill.size() + hiddenBlocks.size();
				if((framing || extendsStand) ? fill.size() > 4 || 3 * unsupported > 2 * blocks.size() || 2 * hiddenBlocks.size() > blocks.size()
					: fill.size() > 2 || 2 * unsupported > blocks.size())
					continue;

				auto footprint = siteFootprint(*variant.shape, anchor);
				if(!std::all_of(footprint.begin(), footprint.end(), [&](const auto & pos)
				{
					const auto found = fresh.find(pos);
					if(reserved.count(pos) || sites.foundations.count(pos))
						return false;
					if(found == fresh.end())
						return canReserveUnderFog(map, draft, pos);
					const auto & target = *found->second;
					const auto & tile = map.getTile(pos);
					return target.land == cell.land && !target.road && (target.mark == Open || target.mark == Forest)
						&& !tile.blocked() && !tile.visitable();
				}))
					continue;

				const SceneryPlacement placement{variant, anchor, cell.land};
				float score = 0;
				if(model().scoresGroves())
				{
					std::set<int3> absoluteBlocks;
					for(const auto & block : blocks)
						absoluteBlocks.insert(anchor + block);
					score = model().scoreGrove(groveFeatures(map, draft, placement, footprint, absoluteBlocks));
				}
				if(model().roadsideWoodland)
				{
					score += model().roadsideWoodland->at(2) * (blocks.size() - 2);
					if(framing) score += model().roadsideWoodland->at(1);
					if(extendsStand) score += model().settlementForestOdds[2];
				}
				candidates.push_back({placement, std::move(footprint), std::move(fill), std::move(hiddenBlocks), score});
			}
		}
	}
	std::stable_sort(candidates.begin(), candidates.end(), [](const auto & first, const auto & second)
	{
		return first.score > second.score;
	});
	std::vector<SceneryPlacement> groves;
	for(const auto & candidate : candidates)
	{
		if(std::any_of(candidate.footprint.begin(), candidate.footprint.end(), [&](const auto & pos){ return reserved.count(pos); }))
			continue;
		for(auto * extra : candidate.fill)
		{
			extra->mark = Forest;
			draft.at(extra->pos) = extra->land | (Forest << 8);
		}
		futureBlocks.insert(candidate.hiddenBlocks.begin(), candidate.hiddenBlocks.end());
		if((!candidate.fill.empty() || !candidate.hiddenBlocks.empty()) && hadExit && !canContinue(map, draft, hero, futureBlocks))
		{
			for(const auto & pos : candidate.hiddenBlocks) futureBlocks.erase(pos);
			for(auto * extra : candidate.fill)
			{
				extra->mark = Open;
				draft.at(extra->pos) = extra->land;
			}
			continue;
		}
		reserved.insert(candidate.footprint.begin(), candidate.footprint.end());
		groves.push_back(candidate.placement);
		if(model().scoresGroves())
			logGlobal->debug("GENERATE grove choice at %s score %f from %d candidates",
				candidate.placement.anchor.toString(), candidate.score, static_cast<int>(candidates.size()));
	}
	return groves;
}

void breakSingleTreeGrids(const CMap & map, GeneratedTerrain & pack, Draft & draft,
	const PlacedSites & sites, const std::vector<SceneryPlacement> & groves, std::span<const int3> towns, std::mt19937 rng)
{
	auto grouped = sites.forestBlocks;
	for(const auto & grove : groves)
		for(const auto & offset : grove.scenery.shape->getBlockedOffsets())
			grouped.insert(grove.anchor + offset);

	std::vector<GeneratedCell *> singles;
	for(auto & cell : pack.cells)
		if(cell.mark == Forest && !grouped.count(cell.pos))
			singles.push_back(&cell);
	std::shuffle(singles.begin(), singles.end(), rng);

	int gaps = 0;
	for(auto * cell : singles)
	{
		if(model().townCanopyTarget > 0.f && bordersGrove(cell->pos, grouped)
			&& std::any_of(towns.begin(), towns.end(), [&](const auto & entry){ return inTownApproach(cell->pos, entry); }))
			continue;
		if(!formsSingleTreeGrid(map, draft, cell->pos, cell->land, grouped)) continue;

		cell->mark = Open;
		draft.at(cell->pos) = cell->land | (cell->road << 4);
		++gaps;
	}
	if(gaps)
		logGlobal->debug("GENERATE opened %d gaps in single-tree grids", gaps);
}

void finishTownCanopy(const CMap & map, GeneratedTerrain & pack, Draft & draft, const int3 & hero,
	const PlacedSites & sites, const std::set<int3> & plannedFootprints, std::span<const int3> towns,
	const std::vector<SceneryPlacement> & mountains, const std::vector<SceneryPlacement> & groves)
{
	if(model().townCanopyTarget <= 0.f || std::none_of(pack.cells.begin(), pack.cells.end(), [&](const auto & cell)
		{ return std::any_of(towns.begin(), towns.end(), [&](const auto & entry){ return inTownApproach(cell.pos, entry); }); }))
		return;

	auto reserved = plannedFootprints;
	auto occupied = plannedFootprints;
	auto grouped = sites.forestBlocks;
	reserved.insert(hero);
	reserved.insert(sites.townApproach.begin(), sites.townApproach.end());
	for(const auto & [pos, land] : sites.foundations)
		reserved.insert(pos);
	for(const auto * cover : {&mountains, &groves})
		for(const auto & placement : *cover)
		{
			const auto & shape = *placement.scenery.shape;
			const auto area = siteFootprint(shape, placement.anchor);
			reserved.insert(area.begin(), area.end());
			for(const auto & offset : shape.getBlockedOffsets())
			{
				const auto pos = placement.anchor + offset;
				occupied.insert(pos);
				if(cover == &groves) grouped.insert(pos);
			}
		}
	std::set<int3> protectedExit;
	if(!canContinue(map, draft, hero, occupied, &protectedExit)) return;
	std::map<int3, GeneratedCell *> fresh;
	for(auto & cell : pack.cells)
	{
		fresh.emplace(cell.pos, &cell);
		if(cell.mark == Site)
			for(int y = -model().siteClearance(); y <= model().siteClearance(); ++y)
				for(int x = -model().siteClearance(); x <= model().siteClearance(); ++x)
					reserved.insert(cell.pos + int3(x, y, 0));
	}
	fillTownCanopy(map, draft, towns, fresh, reserved, protectedExit, &grouped);
}

const Scenery & pickSingleTree(const CMap & map, const GeneratedCell & cell, const std::vector<Scenery> & choices,
	std::mt19937 & rng, bool townGrove)
{
	std::map<AnimationPath, int> nearbySprites;
	int nearbyForest = 0;
	for(const auto & offset : int3::getDirs())
	{
		const auto pos = cell.pos + offset;
		if(!map.isInTheMap(pos)) continue;
		const int token = GeneratedMapState::token(map, pos);
		if(token >= 0 && ((token >> 8) == Forest || (token >> 8) == Mountain))
			++nearbyForest;
		for(const auto & id : map.getTile(pos).blockingObjects)
		{
			const auto * object = map.getObject(id);
			if(object && object->appearance && object->appearance->getBlockedOffsets().size() == 1)
				++nearbySprites[object->appearance->animationFile];
		}
	}

	const bool preferTrees = nearbyForest >= 4 || rng() % 3 != 0;
	int best = std::numeric_limits<int>::max();
	std::vector<const Scenery *> matching;
	for(const auto & variant : choices)
	{
		const int canopyPenalty = townGrove && variant.type != Obj::SHRUB && variant.type != Obj::DEAD_VEGETATION
			&& !isTree(variant.type) ? 4 : 0;
		const int penalty = 2 * nearbySprites[variant.shape->animationFile] + (isTree(variant.type) != preferTrees) + canopyPenalty;
		if(penalty < best)
		{
			matching.clear();
			best = penalty;
		}
		if(penalty == best)
			matching.push_back(&variant);
	}
	return *matching[rng() % matching.size()];
}

void placeObjects(CGameHandler & game, const GeneratedTerrain & pack, const int3 & hero, PlacedSites & sites,
	std::span<const int3> towns, std::mt19937 & rng)
{
	const auto & map=game.gameState().getMap();
	const auto * world = regionalWorld(map);
	const auto * layout = world ? &world->layout : nullptr;
	const bool futureTown = layout && layout->destinationTown() && !hasTownAt(map, *layout->destinationTown());
	const auto reserved = [&](const auto & pos)
	{
		return sites.foundations.count(pos) || sites.townApproach.count(pos) || (futureTown && layout->townSite(pos));
	};
	std::map<std::pair<int,int>,std::vector<Scenery>> palette;
	for(const auto & c : pack.cells)
	{
		const auto & tile=map.getTile(c.pos);
		if(c.mark==Open || c.mark==Site || c.mark==Mountain || c.mark==Mine || reserved(c.pos) || tile.blocked() || tile.visitable()) continue;
		const auto terrain=tile.getTerrainID();
		if(c.mark==Resource)
		{
			auto scores = model().resources.at(c.land);
			if(world && !world->sites.empty() && c.land < themes.size() && distanceInTiles(c.pos, int3(map.width / 2, map.height / 2, 0)) > 10)
				scores.at(themes.at(c.land).resource) += 1.8f;
			const int sub = sample(std::move(scores), [](int){return true;}, rng);
			auto obj=game.createNewObject(c.pos,Obj::RESOURCE,MapObjectSubID(sub));
			game.newObject(obj,PlayerColor::NEUTRAL);
			logGlobal->debug("GENERATE resource %s type %d at %s",obj->instanceName,sub,c.pos.toString());
		}
		else
		{
			const auto key=std::make_pair(static_cast<int>(c.mark),terrain.getNum());
			const auto [it, added] = palette.try_emplace(key);
			auto & choices = it->second;
			if(added)
			{
				choices = scenery(c.mark, terrain);
				std::erase_if(choices, [](const auto & variant){ return variant.shape->getBlockedOffsets().size() != 1; });
			}
			if(choices.empty()) continue;
			const bool townGrove = c.mark == Forest && model().townCanopyTarget > 0.f && std::any_of(towns.begin(), towns.end(),
				[&](const auto & entry){ return inTownApproach(c.pos, entry); });
			const auto anchorFor = [&](const Scenery & choice){ return c.pos - *choice.shape->getBlockedOffsets().begin(); };
			const auto fits = [&](const Scenery & choice, bool overhang = false)
			{
				const auto anchor = anchorFor(choice);
				if(!map.isInTheMap(anchor)) return false;
				const auto painted = siteFootprint(*choice.shape, anchor);
				return std::none_of(painted.begin(), painted.end(), [&](const auto & pos)
				{
					if(!overhang) return reserved(pos);
					// Foliage may hang over a path. The blocking tile was checked above.
					return sites.foundations.count(pos) || (futureTown && layout->townSite(pos));
				});
			};
			const auto * choice = c.mark == Forest ? &pickSingleTree(map, c, choices, rng, townGrove) : &choices[rng() % choices.size()];
			std::vector<Scenery> alternatives;
			if(!fits(*choice))
			{
				if(!townGrove && (c.mark != Forest || !layout || layout->preferredLand(c.pos) < 0)) continue;
				std::copy_if(choices.begin(), choices.end(), std::back_inserter(alternatives), fits);
				if(alternatives.empty() && townGrove)
					std::copy_if(choices.begin(), choices.end(), std::back_inserter(alternatives),
						[&](const auto & variant){ return fits(variant, true); });
				if(alternatives.empty()) continue;
				choice = &pickSingleTree(map, c, alternatives, rng, townGrove);
			}
			auto obj=game.createNewObject(c.pos,choice->type,choice->subtype);
			obj->appearance=choice->shape;
			obj->setAnchorPos(anchorFor(*choice));
			game.newObject(obj,PlayerColor::NEUTRAL);
		}
	}
	if(std::none_of(pack.cells.begin(),pack.cells.end(),[](const auto & c){ return c.mark == Site; })) return;
	std::set<int3> fresh;
	for(const auto & c : pack.cells) fresh.insert(c.pos);
	const auto covered = coveredByObjects(map);
	for(const auto & c : pack.cells)
		if(c.mark == Site && !sites.foundations.count(c.pos))
			if(const auto site = planSite(map, {}, c, hero, fresh, covered, sites, {}, rng))
				publishSite(game, *site, sites);
}
}

std::vector<RegionalExploration::Scenery> RegionalExploration::scenery(Cover cover, TerrainId terrain, const std::set<MapObjectID> & objectTypes)
{
	std::vector<MapObjectID> types;
	if(cover == Cover::Mountain)
		types = {Obj::MOUNTAIN};
	else if(cover == Cover::Forest)
	{
		if(terrain == ETerrainId::SNOW)
			types = {Obj::PINE_TREES, Obj::TREES, Obj::SHRUB};
		else if(terrain == ETerrainId::SAND)
			types = {Obj::CACTUS, Obj::TREES, Obj::SHRUB};
		else if(terrain == ETerrainId::LAVA || terrain == ETerrainId::SUBTERRANEAN)
			types = {Obj::DEAD_VEGETATION, Obj::SHRUB, Obj::TREES};
		else
			types = {Obj::TREES, Obj::OAK_TREES, Obj::PINE_TREES, Obj::SHRUB, Obj::BUSH};
	}
	else
		types = {Obj::ROCK, Obj::OUTCROPPING};
	std::vector<Scenery> out;
	for(const auto type : types)
	{
		if(!objectTypes.contains(type))
			continue;
		for(const auto sub : LIBRARY->objtypeh->knownSubObjects(type))
			for(const auto & shape : LIBRARY->objtypeh->getHandlerFor(type,sub).getTemplates(terrain))
				if(!shape->isVisitable() && !shape->getBlockedOffsets().empty())
					out.push_back({type,sub,shape});
	}
	return out;
}

void loadExplorationModel()
{
	(void)model();
}

void generateSight(CGameHandler & game, const int3 & center, const std::set<int3> & sight, bool starting)
{
	const auto began = std::chrono::steady_clock::now();
	const auto & map=game.gameState().getMap();
	if(starting && GeneratedMapState::regionsEnabled(map) && GeneratedMapState::token(map, center) < 0
		&& !GeneratedMapState::routeTownEnabled(map).has_value())
		game.setScriptVariable(GeneratedMapState::scope, GeneratedMapState::routeTownKey, JsonNode(model().regionalDestinationTown));
	const auto * world = regionalWorld(map);
	const auto * layout = world ? &world->layout : nullptr;
	std::vector<int3> missing;
	for(const auto & p : sight)
		if(map.isInTheMap(p) && GeneratedMapState::token(map,p)<0) missing.push_back(p);
	if(missing.empty()) return;
	std::sort(missing.begin(),missing.end(),[&](const auto & a,const auto & b){
		return std::tuple(a.dist2dSQ(center),a.y,a.x) < std::tuple(b.dist2dSQ(center),b.y,b.x);
	});
	const auto seed=static_cast<uint32_t>(GeneratedMapState::seed(map));
	std::optional<int3> revealTown;
	if(layout && layout->destinationTown()
		&& std::any_of(missing.begin(), missing.end(), [&](const auto & p){ return layout->townSite(p); }))
	{
		const auto & entry = *layout->destinationTown();
		if(GeneratedMapState::token(map, entry) < 0 && !hasTownAt(map, entry))
			revealTown = entry;
	}
	PlacedSites sites(map);
	std::set<int3> plots;
	std::vector<const ExpeditionSite *> revealed;
	if(world)
		for(const auto & site : world->sites)
		{
			if(sites.foundations.count(site.entry)) continue;
			const auto cells = siteFootprint(*site.shape, site.entry + site.shape->getVisitableOffset());
			for(const auto & p : cells)
			{
				sites.foundations.emplace(p, site.land);
				plots.insert(p);
			}
			sites.entrances.emplace_back(site.type.id, site.entry);
			if(std::any_of(missing.begin(), missing.end(), [&](const auto & p){ return cells.count(p); }))
				revealed.push_back(&site);
		}
	if(settlementLayout(map))
		for(const auto & pos : missing)
			if(GeneratedMapState::approachReserved(map, pos))
				sites.townApproach.insert(pos);
	const bool needsStarterTown = starting && GeneratedMapState::token(map, center) < 0 && !hasNearbyTown(map, center);
	std::vector<int3> existingTowns;
	if(model().settlementGreenery && layout)
	{
		if(layout->destinationTown()) existingTowns.push_back(*layout->destinationTown());
		for(const auto & id : map.getAllTowns())
			existingTowns.push_back(map.getObject(id)->visitablePos());
		std::sort(existingTowns.begin(), existingTowns.end());
		existingTowns.erase(std::unique(existingTowns.begin(), existingTowns.end()), existingTowns.end());
	}
	// Let the starter planner secure a town, mine and road before increasing woodland.
	const std::span<const int3> predictedTowns = needsStarterTown ? std::span<const int3>{} : existingTowns;
	std::optional<bool> exitPossible;
	constexpr int maxRetries = 8;
	for(int attempt=0; attempt<=maxRetries; ++attempt)
	{
		GeneratedTerrain pack;
		Draft draft;
		for(const auto & p : missing)
		{
			std::seed_seq seq{seed,static_cast<uint32_t>(p.x),static_cast<uint32_t>(p.y),static_cast<uint32_t>(attempt)};
			std::mt19937 rng(seq);
			const bool clear=attempt==maxRetries || p==center || map.getTile(p).visitable();
			auto c=model().predict(map,draft,p,clear,sites.foundations,rng,predictedTowns);
			if(sites.mountainBlocks.count(p))
				c.mark = Mountain;
			else if(sites.forestBlocks.count(p))
				c.mark = Forest;
			draft.emplace(p,c.land | (c.road<<4) | (c.mark<<8));
			pack.cells.push_back(c);
		}
		if(model().noIsolatedWater)
			for(auto & cell : pack.cells)
			{
				if(cell.land != waterTerrain || std::any_of(cardinal.begin(), cardinal.end(), [&](const auto & delta)
				{
					const int neighbor = terrainNeighbor(map, draft, cell.pos + delta);
					return (neighbor >= 0 && (neighbor & 15) == waterTerrain)
						|| (neighbor < 0 && layout && layout->terrain(cell.pos + delta) == waterTerrain);
				})) continue;
				std::seed_seq seq{seed,static_cast<uint32_t>(cell.pos.x),static_cast<uint32_t>(cell.pos.y),
					static_cast<uint32_t>(attempt),static_cast<uint32_t>(waterTerrain)};
				std::mt19937 rng(seq);
				cell = model().predict(map, draft, cell.pos, true, sites.foundations, rng);
				draft.at(cell.pos) = cell.land | (cell.road << 4) | (cell.mark << 8);
			}
		if(!canContinue(map,draft,center,plots))
		{
			// The map edge and the reserved river can legitimately leave no outward exit.
			if(!exitPossible.has_value())
			{
				Draft openArea;
				for(const auto & p : missing)
					openArea.emplace(p, layout && layout->terrain(p) == waterTerrain ? waterTerrain : Open);
				exitPossible = canContinue(map,openArea,center,plots);
			}
			if(*exitPossible)
				continue;
		}
		std::seed_seq seq{seed,static_cast<uint32_t>(center.x),static_cast<uint32_t>(center.y),static_cast<uint32_t>(missing.size())};
		std::mt19937 rng(seq);
		std::optional<StarterTown> town;
		std::optional<StarterMine> mine;
		std::set<int3> plannedFootprints;
		std::shared_ptr<CGTownInstance> destination;
		int destinationLand = -1;
		if(revealTown)
		{
			const auto token = readToken(map, draft, *revealTown);
			std::mt19937 terrainRng(RegionalExploration::coordinateHash(seed, revealTown->x, revealTown->y));
			destinationLand = token >= 0 ? token & 15
				: model().predict(map, draft, *revealTown, true, sites.foundations, terrainRng).land;
			destination = planDestinationTown(game, *layout, *revealTown, destinationLand, seed);
			if(!destination)
			{
				if(attempt < maxRetries) continue;
				logGlobal->warn("GENERATE could not place destination town at %s", revealTown->toString());
			}
			else
				plannedFootprints = siteFootprint(*destination->appearance, destination->anchorPos());
		}
		plannedFootprints.insert(plots.begin(), plots.end());
		if(needsStarterTown)
		{
			town = planStarterTown(game, pack, draft, center, sites, rng, attempt == maxRetries);
			if(!town && attempt < maxRetries)
				continue;
			if(!town)
				logGlobal->warn("GENERATE no starter town site near %s", center.toString());
			else
			{
				const auto footprint = siteFootprint(*town->object->appearance, town->object->anchorPos());
				plannedFootprints.insert(footprint.begin(), footprint.end());
				mine = planStarterMine(map, pack, draft, *town, plannedFootprints, center, sites, rng);
				if(!mine && attempt < maxRetries)
					continue;
				if(mine)
				{
					const auto footprint = siteFootprint(*mine->shape, mine->approach.front() + mine->shape->getVisitableOffset());
					plannedFootprints.insert(footprint.begin(), footprint.end());
				}
				connectStarterRoad(map, pack, draft, *town, mine, plannedFootprints, center, sites);
			}
		}
		std::vector<SceneryPlacement> mountains, groves;
		std::vector<SitePlacement> roadside;
		std::vector<int3> towns;
		if(attempt < maxRetries)
		{
			roadside = planRoadsideSites(map, pack, draft, center, plannedFootprints, sites, rng);
			const auto backdrops = woodlandBackdrops(roadside);
			towns = existingTowns;
			if(town && model().settlementGreenery && layout) towns.push_back(town->approach.front());
			mountains = addTerrainCover(map, pack, draft, center, sites, plannedFootprints, backdrops, towns, rng);
			groves = planForestGroups(map, pack, draft, center, sites, plannedFootprints, mountains, backdrops, rng);
			breakSingleTreeGrids(map, pack, draft, sites, groves, towns, rng);
			addRoadsideTrail(map, pack, draft, roadside);
			finishTownCanopy(map, pack, draft, center, sites, plannedFootprints, towns, mountains, groves);
		}
		game.sendAndApply(pack);
		for(const auto * site : revealed)
			publishExpedition(game, *site);
		if(destination)
		{
			if(GeneratedMapState::token(map, *revealTown) < 0)
				game.setScriptVariable(GeneratedMapState::foundationScope, revealTown->toString(), JsonNode(destinationLand));
			game.newObject(destination, PlayerColor::NEUTRAL);
			sites.add(*destination, destinationLand);
			logGlobal->info("GENERATE destination town %s at %s", destination->getNameTextID(), revealTown->toString());
		}
		if(town)
		{
			game.newObject(town->object, PlayerColor::NEUTRAL);
			sites.add(*town->object, town->land);
			logGlobal->info("GENERATE starter town %s at %s, %d steps from %s", town->object->getNameTextID(), town->approach.front().toString(), town->approach.size(), center.toString());
		}
		if(mine)
		{
			const auto & entry = mine->approach.front();
			auto object = game.createNewObject(entry, Obj::MINE, mine->subtype);
			object->appearance = mine->shape;
			object->setAnchorPos(entry + mine->shape->getVisitableOffset());
			game.newObject(object, PlayerColor::NEUTRAL);
			sites.add(*object, mine->land);
			logGlobal->info("GENERATE starter mine %s subtype %d at %s, %d steps from %s",
				object->instanceName, mine->subtype.getNum(), entry.toString(), mine->approach.size(), center.toString());
		}
		for(const auto & site : roadside)
		{
			if(settlementLayout(map))
				for(const auto & pos : site.roadPath)
					if(GeneratedMapState::token(map, pos) < 0 && !layout->road(pos) && !GeneratedMapState::approachReserved(map, pos))
						game.setScriptVariable(GeneratedMapState::approachScope, pos.toString(), JsonNode(true));
			publishSite(game, site, sites);
		}
		if(layout)
			for(const auto & cell : pack.cells)
			{
				const auto encounter = layout->encounter(cell.pos);
				if(encounter == RegionalExploration::Encounter::None) continue;
				const auto id = encounter == RegionalExploration::Encounter::Cache ? Obj::TREASURE_CHEST : Obj::CAMPFIRE;
				auto object = game.createNewObject(cell.pos, id, MapObjectSubID(0));
				game.newObject(object, PlayerColor::NEUTRAL);
				logGlobal->info("GENERATE regional encounter %s at %s", encounter == RegionalExploration::Encounter::Cache ? "cache" : "campfire",
					cell.pos.toString());
			}
		for(const auto & mountain : mountains)
		{
			const auto & variant = mountain.scenery;
			const auto & handler = LIBRARY->objtypeh->getHandlerFor(variant.type, variant.subtype);
			auto object = handler.create(&game.gameInfo(), variant.shape);
			object->setAnchorPos(mountain.anchor);
			game.newObject(object, PlayerColor::NEUTRAL);
			sites.add(*object, mountain.land);
			const auto footprint = siteFootprint(*variant.shape, mountain.anchor);
			const auto underFog = std::count_if(footprint.begin(), footprint.end(), [&](const auto & pos)
			{
				return GeneratedMapState::token(map, pos) < 0;
			});
			logGlobal->debug("GENERATE mountain at %s terrain %d footprint %d under fog %d", mountain.anchor.toString(), mountain.land, footprint.size(), underFog);
		}
		for(const auto & grove : groves)
		{
			const auto & variant = grove.scenery;
			const auto & handler = LIBRARY->objtypeh->getHandlerFor(variant.type, variant.subtype);
			auto object = handler.create(&game.gameInfo(), variant.shape);
			object->setAnchorPos(grove.anchor);
			game.newObject(object, PlayerColor::NEUTRAL);
			const auto footprint = siteFootprint(*variant.shape, grove.anchor);
			const auto underFog = std::count_if(footprint.begin(), footprint.end(), [&](const auto & pos)
			{
				return GeneratedMapState::token(map, pos) < 0;
			});
			logGlobal->debug("GENERATE forest group %s at %s, %d blocked cells, %d tile footprint, %d under fog",
				variant.shape->animationFile.getName(), grove.anchor.toString(), variant.shape->getBlockedOffsets().size(), footprint.size(), underFog);
		}
		placeObjects(game, pack, center, sites, towns, rng);
		logGlobal->info("GENERATE %s center %s published %d sight %d retries %d",starting?"start":"move",center.toString(),missing.size(),sight.size(),attempt);
		if(layout)
			logGlobal->info("GENERATE regional reveal %d microseconds for %d cells",
				std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - began).count(), missing.size());
		return;
	}
	logGlobal->warn("GENERATE deferred unreachable frontier at %s",center.toString());
}

void benchmarkExploration(CGameHandler & game, CMap & map, const int3 & start, int sightRadius, const std::string & filename)
{
	const auto * layout = regionalLayout(map);
	const char * order = std::getenv("VCMI_EXPLORATION_ORDER");
	const bool reverse = order && std::string_view(order) == "west";
	std::set<int3> pending, centers;
	for(int y = 0; y < map.height; ++y)
		for(int x = 0; x < map.width; ++x)
		{
			const int3 pos(x, y, start.z);
			(GeneratedMapState::token(map, pos) < 0 ? pending : centers).insert(pos);
		}
	std::set<int3> initialSight;
	game.gameInfo().getTilesInRange(initialSight, start, sightRadius, ETileVisibility::REVEALED);
	std::vector<int3> offsets;
	for(const auto & tile : initialSight)
		offsets.push_back(tile - start);

	size_t probes = 0, remoteProbes = 0, retries = 0;
	const auto area = static_cast<size_t>(map.width) * map.height;
	std::set<int3> deferred;
	auto previous = start;
	while(!pending.empty() && probes + retries < area * 2)
	{
		const auto accessible = reachable(map, start, {}, {});
		using Score = std::tuple<bool, bool, int, int, int, int3>;
		std::optional<Score> best;
		for(auto it = centers.begin(); it != centers.end();)
		{
			const auto pos = *it;
			const auto reveal = std::count_if(offsets.begin(), offsets.end(), [&](const auto & offset)
			{
				return pending.count(pos + offset);
			});
			if(!reveal)
			{
				it = centers.erase(it);
				continue;
			}
			++it;
			if(deferred.count(pos)) continue;
			const auto & tile = map.getTile(pos);
			const Score score{accessible.previous.count(pos) != 0, tile.isLand() && !tile.blocked(),
				layout ? (reverse ? -pos.x : pos.x) : 0, static_cast<int>(reveal), -static_cast<int>(pos.dist2dSQ(previous)), pos};
			if(!best || score > *best)
				best = score;
		}
		if(!best)
			throw std::runtime_error("Exploration benchmark has no usable reveal centers");
		const auto center = std::get<5>(*best);
		std::set<int3> sight;
		for(const auto & offset : offsets)
			if(pending.count(center + offset))
				sight.insert(center + offset);
		generateSight(game, center, sight, false);
		size_t committed = 0;
		for(const auto & pos : sight)
			if(GeneratedMapState::token(map, pos) >= 0)
			{
				pending.erase(pos);
				centers.insert(pos);
				++committed;
			}
		if(!committed)
		{
			deferred.insert(center);
			++retries;
			continue;
		}
		deferred.clear();
		++probes;
		remoteProbes += !std::get<0>(*best);
		previous = center;
	}
	if(!pending.empty())
		throw std::runtime_error("Exploration benchmark ended with ungenerated tiles");

	JsonNode metadata;
	metadata["seed"].Integer() = GeneratedMapState::seed(map);
	metadata["sightRadius"].Integer() = sightRadius;
	metadata["generatedTiles"].Integer() = area;
	metadata["probes"].Integer() = probes;
	metadata["remoteProbes"].Integer() = remoteProbes;
	metadata["deferredProbes"].Integer() = retries;
	metadata["protocol"].String() = "land-frontier-v1";
	if(layout)
	{
		metadata["explorationOrder"].String() = reverse ? "west" : "east";
		auto & regional = metadata["regional"];
		const auto & plan = GeneratedMapState::regionalTerrain(map);
		if(!plan.isNull())
			regional[RegionalTerrain::key].String() = plan.String();
		if(layout->wraps())
			regional[RegionalTerrain::toroidalKey].Bool() = true;
		const auto point = [](const int3 & pos)
		{
			JsonNode node;
			node.Vector() = {JsonNode(pos.x), JsonNode(pos.y)};
			return node;
		};
		if(layout->destinationTown())
			regional["destinationTown"] = point(*layout->destinationTown());
		const auto & expeditions = regionalWorld(map)->sites;
		for(size_t i = 0; i < expeditions.size(); ++i)
		{
			const auto & site = expeditions.at(i);
			JsonNode node;
			node["pair"].Integer() = i / 2;
			node["position"] = point(site.entry);
			node["road"] = point(site.entry + int3(0, 1, 0));
			node["land"].Integer() = site.land;
			node["subtype"].Integer() = site.subtype.getNum();
			node["kind"].String() = site.type.name;
			node["guards"].Integer() = site.guards;
			regional["expeditions"].Vector().push_back(std::move(node));
		}
		for(const auto & [pos, mask] : layout->routes())
		{
			auto node = point(pos);
			node.Vector().emplace_back(static_cast<int>(mask));
			regional["roads"].Vector().push_back(std::move(node));
		}
		for(const auto & pos : layout->crossings())
			regional["crossings"].Vector().push_back(point(pos));
		for(int y = 0; y < map.height; ++y)
			for(int x = 0; x < map.width; ++x)
			{
				const int3 pos(x, y, 0);
				if(layout->terrain(pos) == waterTerrain)
					regional["water"].Vector().push_back(point(pos));
			}
		for(const auto & [pos, encounter] : layout->objectives())
		{
			JsonNode node;
			node["position"] = point(pos);
			node["kind"].String() = encounter == RegionalExploration::Encounter::Cache ? "treasureChest" : "campfire";
			regional["encounters"].Vector().push_back(std::move(node));
		}
		const auto recordMotif = [&](const int3 & pos, int kind)
		{
			auto node = point(pos);
			node.Vector().emplace_back(kind);
			regional["motifs"].Vector().push_back(std::move(node));
		};
		for(int y = RegionalExploration::districtSide / 2; y < map.height; y += RegionalExploration::districtSide)
		{
			const int3 river(layout->riverX(y), y, 0);
			recordMotif(river, layout->districtType(river, model().motifProbabilities));
			for(int x = RegionalExploration::districtSide / 2; x < map.width; x += RegionalExploration::districtSide)
			{
				const int3 pos(x, y, 0);
				const int kind = layout->districtType(pos, model().motifProbabilities);
				if(kind != 1)
					recordMotif(pos, kind);
			}
		}
	}
	CMemoryBuffer buffer;
	{
		CMapSaverJson saver(&buffer);
		saver.saveExplorationSnapshot(map);
		saver.addToArchive(metadata, "benchmark.json");
	}
	const auto temporary = filename + ".partial";
	std::ofstream output(temporary, std::ios::binary);
	output.write(reinterpret_cast<const char *>(buffer.getBuffer().data()), buffer.getSize());
	output.close();
	if(!output)
		throw std::runtime_error("Failed to write exploration snapshot");
	boost::filesystem::rename(temporary, filename);
	logGlobal->info("GENERATE benchmark completed %d cells, probes %d, remote %d, deferred %d",
		area, probes, remoteProbes, retries);
}

void recordExplorationCheckpoint(const CMap & map, const char * event)
{
	const auto * file = std::getenv("VCMI_EXPLORATION_CHECKPOINTS");
	if(!file || !*file || !GeneratedMapState::regionsEnabled(map)) return;
	std::ofstream out(file, std::ios::app);
	out << event << ' ' << GeneratedMapState::seed(map) << ' ' << GeneratedMapState::expeditionsEnabled(map)
		<< ' ' << GeneratedMapState::regionalTerrain(map).String() << '\n';
	for(int y = 0; y < map.height; ++y)
		for(int x = 0; x < map.width; ++x)
		{
			const int3 pos(x, y, 0);
			const int token = GeneratedMapState::token(map, pos);
			if(token < 0) continue;
			const auto & tile = map.getTile(pos);
			out << "tile " << x << ' ' << y << ' ' << token << ' ' << GeneratedMapState::viewQuarters(map, pos)
				<< ' ' << tile.terrainType.getNum() << ' ' << int(tile.terView) << ' ' << tile.roadType.getNum()
				<< ' ' << int(tile.roadDir) << ' ' << int(tile.extTileFlags) << '\n';
		}
	for(const auto & object : map.getObjects())
	{
		if(!object || !object->appearance) continue;
		const auto anchor = object->anchorPos();
		const auto entry = object->isVisitable() ? object->visitablePos() : anchor;
		out << "object " << object->id.getNum() << ' ' << object->ID.getNum() << ' ' << object->getObjTypeIndex().getNum()
			<< ' ' << int(object->getOwner().getNum()) << ' ' << anchor.x << ' ' << anchor.y << ' ' << entry.x << ' ' << entry.y
			<< ' ' << object->appearance->animationFile.getName() << '\n';
	}
	out << "end\n";
	out.close();
	if(!out)
		logGlobal->error("Failed to record exploration checkpoint at %s", file);
}
