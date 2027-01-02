// SPDX-License-Identifier: GPL-3.0-only
// Copyright (c) 2026 NearMidnightNow (NMN).

#pragma once

#include "BoxFilter.h"
#include "CoverageWorkQueue.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <utility>
#include <vector>

namespace CoverageFill
{
	inline constexpr float    kNearReach = 4096.0f;
	inline constexpr double   kNearRetry = 0.05;
	inline constexpr double   kFarRetry = 0.5;
	inline constexpr double   kBurstMs = 12.0;
	inline constexpr uint32_t kFirstFillRush = 4;
	inline constexpr uint32_t kLooksPerClock = 64;
	// Of this many looks at ground that was not loaded, one is for far ground, however much near ground is due.
	inline constexpr uint32_t kFarTurn = 4;
	// And of this many looks while ground never looked at is left, one is for ground that was not loaded.
	inline constexpr uint32_t kRetryTurn = 8;

	enum class Ground
	{
		kNotLoaded,
		kBare,
		kSnow
	};

	struct Counts
	{
		uint32_t looked{}, misses{}, filled{};
		bool     first{};
	};

	// Seconds until ground that was not loaded is looked at again.
	inline double RetryAfter(float a_distance)
	{
		return a_distance < kNearReach ? kNearRetry : kFarRetry;
	}

	// Which ground round the player is snow, N cells across, one byte a cell.
	template <uint32_t N>
	class Window
	{
	public:
		static constexpr uint32_t kTotal = N * N;
		static constexpr int32_t  kNowhere = -0x40000000;
		// Cells gone at once that no walk covers in a frame.
		static constexpr int32_t kLeap = N / 8;

		explicit Window(float a_cellSize) :
			_cellSize(a_cellSize), _coverage(kTotal), _filledX(kTotal, kNowhere), _filledY(kTotal, kNowhere),
			_valueX(kTotal, kNowhere), _valueY(kTotal, kNowhere), _due(kTotal, kNever), _known(kTotal)
		{
		}

		// Every cell is looked at again, from the middle outwards; what was known of it stands until then.
		void Recheck()
		{
			std::fill(_filledX.begin(), _filledX.end(), kNowhere);
			std::fill(_filledY.begin(), _filledY.end(), kNowhere);
			_fresh.Reset();
			_near.clear();
			_far.clear();
			std::fill(_due.begin(), _due.end(), kNever);
			_waiting = 0;
			_burst = kBurstMs;
		}

		// Recheck with the next Move, from any thread: a game was loaded.
		void RecheckSoon() { _again.store(true); }

		void Forget()
		{
			Recheck();
			_dirty = true;
			std::fill(_coverage.begin(), _coverage.end(), uint8_t{ 0 });
			std::fill(_valueX.begin(), _valueX.end(), kNowhere);
			std::fill(_valueY.begin(), _valueY.end(), kNowhere);
		}

		void Move(int32_t a_x, int32_t a_y)
		{
			const bool leapt = std::max(std::abs(int64_t{ a_x } - _centreX), std::abs(int64_t{ a_y } - _centreY)) >= kLeap;
			if (_again.exchange(false) || leapt) { Recheck(); }
			_centreX = a_x;
			_centreY = a_y;
			// Ground that enters takes the place of other ground, whether or not it can be looked at yet.
			_dirty |= _fresh.Move(a_x, a_y, [this](uint32_t a_index) { Unwait(a_index); });
		}

		uint32_t Pending() const { return _fresh.Count() + _waiting; }

		// Whether the window holds anything else than when it was last Shown.
		bool Dirty() const { return _dirty; }
		void Shown() { _dirty = false; }

		// A window starts with one burst, held to its time and not to a number of cells. Past that a frame looks at
		// a_budget cells, and at more on the first look at a whole window while its time is within the burst's.
		// a_look answers for a cell, a_spentMs how long this call has taken.
		template <class Look, class Spent>
		Counts Fill(uint32_t a_budget, double a_now, Look&& a_look, Spent&& a_spentMs)
		{
			Counts         out;
			out.first = _fresh.Rushing();
			const bool     bursting = _burst > 0.0;
			const uint32_t pace = out.first ? a_budget * kFirstFillRush : a_budget;
			const auto     over = [&] {
				if (!bursting && out.looked < a_budget) { return false; }
				if (!bursting && out.looked >= pace) { return true; }
				return out.looked % kLooksPerClock == 0 && a_spentMs() >= (bursting ? _burst : kBurstMs);
			};
			for (uint32_t index = 0; !over() && Next(a_now, index);) {
				const int32_t x = CellX(index), y = CellY(index);
				if (_filledX[index] == x && _filledY[index] == y) { continue; }
				++out.looked;
				const auto ground = a_look(index, x, y);
				if (ground == Ground::kNotLoaded) {
					++out.misses;
					Wait(index, a_now, std::hypot(static_cast<float>(x - _centreX), static_cast<float>(y - _centreY)) * _cellSize);
					continue;
				}
				_coverage[index] = ground == Ground::kSnow ? 255 : 0;
				_filledX[index] = _valueX[index] = x;
				_filledY[index] = _valueY[index] = y;
				++out.filled;
			}
			if (bursting) { _burst = Pending() ? std::max(_burst - a_spentMs(), 0.0) : 0.0; }
			_dirty |= out.filled != 0;
			return out;
		}

