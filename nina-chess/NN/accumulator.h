#pragma once
#include "Core/Engine/bit_manip.h"
#include "Core/Engine/utils.h"
#include "Hardware/architecture.h"
#include "Hardware/avx_utils.h"
#include "Core/Engine/rng.h"
#include <cmath>
#include <cstdint>
#include <fstream>
#include <random>
#include <stdexcept>
#include <string.h>

inline static constexpr size_t BITS_IN_BITBOARD = 64;

template<typename BitboardFeatureIterator, size_t outputSize>
struct AccumulatorWeights
{
	alignas(CACHE_LINE_SIZE) float Weights[BitboardFeatureIterator::NumBitboardFeatures() * BITS_IN_BITBOARD][outputSize];
	alignas(CACHE_LINE_SIZE) float Bias[outputSize];

	forceinline constexpr void SetWeights(std::ifstream& weightsFile);
	forceinline void Randomize();
};

template<typename BitboardFeatureIterator, size_t outputSize, bool mirrorFeatures>
class BitboardFeatureAccumulator
{
public:
	using Weights = AccumulatorWeights<BitboardFeatureIterator, outputSize>;
	
	inline static constexpr size_t UPDATES_BEFORE_RESET = 490000;
	inline static constexpr size_t OUTPUT_SIZE = outputSize;

	BitboardFeatureAccumulator();

	forceinline constexpr void AccumulateFeatures(const BitboardFeatureIterator& newFeaturesIterator, const BitboardFeatureIterator& oldFeaturesIterator);
	forceinline constexpr const float* GetOutput() const { return m_Output; }
	forceinline constexpr void Reset(const BitboardFeatureIterator& newFeaturesIterator);
	forceinline constexpr void SetWeights(Weights& weightsToSet) { m_Weights = &weightsToSet; }

private:
	template<size_t bitboardIndex>
	forceinline constexpr void accumulateFeatures(const BitboardFeatureIterator& newFeaturesIterator, const BitboardFeatureIterator& oldFeaturesIterator);

	forceinline constexpr size_t getWeightsIndex(const size_t bitboard_index, const uint32_t feature_in_bitboard_index) const;
	forceinline constexpr void resetOutput(const BitboardFeatureIterator& newFeaturesIterator);
	forceinline constexpr void validateOutput(const BitboardFeatureIterator& new_features_iterator);

	const AccumulatorWeights<BitboardFeatureIterator, outputSize>* m_Weights;
	size_t m_UpdatesSinceReset = 0;
	alignas(CACHE_LINE_SIZE) float m_Output[outputSize];
};

template<typename BitboardFeatureIterator, size_t outputSize>
forceinline constexpr void AccumulatorWeights<BitboardFeatureIterator, outputSize>::SetWeights(std::ifstream& weightsFile)
{
	weightsFile.read((char*)Weights, sizeof(Weights));
	weightsFile.read((char*)Bias, sizeof(Bias));
	if (!weightsFile.good())
	{
		throw std::runtime_error("Failed to read weights from file");
	}
}

template<typename BitboardFeatureIterator, size_t outputSize>
forceinline void AccumulatorWeights<BitboardFeatureIterator, outputSize>::Randomize()
{
	Xorshift64 rng;
	const float bound = 1.f / std::sqrt(static_cast<float>(BitboardFeatureIterator::NumBitboardFeatures() * BITS_IN_BITBOARD));
	std::uniform_real_distribution<float> distribution(-bound, bound);
	for (auto& row : Weights)
	{
		for (float& weight : row)
		{
			weight = distribution(rng);
		}
	}
	for (float& bias : Bias)
	{
		bias = distribution(rng);
	}
}

template<typename BitboardFeatureIterator, size_t outputSize, bool mirrorFeatures>
template<size_t bitboardIndex>
forceinline constexpr void BitboardFeatureAccumulator<BitboardFeatureIterator, outputSize, mirrorFeatures>::accumulateFeatures(const BitboardFeatureIterator& newFeaturesIterator,
	const BitboardFeatureIterator& oldFeaturesIterator)
{
	const Bitboard newFeatures = newFeaturesIterator.template Get<bitboardIndex>(0.f);
	const Bitboard oldFeatures = oldFeaturesIterator.template Get<bitboardIndex>(0.f);

	Bitboard addedFeatures = newFeatures & ~oldFeatures;
	Bitboard removedFeatures = ~newFeatures & oldFeatures;

	// add weights of added features
	while (addedFeatures)
	{
		const uint32_t featureIndex = PopBitAndGetIndex(addedFeatures);
		const size_t weightsIndex = getWeightsIndex(bitboardIndex, featureIndex);

		SumMemoryFloats<outputSize, false>(m_Weights->Weights[weightsIndex], m_Output);
	}

	// subtract weights of removed features
	while (removedFeatures)
	{
		const uint32_t featureIndex = PopBitAndGetIndex(removedFeatures);
		const size_t weightsIndex = getWeightsIndex(bitboardIndex, featureIndex);

		SumMemoryFloats<outputSize, true>(m_Weights->Weights[weightsIndex], m_Output);
	}

	if constexpr (bitboardIndex + 1 < BitboardFeatureIterator::NumBitboardFeatures())
	{
		accumulateFeatures<bitboardIndex + 1>(newFeaturesIterator, oldFeaturesIterator);
	}
}

