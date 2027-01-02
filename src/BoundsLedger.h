// SPDX-License-Identifier: GPL-3.0-only
// Copyright (c) 2026 NearMidnightNow (NMN).

#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace BoundsLedger
{
	inline constexpr float kSlack = 8.0f;

	struct Radii
	{
		float model{}, world{};
		bool  operator==(const Radii&) const = default;
	};

	// How much further than its own shape the snow drawn from it can reach.
	inline float Pad(bool a_expand, bool a_raising, float a_raiseHeight)
	{
		return a_expand ? (a_raising ? std::max(a_raiseHeight, 0.0f) : 0.0f) + kSlack : 0.0f;
	}

	inline bool Same(float a_a, float a_b)
	{
		return std::abs(a_a - a_b) <= 0.01f + 1e-5f * std::abs(a_b);
	}

	// One shape's own radii, and the wider ones last written over them.
	class Entry
	{
	public:
		// The radii the engine gave the shape, whichever of the two it has worked out again since, at whatever scale.
		// A world radius is told by the model and scale it comes from first: by its size alone, one worked out from
		// the wider model at another scale can pass for the shape's own.
		Radii Own(const Radii& a_now, float a_scale) const
		{
			if (_pad <= 0.0f) { return a_now; }
			Radii      own = a_now;
			const bool ours = Same(a_now.model, _written.model);
			if (ours) { own.model = _own.model; }
			if (Same(a_now.world, a_now.model * a_scale)) {
				own.world = ours ? _own.model * a_scale : a_now.world;
				// At another scale, however near, the radius noted before is not the shape's own any more.
				if (a_scale == _scale && Same(own.world, _own.world)) { own.world = _own.world; }
			} else if (Same(a_now.world, _written.world)) {
				own.world = _own.world;
			} else if (ours && !Same(a_now.world, _own.world)) {
				// Worked out from the wider model all the same, so it carries the pad already.
				own.world = a_now.world - (_written.model - _own.model) * a_scale;
			}
			return own;
		}

		// What to write so that the shape reaches a_pad world units past its own radii, never past a pad.
		Radii Widen(const Radii& a_now, float a_scale, float a_pad)
		{
			const auto own = Own(a_now, a_scale);
			// A world radius not worked out again yet is still one of the scale before.
			if (own.world != _own.world) { _scale = a_scale; }
			_own = own;
			_pad = std::isfinite(a_scale) && a_scale > 0.0f ? std::max(a_pad, 0.0f) : 0.0f;
			_written = _pad > 0.0f ? Radii{ _own.model + _pad / a_scale, _own.world + _pad } : _own;
			return _written;
		}

	private:
		Radii _own{}, _written{};
		float _pad{};
		float _scale{};  // that _own.world was worked out at
	};

	enum class Kind
	{
		kLand,
		kMesh
	};

	// The shapes that snow is drawn from now, by address. Listed anew for every update, because the game can hold
	// on to the land of a cell it has let go of.
	struct InUse
	{
		std::unordered_set<const void*> loaded;  // land of the cells that are loaded
		std::unordered_set<const void*> drawn;   // land drawn since the last update
		std::unordered_set<const void*> meshes;  // snow meshes that take prints

		bool Keeps(const void* a_shape, Kind a_kind) const
		{
			return a_kind == Kind::kLand ? loaded.contains(a_shape) || drawn.contains(a_shape) : meshes.contains(a_shape);
		}
		void Clear()
		{
			loaded.clear();
			drawn.clear();
			meshes.clear();
		}
	};

	// The shapes whose bounds are widened. Each is held by a counted Handle, so none is read after it is gone,
	// and none leaves the ledger alive without its own radii back: added again, it starts from those.
	// Access reads and writes a shape: Read, Scale, Write, and Shared, false when only the ledger still holds it.
	template <class Handle, class Access>
	class Ledger
	{
	public:
		void Add(Handle a_shape, Kind a_kind)
		{
			if (const void* key = a_shape.get()) { _held.try_emplace(key, Held{ std::move(a_shape), a_kind, {} }); }
		}

		bool   Has(const void* a_shape) const { return _held.contains(a_shape); }
		size_t Size() const { return _held.size(); }

		void Update(float a_pad, const InUse& a_inUse)
		{
			std::erase_if(_held, [&](auto& a_item) {
				auto& held = a_item.second;
				if (!Access::Shared(*held.shape)) { return true; }
				const bool kept = a_inUse.Keeps(a_item.first, held.kind);
				Write(held, kept ? a_pad : 0.0f);
				return !kept;
			});
		}

		void Release()
		{
			for (auto& [key, held] : _held) { Write(held, 0.0f); }
			_held.clear();
		}

		template <class Shape>
		Radii Own(const Shape& a_shape) const
		{
			const auto now = Access::Read(a_shape);
			const auto found = _held.find(&a_shape);
			return found == _held.end() ? now : found->second.entry.Own(now, Access::Scale(a_shape));
		}

		template <class Visit>
		void Each(Visit&& a_visit) const
		{
			for (const auto& [key, held] : _held) { a_visit(*held.shape, held.kind); }
		}

	private:
		struct Held
		{
			Handle shape;
			Kind   kind{};
			Entry  entry;
		};

		static void Write(Held& a_held, float a_pad)
		{
			const auto now = Access::Read(*a_held.shape);
			const auto wanted = a_held.entry.Widen(now, Access::Scale(*a_held.shape), a_pad);
			if (wanted != now) { Access::Write(*a_held.shape, wanted); }
		}

		std::unordered_map<const void*, Held> _held;
	};
}
