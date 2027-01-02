// SPDX-License-Identifier: GPL-3.0-only
// Copyright (c) 2026 NearMidnightNow (NMN).

// Adapted from qtuna / Iwillbewarlock, commit 426747c (GPL-3.0-only).
#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>

namespace BoxFilter
{
	// Texels that changed, as one run a row. A run that would wrap is the whole row.
	template <uint32_t N>
	class Spans
	{
	public:
		Spans() { Clear(); }

		void Clear()
		{
			_first.fill(N);
			_last.fill(0);
			_any = false;
		}
		void MarkAll()
		{
			_first.fill(0);
			_last.fill(N - 1);
			_any = true;
		}
		void Mark(uint32_t a_index) { Mark(a_index / N, a_index % N, a_index % N); }
		void Mark(uint32_t a_row, uint32_t a_first, uint32_t a_last)
		{
			_first[a_row] = std::min(_first[a_row], a_first);
			_last[a_row] = std::max(_last[a_row], a_last);
			_any = true;
		}
		void Add(const Spans& a_other)
		{
			a_other.Each([&](uint32_t a_row, uint32_t a_first, uint32_t a_last) { Mark(a_row, a_first, a_last); });
		}

		bool Any() const { return _any; }

		template <class Run>
		void Each(Run&& a_run) const
		{
			if (!_any) { return; }
			for (uint32_t row = 0; row < N; ++row) {
				if (_first[row] <= _last[row]) { a_run(row, _first[row], _last[row]); }
			}
		}

		Spans Grown(uint32_t a_by) const
		{
			Spans out;
			Each([&](uint32_t a_row, uint32_t a_first, uint32_t a_last) {
				const bool wraps = a_first < a_by || a_last + a_by >= N;
				for (uint32_t row = a_row + N - a_by; row <= a_row + N + a_by; ++row) {
					out.Mark(row & (N - 1), wraps ? 0 : a_first - a_by, wraps ? N - 1 : a_last + a_by);
				}
			});
			return out;
		}

	private:
		std::array<uint32_t, N> _first, _last;
		bool                    _any{};
	};

	namespace detail
	{

		template <uint32_t N, int R>
		void RowSums(const uint8_t* a_row, uint32_t* a_sums, uint32_t a_first, uint32_t a_last)
		{
			static_assert(R == 1 || R == 2);
			static_assert(N > 2 * R);
			constexpr uint32_t mask = N - 1;

			const auto wrapped = [&](uint32_t a_x) {
				uint32_t sum = 0;
				for (int k = -R; k <= R; ++k) {
					sum += a_row[(a_x + static_cast<uint32_t>(k)) & mask];
				}
				a_sums[a_x] = sum;
			};

			const uint32_t end = a_last + 1;
			for (uint32_t x = a_first; x < std::min<uint32_t>(end, R); ++x) {
				wrapped(x);
			}
			for (uint32_t x = std::max<uint32_t>(a_first, R); x < std::min(end, N - R); ++x) {
				uint32_t sum = static_cast<uint32_t>(a_row[x - 1]) + a_row[x] + a_row[x + 1];
				if constexpr (R == 2) {
					sum += static_cast<uint32_t>(a_row[x - 2]) + a_row[x + 2];
				}
				a_sums[x] = sum;
			}
			for (uint32_t x = std::max(a_first, N - R); x < end; ++x) {
				wrapped(x);
			}
		}

		template <uint32_t N, int R>
		void Means(const uint32_t* a_rowSums, uint8_t* a_dst, uint32_t a_y, uint32_t a_first, uint32_t a_last)
		{
			constexpr uint32_t mask = N - 1;
			constexpr uint32_t area = (2 * R + 1) * (2 * R + 1);
			const auto row = [&](int a_offset) {
				return a_rowSums + static_cast<size_t>((a_y + static_cast<uint32_t>(a_offset)) & mask) * N;
			};
			const uint32_t* above = row(-1);
			const uint32_t* centre = row(0);
			const uint32_t* below = row(1);
			const uint32_t* above2 = row(-R);
			const uint32_t* below2 = row(R);

			uint8_t* dst = a_dst + static_cast<size_t>(a_y) * N;
			for (uint32_t x = a_first; x <= a_last; ++x) {
				uint32_t sum = above[x] + centre[x] + below[x];
				if constexpr (R == 2) {
					sum += above2[x] + below2[x];
				}
				dst[x] = static_cast<uint8_t>(sum / area);
			}
		}

		template <uint32_t N, int R>
		void Fixed(const uint8_t* a_src, uint8_t* a_dst, uint32_t* a_rowSums)
		{
			for (uint32_t y = 0; y < N; ++y) {
				RowSums<N, R>(a_src + static_cast<size_t>(y) * N, a_rowSums + static_cast<size_t>(y) * N, 0, N - 1);
			}
			for (uint32_t y = 0; y < N; ++y) {
				Means<N, R>(a_rowSums, a_dst, y, 0, N - 1);
			}
		}

		template <uint32_t N, int R>
		Spans<N> FixedChanged(const uint8_t* a_src, uint8_t* a_dst, uint32_t* a_rowSums, const Spans<N>& a_changed)
		{
			a_changed.Each([&](uint32_t a_row, uint32_t a_first, uint32_t a_last) {
				const bool   wraps = a_first < R || a_last + R >= N;
				const size_t at = static_cast<size_t>(a_row) * N;
				RowSums<N, R>(a_src + at, a_rowSums + at, wraps ? 0 : a_first - R, wraps ? N - 1 : a_last + R);
			});
			const auto written = a_changed.Grown(R);
			written.Each([&](uint32_t a_row, uint32_t a_first, uint32_t a_last) { Means<N, R>(a_rowSums, a_dst, a_row, a_first, a_last); });
			return written;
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

	// The bytes Apply would give, written only where a_changed reaches; returns what was written.
	// a_dst and a_rowSums must be left from the last run over a_src with the same radius.
	// Radii past 2 are run in full.
	template <uint32_t N>
	Spans<N> ApplyChanged(const uint8_t* a_src, uint8_t* a_dst, uint32_t* a_rowSums, int a_radius, const Spans<N>& a_changed)
	{
		switch (a_radius) {
		case 0:
			a_changed.Each([&](uint32_t a_row, uint32_t a_first, uint32_t a_last) {
				const size_t at = static_cast<size_t>(a_row) * N;
				std::copy(a_src + at + a_first, a_src + at + a_last + 1, a_dst + at + a_first);
			});
			return a_changed;
		case 1:
			return detail::FixedChanged<N, 1>(a_src, a_dst, a_rowSums, a_changed);
		case 2:
			return detail::FixedChanged<N, 2>(a_src, a_dst, a_rowSums, a_changed);
		default:
			Spans<N> written;
			if (a_changed.Any()) {
				Apply<N>(a_src, a_dst, a_rowSums, a_radius);
				written.MarkAll();
			}
			return written;
		}
	}
}
