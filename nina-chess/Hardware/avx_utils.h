#pragma once
#include "Core/Engine/utils.h"
#include "Hardware/simd.h"
#include <immintrin.h>

forceinline float SimdHorizontalSum(const SimdVector& input);
template<size_t size>
forceinline void SumMemoryFloats(const float* __restrict input, float* __restrict output);

#ifdef __AVX512F__
forceinline float SimdHorizontalSum(const SimdVector& input)
{
	// based on pretty limited benchmarking this is better than _mm512_reduce_add_ps on MSVC but who knows
	// maybe this sucks and I will never know because that's not the highest priority thing in my life

	// input = [x0,x1,x2,x3,x4,x5,x6,x7,x8,x9,x10,x11,x12,x13,x14,x15]
	// castps512_ps256 is a free cast, no instruction emitted
	// low = [x0,x1,x2,x3,x4,x5,x6,x7]
	__m256 low = _mm512_castps512_ps256(input);
	// extractf32x8 imm8 argument is either 1 or 0
	// 0 extracts the lower half, 1 extracts the upper half
	// high = [x8,x9,x10,x11,x12,x13,x14,x15]
	__m256 high = _mm512_extractf32x8_ps(input, 1);

	// sum256 = [x0+x8,x1+x9,x2+x10,x3+x11,x4+x12,x5+x13,x6+x14,x7+x15]
	__m256 sum256 = _mm256_add_ps(low, high);

	// from here on the reduction is the same as the AVX2 path
	// lower_half = [x0+x8,x1+x9,x2+x10,x3+x11]
	// higher_half = [x4+x12,x5+x13,x6+x14,x7+x15]
	__m128 lowerHalf = _mm256_extractf128_ps(sum256, 0);
	__m128 higherHalf = _mm256_extractf128_ps(sum256, 1);

	// higher_half = [x0+x4+x8+x12,x1+x5+x9+x13,x2+x6+x10+x14,x3+x7+x11+x15]
	higherHalf = _mm_add_ps(higherHalf, lowerHalf);

	// lower_half = [x2+x6+x10+x14,x3+x7+x11+x15 ...]
	lowerHalf = _mm_movehl_ps(higherHalf, higherHalf);

	// higher_half = [x0+x2+x4+x6+x8+x10+x12+x14,x1+x3+x5+x7+x9+x11+x13+x15 ...]
	higherHalf = _mm_add_ps(lowerHalf, higherHalf);

	// lower_half = [x1+x3+x5+x7+x9+x11+x13+x15 ...]
	lowerHalf = _mm_shuffle_ps(higherHalf, higherHalf, _MM_SHUFFLE(0, 0, 0, 1));

	// scalar add of the two remaining partial sums
	higherHalf = _mm_add_ss(higherHalf, lowerHalf);

	// return the scalar value
	return _mm_cvtss_f32(higherHalf);
}
#elifdef __AVX2__
forceinline float SimdHorizontalSum(const SimdVector& input)
{
	// this is really good even though people say horizontal sums are not really that amazing

	// input = [x0,x1,x2,x3,x4,x5,x6,x7]
	// extractf imm8 argument is either 1 or 0
	// 0 extracts the lower half, 1 extracts the upper half
	// lower_half = [x0,x1,x2,x3]
	// upper_half = [x4,x5,x6,x7]
	__m128 lowerHalf = _mm256_extractf128_ps(input, 0);
	__m128 higherHalf = _mm256_extractf128_ps(input, 1);

	// higher_half = [x0+x4, x1+x5, x2+x6, x3+x7]
	higherHalf = _mm_add_ps(higherHalf, lowerHalf);

	// lower_half = [x2+x6,x3+x7 ...] 
	lowerHalf = _mm_movehl_ps(higherHalf, higherHalf);

	// we do not care about the third and fourth value in the lower half currently
	// we only care that the first two values in each vector get added to each other
	// higher_half = [x2+x6+x0+x4,x1+x5+x3+x7 ...]
	higherHalf = _mm_add_ps(lowerHalf, higherHalf);

	// now we need to add the first and second element in the higher half 
	// the idea is to move the second element of higher half
	// to first element of lower half
	// lower_half = [x1+x5+x3+x7 ...]
	lowerHalf = _mm_shuffle_ps(higherHalf, higherHalf, _MM_SHUFFLE(0, 0, 0, 1));

	// now we can just add the very first elements using a simple scalar add
	higherHalf = _mm_add_ss(higherHalf, lowerHalf);

	// return the scalar value 
	return _mm_cvtss_f32(higherHalf);
}
#else
forceinline float SimdHorizontalSum(const SimdVector& input)
{
	// input = [x0,x1,x2,x3]
	
	// shuffled = [x1,x1,x3,x3]
	__m128 shuffled = _mm_movehdup_ps(input);

	// sum = [x0+x1,x1+x1,x2+x3,x3+x3]
	__m128 sum = _mm_add_ps(input, shuffled);

	// sum now has both the x0 + x1 and x2+x3 values
	// we need to put x2 + x3 at index 0, we don't care about anything else
	// shuffled = [x2+x3,...]
	shuffled = _mm_shuffle_ps(sum, sum, _MM_SHUFFLE(0, 0, 0, 2));
	
	// sum = [x0+x1+x2+x3,...]
	sum = _mm_add_ss(sum, shuffled);

	return _mm_cvtss_f32(sum);
}
#endif

