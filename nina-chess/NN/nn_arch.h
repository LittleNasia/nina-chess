#pragma once

#include "Eval/chess_bitboard_feature_iterator.h"
#include "NN/activation_function.h"
#include <array>
#include <cstddef>
#include <iterator>
#include <string_view>

#define NUM_LAYERS 4

inline constexpr size_t LAYER_SIZES[] = {
#include "LayerSizes.txt"
};

static_assert(NUM_LAYERS >= 1 && NUM_LAYERS <= 4 && static_cast<int>(std::size(LAYER_SIZES)) == NUM_LAYERS,
	"NUM_LAYERS must be 1 to 4 and equal the number of sizes in LayerSizes.txt");

inline constexpr ActivationFunction LAYER_ACTIVATIONS[] = {
	ActivationFunction::TANH,
	ActivationFunction::RELU,
	ActivationFunction::TANH,
	ActivationFunction::RELU
};

static_assert(static_cast<int>(std::size(LAYER_ACTIVATIONS)) == NUM_LAYERS,
	"LAYER_ACTIVATIONS needs one activation per layer size");

template <size_t I>
inline constexpr size_t DENSE_OUTPUT = (I + 1 < NUM_LAYERS) ? LAYER_SIZES[I + 1] : 1;

struct WeightsFilename
{
	inline static constexpr size_t MAX_FILENAME_LENGTH = 256;

	std::array<char, MAX_FILENAME_LENGTH> Text{};
	size_t Length = 0;
};

template <ActivationFunction activation>
consteval char ActivationLetter()
{
	if constexpr (activation == ActivationFunction::RELU)
		return 'r';
	else if constexpr (activation == ActivationFunction::TANH)
		return 't';
	else
		return 'n';
}

inline constexpr size_t maxDigits = 5;
template <size_t value>
consteval std::array<char, maxDigits> NumberToString()
{
	std::array<char, maxDigits> digits{};

	size_t maxMultiplier = 1;
	for (size_t digit = 1; digit < maxDigits; digit++)
		maxMultiplier *= 10;

	for (size_t digitIndex = 0; digitIndex < maxDigits; digitIndex++)
	{
		size_t multiplier = maxMultiplier;
		for (size_t index = 0; index < digitIndex; index++)
			multiplier /= 10;

		digits[digitIndex] =
			static_cast<char>('0' + (value / multiplier) % 10);
	}

	for (size_t digitIndex = 0; digitIndex < maxDigits; digitIndex++)
	{
		if (digits[digitIndex] != '0')
			break;

		digits[digitIndex] = ' ';
	}

	return digits;
}

template<size_t layerIndex>
consteval WeightsFilename MakeWeightsFilename(WeightsFilename name)
{
	if constexpr (layerIndex == 0)
	{
		constexpr size_t size = ChessBitboardFeatureIterator::NumBitboardFeatures() * 64;
		const auto sizeDigits = NumberToString<size>();
		for (size_t digitIndex = 0; digitIndex < maxDigits; digitIndex++)
		{
			if (sizeDigits[digitIndex] != ' ')
				name.Text[name.Length++] = sizeDigits[digitIndex];
		}
		name.Text[name.Length++] = '-';
		return MakeWeightsFilename<layerIndex + 1>(name);
	}
	else if constexpr (layerIndex <= NUM_LAYERS)
	{
		constexpr size_t size = LAYER_SIZES[layerIndex - 1];
		const auto sizeDigits = NumberToString<size>();
		for (size_t digitIndex = 0; digitIndex < maxDigits; digitIndex++)
		{
			if (sizeDigits[digitIndex] != ' ')
				name.Text[name.Length++] = sizeDigits[digitIndex];
		}
		name.Text[name.Length++] = ActivationLetter<LAYER_ACTIVATIONS[layerIndex - 1]>();
		name.Text[name.Length++] = '-';
		if constexpr (layerIndex < NUM_LAYERS)
		{
			return MakeWeightsFilename<layerIndex + 1>(name);
		}

		name.Text[name.Length++] = '1';
		name.Text[name.Length++] = 't';
		name.Text[name.Length++] = '.';
		name.Text[name.Length++] = 'b';
		name.Text[name.Length++] = 'i';
		name.Text[name.Length++] = 'n';
		return name;
	}
	else
	{
		return name;
	}
}

inline constexpr WeightsFilename WEIGHTS_FILENAME_BUFFER = MakeWeightsFilename<0>(WeightsFilename{});
inline constexpr std::string_view WEIGHTS_FILENAME(WEIGHTS_FILENAME_BUFFER.Text.data(), WEIGHTS_FILENAME_BUFFER.Length);
