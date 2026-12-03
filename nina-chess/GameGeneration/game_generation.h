#pragma once
#include "Chess/color.h"
#include "Chess/move.h"
#include "Chess/position.h"
#include "Core/Engine/bit_manip.h"
#include "Core/Engine/rng.h"
#include "Core/Engine/utils.h"
#include "Eval/chess_bitboard_feature_iterator.h"
#include "Eval/evaluator.h"
#include "Eval/score.h"
#pragma warning(push, 0)
#include "tbprobe.h"
#pragma warning(pop)
#include "GameGeneration/book.h"
#include "MoveGen/move_list.h"
#include "Search/SearchContext/SearchCancellationPolicies/search_time_cancellation_policy.h"
#include "Search/SearchContext/shared_search_context.h"
#include "Search/position_stack.h"
#include "Search/search.h"
#include "Search/search_constraints.h"
#include "Search/transposition_table.h"
#include <intrin.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <exception>
#include <fstream>
#include <functional>
#include <iomanip>
#include <iostream>
#include <memory>
#include <mutex>
#include <random>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

enum class GameResult : uint32_t
{
	LOSS = 0,
	DRAW = 1,
	WIN = 2,
	UNKNOWN = 255
};

struct PositionEntry
{
	uint64_t Features[ChessBitboardFeatureIterator::NumBitboardFeatures()];
	Score SearchScore;
	Move BestMove;
	uint32_t Result;
	uint32_t SideToMove;
};

using Game = std::vector<PositionEntry>;

struct GameGenerationSettings
{
	int NumThreads = 13;
	int NumGames = 2000;
	int MaxDepth = 1;
	int MaxMovetime = 0;
	int NumRandomMovesInOpening = 256;
	int MaxRandomMoves = 256;
	float RandomMoveChance = 1.f;
	float RandomMoveChanceDecay = 0.f;
	bool ReplyRandomWithRandom = true;
	int MaxGameLength = 256;
	bool ScoreBySearchEval = true;
	bool SampleRootByEval = false;
	float RootSoftmaxTemperature = 0.03f;
	const char* OutputFile = "D:\\miau\\data.bin";
	int GamesPerWrite = 30;
	const char* BookFile = "D:\\nina-chess\\book\\book.bin";
	int BookPly = 0; // 0 = random from available plies
	const char* SyzygyPath = "Z:\\home\\nasia\\syzygy"; // empty = no tablebase adjudication
};

struct MoveDecision
{
	Move ChosenMove;
	Score SearchScore;
	bool IsRandom;
};

forceinline PositionEntry PackPosition(const Position& position, const MoveListMiscellaneous& moveListMisc,
	const Score score, const Move& bestMove)
{
	PositionEntry entry{};

	std::memcpy(
		&entry.Features[ChessBitboardFeatureIterator::WHITE_PIECES_START],
		&position.WhitePieces.Pawns,
		ChessBitboardFeatureIterator::NUM_SIDE_FEATURES * sizeof(uint64_t));

	std::memcpy(
		&entry.Features[ChessBitboardFeatureIterator::BLACK_PIECES_START],
		&position.BlackPieces.Pawns,
		ChessBitboardFeatureIterator::NUM_SIDE_FEATURES * sizeof(uint64_t));

	entry.Features[ChessBitboardFeatureIterator::EN_PASSANT_INDEX] = position.EnPassantSquare;
	entry.Features[ChessBitboardFeatureIterator::CASTLING_INDEX] = position.CastlingPermissions.CurrentCastlingPermissions;

	std::memcpy(
		&entry.Features[ChessBitboardFeatureIterator::MOVELIST_MISC_START],
		&moveListMisc,
		sizeof(MoveListMiscellaneous));

	entry.SearchScore = score;
	entry.BestMove = bestMove;
	entry.SideToMove = static_cast<uint32_t>(position.SideToMove);
	entry.Result = static_cast<uint32_t>(GameResult::UNKNOWN);

	return entry;
}

