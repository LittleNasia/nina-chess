#pragma once
#include "Chess/board_features.h"
#include "Chess/position.h"
#include "Core/Engine/utils.h"
#include "Eval/chess_bitboard_feature_iterator.h"
#include "Hardware/architecture.h"
#include "Hardware/simd.h"
#include "MoveGen/move_list.h"
#include "NN/accumulator.h"
#include "NN/activation_function.h"
#include "NN/dense_layer.h"
#include "NN/nn_arch.h"
#include <Search/search_core.h>
#include <array>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <mutex>
#include <random>
#include <string>
#include <string_view>
#include <system_error>

class NN
{
public:
	inline static constexpr size_t ACCUMULATOR_NEURONS = LAYER_SIZES[0];
	inline static constexpr size_t PSQT_INDEX = ACCUMULATOR_NEURONS;
	inline static constexpr size_t ACCUMULATOR_OUTPUT_SIZE = ACCUMULATOR_NEURONS + 1;
	using WhiteAccumulatorType = BitboardFeatureAccumulator<ChessBitboardFeatureIterator, ACCUMULATOR_OUTPUT_SIZE, false>;
	using BlackAccumulatorType = BitboardFeatureAccumulator<ChessBitboardFeatureIterator, ACCUMULATOR_OUTPUT_SIZE, true>;

	forceinline NN();

	template<Color side>
	forceinline float Evaluate(const Position& position, const MoveList& moveList);
	template<Color side>
	forceinline constexpr const auto& GetAccumulator() const
	{
		if constexpr (side == WHITE)
		{
			return m_WhiteAccumulator;
		}
		else
		{
			return m_BlackAccumulator;
		}
	}

private:

	struct AccumulatorContext
	{
		WhiteAccumulatorType::Weights AccumulatorWeights;
	};

	struct FeatureSnapshot
	{
		forceinline constexpr void Store(const Position& position, const MoveListMiscellaneous& moveListMisc)
		{
			WhitePieces = position.WhitePieces;
			BlackPieces = position.BlackPieces;
			EnPassantSquare = position.EnPassantSquare;
			CastlingPermissions = position.CastlingPermissions;
			MoveListMisc = moveListMisc;
		}

		forceinline constexpr BoardFeatures GetBoardFeatures() const
		{
			return BoardFeatures{ &WhitePieces, &BlackPieces, EnPassantSquare, CastlingPermissions };
		}

		Side WhitePieces{};
		Side BlackPieces{};
		Bitboard EnPassantSquare = 0;
		Castling CastlingPermissions{ 0u };
		MoveListMiscellaneous MoveListMisc{};
	};

	template<Color side>
	forceinline constexpr void syncAccumulator(const Position& position, const MoveList& moveList);
	forceinline void randomizeWeights();
	forceinline static std::filesystem::path findWeightsFile();

	alignas(CACHE_LINE_SIZE) FeatureSnapshot m_StoredFeatures[COLOR_NONE];
	alignas(CACHE_LINE_SIZE) AccumulatorContext m_AccumulatorContext;
	alignas(CACHE_LINE_SIZE) WhiteAccumulatorType m_WhiteAccumulator;
	alignas(CACHE_LINE_SIZE) BlackAccumulatorType m_BlackAccumulator;


	DenseLayer<LAYER_SIZES[0], DENSE_OUTPUT<0>, LAYER_ACTIVATIONS[0]> m_Dense1;
#if NUM_LAYERS >= 2
	DenseLayer<LAYER_SIZES[1], DENSE_OUTPUT<1>, LAYER_ACTIVATIONS[1]> m_Dense2;
#endif
#if NUM_LAYERS >= 3
	DenseLayer<LAYER_SIZES[2], DENSE_OUTPUT<2>, LAYER_ACTIVATIONS[2]> m_Dense3;
#endif
#if NUM_LAYERS >= 4
	DenseLayer<LAYER_SIZES[3], DENSE_OUTPUT<3>, LAYER_ACTIVATIONS[3]> m_Dense4;
#endif
	int m_Depth;
};


