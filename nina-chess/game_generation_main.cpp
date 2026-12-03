#ifdef _GAMEGEN

#include "GameGeneration/game_generation.h"
#include <iostream>
#include <string>

bool tbInitialized = false;

int main([[maybe_unused]] const int argc, [[maybe_unused]] char* argv[])
{
	try
	{
		const GameGenerationSettings settingsTrainData{ .NumGames = 200000, .OutputFile = "D:\\miau" };
		const GameGenerationSettings settingsValData{ .NumGames = 10000, .OutputFile = "D:\\miau" };	
		if (!tbInitialized)
		{
			InitTablebases(settingsTrainData.SyzygyPath);
			tbInitialized = true;
		}
		for (int i = 0; i > -1; i++)
		{
			;// = ParseArgs(argc, argv);
			RunGameGeneration(settingsTrainData);
			;// = ParseArgs(argc, argv);
			RunGameGeneration(settingsValData);
		}
		tb_free();
	}
	catch (const std::exception& exception)
	{
		std::cerr << "Error: " << exception.what() << std::endl;
		return 1;
	}
	return 0;
}

#endif