inline constexpr uint32_t RANK_MIRROR_SQUARE_MASK = 56;
inline constexpr uint32_t FILE_MIRROR_SQUARE_MASK = 7;

forceinline constexpr Bitboard FlipBitboardRanks(Bitboard bitboard)
{
	bitboard = ((bitboard >> 8) & 0x00FF00FF00FF00FFULL) | ((bitboard & 0x00FF00FF00FF00FFULL) << 8);
	bitboard = ((bitboard >> 16) & 0x0000FFFF0000FFFFULL) | ((bitboard & 0x0000FFFF0000FFFFULL) << 16);
	return (bitboard >> 32) | (bitboard << 32);
}

forceinline constexpr Bitboard FlipBitboardFiles(Bitboard bitboard)
{
	bitboard = ((bitboard >> 1) & 0x5555555555555555ULL) | ((bitboard & 0x5555555555555555ULL) << 1);
	bitboard = ((bitboard >> 2) & 0x3333333333333333ULL) | ((bitboard & 0x3333333333333333ULL) << 2);
	return ((bitboard >> 4) & 0x0F0F0F0F0F0F0F0FULL) | ((bitboard & 0x0F0F0F0F0F0F0F0FULL) << 4);
}

forceinline constexpr Bitboard MirrorBitboard(Bitboard bitboard, const bool swapColors, const bool mirrorFiles)
{
	if (swapColors)
		bitboard = FlipBitboardRanks(bitboard);
	if (mirrorFiles)
		bitboard = FlipBitboardFiles(bitboard);
	return bitboard;
}

forceinline constexpr uint64_t MirrorCastling(const uint64_t castling)
{
	return ((castling & Castling::CastlingPermissionsBitmask<WHITE>()) << 2) | ((castling & Castling::CastlingPermissionsBitmask<BLACK>()) >> 2);
}

forceinline constexpr uint32_t InvertResult(const uint32_t result)
{
	if (result == static_cast<uint32_t>(GameResult::WIN))
		return static_cast<uint32_t>(GameResult::LOSS);
	if (result == static_cast<uint32_t>(GameResult::LOSS))
		return static_cast<uint32_t>(GameResult::WIN);
	return result;
}


forceinline SearchConstraints BuildSearchConstraints(const GameGenerationSettings& settings)
{
	SearchConstraints constraints;
	constraints.Depth = settings.MaxDepth;
	if (settings.MaxMovetime > 0)
		constraints.Movetime = settings.MaxMovetime;
	return constraints;
}

forceinline GameResult IsGameOver(const Position& position, const PositionStack& positionStack, const MoveList& moveList)
{
	if (position.IsDrawn() || positionStack.IsThreefoldRepetition())
		return GameResult::DRAW;

	if (moveList.GetNumMoves() == 0)
	{
		if (moveList.MoveListMisc.Checkers)
			return GameResult::LOSS;
		return GameResult::DRAW;
	}

	return GameResult::UNKNOWN;
}

forceinline GameResult ProbeTablebases(const Position& position)
{
	if (Popcnt(position.OccupiedBitmask) > TB_LARGEST || position.CastlingPermissions.CurrentCastlingPermissions != 0)
		return GameResult::UNKNOWN;

	const Side& white = position.WhitePieces;
	const Side& black = position.BlackPieces;
	const uint32_t enPassantSquare = position.EnPassantSquare ? (BitIndex(position.EnPassantSquare) ^ FILE_MIRROR_SQUARE_MASK) : 0;

	const uint32_t tablebaseResult = tb_probe_wdl(
		FlipBitboardFiles(white.Pieces),
		FlipBitboardFiles(black.Pieces),
		FlipBitboardFiles(white.King | black.King),
		FlipBitboardFiles(white.Queens | black.Queens),
		FlipBitboardFiles(white.Rooks | black.Rooks),
		FlipBitboardFiles(white.Bishops | black.Bishops),
		FlipBitboardFiles(white.Knights | black.Knights),
		FlipBitboardFiles(white.Pawns | black.Pawns),
		0,
		0,
		enPassantSquare,
		position.SideToMove == WHITE);

	switch (tablebaseResult)
	{
	case TB_WIN:
	case TB_CURSED_WIN:
		return GameResult::WIN;
	case TB_LOSS:
	case TB_BLESSED_LOSS:
		return GameResult::LOSS;
	case TB_DRAW:
		return GameResult::DRAW;
	default:
		return GameResult::UNKNOWN;
	}
}

