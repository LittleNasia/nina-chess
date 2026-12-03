#pragma once

#include "Core/Engine/rng.h"
#include "Core/Engine/utils.h"
#include "Hardware/architecture.h"
#include "Hardware/avx_utils.h"
#include "Hardware/simd.h"
#include "NN/activation_function.h"
#include <cmath>
#include <cstring>
#include <fstream>
#include <memory>
#include <pmmintrin.h>
#include <random>

// i was having fun with simd residuals just to learn you can put residuals into weights with identity matrix?? ??
// that's so cool, so the residual code is dead code, but it's still cool
template<int inputNeurons, int outputNeurons, ActivationFunction activationFunction = ActivationFunction::RELU, bool residual = false>
class DenseLayer
{
public:
	static constexpr int NUM_INPUT_PACKS = inputNeurons / FLOATS_PER_REGISTER;
	// AVX2 and AVX512 implementation parses a few input vectors at once
	// 8 is a number found through trial and error on my hardware to be correct
	static constexpr size_t INPUT_VECTORS_PARSED = 8;
	static constexpr bool isDoubleResidual = residual && (inputNeurons == outputNeurons * 2);

	alignas(CACHE_LINE_SIZE) SimdPack Weights[NUM_INPUT_PACKS][outputNeurons];
	alignas(CACHE_LINE_SIZE) float Biases[outputNeurons];
	alignas(CACHE_LINE_SIZE) float Output[outputNeurons];

	DenseLayer()
	{
		static_assert((inputNeurons % FLOATS_PER_REGISTER) == 0,
			"Incorrect dense layer input size, must be a multiple of FLOATS_PER_REGISTER (4/8/16 depending on SSE/AVX2/AVX512 architecture)");

		static_assert((residual && ((inputNeurons == outputNeurons) || isDoubleResidual)) || !residual,
			"Residual connections are not possible, sorry, good luck next time!");
	}

	forceinline void ReadWeights(std::ifstream& weightsFile)
	{
		auto weightsFromFile = std::make_unique<float[]>(inputNeurons * outputNeurons);
		weightsFile.read((char*)weightsFromFile.get(), inputNeurons * outputNeurons * sizeof(float));
		for (int inputNeuronIndex = 0; inputNeuronIndex < inputNeurons; inputNeuronIndex++)
		{
			for (int outputNeuronIndex = 0; outputNeuronIndex < outputNeurons; outputNeuronIndex++)
			{
				const int inputPack = inputNeuronIndex / FLOATS_PER_REGISTER;
				const int inputInPack = inputNeuronIndex % FLOATS_PER_REGISTER;

				Weights[inputPack][outputNeuronIndex][(const uint64_t)inputInPack] =
					weightsFromFile[(uint64_t)inputNeuronIndex * outputNeurons + outputNeuronIndex];
			}
		}
		weightsFile.read((char*)Biases, sizeof(Biases));
	}

	forceinline void InitializeWeights();
	forceinline void RandomizeWeights();

	forceinline float* Forward(const float* __restrict input)
	{
		// no matter what, the output is biases + input * weights
		// input * weights get calculated later depending on architecture
		// but this step is always identical
		std::memcpy(Output, Biases, sizeof(Output));
		return forwardAvx(input);
	}

private:
	forceinline constexpr void ApplyResidual(const SimdVector& inputVector, [[maybe_unused]] const SimdVector nextInputVector, const int inputIndex)
	{
		if constexpr (residual && !isDoubleResidual)
		{
			SimdStore(&Output[inputIndex], SimdAdd(inputVector, SimdLoad(&Output[inputIndex])));
		}
		else if constexpr (isDoubleResidual)
		{
			SimdVector pairwiseAverage = SimdPairwiseAvg(inputVector, nextInputVector);
			SimdStore(&Output[inputIndex/2], SimdAdd(pairwiseAverage, SimdLoad(&Output[inputIndex/2])));
		}
	}