template<size_t size, bool negative>
forceinline void SumMemoryFloats(const float* __restrict input, float* __restrict output)
{
	static constexpr size_t biggestRegisterSize = FLOATS_PER_REGISTER;
	static constexpr size_t numFullRegisters = size / biggestRegisterSize;
	static constexpr size_t remainingFloats = size % biggestRegisterSize;
	for (size_t fullRegisterIndex = 0; fullRegisterIndex < numFullRegisters; fullRegisterIndex++)
	{
		const SimdVector inputVector = SimdLoad(input + fullRegisterIndex * biggestRegisterSize);
		const SimdVector outputVector = SimdLoad(output + fullRegisterIndex * biggestRegisterSize);
		const SimdVector sumVector = negative ? SimdSub(outputVector, inputVector) : SimdAdd(inputVector, outputVector);
		SimdStore(output + fullRegisterIndex * biggestRegisterSize, sumVector);
	}

	static constexpr size_t halfRegisterSize = biggestRegisterSize / 2;
	static constexpr size_t halfHalfRegisterSize = biggestRegisterSize / 4;
	if constexpr (remainingFloats >= halfRegisterSize)
	{
		const SimdVector inputVector = SimdLoad(input + numFullRegisters * biggestRegisterSize);
		const SimdVector outputVector = SimdLoad(output + numFullRegisters * biggestRegisterSize);
		const SimdVector sumVector = negative ? SimdSub(outputVector, inputVector) : SimdAdd(inputVector, outputVector);
		SimdStore(output + numFullRegisters * biggestRegisterSize, sumVector);
	}
	static constexpr size_t remainingAfterHalfRegister = (remainingFloats >= halfRegisterSize) ? (remainingFloats - halfRegisterSize) : remainingFloats;

	if constexpr (remainingAfterHalfRegister >= halfHalfRegisterSize)
	{
		const SimdVector inputVector = SimdLoad(input + numFullRegisters * biggestRegisterSize + halfRegisterSize);
		const SimdVector outputVector = SimdLoad(output + numFullRegisters * biggestRegisterSize + halfRegisterSize);
		const SimdVector sumVector = negative ? SimdSub(outputVector, inputVector) : SimdAdd(inputVector, outputVector);
		SimdStore(output + numFullRegisters * biggestRegisterSize + halfRegisterSize, sumVector);
	}

	static constexpr size_t remainingAfterHalfHalfRegister = (remainingAfterHalfRegister >= halfHalfRegisterSize) ? (remainingAfterHalfRegister - halfHalfRegisterSize) : remainingAfterHalfRegister;
	if constexpr (remainingAfterHalfHalfRegister > 0)
	{
		for (size_t remainingIndex = 0; remainingIndex < remainingAfterHalfHalfRegister; remainingIndex++)
		{
			if constexpr (negative)
			{
				output[numFullRegisters * biggestRegisterSize + halfRegisterSize + halfHalfRegisterSize + remainingIndex] -=
					input[numFullRegisters * biggestRegisterSize + halfRegisterSize + halfHalfRegisterSize + remainingIndex];
			}
			else
			{
				output[numFullRegisters * biggestRegisterSize + halfRegisterSize + halfHalfRegisterSize + remainingIndex] +=
					input[numFullRegisters * biggestRegisterSize + halfRegisterSize + halfHalfRegisterSize + remainingIndex];
			}
		}
	}
}
