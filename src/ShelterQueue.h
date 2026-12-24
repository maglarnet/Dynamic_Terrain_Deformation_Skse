// SPDX-License-Identifier: GPL-3.0-only
// Copyright (c) 2026 NearMidnightNow (NMN).
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <limits>
#include <memory>

namespace ShelterQueue
{
	enum class Result
	{
		kDone,
		kNoLand,
		kWait
	};

	class Allowance
	{
	public:
		uint32_t Take(double a_seconds, uint32_t a_perStep)
		{
			const double steps = std::isfinite(a_seconds) ? std::clamp(a_seconds * 60.0, 0.0, 3.0) : 0.0;
			_credit += steps * a_perStep;
			const auto whole = static_cast<uint32_t>(_credit + 1e-6);
			_credit = std::max(_credit - whole, 0.0);
			return whole;
		}

	private:
		double _credit{};
	};

	template <uint32_t N>
	class Window
	{
	public:
		static_assert(N > 1 && (N & (N - 1)) == 0);
		static constexpr uint32_t kTotal = N * N;

		static uint32_t Index(int32_t a_x, int32_t a_y)
		{
			return (static_cast<uint32_t>(a_y) & (N - 1)) * N + (static_cast<uint32_t>(a_x) & (N - 1));
		}

		static uint32_t CellsWithin(float a_cells)
		{
			const auto& order = Order();
			return static_cast<uint32_t>(std::partition_point(order.begin(), order.end(),
				[&](const Offset& a_at) { return Length(a_at) <= a_cells; }) - order.begin());
		}

		void Forget()
		{
			_x.fill(kNowhere);
			_y.fill(kNowhere);
			_known.fill(false);
			_next = 0;
			_waiting = _placed = false;
		}

		void Recheck()
		{
			_known.fill(false);
			_next = 0;
			_waiting = false;
		}

		template <class Entering>
		bool Move(int32_t a_x, int32_t a_y, Entering&& a_entering)
		{
			if (_placed && a_x == _centreX && a_y == _centreY) { return false; }
			_centreX = a_x;
			_centreY = a_y;
			_placed = true;
			_next = 0;
			for (uint32_t rank = 0; rank < kTotal; ++rank) {
				const auto cell = At(rank);
				const auto i = Index(cell.x, cell.y);
				if (_x[i] == cell.x && _y[i] == cell.y) { continue; }
				_x[i] = cell.x;
				_y[i] = cell.y;
				_known[i] = false;
				a_entering(i, rank);
			}
			return true;
		}

		template <class Probe>
		uint32_t Run(uint32_t a_limit, uint32_t a_nearLimit, uint32_t a_near, Probe&& a_probe)
		{
			uint32_t asked = 0;
			for (; _next < kTotal; ++_next) {
				const auto cell = At(_next);
				const auto i = Index(cell.x, cell.y);
				if (_known[i]) { continue; }
				if (asked >= (_next < a_near ? a_nearLimit : a_limit)) { break; }
				const auto result = a_probe(i, cell.x, cell.y, false);
				asked += result != Result::kWait ? 1u : 0u;
				_known[i] = result == Result::kDone;
				_waiting |= result != Result::kDone;
			}
			return asked;
		}

		void Retry()
		{
			if (_next == kTotal && _waiting) {
				_next = 0;
				_waiting = false;
			}
		}

		template <class Probe>
		void Refresh(uint32_t a_cells, uint32_t a_near, Probe&& a_probe)
		{
			a_near = std::min(a_near, kTotal - 1);
			for (uint32_t n = 0; n < a_cells; ++n) {
				const bool close = a_near && (_next < kTotal || ++_turn % 4 == 0);
				const uint32_t rank = close ? _nearCursor % a_near : a_near + _farCursor % (kTotal - a_near);
				if (close) {
					_nearCursor = (_nearCursor + 1) % a_near;
				} else {
					_farCursor = (_farCursor + 1) % (kTotal - a_near);
				}
				const auto cell = At(rank);
				const auto i = Index(cell.x, cell.y);
				if (_known[i]) { a_probe(i, cell.x, cell.y, true); }
			}
		}

		template <class Probe>
		void Update(uint32_t a_cells, uint32_t a_rush, uint32_t a_near, uint32_t a_nearRefresh, uint32_t& a_owed, Probe&& a_probe)
		{
			const uint32_t kept = std::min(a_cells / 8, a_owed);
			const uint32_t asked = Run(a_cells - kept, a_cells * a_rush - kept, a_near, a_probe);
			const uint32_t again = std::min(std::max(a_cells - std::min(asked, a_cells), kept), a_owed);
			Refresh(again, a_nearRefresh, a_probe);
			a_owed -= again;
		}

		bool Reached(uint32_t a_rank) const { return _next >= std::min(a_rank, kTotal); }

		float NearestQueued() const
		{
			return _next < kTotal ? Length(Order()[_next]) : std::numeric_limits<float>::infinity();
		}

	private:
		struct Offset { int16_t x, y; };
		struct Cell { int32_t x, y; };
		static constexpr int32_t kNowhere = std::numeric_limits<int32_t>::min();

		static float Length(const Offset& a_at)
		{
			return static_cast<float>(std::max(std::abs(a_at.x), std::abs(a_at.y)));
		}

		static const std::array<Offset, kTotal>& Order()
		{
			static const auto order = [] {
				auto out = std::make_unique<std::array<Offset, kTotal>>();
				constexpr int half = static_cast<int>(N / 2);
				for (int y = 0; y < static_cast<int>(N); ++y) {
					for (int x = 0; x < static_cast<int>(N); ++x) {
						(*out)[y * N + x] = { static_cast<int16_t>(x - half), static_cast<int16_t>(y - half) };
					}
				}
				std::stable_sort(out->begin(), out->end(), [](const Offset& a_a, const Offset& a_b) {
					const float a = Length(a_a), b = Length(a_b);
					return a != b ? a < b : a_a.x * a_a.x + a_a.y * a_a.y < a_b.x * a_b.x + a_b.y * a_b.y;
				});
				return out;
			}();
			return *order;
		}

		Cell At(uint32_t a_rank) const
		{
			const auto& at = Order()[a_rank];
			return { _centreX + at.x, _centreY + at.y };
		}

		std::array<int32_t, kTotal> _x = Filled(), _y = Filled();
		std::array<bool, kTotal>    _known{};
		int32_t  _centreX{}, _centreY{};
		uint32_t _next{};
		uint32_t _nearCursor{}, _farCursor{}, _turn{};
		bool     _waiting{}, _placed{};

		static std::array<int32_t, kTotal> Filled()
		{
			std::array<int32_t, kTotal> out;
			out.fill(kNowhere);
			return out;
		}
	};
}