	template<int packsInPass>
	forceinline void forwardAvxPass(const float* __restrict input, const int weightsBaseIndex, const int inputGlobalIndex)
	{
		SimdVector inputs[packsInPass];
		for (int inputVector = 0, inputIndex = 0; inputVector < packsInPass;
			inputVector++, inputIndex += FLOATS_PER_REGISTER)
		{
			inputs[inputVector] = SimdLoad(&input[inputIndex]);
			inputs[inputVector] = ApplyActivation<activationFunction>(inputs[inputVector]);
		}

		for (int inputVector = 0, inputIndex = 0; inputVector < packsInPass;
			inputVector += isDoubleResidual ? 2 : 1, inputIndex += FLOATS_PER_REGISTER * (isDoubleResidual ? 2 : 1))
		{
			ApplyResidual(inputs[inputVector], inputs[inputVector + (isDoubleResidual ? 1 : 0)], inputGlobalIndex + inputIndex);
		}

		for (int outputNode = 0; outputNode < outputNeurons; outputNode++)
		{
			SimdVector outputSum = SimdSetZero();
			for (int inputVector = 0; inputVector < packsInPass; inputVector++)
			{
				const int weightsIndex = weightsBaseIndex + inputVector;
				SimdVector weights = SimdLoad((const float*)&Weights[weightsIndex][outputNode]);
				outputSum = SimdFusedMultiplyAdd(inputs[inputVector], weights, outputSum);
			}
			// horizontal sum
			// although doing horizontal sums in the innermost loop is not really good
			// the important thing to note is that the iterations of the outermost loop
			// are divided by the num_input_vectors
			// that means the innermost loop executes way less often
			// this outperforms doing it in the outer loop
			// due to the memory accesses we save by reversing the loops
			// I benchmarked that I promise!!!!! this is really better !!!!!! (on my machine)

			Output[outputNode] += SimdHorizontalSum(outputSum);
		}

	}

	forceinline float* forwardAvx(const float* __restrict input)
	{
		static constexpr int inputPacksPerPass = ((NUM_INPUT_PACKS < INPUT_VECTORS_PARSED) ? NUM_INPUT_PACKS : INPUT_VECTORS_PARSED);
		static constexpr int numFullPasses = NUM_INPUT_PACKS / inputPacksPerPass;
		static constexpr int remainderPacks = NUM_INPUT_PACKS % inputPacksPerPass;

		int flatInputIndex = 0;
		for (int inputPass = 0; inputPass < numFullPasses; inputPass++,
			flatInputIndex += FLOATS_PER_REGISTER * inputPacksPerPass)
		{
			forwardAvxPass<inputPacksPerPass>(&input[flatInputIndex], inputPass * inputPacksPerPass, flatInputIndex);
		}

		if constexpr (remainderPacks > 0)
		{
			forwardAvxPass<remainderPacks>(&input[flatInputIndex], numFullPasses * inputPacksPerPass, flatInputIndex);
		}

		return Output;
	}
	// in case the output layer has at least 4 neurons, we can optimize in a neat little way
	// not that neat actually, but here because it's so cute I did it so cute
	forceinline float* forwardMulti(const float* __restrict input)
	{
		for (int inputPack = 0, inputNeuronIndex = 0; inputPack < NUM_INPUT_PACKS; inputPack++, inputNeuronIndex += 4)
		{
			// load 4 inputs into one register
			__m128 currInputPack = _mm_load_ps(input + inputNeuronIndex);
			currInputPack = ApplyActivation<activationFunction>(currInputPack);

			// 4 output values are calculated in one iteration
			static constexpr int numOutputPacks = outputNeurons / 4;
			for (int outputPack = 0, outputNeuronIndex = 0; outputPack < numOutputPacks; outputPack++, outputNeuronIndex += 4)
			{
				// weights for each of the packs
				__m128 weightPacks[4];
				for (int weightPackIndex = 0; weightPackIndex < 4; weightPackIndex++)
				{
					// load the weights
					weightPacks[weightPackIndex] = _mm_load_ps((float*)&Weights[inputPack][outputNeuronIndex + weightPackIndex]);
					// multiply each of the weights by the input
					weightPacks[weightPackIndex] = _mm_mul_ps(weightPacks[weightPackIndex], currInputPack);
				}

				// sum the weights corresponding to the first two output neurons
				__m128 firstTwoSums = _mm_hadd_ps(weightPacks[0], weightPacks[1]);
				firstTwoSums = _mm_hadd_ps(firstTwoSums, firstTwoSums);

				// identical logic for the next two thingies
				__m128 nextTwoSums = _mm_hadd_ps(weightPacks[2], weightPacks[3]);
				nextTwoSums = _mm_hadd_ps(nextTwoSums, nextTwoSums);

				// now the first vector has sums of input*weight for the first two output neurons
				// and the second vector has just that for the next two output neurons
				// if 1 is the value we need to add to the first output neuron, 2 to the second etc.
				// then the vectors look as follows:
				// firstTwoSums = [ 1, 2, 1, 2]
				// nextTwoSums = [ 3, 4, 3, 4]
				// we want a vector in form of:
				// [1, 2, 3, 4]
				// to which we then add current values in output, and store it where it needs to be

				nextTwoSums = _mm_movehl_ps(nextTwoSums, firstTwoSums);

				// now we need to add the values to the ones currently present in output
				__m128 currOutputPart = _mm_load_ps(Output + outputNeuronIndex);
				nextTwoSums = _mm_add_ps(nextTwoSums, currOutputPart);

				// store the result
				_mm_store_ps(Output + outputNeuronIndex, nextTwoSums);
			}
		}
		return Output;
	}