forceinline constexpr Score TablebaseResultToScore(const GameResult result)
{
	switch (result)
	{
	case GameResult::WIN:  return Score::WIN;
	case GameResult::LOSS: return Score::LOSS;
	default:               return Score::DRAW;
	}
}

forceinline void InitTablebases(const std::string& syzygyPath)
{
	if (syzygyPath.empty())
		return;

	if (!tb_init(syzygyPath.c_str()) || TB_LARGEST == 0)
	{
		std::cerr << "Failed to load Syzygy tablebases from: " << syzygyPath << std::endl;
		return;
	}
	std::cout << "  Syzygy: " << syzygyPath << " (up to " << TB_LARGEST << " pieces)" << std::endl;
}

forceinline Move GetRandomMoveIfNeeded(const MoveList& moveList, Xorshift64& rng,
	const GameGenerationSettings& settings, const int ply, const int randomMovesAfterOpening,
	const bool lastMoveWasRandom, const float currentRandomChance)
{
	const bool isInOpening = ply < settings.NumRandomMovesInOpening;
	const bool forceRandomReply = settings.ReplyRandomWithRandom && lastMoveWasRandom;
	const bool randomBudgetRemaining = randomMovesAfterOpening < settings.MaxRandomMoves;

	std::uniform_real_distribution<float> randomChanceDist(0.0f, 1.0f);
	const bool chanceRoll = currentRandomChance > 0.0f && randomChanceDist(rng) < currentRandomChance;
	const bool useRandom = isInOpening ||
		(randomBudgetRemaining && (forceRandomReply || (!isInOpening && chanceRoll)));

	if (!useRandom)
		return NULL_MOVE;

	std::uniform_int_distribution<uint32_t> moveDist(0, moveList.GetNumMoves() - 1);
	return moveList[moveDist(rng)];
}

forceinline bool IsForcedWin(const Score score)
{
	return score > Score::WIN || score < Score::LOSS;
}

forceinline Move SampleRootMove(std::vector<std::pair<Move, Score>>& rootMoveScores, Xorshift64& rng, [[maybe_unused]] const float temperature)
{
	std::vector<double> weights;
	weights.reserve(rootMoveScores.size());
	Score minScore = Score::WIN;
	Score maxScore = Score::LOSS;
	for (const auto& rootMoveScore : rootMoveScores)
	{
		if (rootMoveScore.second > maxScore)
			maxScore = rootMoveScore.second;
		if (rootMoveScore.second < minScore)
			minScore = rootMoveScore.second;
	}
	for (const auto& rootMoveScore : rootMoveScores)
	{
		double weight = static_cast<double>(rootMoveScore.second) - static_cast<double>(minScore);
		weight /= std::abs(static_cast<double>(maxScore) + 0.000001);
		double weightExp = std::pow(weight, 1.0 / temperature);
		weights.push_back(weightExp);
	}
	double sumWeights = 0;
	for (const auto weight : weights)
	{
		sumWeights += weight;
	}
	for (auto& weight : weights)
	{
		weight /= sumWeights;
	}

	std::discrete_distribution<size_t> distribution(weights.begin(), weights.end());
	return rootMoveScores[distribution(rng)].first;
}