		// The seam, over the cells whose ground is known: one not looked at yet is no bare ground.
		void Smooth(uint8_t* a_out, uint32_t* a_rowSums, int a_radius)
		{
			std::array<int32_t, N> columns;
			for (uint32_t x = 0; x < N; ++x) { columns[x] = Inside(x, _centreX); }
			uint32_t known = 0;
			for (uint32_t y = 0, i = 0; y < N; ++y) {
				const int32_t row = Inside(y, _centreY);
				for (uint32_t x = 0; x < N; ++x, ++i) { known += _known[i] = _valueX[i] == columns[x] && _valueY[i] == row; }
			}
			if (known < kTotal) {
				BoxFilter::ApplyKnown<N>(_coverage.data(), _known.data(), a_out, _knownSums, a_radius);
			} else if (a_radius > 0) {
				BoxFilter::Apply<N>(_coverage.data(), a_out, a_rowSums, a_radius);
			} else {
				std::copy(_coverage.begin(), _coverage.end(), a_out);
			}
		}

		// Cells from the middle out to which every one has been looked at.
		int32_t KnownReach() const
		{
			for (int32_t reach = 0; reach < static_cast<int32_t>(N / 2); ++reach) {
				for (int32_t at = -reach; at <= reach; ++at) {
					for (const auto& [x, y] : { std::pair{ at, -reach }, { at, reach }, { -reach, at }, { reach, at } }) {
						if (!Filled(_centreX + x, _centreY + y)) { return reach - 1; }
					}
				}
			}
			return static_cast<int32_t>(N / 2) - 1;
		}

		bool Filled(int32_t a_x, int32_t a_y) const
		{
			const auto index = CoverageWorkQueue::Grid<N>::Index(a_x, a_y);
			return _filledX[index] == a_x && _filledY[index] == a_y;
		}

		const uint8_t* Coverage() const { return _coverage.data(); }
		const int32_t* FilledX() const { return _filledX.data(); }
		const int32_t* FilledY() const { return _filledY.data(); }

	private:
		static constexpr double kNever = -1.0;

		struct Waiting
		{
			uint32_t index{};
			double   at{};
		};

		int32_t Inside(uint32_t a_at, int32_t a_centre) const
		{
			const int32_t base = a_centre - static_cast<int32_t>(N / 2);
			return base + static_cast<int32_t>((a_at - static_cast<uint32_t>(base)) & (N - 1));
		}
		int32_t CellX(uint32_t a_index) const { return Inside(a_index & (N - 1), _centreX); }
		int32_t CellY(uint32_t a_index) const { return Inside(a_index / N, _centreY); }

		void Wait(uint32_t a_index, double a_now, float a_distance)
		{
			const double after = RetryAfter(a_distance);
			_due[a_index] = a_now + after;
			++_waiting;
			(after == kNearRetry ? _near : _far).push_back({ a_index, _due[a_index] });
		}

		void Unwait(uint32_t a_index)
		{
			if (_due[a_index] != kNever) {
				_due[a_index] = kNever;
				--_waiting;
			}
		}

		// Ground never looked at first, but for the turns of ground that was not loaded: on a walk new ground can
		// take the whole budget of every frame.
		bool Next(double a_now, uint32_t& a_index)
		{
			const bool fresh = _fresh.Count() != 0;
			if ((!fresh || ++_freshTurn % kRetryTurn == 0) && NextDue(a_now, a_index)) { return true; }
			if (!fresh) { return false; }
			a_index = _fresh.Pop();
			return true;
		}

		// Ground that was not loaded and is due again, near before far but for far ground's turns.
		// Each list is in the order its cells fall due, so those still waiting cost nothing.
		bool NextDue(double a_now, uint32_t& a_index)
		{
			const bool farFirst = ++_turn % kFarTurn == 0;
			for (auto* list : { farFirst ? &_far : &_near, farFirst ? &_near : &_far }) {
				while (!list->empty() && list->front().at <= a_now) {
					const auto waiting = list->front();
					list->pop_front();
					if (_due[waiting.index] != waiting.at) { continue; }
					Unwait(waiting.index);
					a_index = waiting.index;
					return true;
				}
			}
			return false;
		}

		float                      _cellSize;
		int32_t                    _centreX{}, _centreY{};
		std::vector<uint8_t>       _coverage;
		std::vector<int32_t>       _filledX, _filledY, _valueX, _valueY;
		CoverageWorkQueue::Grid<N> _fresh;
		std::deque<Waiting>        _near, _far;
		std::vector<double>        _due;
		uint32_t                   _waiting{};
		uint32_t                   _turn{}, _freshTurn{};
		double                     _burst{ kBurstMs };
		bool                       _dirty{};
		std::atomic<bool>          _again{};
		std::vector<uint8_t>       _known;
		std::vector<uint64_t>      _knownSums;
	};
}
