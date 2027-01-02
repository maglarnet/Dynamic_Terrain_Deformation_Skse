// SPDX-License-Identifier: GPL-3.0-only
// Copyright (c) 2026 NearMidnightNow (NMN).

#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <compare>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <map>
#include <vector>

namespace SceneTops
{
	inline constexpr uint32_t kSize = 512;
	inline constexpr float    kCell = 4096.0f;
	inline constexpr float    kTexel = kCell / static_cast<float>(kSize);
	inline constexpr uint32_t kPoints = 64;
	inline constexpr uint32_t kTexelsPerPoint = kSize / kPoints;
	inline constexpr float    kEmpty = -1e30f;
	inline constexpr float kSame = 0.5f;

	struct Cell
	{
		int32_t x{}, y{};
		auto    operator<=>(const Cell&) const = default;
	};

	inline Cell CellOf(int32_t a_pointX, int32_t a_pointY)
	{
		static_assert(kPoints == 64);
		return { a_pointX >> 6, a_pointY >> 6 };
	}
	inline uint32_t PointIndex(int32_t a_pointX, int32_t a_pointY)
	{
		return (static_cast<uint32_t>(a_pointY) & (kPoints - 1)) * kPoints + (static_cast<uint32_t>(a_pointX) & (kPoints - 1));
	}

	struct VertexLayout
	{
		uint32_t stride{};
		bool     halves{}, valid{};
	};
	inline VertexLayout DecodeVertexDesc(uint64_t a_desc)
	{
		enum : uint32_t { kVertex = 1, kUV = 2, kUV2 = 4, kNormal = 8, kTangent = 16, kColors = 32, kSkinned = 64, kLand = 128, kEye = 256, kInstance = 512, kFull = 1024 };
		const auto   flags = static_cast<uint32_t>((a_desc >> 44) & 0xFFF);
		VertexLayout out;
		out.stride = static_cast<uint32_t>(a_desc & 0xF) * 4;
		if (!(flags & kVertex) || (flags & (kSkinned | kInstance))) { return out; }
		uint32_t position = out.stride;
		for (uint32_t attribute = 1; attribute < 9; ++attribute) {
			if (flags & (1u << attribute)) { position = std::min(position, static_cast<uint32_t>((a_desc >> (4 * attribute + 4)) & 0xF) * 4); }
		}
		if (position != 8 && position != 16) { return out; }
		if ((flags & kFull) && position != 16) { return out; }
		out.halves = position == 8;
		uint32_t size = position;
		for (const uint32_t flag : { kUV, kUV2, kNormal, kColors, kLand, kEye }) { size += flags & flag ? 4 : 0; }
		size += (flags & kNormal) && (flags & kTangent) ? 4 : 0;
		out.valid = out.stride == size;
		return out;
	}

	struct Object
	{
		uint32_t form{};
		bool     road{};
	};

	struct Spot
	{
		float    top{ kEmpty };
		uint16_t object{};
		bool     operator==(const Spot&) const = default;
	};

	struct Tile
	{
		std::array<Spot, kPoints * kPoints>     points{};
		std::array<uint16_t, kPoints * kPoints> quarterOf{};
		std::vector<std::array<Spot, 4>>        quarters;
		std::vector<Object>                     objects;

		const Object* ObjectOf(const Spot& a_spot) const
		{
			return a_spot.object && a_spot.object <= objects.size() ? &objects[a_spot.object - 1] : nullptr;
		}
		bool Road(const Spot& a_spot) const
		{
			const auto* object = ObjectOf(a_spot);
			return object && object->road;
		}
	};

	struct Texels
	{
		const std::byte* heights{};
		size_t           heightPitch{};
		const std::byte* objects{};
		size_t           objectPitch{};

		Spot At(uint32_t a_x, uint32_t a_y) const
		{
			Spot out;
			std::memcpy(&out.object, objects + a_y * objectPitch + a_x * sizeof(uint16_t), sizeof(uint16_t));
			if (out.object) { std::memcpy(&out.top, heights + a_y * heightPitch + a_x * sizeof(float), sizeof(float)); }
			return out;
		}