forceinline std::vector<std::pair<Move, Score>> ScoreRootMoves(PositionStack& positionStack, Evaluator& evaluator,
	TranspositionTable& transpositionTable, const MoveList& moveList, const GameGenerationSettings& settings)
{
	std::vector<std::pair<Move, Score>> rootMoveScores;
	rootMoveScores.reserve(moveList.GetNumMoves());

	SearchConstraints constraints = BuildSearchConstraints(settings);
	constraints.Depth = std::max(settings.MaxDepth - 2, 1);

	for (uint32_t moveIndex = 0; moveIndex < moveList.GetNumMoves(); moveIndex++)
	{
		const Move move = moveList[moveIndex];
		positionStack.MakeMove(move);

		SharedSearchContext searchContext(constraints, std::chrono::high_resolution_clock::now(), &transpositionTable);
		const auto results = StartSearch<false>(positionStack, evaluator, searchContext);
		if (results.empty())
			throw std::runtime_error("search returned no results");

		positionStack.UndoMove();
		rootMoveScores.push_back({ move, static_cast<Score>(-static_cast<int32_t>(results.back().Score)) });
	}

	return rootMoveScores;
}

forceinline MoveDecision DecideOnMove(PositionStack& positionStack, Evaluator& evaluator,
	TranspositionTable& transpositionTable, const MoveList& moveList, Xorshift64& rng,
	const GameGenerationSettings& settings, const int ply, int& randomMovesAfterOpening,
	const bool lastMoveWasRandom, float& currentRandomChance)
{
	Move bestMove;
	Score searchScore = Score::DRAW;
	std::vector<std::pair<Move, Score>> rootMoveScores;

	if (settings.SampleRootByEval)
	{
		rootMoveScores = ScoreRootMoves(positionStack, evaluator, transpositionTable, moveList, settings);
		const auto best = std::max_element(rootMoveScores.begin(), rootMoveScores.end(),
			[](const auto& left, const auto& right) { return left.second < right.second; });
		bestMove = best->first;
		searchScore = best->second;
	}
	else
	{
		const SearchConstraints constraints = BuildSearchConstraints(settings);
		const TimePoint searchStart = std::chrono::high_resolution_clock::now();
		SharedSearchContext searchContext(constraints, searchStart, &transpositionTable);
		const auto results = StartSearch<false>(positionStack, evaluator, searchContext);
		if (results.empty())
			throw std::runtime_error("search returned no results");

		const auto& lastResult = results.back();
		bestMove = lastResult.Pv[0];
		searchScore = lastResult.Score;
	}

	const Move randomMove = GetRandomMoveIfNeeded(moveList, rng, settings, ply,
		randomMovesAfterOpening, lastMoveWasRandom, currentRandomChance);

	const bool isRandom = static_cast<bool>(randomMove);

	if (isRandom)
	{
		const bool isInOpening = ply < settings.NumRandomMovesInOpening;
		if (!isInOpening)
		{
			randomMovesAfterOpening++;
			currentRandomChance -= settings.RandomMoveChanceDecay;
			if (currentRandomChance < 0.0f)
				currentRandomChance = 0.0f;
		}
	}

	Move chosenMove = bestMove;
	if (isRandom)
		chosenMove = randomMove;
	else if (settings.SampleRootByEval && !IsForcedWin(searchScore))
		chosenMove = SampleRootMove(rootMoveScores, rng, settings.RootSoftmaxTemperature);

	return MoveDecision{ chosenMove, searchScore, isRandom };
}