	// in case the output layer has only 1 neuron, we can't optimize it in that neat little way
	// also cute but smol
	forceinline float* forwardSingle(const float* __restrict input)
	{
		// there is only one output neuron
		constexpr int outputNeuronIndex = 0;
		float& outputValue = Output[outputNeuronIndex];

		// we load two input packs so that two additions at once can be performed using haddps
		for (int inputPack = 0, inputNeuronIndex = 0; inputPack < NUM_INPUT_PACKS; inputPack += 2, inputNeuronIndex += 8)
		{
			// load 4 inputs into one register twice
			__m128 firstInputPack = _mm_load_ps(input + inputNeuronIndex);
			__m128 secondInputPack = _mm_load_ps(input + inputNeuronIndex + 4);
			firstInputPack = ApplyActivation<activationFunction>(firstInputPack);
			secondInputPack = ApplyActivation<activationFunction>(secondInputPack);

			// load weights of these packs
			__m128 firstInputPackWeights = _mm_load_ps((float*)&Weights[inputPack][outputNeuronIndex]);
			__m128 secondInputPackWeights = _mm_load_ps((float*)&Weights[inputPack + 1][outputNeuronIndex]);

			firstInputPackWeights = _mm_mul_ps(firstInputPack, firstInputPackWeights);
			secondInputPackWeights = _mm_mul_ps(secondInputPack, secondInputPackWeights);

			// sum all the values
			firstInputPackWeights = _mm_hadd_ps(firstInputPackWeights, secondInputPackWeights);
			firstInputPackWeights = _mm_hadd_ps(firstInputPackWeights, firstInputPackWeights);
			firstInputPackWeights = _mm_hadd_ps(firstInputPackWeights, firstInputPackWeights);

			outputValue += _mm_cvtss_f32(firstInputPackWeights);
		}
		return Output;
	}
};


template<int inputNeurons, int outputNeurons, ActivationFunction activationFunction, bool residual>
forceinline void DenseLayer<inputNeurons, outputNeurons, activationFunction, residual>::RandomizeWeights()
{
	Xorshift64 rng;

	const float bound = 1.f / std::sqrt(static_cast<float>(inputNeurons));
	std::uniform_real_distribution<float> weightDist(-bound, bound);

	for (int outputNeuronIndex = 0; outputNeuronIndex < outputNeurons; outputNeuronIndex++)
	{
		Biases[outputNeuronIndex] = weightDist(rng);
	}
		
	for (size_t inputNeuronIndex = 0; inputNeuronIndex < inputNeurons; inputNeuronIndex++)
	{
		const size_t currInputPack = inputNeuronIndex / FLOATS_PER_REGISTER;
		const size_t neuronInPackIndex = inputNeuronIndex % FLOATS_PER_REGISTER;
		for (int outputNeuronIndex = 0; outputNeuronIndex < outputNeurons; outputNeuronIndex++)
		{
			Weights[currInputPack][outputNeuronIndex][neuronInPackIndex] = weightDist(rng);
		}
	}
}