NN::NN() :
	m_StoredFeatures{},
	m_AccumulatorContext{},
	m_WhiteAccumulator{},
	m_BlackAccumulator{},
	m_Depth{ 0 }
{
	std::ifstream weightsFile(findWeightsFile(), std::ios::binary);
	if (!weightsFile.is_open())
	{
		randomizeWeights();
	}
	else
	{
		m_AccumulatorContext.AccumulatorWeights.SetWeights(weightsFile);
		m_Dense1.ReadWeights(weightsFile);
#if NUM_LAYERS >= 2
		m_Dense2.ReadWeights(weightsFile);
#endif
#if NUM_LAYERS >= 3
		m_Dense3.ReadWeights(weightsFile);
#endif
#if NUM_LAYERS >= 4
		m_Dense4.ReadWeights(weightsFile);
#endif
	}

	m_WhiteAccumulator.SetWeights(m_AccumulatorContext.AccumulatorWeights);
	m_BlackAccumulator.SetWeights(m_AccumulatorContext.AccumulatorWeights);

	syncAccumulator<WHITE>(Position{}, MoveList{});
	syncAccumulator<BLACK>(Position{}, MoveList{});
}

forceinline std::filesystem::path NN::findWeightsFile()
{
	const std::filesystem::path::string_type expectedName = std::filesystem::path(WEIGHTS_FILENAME).native();

	std::filesystem::path newestFile;
	std::filesystem::file_time_type newestTime{};
	std::error_code directoryError;
	for (std::filesystem::directory_iterator file(".", directoryError), end;
		!directoryError && file != end; file.increment(directoryError))
	{
		std::filesystem::path::string_type name = file->path().filename().native();
		std::erase(name, static_cast<std::filesystem::path::value_type>('R'));

		std::error_code fileError;
		if (name != expectedName || !file->is_regular_file(fileError))
		{
			continue;
		}

		const std::filesystem::file_time_type modificationTime = file->last_write_time(fileError);
		if (fileError)
		{
			continue;
		}

		if (newestFile.empty() || modificationTime > newestTime)
		{
			newestFile = file->path();
			newestTime = modificationTime;
		}
	}

	return newestFile;
}

forceinline void NN::randomizeWeights()
{
	{
		static std::mutex outputMutex;
		const std::lock_guard<std::mutex> lock(outputMutex);
		std::cout << "no wegihts file, doing the funny, pls give " << WEIGHTS_FILENAME << std::endl;
	}

	m_AccumulatorContext.AccumulatorWeights.Randomize();
	m_Dense1.RandomizeWeights();
#if NUM_LAYERS >= 2
	m_Dense2.RandomizeWeights();
#endif
#if NUM_LAYERS >= 3
	m_Dense3.RandomizeWeights();
#endif
#if NUM_LAYERS >= 4
	m_Dense4.RandomizeWeights();
#endif
}

template<Color side>
forceinline constexpr void NN::syncAccumulator(const Position& position, const MoveList& moveList)
{
	FeatureSnapshot& storedFeatures = m_StoredFeatures[side];
	const BoardFeatures storedBoardFeatures = storedFeatures.GetBoardFeatures();
	const BoardFeatures currentBoardFeatures{ &position.WhitePieces, &position.BlackPieces, position.EnPassantSquare, position.CastlingPermissions };

	const ChessBitboardFeatureIterator currentFeatures(currentBoardFeatures, moveList.MoveListMisc);
	const ChessBitboardFeatureIterator storedFeaturesIterator(storedBoardFeatures, storedFeatures.MoveListMisc);
	if constexpr (side == WHITE)
	{
		m_WhiteAccumulator.AccumulateFeatures(currentFeatures, storedFeaturesIterator);
	}
	else
	{
		m_BlackAccumulator.AccumulateFeatures(currentFeatures, storedFeaturesIterator);
	}

	storedFeatures.Store(position, moveList.MoveListMisc);
}

template<Color side>
forceinline float NN::Evaluate([[maybe_unused]] const Position& position, [[maybe_unused]] const MoveList& moveList)
{
	syncAccumulator<side>(position, moveList);

	const float* __restrict accumulator = side == WHITE ? m_WhiteAccumulator.GetOutput() : m_BlackAccumulator.GetOutput();
	const float* __restrict output = m_Dense1.Forward(accumulator);
#if NUM_LAYERS >= 2
	output = m_Dense2.Forward(output);
#endif
#if NUM_LAYERS >= 3
	output = m_Dense3.Forward(output);
#endif
#if NUM_LAYERS >= 4
	output = m_Dense4.Forward(output);
#endif

	return std::tanh(output[0]);
}