inline Game PlayOneGame(const GameGenerationSettings& settings, [[maybe_unused]] const uint64_t seed,
	PositionStack& positionStack, Evaluator& evaluator, TranspositionTable& transpositionTable,
	const Book* book = nullptr)
{
	static thread_local Xorshift64 rng;

	int startPly = 0;
	Position startPosition;

	if (book != nullptr)
	{
		if (settings.BookPly > 0)
		{
			startPly = settings.BookPly;
			startPosition = book->GetRandomPosition(startPly, rng);
		}
		else
		{
			const auto [uniformPosition, uniformPly] = book->GetRandomPositionUniform(rng);
			startPosition = uniformPosition;
			startPly = uniformPly;
		}
	}

	positionStack.Reset(startPosition);
	evaluator.Reset();

	Game game;
	GameResult result = GameResult::UNKNOWN;
	Color resultSide = WHITE;
	int ply = startPly;
	int randomMovesAfterOpening = 0;
	float currentRandomChance = settings.RandomMoveChance;
	bool lastMoveWasRandom = false;

	while (ply < settings.MaxGameLength)
	{
		const Position& currentPosition = positionStack.GetCurrentPosition();
		MoveList& moveList = positionStack.GetMoveList();

		GameResult gameOver = IsGameOver(currentPosition, positionStack, moveList);
		Score terminalScore = (gameOver == GameResult::DRAW) ? Score::DRAW : Score::MATED;
		if (gameOver != GameResult::UNKNOWN)
		{
			/*if (terminalScore != Score::DRAW)
			{
				const PositionEntry entry = PackPosition(currentPosition, moveList.MoveListMisc, terminalScore, NULL_MOVE);
				game.push_back(entry);
			}*/
			
			result = gameOver;
			resultSide = currentPosition.SideToMove;
			break;
		}
		if (gameOver == GameResult::UNKNOWN)
		{
			GameResult tbResult = ProbeTablebases(currentPosition);
			terminalScore = TablebaseResultToScore(tbResult);

			if (tbResult != GameResult::UNKNOWN)
			{
				const PositionEntry entry = PackPosition(currentPosition, moveList.MoveListMisc, terminalScore, NULL_MOVE);
				game.push_back(entry);
			}
		}

		

		const MoveDecision decision = DecideOnMove(positionStack, evaluator, transpositionTable,
			moveList, rng, settings, ply, randomMovesAfterOpening, lastMoveWasRandom, currentRandomChance);

		const PositionEntry entry = PackPosition(currentPosition, moveList.MoveListMisc,
			decision.SearchScore, decision.ChosenMove);

		/*if (decision.SearchScore > Score::WIN || decision.SearchScore < Score::LOSS || gameOver == GameResult::LOSS || gameOver == GameResult::WIN)
			game.push_back(entry);*/

		positionStack.MakeMove(decision.ChosenMove);

		lastMoveWasRandom = decision.IsRandom;
		ply++;
	}

	if (result == GameResult::UNKNOWN)
		result = GameResult::DRAW;

	for (auto& entry : game)
	{
		entry.Result = (entry.SideToMove == static_cast<uint32_t>(resultSide)) ? static_cast<uint32_t>(result) : InvertResult(static_cast<uint32_t>(result));
	}

	//const size_t numPositions = static_cast<size_t>(game.size());
	//const size_t tenthPercentile = std::max(numPositions / 10, 0ULL);
	//Game sampledGames;
	//std::sample(std::begin(game) + (int64_t)tenthPercentile, std::end(game), std::back_inserter(sampledGames), tenthPercentile, rng);

	return game;
}

struct SharedGameGenState
{
	std::mutex Mutex;
	std::ofstream OutputFile;
	std::mutex PendingGamesMutex;
	std::vector<PositionEntry> PendingGames;
	int NumPendingGames = 0;
	std::atomic<int> GamesCompleted{ 0 };
	std::atomic<int> TotalPositions{ 0 };
	int TotalGames;
	std::exception_ptr Exception;
	TimePoint StartTime;
	std::mutex ProgressMutex;
	TimePoint LastProgressTime;
	size_t LastProgressLength = 0;
};

inline void PrintProgress(SharedGameGenState& shared)
{
	const auto now = std::chrono::high_resolution_clock::now();
	const double elapsedSeconds = std::chrono::duration<double>(now - shared.StartTime).count();
	const int completed = shared.GamesCompleted.load();
	const int positions = shared.TotalPositions.load();
	const double gamesPerSecond = completed / elapsedSeconds;
	const double positionsPerSecond = positions / elapsedSeconds;
	const int remainingGames = shared.TotalGames - completed;
	const int etaSeconds = gamesPerSecond > 0 ? static_cast<int>(remainingGames / gamesPerSecond) : 0;
	const int etaMinutes = etaSeconds / 60;
	const int etaRemainderSeconds = etaSeconds % 60;
	const int percent = static_cast<int>(completed * 100LL / shared.TotalGames);

	const int barWidth = 30;
	const int filledWidth = percent * barWidth / 100;
	std::string progressBar(static_cast<size_t>(filledWidth), '#');
	progressBar += std::string(static_cast<size_t>(barWidth - filledWidth), '-');

	std::ostringstream line;
	line << "\r[" << progressBar << "] "
		<< percent << "% | "
		<< completed << "/" << shared.TotalGames << " | "
		<< std::fixed << std::setprecision(1) << gamesPerSecond << " g/s | "
		<< std::setprecision(0) << positionsPerSecond << " pos/s | "
		<< "ETA " << etaMinutes << "m" << std::setw(2) << std::setfill('0') << etaRemainderSeconds << "s";

	std::string text = line.str();
	const size_t length = text.size();
	if (length < shared.LastProgressLength)
		text.append(shared.LastProgressLength - length, ' ');
	shared.LastProgressLength = length;

	std::cout << text << std::flush;
}

