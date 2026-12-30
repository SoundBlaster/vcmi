/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "RegionTransformer.h"
#include "../../lib/mapping/RegionalTerrain.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <limits>
#include <numeric>
#include <random>
#include <vector>

namespace RegionalExploration
{
namespace
{
constexpr int side = RegionalTerrain::side;
constexpr int endToken = side * side;
constexpr int noDistance = 2 * (side / 2) * (side / 2) + 1;
// Vocabulary order, with hl and ws mapped to the native surface types.
constexpr std::array<std::string_view, 9> codes{"dt", "gr", "gr", "lv", "rg", "sa", "sn", "sw", "rg"};

template<size_t N>
using Vector = std::array<double, N>;
using Hidden = Vector<48>;
using Attention = Vector<3 * 48>;

struct Layer
{
	std::array<float, 48> norm1Scale, norm1Bias;
	std::array<float, 144 * 48> qkvWeights;
	std::array<float, 144> qkvBias;
	std::array<float, 48 * 48> attentionWeights;
	std::array<float, 48> attentionBias, norm2Scale, norm2Bias;
	std::array<float, 96 * 48> expandWeights;
	std::array<float, 96> expandBias;
	std::array<float, 48 * 96> reduceWeights;
	std::array<float, 48> reduceBias;
};

template<size_t N>
constexpr auto tensor(const uint32_t (&bits)[N])
{
	static_assert(std::numeric_limits<float>::is_iec559);
	return std::bit_cast<std::array<float, N>>(bits);
}

#include "RegionTransformerWeights.inc"

// Preserve the order of rounding in dot products across CPU targets.
#if defined(__clang__)
#pragma clang fp contract(off)
#elif defined(__GNUC__)
#pragma GCC optimize ("fp-contract=off")
#elif defined(_MSC_VER)
#pragma fp_contract(off)
#endif

template<size_t Inputs, size_t Outputs>
Vector<Outputs> linear(const Vector<Inputs> & input, const std::array<float, Inputs * Outputs> & weights,
	const std::array<float, Outputs> & bias)
{
	Vector<Outputs> result;
	for(size_t row = 0; row < Outputs; ++row)
	{
		double sum = bias[row];
		for(size_t i = 0; i < Inputs; ++i)
			sum += input[i] * weights[row * Inputs + i];
		result[row] = sum;
	}
	return result;
}

Hidden normalize(const Hidden & input, const std::array<float, 48> & scale, const std::array<float, 48> & bias)
{
	const double mean = std::accumulate(input.begin(), input.end(), 0.) / input.size();
	double variance = 0;
	for(double x : input)
		variance += (x - mean) * (x - mean);
	const double inverse = 1. / std::sqrt(variance / input.size() + 1e-5);
	Hidden result;
	for(size_t i = 0; i < result.size(); ++i)
		result[i] = (input[i] - mean) * inverse * scale[i] + bias[i];
	return result;
}

// Both softmaxes and the GELU density only need exp(x) for nonpositive x.
// Range reduction by 2^12 keeps the polynomial argument below 0.01.
double exponential(double x)
{
	if(x < -40.)
		return 0.;
	x /= 4096.;
	double value = 1.;
	for(int i = 6; i > 0; --i)
		value = 1. + x * value / i;
	for(int i = 0; i < 12; ++i)
		value *= value;
	return value;
}

double gelu(double x)
{
	if(std::abs(x) >= 8.)
		return std::max(x, 0.);
	// Phi(x) = 1/2 + phi(x) * (x + x^3/3 + x^5/(3*5) + ...).
	double term = x;
	double sum = x;
	for(int i = 3; i <= 201; i += 2)
	{
		term *= x * x / i;
		if(sum + term == sum)
			break;
		sum += term;
	}
	return x * (0.5 + 0.3989422804014327 * exponential(-0.5 * x * x) * sum);
}

Hidden position(int center)
{
	Hidden result;
	for(size_t i = 0; i < result.size(); ++i)
	{
		double phase = 0;
		for(int axis = 0; axis < 4; ++axis)
			phase += static_cast<double>(projection[i * 4 + axis]) * periodic[center * 4 + axis];
		result[i] = positions[center * result.size() + i] + phase;
	}
	return result;
}

Hidden attend(const std::vector<Attention> & cache)
{
	constexpr size_t headWidth = 12;
	constexpr size_t width = Hidden{}.size();
	Hidden result{};
	for(size_t offset = 0; offset < width; offset += headWidth)
	{
		Vector<endToken + 1> scores;
		double peak = -std::numeric_limits<double>::infinity();
		for(size_t t = 0; t < cache.size(); ++t)
		{
			double dot = 0;
			for(size_t j = offset; j < offset + headWidth; ++j)
				dot += cache.back()[j] * cache[t][width + j];
			scores[t] = dot / std::sqrt(double(headWidth));
			peak = std::max(peak, scores[t]);
		}

		double total = 0;
		for(size_t t = 0; t < cache.size(); ++t)
		{
			const double weight = exponential(scores[t] - peak);
			total += weight;
			for(size_t j = offset; j < offset + headWidth; ++j)
				result[j] += weight * cache[t][2 * width + j];
		}
		for(size_t j = offset; j < offset + headWidth; ++j)
			result[j] /= total;
	}
	return result;
}

int squaredDistance(int a, int b)
{
	const auto squared = [](int delta)
	{
		const int d = std::min(std::abs(delta), side - std::abs(delta));
		return d * d;
	};
	return squared(a / side - b / side) + squared(a % side - b % side);
}

struct Decoder
{
	std::array<std::vector<Attention>, std::size(layers)> cache;
	std::array<int, endToken + 1> nearest;
	RegionalTerrain::Grid grid{};
	Hidden hidden;