		Spot Corner(uint32_t a_x, uint32_t a_y) const
		{
			const std::array<Spot, 4> at{ At(a_x - 1, a_y - 1), At(a_x, a_y - 1), At(a_x - 1, a_y), At(a_x, a_y) };
			Spot     best;
			uint32_t bestCount = 0;
			for (const auto& spot : at) {
				uint32_t count = 0;
				float    offset = 0.0f;
				for (const auto& other : at) {
					if (other.object != spot.object) { continue; }
					++count;
					offset += other.top - spot.top;
				}
				const float top = spot.object ? spot.top + offset / static_cast<float>(count) : kEmpty;
				if (count > bestCount || (count == bestCount && top > best.top)) {
					best = { top, spot.object };
					bestCount = count;
				}
			}
			return best;
		}
	};

	inline void Reduce(const Texels& a_texels, Tile& a_out)
	{
		constexpr uint32_t half = kTexelsPerPoint / 2, quarter = kTexelsPerPoint / 4;
		a_out.quarters.clear();
		for (uint32_t y = 0; y < kPoints; ++y) {
			for (uint32_t x = 0; x < kPoints; ++x) {
				const uint32_t i = y * kPoints + x, tx = x * kTexelsPerPoint, ty = y * kTexelsPerPoint;
				a_out.points[i] = a_texels.Corner(tx + half, ty + half);
				a_out.quarterOf[i] = 0;
				if (!a_out.Road(a_out.points[i])) { continue; }
				a_out.quarters.push_back({ a_texels.Corner(tx + quarter, ty + quarter), a_texels.Corner(tx + quarter, ty + 3 * quarter),
					a_texels.Corner(tx + 3 * quarter, ty + quarter), a_texels.Corner(tx + 3 * quarter, ty + 3 * quarter) });
				a_out.quarterOf[i] = static_cast<uint16_t>(a_out.quarters.size());
			}
		}
	}

	inline bool Changed(const Tile& a_before, const Tile& a_now, uint32_t a_i)
	{
		const auto differs = [&](const Spot& a_a, const Spot& a_b) {
			return (a_a.object != 0) != (a_b.object != 0) || std::abs(a_a.top - a_b.top) > kSame || a_before.Road(a_a) != a_now.Road(a_b);
		};
		if (differs(a_before.points[a_i], a_now.points[a_i])) { return true; }
		const auto before = a_before.quarterOf[a_i], now = a_now.quarterOf[a_i];
		if ((before != 0) != (now != 0)) { return true; }
		if (!now) { return false; }
		for (uint32_t q = 0; q < 4; ++q) {
			if (differs(a_before.quarters[before - 1][q], a_now.quarters[now - 1][q])) { return true; }
		}
		return false;
	}

	// The points a tile reads otherwise than the one before it. What a tile drawn while its cell was still
	// loading said was a guess, and so was whatever stood in before the first tile.
	template <class Out>
	void ListChanges(const Tile* a_before, bool a_beforeSettled, const Tile& a_now, Out&& a_out)
	{
		const bool guessed = !a_before || !a_beforeSettled;
		for (uint32_t i = 0; i < kPoints * kPoints; ++i) {
			if (!a_before || Changed(*a_before, a_now, i)) { a_out(i, guessed); }
		}
	}

	enum class Over
	{
		kOpen,
		kFloor,
		kRoad,
		kUnsure
	};
	struct Heights
	{
		float low{}, high{}, clearance{};
		bool  caps{ true }, roads{ true };
	};
	inline Over Judge(const Spot& a_spot, bool a_road, float a_land, const Heights& a_by)
	{
		if (!a_spot.object) { return Over::kOpen; }
		const float above = a_spot.top - a_land;
		if (above > (a_by.caps ? std::min(a_by.high, a_by.clearance) : a_by.clearance)) { return Over::kUnsure; }
		if (!a_by.caps) { return Over::kOpen; }
		if (a_road && a_by.roads && above >= 0.0f) { return Over::kRoad; }
		return above < a_by.low ? Over::kOpen : Over::kFloor;
	}

