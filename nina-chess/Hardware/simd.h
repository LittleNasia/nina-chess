#pragma once

#include "Core/Engine/utils.h"
#include <immintrin.h>
#include <xmmintrin.h>
#include <array>

#ifdef __AVX512F__
using SimdVector = __m512;
#elifdef __AVX2__
using SimdVector = __m256;
#else
using SimdVector = __m128;
#endif

inline constexpr int FLOATS_PER_REGISTER = sizeof(SimdVector) / sizeof(float);

struct SimdPack
{
public:
	forceinline constexpr float& operator[] (const size_t index) { return m_Values[index]; }
	forceinline constexpr float operator[] (const size_t index) const { return m_Values[index]; }

private:
	float m_Values[FLOATS_PER_REGISTER];
};

consteval SimdPack CreateSimdPack(const float value)
{
	SimdPack pack;
	for (size_t i = 0; i < FLOATS_PER_REGISTER; i++)
	{
		pack[i] = value;
	}
	return pack;
}

consteval SimdPack CreateSimdPack(std::array<float, FLOATS_PER_REGISTER> values)
{
	SimdPack pack;
	for (size_t i = 0; i < FLOATS_PER_REGISTER; i++)
	{
		pack[i] = values[i];
	}
	return pack;
}

#ifdef __AVX512F__
forceinline SimdVector	SimdLoad(const float* __restrict address) { return _mm512_load_ps(address); }
forceinline SimdVector	SimdSetZero() { return _mm512_setzero_ps(); }
forceinline SimdVector	SimdAdd(const SimdVector& a, const SimdVector& b) { return _mm512_add_ps(a, b); }
forceinline SimdVector	SimdSub(const SimdVector& a, const SimdVector& b) { return _mm512_sub_ps(a, b); }	
forceinline SimdVector	SimdMax(const SimdVector& a, const SimdVector& b) { return _mm512_max_ps(a, b); }
forceinline SimdVector	SimdTanh(const SimdVector& input) { return _mm512_tanh_ps(input); }
forceinline SimdVector	SimdFusedMultiplyAdd(const SimdVector& a, const SimdVector& b, const SimdVector& c) { return _mm512_fmadd_ps(a, b, c); }
forceinline void		SimdStore(float* __restrict address, const SimdVector& value) { return _mm512_store_ps(address, value); }
forceinline SimdVector	SimdMultiply(const SimdVector& a, const SimdVector& b) { return _mm512_mul_ps(a, b); }
forceinline SimdVector	SimdPairwiseAvg(const SimdVector& a, const SimdVector& b)
{
	const __m512i even = _mm512_setr_epi32(0, 2, 4, 6, 8, 10, 12, 14, 16, 18, 20, 22, 24, 26, 28, 30);
	const __m512i odd = _mm512_setr_epi32(1, 3, 5, 7, 9, 11, 13, 15, 17, 19, 21, 23, 25, 27, 29, 31);
	__m512 sum = _mm512_add_ps(_mm512_permutex2var_ps(a, even, b),
		_mm512_permutex2var_ps(a, odd, b));
	return _mm512_mul_ps(sum, _mm512_set1_ps(0.5f));
}
#elifdef __AVX2__
forceinline SimdVector	SimdLoad(const float* __restrict address) { return _mm256_load_ps(address); }
forceinline SimdVector	SimdSetZero() { return _mm256_setzero_ps(); }
forceinline SimdVector	SimdAdd(const SimdVector& a, const SimdVector& b) { return _mm256_add_ps(a, b); }
forceinline SimdVector	SimdSub(const SimdVector& a, const SimdVector& b) { return _mm256_sub_ps(a, b); }
forceinline SimdVector	SimdMax(const SimdVector& a, const SimdVector& b) { return _mm256_max_ps(a, b); }
forceinline SimdVector	SimdTanh(const SimdVector& input) { return _mm256_tanh_ps(input); }
forceinline SimdVector	SimdFusedMultiplyAdd(const SimdVector& a, const SimdVector& b, const SimdVector& c) { return _mm256_fmadd_ps(a, b, c); }
forceinline void		SimdStore(float* __restrict address, const SimdVector& value) { return _mm256_store_ps(address, value); }
forceinline SimdVector	SimdMultiply(const SimdVector& a, const SimdVector& b) { return _mm256_mul_ps(a, b); }
forceinline SimdVector	SimdPairwiseAvg(const SimdVector& a, const SimdVector& b)
{
	__m256 h = _mm256_mul_ps(_mm256_hadd_ps(a, b), _mm256_set1_ps(0.5f));  // [a01 a23 b01 b23 | a45 a67 b45 b67]
	return _mm256_castpd_ps(_mm256_permute4x64_pd(_mm256_castps_pd(h), _MM_SHUFFLE(3, 1, 2, 0)));
}
#else
forceinline SimdVector	SimdLoad(const float* __restrict address) { return _mm_load_ps(address); }
forceinline SimdVector	SimdSetZero() { return _mm_setzero_ps(); }
forceinline SimdVector	SimdAdd(const SimdVector& a, const SimdVector& b) { return _mm_add_ps(a, b); }
forceinline SimdVector	SimdSub(const SimdVector& a, const SimdVector& b) { return _mm_sub_ps(a, b); }
forceinline SimdVector	SimdMax(const SimdVector& a, const SimdVector& b) { return _mm_max_ps(a, b); }
forceinline SimdVector	SimdTanh(const SimdVector& input) { return _mm_tanh_ps(input); }
forceinline SimdVector	SimdFusedMultiplyAdd(const SimdVector& a, const SimdVector& b, const SimdVector& c) { return _mm_add_ps(_mm_mul_ps(a, b), c); }
forceinline void		SimdStore(float* __restrict address, const SimdVector& value) { return _mm_store_ps(address, value); }
forceinline SimdVector	SimdMultiply(const SimdVector& a, const SimdVector& b) { return _mm_mul_ps(a, b); }
forceinline SimdVector	SimdPairwiseAvg(const SimdVector& a, const SimdVector& b)
{
	return _mm_mul_ps(_mm_hadd_ps(a, b), _mm_set1_ps(0.5f));
}
#endif 