inline constexpr std::chrono::milliseconds PROGRESS_UPDATE_PERIOD{ 100 };

inline void UpdateProgress(SharedGameGenState& shared)
{
	const std::unique_lock<std::mutex> lock(shared.ProgressMutex, std::try_to_lock);
	if (!lock.owns_lock())
		return;

	const auto now = std::chrono::high_resolution_clock::now();
	if (now - shared.LastProgressTime < PROGRESS_UPDATE_PERIOD)
		return;

	shared.LastProgressTime = now;
	PrintProgress(shared);
}

inline void WriteGames(const std::vector<PositionEntry>& games, SharedGameGenState& shared)
{
	const std::lock_guard<std::mutex> lock(shared.Mutex);
	shared.OutputFile.write(reinterpret_cast<const char*>(games.data()),
		static_cast<std::streamsize>(games.size() * sizeof(PositionEntry)));
	shared.OutputFile.flush();
	if (!shared.OutputFile)
		throw std::runtime_error("failed to write to the output file");
}

inline void StoreGame(const Game& game, const GameGenerationSettings& settings, SharedGameGenState& shared)
{
	std::vector<PositionEntry> gamesToWrite;
	{
		const std::lock_guard<std::mutex> lock(shared.PendingGamesMutex);
		shared.PendingGames.insert(shared.PendingGames.end(), game.begin(), game.end());
		shared.NumPendingGames++;
		if (shared.NumPendingGames < settings.GamesPerWrite)
			return;

		gamesToWrite.swap(shared.PendingGames);
		shared.PendingGames.reserve(gamesToWrite.size());
		shared.NumPendingGames = 0;
	}
	WriteGames(gamesToWrite, shared);
}

inline void GameGenThreadWorker(const GameGenerationSettings& settings, const int threadId, const int gamesForThread,
	SharedGameGenState& sharedGameState, const Book* book)
{
	try
	{
		PositionStack positionStack;
		std::unique_ptr<Evaluator> evaluator = std::make_unique<Evaluator>();
		TranspositionTable transpositionTable(64);

		for (int gameIndex = 0; gameIndex < gamesForThread; gameIndex++)
		{
			if (sharedGameState.Exception)
				return;

			uint64_t seed = static_cast<uint64_t>(threadId) * 1000000ULL + static_cast<uint64_t>(gameIndex);
			seed ^= std::chrono::high_resolution_clock::now().time_since_epoch().count();

			const Game game = PlayOneGame(settings, seed, positionStack, *evaluator, transpositionTable, book);
			StoreGame(game, settings, sharedGameState);

			sharedGameState.TotalPositions.fetch_add(static_cast<int>(game.size()));
			sharedGameState.GamesCompleted.fetch_add(1);
			UpdateProgress(sharedGameState);
		}
	}
	catch (...)
	{
		const std::lock_guard<std::mutex> lock(sharedGameState.Mutex);
		if (!sharedGameState.Exception)
			sharedGameState.Exception = std::current_exception();
	}
}