template<typename BitboardFeatureIterator, size_t outputSize, bool mirrorFeatures>
forceinline BitboardFeatureAccumulator<BitboardFeatureIterator, outputSize, mirrorFeatures>::BitboardFeatureAccumulator():
	m_Weights(nullptr),
	// ugly
	m_UpdatesSinceReset(UPDATES_BEFORE_RESET),
	m_Output{}
{
}

template<typename BitboardFeatureIterator, size_t outputSize, bool mirrorFeatures>
forceinline constexpr void BitboardFeatureAccumulator<BitboardFeatureIterator, outputSize, mirrorFeatures>::AccumulateFeatures(const BitboardFeatureIterator& newFeaturesIterator,
	const BitboardFeatureIterator& oldFeaturesIterator)
{
	if (m_UpdatesSinceReset + 1 >= UPDATES_BEFORE_RESET)
	{
		resetOutput(newFeaturesIterator);
		m_UpdatesSinceReset = 0;
	}
	else
	{
		++m_UpdatesSinceReset;

		accumulateFeatures<0>(newFeaturesIterator, oldFeaturesIterator);
	}

	validateOutput(newFeaturesIterator);
}

template<typename BitboardFeatureIterator, size_t outputSize, bool mirrorFeatures>
forceinline constexpr void BitboardFeatureAccumulator<BitboardFeatureIterator, outputSize, mirrorFeatures>::Reset(const BitboardFeatureIterator& newFeaturesIterator)
{
	resetOutput(newFeaturesIterator);
	m_UpdatesSinceReset = 0;
}

template<typename BitboardFeatureIterator, size_t outputSize, bool mirrorFeatures>
forceinline constexpr void BitboardFeatureAccumulator<BitboardFeatureIterator, outputSize, mirrorFeatures>::resetOutput(const BitboardFeatureIterator& newFeaturesIterator)
{
	std::memcpy(m_Output, m_Weights->Bias, sizeof(m_Weights->Bias));

	for (size_t bitboardIndex = 0; bitboardIndex < BitboardFeatureIterator::NumBitboardFeatures(); bitboardIndex++)
	{
		Bitboard newFeatures = newFeaturesIterator.Get(bitboardIndex);

		while (newFeatures)
		{
			const uint32_t featureIndex = PopBitAndGetIndex(newFeatures);
			const size_t weightsIndex = getWeightsIndex(bitboardIndex, featureIndex);

			SumMemoryFloats<outputSize, false>(m_Weights->Weights[weightsIndex], m_Output);
		}
	}
}

template<typename BitboardFeatureIterator, size_t outputSize, bool mirrorFeatures>
forceinline constexpr size_t BitboardFeatureAccumulator<BitboardFeatureIterator, outputSize, mirrorFeatures>::getWeightsIndex(const size_t bitboardIndex, const uint32_t featureInBitboardIndex) const
{
	const size_t weightsBitboardIndex = mirrorFeatures ? BitboardFeatureIterator::MirrorBitboardIndex(bitboardIndex) : bitboardIndex;
	const uint32_t weightsFeatureIndex = mirrorFeatures ? BitboardFeatureIterator::MirrorFeatureInBitboardIndex(bitboardIndex, featureInBitboardIndex) : featureInBitboardIndex;
	const size_t weightsIndex = weightsBitboardIndex * BITS_IN_BITBOARD + weightsFeatureIndex;
	DEBUG_ASSERT(weightsIndex < BitboardFeatureIterator::NumBitboardFeatures() * BITS_IN_BITBOARD);
	return weightsIndex;
}

template<typename BitboardFeatureIterator, size_t outputSize, bool mirrorFeatures>
forceinline constexpr void BitboardFeatureAccumulator<BitboardFeatureIterator, outputSize, mirrorFeatures>::validateOutput(const BitboardFeatureIterator& newFeaturesIterator)
{
	DEBUG_IF(true)
	{
		float outputCopy[outputSize];
		std::memcpy(outputCopy, m_Output, sizeof(outputCopy));
		resetOutput(newFeaturesIterator);
		bool exceeded = false;
		for (size_t outputIndex = 0; outputIndex < outputSize; outputIndex++)
		{
			const float val = m_Output[outputIndex];
			const float valCopy = outputCopy[outputIndex];
			const float diff = val - valCopy;
			if (std::fabs(diff) > 0.01)
			{
				exceeded = true;
			}
		}
		if (exceeded)
		{
			m_UpdatesSinceReset = 0;
		}
		if (!exceeded)
		{
			std::memcpy(m_Output, outputCopy, sizeof(outputCopy));
		}
	}
}
