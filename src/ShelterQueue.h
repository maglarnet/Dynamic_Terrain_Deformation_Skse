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

	enum class Reading
	{
		kKnown,
		kProbe,
		kNoLand,
		kWait,
		kLater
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

		void Start(bool a_map, uint32_t a_reach)
		{
			_first = a_map ? State::kUnread : State::kUnprobed;
			_reach = std::min(a_reach, kTotal);
			Recheck();
		}

		void Forget()
		{
			_x.fill(kNowhere);
			_y.fill(kNowhere);
			_placed = false;
			Recheck();
		}

		void Recheck()
		{
			_state.fill(_first);
			_unread = _next = 0;
			_unreadWaiting = _waiting = false;
		}

		bool Reread(int32_t a_x, int32_t a_y)
		{
			const auto i = Index(a_x, a_y);
			if (_first != State::kUnread || _x[i] != a_x || _y[i] != a_y) { return false; }
			_state[i] = State::kUnread;
			_unread = std::min(_unread, RingStart(std::max(std::abs(a_x - _centreX), std::abs(a_y - _centreY))));
			return true;
		}

		template <class Entering>
		bool Move(int32_t a_x, int32_t a_y, Entering&& a_entering)
		{
			if (_placed && a_x == _centreX && a_y == _centreY) { return false; }
			const int64_t step = _placed ? std::max(std::abs(int64_t{ a_x } - _centreX), std::abs(int64_t{ a_y } - _centreY)) : int64_t{ N };
			const int32_t oldX = _centreX, oldY = _centreY;
			_centreX = a_x;
			_centreY = a_y;
			_placed = true;
			const bool all = step >= kHalf;
			const auto entered = [](int32_t a_at, int32_t a_old) { return a_at < a_old - kHalf || a_at >= a_old + kHalf; };
			for (int32_t y = a_y - kHalf; y < a_y + kHalf; ++y) {
				const bool row = all || entered(y, oldY);
				for (int32_t x = a_x - kHalf; x < a_x + kHalf; ++x) {
					if (!row && !entered(x, oldX)) {
						x = std::min(a_x, oldX) + kHalf - 1;
						continue;
					}
					const auto i = Index(x, y);
					if (_x[i] == x && _y[i] == y) { continue; }
					_x[i] = x;
					_y[i] = y;
					_state[i] = _first;
					a_entering(i, static_cast<float>(std::max(std::abs(x - a_x), std::abs(y - a_y))));
				}
			}
			_unread = all ? 0 : Nearer(_unread, static_cast<int32_t>(step));
			_next = all ? 0 : Nearer(_next, static_cast<int32_t>(step));
			return true;
		}

		template <class Read>
		uint32_t ReadCells(uint32_t a_limit, Read&& a_read)
		{
			uint32_t read = 0;
			for (; _unread < kTotal; ++_unread) {
				const auto cell = At(_unread);
				const auto i = Index(cell.x, cell.y);
				if (_state[i] != State::kUnread) { continue; }
				if (read >= a_limit) { break; }
				switch (a_read(i, cell.x, cell.y)) {
				case Reading::kKnown:
					_state[i] = State::kKnown;
					++read;
					break;
				case Reading::kProbe:
					_state[i] = State::kUnprobed;
					_next = std::min(_next, _unread);
					++read;
					break;
				case Reading::kNoLand:
					_unreadWaiting = true;
					++read;
					break;
				case Reading::kWait:
					_unreadWaiting = true;
					break;
				case Reading::kLater:
					break;
				}
			}
			return read;
		}

		template <class Probe>
		uint32_t Run(uint32_t a_limit, uint32_t a_nearLimit, uint32_t a_near, Probe&& a_probe)
		{
			uint32_t asked = 0;
			for (; _next < _reach; ++_next) {
				const auto cell = At(_next);
				const auto i = Index(cell.x, cell.y);
				if (_state[i] != State::kUnprobed) { continue; }
				if (asked >= (_next < a_near ? a_nearLimit : a_limit)) { break; }
				const auto result = a_probe(i, cell.x, cell.y, false);
				asked += result != Result::kWait ? 1u : 0u;
				if (result == Result::kDone) { _state[i] = State::kKnown; }
				_waiting |= result != Result::kDone;
			}
			return asked;
		}

		void Retry()
		{
			if (_unread == kTotal && _unreadWaiting) {
				_unread = 0;
				_unreadWaiting = false;
			}
			if (_next >= _reach && _waiting) {
				_next = 0;
				_waiting = false;
			}
		}

		template <class Probe>
		void Refresh(uint32_t a_cells, uint32_t a_near, Probe&& a_probe)
		{
			a_near = std::min(a_near, _reach - 1);
			for (uint32_t n = 0; n < a_cells; ++n) {
				const bool close = a_near && (_next < _reach || ++_turn % 4 == 0);
				const uint32_t rank = close ? _nearCursor % a_near : a_near + _farCursor % (_reach - a_near);
				if (close) {
					_nearCursor = (_nearCursor + 1) % a_near;
				} else {
					_farCursor = (_farCursor + 1) % (_reach - a_near);
				}
				const auto cell = At(rank);
				const auto i = Index(cell.x, cell.y);
				if (_state[i] == State::kKnown) { a_probe(i, cell.x, cell.y, true); }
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

		bool Reached(uint32_t a_rank) const
		{
			return _next >= std::min(a_rank, _reach) && (_first == State::kUnprobed || _unread >= std::min(a_rank, kTotal));
		}

		float NearestQueued() const
		{
			const uint32_t rank = std::min(_next < _reach ? _next : kTotal, _first == State::kUnread ? _unread : kTotal);
			return rank < kTotal ? Length(Order()[rank]) : std::numeric_limits<float>::infinity();
		}

	private:
		struct Offset { int16_t x, y; };
		struct Cell { int32_t x, y; };
		enum class State : uint8_t { kUnread, kUnprobed, kKnown };
		static constexpr int32_t kNowhere = std::numeric_limits<int32_t>::min();
		static constexpr int32_t kHalf = static_cast<int32_t>(N / 2);

		static float Length(const Offset& a_at)
		{
			return static_cast<float>(std::max(std::abs(a_at.x), std::abs(a_at.y)));
		}

		static uint32_t RingStart(int32_t a_length)
		{
			return a_length <= 0 ? 0u : static_cast<uint32_t>((2 * a_length - 1) * (2 * a_length - 1));
		}

		static uint32_t Nearer(uint32_t a_rank, int32_t a_step)
		{
			const int32_t length = a_rank < kTotal ? static_cast<int32_t>(Length(Order()[a_rank])) : kHalf;
			return std::min(a_rank, RingStart(std::min(length, kHalf) - a_step));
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
		std::array<State, kTotal>   _state = Unprobed();
		State    _first{ State::kUnprobed };
		int32_t  _centreX{}, _centreY{};
		uint32_t _reach{ kTotal };
		uint32_t _unread{}, _next{};
		uint32_t _nearCursor{}, _farCursor{}, _turn{};
		bool     _unreadWaiting{}, _waiting{}, _placed{};

		static std::array<State, kTotal> Unprobed()
		{
			std::array<State, kTotal> out;
			out.fill(State::kUnprobed);
			return out;
		}

		static std::array<int32_t, kTotal> Filled()
		{
			std::array<int32_t, kTotal> out;
			out.fill(kNowhere);
			return out;
		}
	};
}
