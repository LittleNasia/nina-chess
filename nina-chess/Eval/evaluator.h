#pragma once
#include "Chess/color.h"
#include "Chess/position.h"
#include "Core/Engine/utils.h"
#include "Eval/nn.h"
#include "Eval/score.h"
#include "MoveGen/move_list.h"
#include "Search/position_stack.h"
#include <cstdint>
#include <cstdlib>
#include <string>
#include <string_view>

class Evaluator
{
public:
	forceinline Evaluator();

	template<Color sideToMove>
	forceinline constexpr Score Evaluate(const Position& position, const MoveList& moveList, const int64_t searchDepth);

private:
	NN m_NN;
};

forceinline Score GetScore(const float wdlChances)
{
	DEBUG_ASSERT(wdlChances >= -1.0f && wdlChances <= 1.0f);

	constexpr int32_t winScore = static_cast<int32_t>(Score::WIN);
	return static_cast<Score>(wdlChances * winScore);
}

forceinline Score GetMatedScore(const int64_t mateIn)
{
	DEBUG_ASSERT(mateIn >= 0);

	return Score(int32_t(Score::MATED) + mateIn);
}


forceinline Evaluator::Evaluator() :
	m_NN{}
{
}

template<Color sideToMove>
forceinline constexpr Score Evaluator::Evaluate(const Position& position, const MoveList& moveList, const int64_t searchDepth)
{
	ValidateColor<sideToMove>();
	DEBUG_ASSERT(position.SideToMove == sideToMove);
	if (moveList.GetNumMoves() == 0)
	{
		if (moveList.MoveListMisc.Checkers)
		{
			Score matedScore = GetMatedScore(searchDepth);
			ValidateScore(matedScore);
			return matedScore;
		}
		else
		{
			return Score::DRAW;
		}
	}

	Score score = GetScore(m_NN.Evaluate<sideToMove>(position, moveList));
	ValidateScore(score);

	return score;
}