inline void RunGameGeneration(const GameGenerationSettings& settings)
{
	std::cout << "Starting game generation:" << std::endl;
	std::cout << "  Games: " << settings.NumGames << std::endl;
	std::cout << "  Threads: " << settings.NumThreads << std::endl;
	std::cout << "  Depth: " << settings.MaxDepth << std::endl;
	std::cout << "  Movetime: " << settings.MaxMovetime << std::endl;
	std::cout << "  Opening random moves: " << settings.NumRandomMovesInOpening << std::endl;
	std::cout << "  Max random moves: " << settings.MaxRandomMoves << std::endl;
	std::cout << "  Random chance: " << settings.RandomMoveChance << std::endl;
	std::cout << "  Random chance decay: " << settings.RandomMoveChanceDecay << std::endl;
	std::cout << "  Reply random with random: " << (settings.ReplyRandomWithRandom ? "yes" : "no") << std::endl;
	std::cout << "  Max game length: " << settings.MaxGameLength << std::endl;
	std::cout << "  Score by eval: " << (settings.ScoreBySearchEval ? "yes" : "no") << std::endl;
	std::cout << "  Sample root by eval: " << (settings.SampleRootByEval ? "yes" : "no") << std::endl;
	std::cout << "  Root softmax temperature: " << settings.RootSoftmaxTemperature << std::endl;
	std::cout << "  Output: " << settings.OutputFile << std::endl;
	std::cout << "  Games per write: " << settings.GamesPerWrite << std::endl;
	std::cout << "  Entry size: " << sizeof(PositionEntry) << " bytes" << std::endl;
	if (!std::string(settings.BookFile).empty())
	{
		std::cout << "  Book: " << settings.BookFile << std::endl;
		std::cout << "  Book ply: " << (settings.BookPly > 0 ? std::to_string(settings.BookPly) : "random") << std::endl;
	}

	std::unique_ptr<Book> book;
	if (!std::string(settings.BookFile).empty())
		book = std::make_unique<Book>(settings.BookFile);

	SharedGameGenState sharedGameState;
	sharedGameState.TotalGames = settings.NumGames;
	sharedGameState.StartTime = std::chrono::high_resolution_clock::now();
	std::string fileName = std::string(settings.OutputFile) + std::to_string(__rdtsc()) + std::string(".bin");
	sharedGameState.OutputFile.open(fileName, std::ios::binary);
	if (!sharedGameState.OutputFile.is_open())
	{
		std::cerr << "Failed to open output file: " << fileName << std::endl;
		return;
	}
	sharedGameState.OutputFile.rdbuf()->pubsetbuf(nullptr, 0);

	const int gamesPerThread = settings.NumGames / settings.NumThreads;
	const int remainder = settings.NumGames % settings.NumThreads;

	std::vector<std::thread> threads;
	for (int threadIndex = 0; threadIndex < settings.NumThreads; threadIndex++)
	{
		const int gamesForThread = gamesPerThread + (threadIndex < remainder ? 1 : 0);
		threads.emplace_back(GameGenThreadWorker, std::cref(settings), threadIndex, gamesForThread, std::ref(sharedGameState), book.get());
	}

	for (auto& thread : threads)
		thread.join();

	WriteGames(sharedGameState.PendingGames, sharedGameState);
	sharedGameState.OutputFile.close();

	PrintProgress(sharedGameState);
	std::cout << std::endl;

	if (sharedGameState.Exception)
		std::rethrow_exception(sharedGameState.Exception);

	const auto endTime = std::chrono::high_resolution_clock::now();
	const double totalSeconds = std::chrono::duration<double>(endTime - sharedGameState.StartTime).count();
	const int totalPositions = sharedGameState.TotalPositions.load();
	const double finalGamesPerSecond = settings.NumGames / totalSeconds;
	const double finalPositionsPerSecond = totalPositions / totalSeconds;
	std::cout << "Done. " << settings.NumGames << " games, " << totalPositions << " positions in "
		<< std::fixed << std::setprecision(1) << totalSeconds << "s"
		<< " (" << finalGamesPerSecond << " g/s, " << std::setprecision(0) << finalPositionsPerSecond << " pos/s)" << std::endl;
}
