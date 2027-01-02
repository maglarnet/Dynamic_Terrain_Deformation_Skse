// SPDX-License-Identifier: GPL-3.0-only
// Copyright (c) 2026 NearMidnightNow (NMN).

// Adapted from qtuna / Iwillbewarlock, commit 426747c (GPL-3.0-only).
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace BoxFilter
{
	namespace detail
	{

		template <uint32_t N, int R>
		void Fixed(const uint8_t* a_src, uint8_t* a_dst, uint32_t* a_rowSums)
		{
			static_assert(R == 1 || R == 2);
			static_assert(N > 2 * R);
			constexpr uint32_t mask = N - 1;
			constexpr uint32_t area = (2 * R + 1) * (2 * R + 1);

			for (uint32_t y = 0; y < N; ++y) {
				const uint8_t* src = a_src + static_cast<size_t>(y) * N;
				uint32_t*      dst = a_rowSums + static_cast<size_t>(y) * N;

				const auto wrapped = [&](uint32_t a_x) {
					uint32_t sum = 0;
					for (int k = -R; k <= R; ++k) {
						sum += src[(a_x + static_cast<uint32_t>(k)) & mask];
					}
					dst[a_x] = sum;
				};

				for (uint32_t x = 0; x < R; ++x) {
					wrapped(x);
				}
				for (uint32_t x = R; x < N - R; ++x) {
					uint32_t sum = static_cast<uint32_t>(src[x - 1]) + src[x] + src[x + 1];
					if constexpr (R == 2) {
						sum += static_cast<uint32_t>(src[x - 2]) + src[x + 2];
					}
					dst[x] = sum;
				}
				for (uint32_t x = N - R; x < N; ++x) {
					wrapped(x);
				}
			}

			for (uint32_t y = 0; y < N; ++y) {
				const auto row = [&](int a_offset) {
					return a_rowSums + static_cast<size_t>((y + static_cast<uint32_t>(a_offset)) & mask) * N;
				};
				const uint32_t* above = row(-1);
				const uint32_t* centre = row(0);
				const uint32_t* below = row(1);
				const uint32_t* above2 = row(-R);
				const uint32_t* below2 = row(R);

				uint8_t* dst = a_dst + static_cast<size_t>(y) * N;
				for (uint32_t x = 0; x < N; ++x) {
					uint32_t sum = above[x] + centre[x] + below[x];
					if constexpr (R == 2) {
						sum += above2[x] + below2[x];
					}
					dst[x] = static_cast<uint8_t>(sum / area);
				}
			}
		}

		template <uint32_t N>
		void Sliding(const uint8_t* a_src, uint8_t* a_dst, uint32_t* a_rowSums, int a_radius)
		{
			constexpr int      n = static_cast<int>(N);
			constexpr uint32_t kMask = N - 1;
			const int          r = a_radius;

			const int      width = 2 * r + 1;
			const uint32_t area = static_cast<uint32_t>(width) * static_cast<uint32_t>(width);

			for (int y = 0; y < n; ++y) {
				const uint8_t* src = &a_src[static_cast<size_t>(y) * n];
				uint32_t*      dst = &a_rowSums[static_cast<size_t>(y) * n];

				uint32_t sum = 0;
				for (int k = -r; k <= r; ++k) {
					sum += src[static_cast<uint32_t>(k) & kMask];
				}
				for (int x = 0; x < n; ++x) {
					dst[x] = sum;
					sum -= src[static_cast<uint32_t>(x - r) & kMask];
					sum += src[static_cast<uint32_t>(x + r + 1) & kMask];
				}
			}

			for (int x = 0; x < n; ++x) {
				uint32_t sum = 0;
				for (int k = -r; k <= r; ++k) {
					sum += a_rowSums[(static_cast<size_t>(static_cast<uint32_t>(k) & kMask) * n) +
						static_cast<size_t>(x)];
				}
				for (int y = 0; y < n; ++y) {
					a_dst[(static_cast<size_t>(y) * n) + static_cast<size_t>(x)] =
						static_cast<uint8_t>(sum / area);
					sum -= a_rowSums[(static_cast<size_t>(static_cast<uint32_t>(y - r) & kMask) * n) +
						static_cast<size_t>(x)];
					sum += a_rowSums[(static_cast<size_t>(static_cast<uint32_t>(y + r + 1) & kMask) * n) +
						static_cast<size_t>(x)];
				}
			}
		}
	}

	template <uint32_t N>
	void Apply(const uint8_t* a_src, uint8_t* a_dst, uint32_t* a_rowSums, int a_radius)
	{
		static_assert((N & (N - 1)) == 0, "N must be a power of two for the toroidal index to be a bitmask");

		switch (a_radius) {
		case 1:
			detail::Fixed<N, 1>(a_src, a_dst, a_rowSums);
			break;
		case 2:
			detail::Fixed<N, 2>(a_src, a_dst, a_rowSums);
			break;
		default:
			detail::Sliding<N>(a_src, a_dst, a_rowSums, a_radius);
			break;
		}
	}

	// Apply, over the texels a_known marks with a 1 alone: the mean of those in reach, 0 where there are none.
	// Two running sums in one: how many are known above bit 32, what they add up to below.
	template <uint32_t N>
	void ApplyKnown(const uint8_t* a_src, const uint8_t* a_known, uint8_t* a_dst, std::vector<uint64_t>& a_rowSums, int a_radius)
	{
		static_assert((N & (N - 1)) == 0, "N must be a power of two for the toroidal index to be a bitmask");
		constexpr uint32_t mask = N - 1;
		const auto         wrapped = [](int a_at) { return static_cast<uint32_t>(a_at) & mask; };
		const auto         texel = [&](size_t a_i) { return a_known[a_i] ? (uint64_t{ 1 } << 32) + a_src[a_i] : uint64_t{ 0 }; };

		a_rowSums.resize(static_cast<size_t>(N) * N);
		for (uint32_t y = 0; y < N; ++y) {
			const size_t row = static_cast<size_t>(y) * N;
			uint64_t     sum = 0;
			for (int k = -a_radius; k <= a_radius; ++k) { sum += texel(row + wrapped(k)); }
			for (int x = 0; x < static_cast<int>(N); ++x) {
				a_rowSums[row + x] = sum;
				sum += texel(row + wrapped(x + a_radius + 1)) - texel(row + wrapped(x - a_radius));
			}
		}
		std::array<uint64_t, N> sums{};
		const auto              rowOf = [&](int a_y) { return a_rowSums.data() + static_cast<size_t>(wrapped(a_y)) * N; };
		for (int k = -a_radius; k <= a_radius; ++k) {
			const auto* row = rowOf(k);
			for (uint32_t x = 0; x < N; ++x) { sums[x] += row[x]; }
		}
		for (int y = 0; y < static_cast<int>(N); ++y) {
			const auto *leaving = rowOf(y - a_radius), *entering = rowOf(y + a_radius + 1);
			for (uint32_t x = 0; x < N; ++x) {
				const auto known = static_cast<uint32_t>(sums[x] >> 32);
				a_dst[static_cast<size_t>(y) * N + x] = known ? static_cast<uint8_t>(static_cast<uint32_t>(sums[x]) / known) : uint8_t{ 0 };
				sums[x] += entering[x] - leaving[x];
			}
		}
	}
}
