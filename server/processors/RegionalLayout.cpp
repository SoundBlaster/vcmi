/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "../StdInc.h"
#include "RegionalLayout.h"

namespace RegionalExploration
{
constexpr int townSiteExtent = 5;
constexpr int centralReserve = 8 + 8 + townSiteExtent; // Junction offset, approach and town footprint.

uint32_t coordinateHash(uint32_t seed, int x, int y)
{
	uint32_t value = seed ^ (0x9e3779b9u * static_cast<uint32_t>(x)) ^ (0x85ebca6bu * static_cast<uint32_t>(y));
	value ^= value >> 16;
	value *= 0x7feb352du;
	value ^= value >> 15;
	value *= 0x846ca68bu;
	return value ^ (value >> 16);
}

int Layout::drift(int position, int salt, int stride, int amplitude, int period) const
{
	const int count = std::max(2, (period + stride / 2) / stride);
	if(toroidal)
	{
		position = MapTopology::wrapCoordinate(position, period) * count;
		stride = period;
	}
	const int index = position / stride;
	const int fraction = position % stride;
	const auto node = [&](int n)
	{
		return static_cast<int>(coordinateHash(seed, toroidal ? n % count : n, salt) % (2 * amplitude + 1)) - amplitude;
	};
	return (node(index) * (stride - fraction) + node(index + 1) * fraction) / stride;
}

void Layout::planRiver()
{
	const int bends = std::max(2, height / 24);
	const int west = width / 4 + 18; // Leave the winding spine on dry land.
	const int east = width - 11;
	// Smoothstep has maximum slope 3/2. Limit adjacent bends to one tile per row.
	const int reach = std::min((east - west) / 3, height / (3 * bends));
	const int axis = west + reach + static_cast<int>(coordinateHash(seed, width, 126) % (east - west - 2 * reach + 1));
	const int phase = coordinateHash(seed, height, 127) % height;
	const auto anchor = [&](int index)
	{
		index %= bends;
		const int excursion = reach / 2 + static_cast<int>(coordinateHash(seed, index, 128) % (reach - reach / 2 + 1));
		return axis + (index % 2 ? excursion : -excursion);
	};

	riverCourse.reserve(height);
	const int64_t total = int64_t(height) * height * height;
	for(int y = 0; y < height; ++y)
	{
		const int scaled = y * bends + phase;
		const int index = scaled / height;
		const int t = scaled % height;
		const int64_t weight = int64_t(t) * t * (3 * height - 2 * t);
		const int x = static_cast<int>((anchor(index) * (total - weight) + anchor(index + 1) * weight + total / 2) / total);
		const int startClearance = width / 2 + 12 - std::max(0, std::abs(y - height / 2) - 10);
		riverCourse.push_back(std::max(x, startClearance));
	}
	riverAxis = riverX(height / 2);
}

int Layout::riverX(int y) const
{
	if(!riverCourse.empty())
		return riverCourse.at(MapTopology::wrapCoordinate(y, height));
	const int axis = riverAxis + drift(y, 101, 12, 4, height);
	if(!plan)
		return axis;
	const int upstream = std::max(0, std::abs(y - height / 2) - centralReserve);
	const int bend = drift(upstream, y < height / 2 ? 121 : 122, 26, 12, height);
	return std::clamp(axis + bend * std::min(upstream, 24) / 24, width / 4 + 8, width - 8);
}

bool Layout::riverTile(const int3 & pos) const
{
	const int radius = plan && std::abs(pos.y - height / 2) > centralReserve
		? 1 + std::max(0, drift(pos.y, 123, 11, 2, height)) : 1;
	return pos.z == 0 && std::abs(pos.x - riverX(pos.y)) <= radius;
}

void Layout::connect(const int3 & a, const int3 & b)
{
	const auto side = std::find(directions.begin(), directions.end(), topology.displacement(a, b)) - directions.begin();
	assert(side < directions.size());
	roads[a] |= 1 << side;
	roads[b] |= 1 << ((side + 2) % directions.size());
}

void Layout::line(int3 a, const int3 & b)
{
	while(a.x != b.x)
	{
		const auto step = int3(a.x < b.x ? 1 : -1, 0, 0);
		connect(a, a + step);
		a += step;
	}
	while(a.y != b.y)
	{
		const auto step = int3(0, a.y < b.y ? 1 : -1, 0);
		connect(a, a + step);
		a += step;
	}
}

int Layout::preferredLand(const int3 & pos) const
{
	if(!plan)
		return -1;

	// Interpolate the four surrounding votes after bending the region boundaries.
	constexpr int side = RegionalTerrain::side;
	constexpr int unit = 256;
	const auto axis = [this](int value, int extent, int across, int period, int salt)
	{
		if(toroidal)
		{
			const int phase = coordinateHash(seed, salt, 0) % unit;
			const int warped = MapTopology::wrapCoordinate(value, extent) * unit + unit / 2 + drift(across, salt, 9, 4 * unit, period);
			return MapTopology::wrapCoordinate(warped * side / extent - unit / 2 + phase, side * unit);
		}
		value += drift(across, salt, 9, 4, period);
		return std::clamp((2 * value + 1) * side * unit / (2 * extent) - unit / 2, 0, (side - 1) * unit - 1);
	};
	const int x = axis(pos.x, width, pos.y, height, 131);
	const int y = axis(pos.y, height, pos.x, width, 132);
	std::array<int, 7> votes{};
	for(int row = 0; row < 2; ++row)
		for(int column = 0; column < 2; ++column)
		{
			const int weightX = column ? x % unit : unit - x % unit;
			const int weightY = row ? y % unit : unit - y % unit;
			const auto land = plan->at(((y / unit + row) % side) * side + (x / unit + column) % side);
			votes.at(land) += weightX * weightY;
		}
	return static_cast<int>(std::max_element(votes.begin(), votes.end()) - votes.begin());
}

bool Layout::ridge(const int3 & pos) const
{
	const int land = preferredLand(pos);
	if(land < 0)
		return false;
	return std::any_of(directions.begin(), directions.end(), [&](const auto & delta)
	{
		const auto across = topology.canonicalize(pos + int3(4 * delta.x, 4 * delta.y, 0));
		return across && preferredLand(*across) != land;
	});
}

void Layout::linkEastBank(const std::vector<int3> & eastJoints)
{
	// Prefer a second route between bands with different landscapes.
	const size_t mandatory = 1 + coordinateHash(seed, width, 141) % (eastJoints.size() - 1);
	for(size_t i = 1; i < eastJoints.size(); ++i)
	{
		const auto & a = eastJoints.at(i - 1);
		const auto & b = eastJoints.at(i);
		if(i != mandatory && (preferredLand(a) == preferredLand(b) || coordinateHash(seed, a.x, b.y) % 2 == 0))
			continue;
		const auto point = [&](int y)
		{
			const int center = a.x + (b.x - a.x) * (y - a.y) / (b.y - a.y);
			const int scale = std::min({y - a.y, b.y - y, 6});
			return int3(center + drift(y, 142, 9, 4, height) * scale / 6, y, 0);
		};
		bool clear = true;
		for(int y = a.y; y <= b.y && clear; ++y)
		{
			const auto p = point(y);
			const int next = point(std::min(y + 1, b.y)).x;
			for(int x = std::min(p.x, next); x <= std::max(p.x, next); ++x)
			{
				const int3 pos(x, y, 0);
				if(townSite(pos) || encounters.count(pos) || riverTile(pos))
					clear = false;
			}
		}
		if(clear)
			for(int y = a.y; y < b.y; ++y)
				line(point(y), point(y + 1));
	}
}

Layout::Layout(int w, int h, uint32_t worldSeed, bool planTown, std::string_view regionalTerrain, bool wrap)
	: seed(worldSeed), width(w), height(h), riverAxis(w / 2 + std::min(12, w / 6)), toroidal(wrap), topology(w, h, 1, wrap)
{
	if(!regionalTerrain.empty())
		plan = RegionalTerrain::decode(regionalTerrain);
	const int bands = std::max(1, h / districtSide);
	const int central = bands / 2;
	const int spine = w / 4;
	int fork = riverAxis - 7;
	int merge = std::min(riverAxis + 7, w - 5);
	if(toroidal)
	{
		planRiver();
		// Keep the bypass approaches and both encounters on the banks.
		const auto first = riverCourse.begin() + h / 2 - 12;
		const auto [left, right] = std::minmax_element(first, first + 25);
		fork = *left - 7;
		merge = *right + 7;
	}
	std::vector<int3> joints;
	std::vector<int3> eastJoints;
	for(int band = 0; band < bands; ++band)
	{
		const int center = band == central ? h / 2 : (2 * band + 1) * h / (2 * bands);
		const bool outer = plan && std::abs(center - h / 2) >= districtSide;
		constexpr int stride = districtSide / 3;
		std::vector<int> waypoints;
		if(outer)
		{
			for(int i = 0; i <= (w - 1) / stride + 1; ++i)
			{
				const int x = toroidal ? i * stride % w : std::min(i * stride, w - 1);
				const int y = center + drift(x, 150 + band, stride, 8, width);
				int pass = y;
				for(int offset = -4; offset <= 4; ++offset)
					if((pass == y || std::abs(offset) < std::abs(pass - y)) && ridge(int3(x, y + offset, 0)))
					{
						pass = y + offset;
						if(!offset)
							break;
					}
				waypoints.push_back(pass);
			}
		}
		// Keep the turn outside the widest bank. The channel and the road
		// approach each shift by at most one tile per step near the ford.
		const auto approach = [&](int x, int y, int crossingY)
		{
			if(!toroidal)
				return int3(x, y, 0);
			const int margin = std::max(0, std::abs(x - riverX(crossingY)) - 5);
			return int3(x, std::clamp(y, crossingY - margin, crossingY + margin), 0);
		};
		const int crossingY = !toroidal || band == central ? center : center + drift(riverX(center), 153 + band, stride, 6, width);
		const auto point = [&](int x)
		{
			if(outer)
			{
				const int left = x - x % stride;
				const int right = toroidal ? left + stride : std::min(w - 1, left + stride);
				const int from = waypoints.at(x / stride);
				const int to = waypoints.at(x / stride + 1);
				const int y = from + (to - from) * (x - left) / (right - left);
				return approach(x, y, crossingY);
			}
			const int margin = band == central ? std::min(8, std::abs(x - w / 2)) : 8;
			const int offset = drift(x, 20 + band, 9, 6, width) * margin / 8;
			return approach(x, center + offset, crossingY);
		};
		for(int x = toroidal ? 1 : 3; x < (toroidal ? w : w - 2); ++x)
			line(point(x - 1), point(x));
		if(toroidal)
		{
			const int3 exit(w - 1, point(0).y, 0);
			line(point(w - 1), exit);
			connect(exit, point(0));
		}
		const int west = outer ? spine + drift(center, 159, 16, 11, height) : spine;
		joints.push_back(point(west));
		if(plan && w >= 96)
		{
			const int right = w - 8;
			const int left = std::min(right, riverAxis + 19);
			const int x = left + static_cast<int>(coordinateHash(seed, band, 140) % (right - left + 1));
			eastJoints.push_back(point(x));
		}
		if(band == central)
		{
			const int side = coordinateHash(seed, band, 103) & 1 ? 1 : -1;
			const int bypass = center + side * 9;
			const auto detour = [&](int x)
			{
				return approach(x, bypass + drift(x, 104, 8, 2, width), bypass);
			};
			line(point(fork), int3(fork, bypass, 0));
			for(int x = fork + 1; x <= merge; ++x)
				line(detour(x - 1), detour(x));
			line(int3(fork, bypass, 0), detour(fork));
			line(detour(merge), point(merge));

			const int cacheX = std::min(merge + 2, w - 3);
			for(const auto offset : {1, -1})
			{
				const auto pos = point(cacheX) + int3(0, offset, 0);
				if(!road(pos) && !riverTile(pos))
				{
					encounters.emplace(pos, Encounter::Cache);
					break;
				}
			}
			const int campX = fork + 1;
			for(const int offset : {side, -side})
			{
				const auto pos = detour(campX) + int3(0, offset, 0);
				if(!road(pos) && !riverTile(pos))
				{
					encounters.emplace(pos, Encounter::Campfire);
					break;
				}
			}
		}
	}
	const auto spinePoint = [&](int y)
	{
		int x = spine + drift(y, 105, 10, 3, height);
		if(plan)
		{
			const int scale = std::clamp(std::abs(y - h / 2) - centralReserve, 0, 16);
			x += drift(y, 159, 16, 11, height) * scale / 16;
		}
		return int3(x, y, 0);
	};
	if(toroidal)
	{
		line(joints.back(), spinePoint(joints.back().y));
		for(int y = joints.back().y + 1; y < h; ++y)
			line(spinePoint(y - 1), spinePoint(y));
		const int3 exit(spinePoint(0).x, h - 1, 0);
		line(spinePoint(h - 1), exit);
		connect(exit, spinePoint(0));
		for(int y = 1; y <= joints.front().y; ++y)
			line(spinePoint(y - 1), spinePoint(y));
		line(spinePoint(joints.front().y), joints.front());
	}
	for(size_t i = 1; i < joints.size(); ++i)
	{
		const int top = joints[i - 1].y;
		const int bottom = joints[i].y;
		line(joints[i - 1], spinePoint(top));
		for(int y = top + 1; y <= bottom; ++y)
			line(spinePoint(y - 1), spinePoint(y));
		line(spinePoint(bottom), joints[i]);
	}
	if(planTown && width >= 72 && height >= 72)
	{
		const int3 center(width / 2, height / 2, 0);
		const int targetSteps = 27 + static_cast<int>(coordinateHash(seed, width, height) % 7);
		std::optional<std::tuple<int, uint32_t, int3, int3>> best;
		for(const auto & [junction, steps] : roadDistances(center, targetSteps + 12))
		{
			if(junction.x <= townSiteExtent || junction.x >= width - townSiteExtent
				|| std::abs(junction.x - center.x) < 9 || std::abs(junction.y - center.y) > 8) continue;
			for(int depth = 1; depth <= 8; ++depth)
			{
				const int3 entry = junction - int3(0, depth, 0);
				bool clear = true;
				for(int dx = -townSiteExtent; dx <= townSiteExtent && clear; ++dx)
					for(int dy = -townSiteExtent; dy <= 0 && clear; ++dy)
					{
						const auto pos = entry + int3(dx, dy, 0);
						clear = pos.y >= 1 && !riverTile(pos) && !road(pos) && !encounters.count(pos);
					}
				for(int y = entry.y + 1; y < junction.y && clear; ++y)
				{
					const int3 pos(entry.x, y, 0);
					clear = !riverTile(pos) && !encounters.count(pos);
				}
				if(!clear) continue;
				const auto candidate = std::tuple(std::abs(steps + depth - targetSteps),
					coordinateHash(seed, entry.x, entry.y), entry, junction);
				if(!best || candidate < *best) best = candidate;
			}
		}
		if(best)
		{
			const auto & [error, tie, entry, junction] = *best;
			townEntry = entry;
			const auto approach = entry + int3(0, 1, 0);
			if(junction != approach)
				line(junction, approach);
		}
	}
	if(eastJoints.size() >= 2)
		linkEastBank(eastJoints);
	for(int y = 0; y < height; ++y)
	{
		const int3 pos(riverX(y), y, 0);
		if(road(pos))
			fords.push_back(pos);
	}
}

int Layout::road(const int3 & pos) const
{
	const auto it = roads.find(pos);
	return it == roads.end() ? 0 : it->second;
}

bool Layout::lake(const int3 & pos) const
{
	const auto moisture = [&](int spacing, uint32_t salt)
	{
		const int cols = width / spacing;
		const int rows = height / spacing;
		const int x = pos.x * cols + static_cast<int>(coordinateHash(seed, salt, 0) % width);
		const int y = pos.y * rows + static_cast<int>(coordinateHash(seed, salt, 1) % height);
		const auto sample = [&](int dx, int dy)
		{
			return static_cast<int>(coordinateHash(seed ^ salt, (x / width + dx) % cols, (y / height + dy) % rows) % 201) - 100;
		};
		const auto row = [&](int dy){ return sample(0, dy) * (width - x % width) + sample(1, dy) * (x % width); };
		return (row(0) * (height - y % height) + row(1) * (y % height)) / (width * height);
	};
	return moisture(12, 164) + moisture(5, 165) / 3 > 55;
}

int Layout::terrain(const int3 & pos) const
{
	if(pos.z != 0 || pos.x < 0 || pos.x >= width || pos.y < 0 || pos.y >= height)
		return -1;
	if(riverTile(pos))
		return road(pos) ? sand : water;
	if(toroidal && !road(pos) && !townSite(pos) && encounter(pos) == Encounter::None
		&& (std::abs(pos.x - width / 2) > 10 || std::abs(pos.y - height / 2) > 10) && lake(pos))
		return water;
	return -1;
}

int Layout::districtType(const int3 & pos, const std::array<float, 3> & probabilities) const
{
	if(std::abs(pos.x - riverX(pos.y)) <= 14 + drift(pos.y, 113, 16, 3, height))
		return 1;

	const auto district = [this](int value, int extent)
	{
		return (toroidal ? MapTopology::wrapCoordinate(value, extent) : std::max(0, value)) / districtSide;
	};
	const int x = district(pos.x + drift(pos.y, 111, 12, 6, height), width);
	const int y = district(pos.y + drift(pos.x, 112, 12, 6, width), height);
	const double roll = (probabilities[0] + probabilities[2]) * (coordinateHash(seed, x, y / 2) / 4294967296.0);
	const bool woodedFirst = roll < probabilities[0];
	return woodedFirst == (y % 2 == 0) ? 0 : 2;
}

Encounter Layout::encounter(const int3 & pos) const
{
	const auto it = encounters.find(pos);
	return it == encounters.end() ? Encounter::None : it->second;
}

bool Layout::reserved(const int3 & pos) const
{
	return road(pos) || terrain(pos) >= 0 || encounter(pos) != Encounter::None || townSite(pos);
}

bool Layout::townSite(const int3 & pos) const
{
	return townEntry && pos.z == townEntry->z && std::abs(pos.x - townEntry->x) <= townSiteExtent
		&& pos.y >= townEntry->y - townSiteExtent && pos.y <= townEntry->y;
}

void Layout::indexRoadAnchors() const
{
	const int3 unknown(-1, -1, -1);
	roadAnchors.assign(width * height, unknown);
	std::vector<std::pair<int3, int>> pending;
	for(const auto & [p, mask] : roads)
	{
		roadAnchors[p.y * width + p.x] = p;
		pending.emplace_back(p, 0);
	}
	for(size_t index = 0; index < pending.size(); ++index)
	{
		const auto [p, distance] = pending[index];
		if(distance >= roadHistoryApproach) continue;
		const auto anchor = roadAnchors[p.y * width + p.x];
		for(const auto & direction : directions)
		{
			const auto neighbor = topology.canonicalize(p + direction);
			if(!neighbor || terrain(*neighbor) == water) continue;
			const auto & q = *neighbor;
			auto & here = roadAnchors[q.y * width + q.x];
			if(here != unknown) continue;
			here = anchor;
			pending.emplace_back(q, distance + 1);
		}
	}
}

std::optional<int3> Layout::roadAnchor(const int3 & pos) const
{
	if(pos.z != 0 || pos.x < 0 || pos.y < 0 || pos.x >= width || pos.y >= height) return std::nullopt;
	if(roadAnchors.empty()) indexRoadAnchors();
	const auto anchor = roadAnchors[pos.y * width + pos.x];
	return anchor.z == 0 ? std::optional(anchor) : std::nullopt;
}

std::map<int3, int> Layout::roadDistances(const int3 & start, int limit) const
{
	if(!road(start)) return {};
	std::map<int3, int> distances{{start, 0}};
	std::vector<int3> pending{start};
	for(size_t index = 0; index < pending.size(); ++index)
	{
		const auto pos = pending[index];
		const int distance = distances.at(pos);
		if(distance >= limit) continue;
		const auto mask = road(pos);
		for(size_t side = 0; side < directions.size(); ++side)
		{
			const auto next = topology.canonicalize(pos + directions[side]);
			if((mask & (1 << side)) && next && distances.emplace(*next, distance + 1).second)
				pending.push_back(*next);
		}
	}
	return distances;
}
}