	class Schedule
	{
	public:
		static constexpr float                kWalkAgain = 0.25f;
		static constexpr uint32_t             kMostWalks = 12;
		static constexpr std::array<float, 3> kDrawAgain{ 2.0f, 8.0f, 20.0f };
		static constexpr float                kLater = 60.0f;
		static constexpr float                kAheadPull = 0.5f;

		void Clear() { _cells.clear(); }

		template <class Gone>
		void Sync(const std::vector<Cell>& a_loaded, float a_now, Gone&& a_gone)
		{
			for (auto it = _cells.begin(); it != _cells.end();) {
				if (std::find(a_loaded.begin(), a_loaded.end(), it->first) == a_loaded.end()) {
					a_gone(it->first);
					it = _cells.erase(it);
				} else {
					++it;
				}
			}
			for (const auto& cell : a_loaded) { _cells.try_emplace(cell, State{ a_now }); }
		}

		bool Pick(float a_now, float a_x, float a_y, Cell& a_out) const { return Pick(a_now, a_x, a_y, 0.0f, 0.0f, a_out); }

		// Cells without a tile first, then the player's own cell, then the nearest, where a cell
		// straight ahead counts as half as far as it is and one behind as half as far again.
		bool Pick(float a_now, float a_x, float a_y, float a_forwardX, float a_forwardY, Cell& a_out) const
		{
			const float length = std::hypot(a_forwardX, a_forwardY);
			const bool  aimed = std::isfinite(length) && length > 1e-3f;
			float best = std::numeric_limits<float>::infinity();
			bool  found = false, foundNew = false;
			for (const auto& [cell, state] : _cells) {
				const bool fresh = !state.draws && !state.early;
				if (state.due > a_now || (foundNew && !fresh)) { continue; }
				const float dx = (static_cast<float>(cell.x) + 0.5f) * kCell - a_x, dy = (static_cast<float>(cell.y) + 0.5f) * kCell - a_y;
				float       distance = std::hypot(dx, dy);
				if (aimed) {
					const bool own = std::floor(a_x / kCell) == static_cast<float>(cell.x) && std::floor(a_y / kCell) == static_cast<float>(cell.y);
					distance = own ? 0.0f : distance - kAheadPull * (dx * a_forwardX + dy * a_forwardY) / length;
				}
				if (!found || (fresh && !foundNew) || distance < best) {
					found = true;
					foundNew = fresh;
					best = distance;
					a_out = cell;
				}
			}
			return found;
		}

		// True when what the walk found is to be drawn. A cell still loading is drawn with what it
		// has, and again each time that has doubled; an empty one waits until it stays empty. Once
		// it settles it is always drawn: as many meshes as before need not be the same ones.
		bool Walked(Cell a_cell, uint32_t a_meshes, float a_now)
		{
			const auto it = _cells.find(a_cell);
			if (it == _cells.end()) { return false; }
			auto& state = it->second;
			state.settled = state.settled || (state.walks && a_meshes == state.meshes) || state.walks + 1 >= kMostWalks;
			state.meshes = a_meshes;
			++state.walks;
			if (!state.settled) {
				state.due = a_now + kWalkAgain;
				if (!a_meshes || a_meshes < 2 * state.early) { return false; }
				state.early = a_meshes;
				return true;
			}
			state.due = a_now + (state.draws < kDrawAgain.size() ? kDrawAgain[state.draws] : kLater);
			++state.draws;
			return true;
		}

		void Lost(Cell a_cell, float a_now)
		{
			if (const auto it = _cells.find(a_cell); it != _cells.end()) {
				it->second.due = a_now;
				it->second.early = 0;
			}
		}

		// True once a cell's meshes are all there: what is drawn of it from now on is no guess.
		bool Settled(Cell a_cell) const
		{
			const auto it = _cells.find(a_cell);
			return it != _cells.end() && it->second.settled;
		}

		bool   Holds(Cell a_cell) const { return _cells.contains(a_cell); }
		size_t Size() const { return _cells.size(); }

	private:
		struct State
		{
			float    due{};
			uint32_t walks{}, draws{}, meshes{}, early{};
			bool     settled{};
		};
		std::map<Cell, State> _cells;
	};
}