	Decoder()
	{
		nearest.fill(noDistance);
	}

	Vector<endToken + 1> step(int center, int terrain)
	{
		const size_t order = cache.front().size();
		if(order)
		{
			// Strict comparison preserves raster-order ties after the origin shift.
			for(int i = 0; i < endToken; ++i)
			{
				const int distance = squaredDistance(i, center);
				if(distance < nearest[i])
				{
					nearest[i] = distance;
					grid[i] = static_cast<uint8_t>(terrain);
				}
			}
		}

		hidden = position(center);
		for(size_t i = 0; i < hidden.size(); ++i)
		{
			hidden[i] += terrains[terrain * hidden.size() + i];
			hidden[i] += orders[order * hidden.size() + i];
		}
		for(size_t i = 0; i < cache.size(); ++i)
		{
			const auto & layer = layers[i];
			const auto input = normalize(hidden, layer.norm1Scale, layer.norm1Bias);
			cache[i].push_back(linear(input, layer.qkvWeights, layer.qkvBias));
			const auto attention = linear(attend(cache[i]), layer.attentionWeights, layer.attentionBias);
			for(size_t j = 0; j < hidden.size(); ++j)
				hidden[j] += attention[j];

			const auto residual = normalize(hidden, layer.norm2Scale, layer.norm2Bias);
			auto expanded = linear(residual, layer.expandWeights, layer.expandBias);
			std::transform(expanded.begin(), expanded.end(), expanded.begin(), gelu);
			const auto reduced = linear(expanded, layer.reduceWeights, layer.reduceBias);
			for(size_t j = 0; j < hidden.size(); ++j)
				hidden[j] += reduced[j];
		}
		hidden = normalize(hidden, normScale, normBias);
		auto logits = linear(hidden, centerWeights, centerBias);
		for(int i = 0; i <= endToken; ++i)
		{
			logits[i] += spacing[nearest[i]];
			if(order ? i <= center : i == endToken)
				logits[i] = -std::numeric_limits<double>::infinity();
		}
		return logits;
	}

	Vector<codes.size()> colors(int center) const
	{
		Vector<96> input;
		const auto embedding = position(center);
		std::copy(hidden.begin(), hidden.end(), input.begin());
		std::copy(embedding.begin(), embedding.end(), input.begin() + hidden.size());
		auto features = linear(input, colorWeights, colorBias);
		std::transform(features.begin(), features.end(), features.begin(), gelu);
		return linear(features, outputWeights, outputBias);
	}
};

template<size_t N>
int sample(const Vector<N> & logits, std::mt19937 & rng)
{
	constexpr double temperature = 0.8;
	// 24-bit masses keep the cumulative weight within 32 bits for an exact 32x32 draw.
	constexpr uint64_t scale = 1u << 24;
	static_assert(N * scale <= UINT32_MAX);
	const double peak = *std::max_element(logits.begin(), logits.end());
	std::array<uint64_t, N> cumulative;
	uint64_t total = 0;
	for(size_t i = 0; i < N; ++i)
	{
		total += static_cast<uint64_t>(exponential((logits[i] - peak) / temperature) * scale + 0.5);
		cumulative[i] = total;
	}
	const uint64_t target = (rng() * total) >> 32;
	return static_cast<int>(std::upper_bound(cumulative.begin(), cumulative.end(), target) - cumulative.begin());
}

std::string candidate(std::mt19937 & rng)
{
	Decoder decoder;
	int center = endToken;
	int terrain = codes.size();
	for(;;)
	{
		center = sample(decoder.step(center, terrain), rng);
		if(center == endToken)
			break;
		terrain = sample(decoder.colors(center), rng);
	}

	const int dy = rng() % side;
	const int dx = rng() % side;
	std::string result;
	result.reserve(2 * endToken);
	for(int y = 0; y < side; ++y)
		for(int x = 0; x < side; ++x)
		{
			const int origin = ((side + y - dy) % side) * side + (side + x - dx) % side;
			result += codes.at(decoder.grid[origin]);
		}
	return result;
}

bool coherent(const RegionalTerrain::Grid & grid)
{
	std::array<int, 7> counts{};
	for(auto terrain : grid)
		++counts.at(terrain);
	if(*std::max_element(counts.begin(), counts.end()) > endToken / 3
		|| std::count_if(counts.begin(), counts.end(), [](int size) { return size >= 9; }) < 5)
		return false;

	std::array<bool, endToken> visited{};
	for(int start = 0; start < endToken; ++start)
	{
		if(visited[start])
			continue;
		visited[start] = true;
		std::vector<int> region{start};
		for(size_t i = 0; i < region.size(); ++i)
		{
			const int y = region[i] / side;
			const int x = region[i] % side;
			for(int n : {((y + side - 1) % side) * side + x, ((y + 1) % side) * side + x,
				y * side + (x + side - 1) % side, y * side + (x + 1) % side})
				if(!visited[n] && grid[n] == grid[start])
				{
					visited[n] = true;
					region.push_back(n);
				}
		}
		if(region.size() < 3)
			return false;
	}
	return true;
}
}

std::string generateTerrainPlan(uint32_t seed)
{
	std::mt19937 rng(seed);
	for(int attempt = 0; attempt < 64; ++attempt)
	{
		auto plan = candidate(rng);
		if(coherent(RegionalTerrain::decode(plan)))
			return plan;
	}
	throw std::runtime_error("No coherent toroidal terrain plan for seed " + std::to_string(seed));
}
}
