// SPDX-License-Identifier: GPL-3.0-only
// Copyright (c) 2026 NearMidnightNow (NMN).

#include "PCH.h"

#include "AuthoredSnow.h"
#include "Settings.h"
#include "SnowBounds.h"

#include <algorithm>
#include <limits>
#include <mutex>
#include <utility>
#include <vector>

namespace SnowBounds
{
	namespace
	{
		using BoundsLedger::Kind;
		using BoundsLedger::Radii;
		using Shape = RE::NiPointer<RE::BSGeometry>;

		struct Access
		{
			static Radii Read(const RE::BSGeometry& a_shape)
			{
				return { const_cast<RE::BSGeometry&>(a_shape).GetModelData().modelBound.radius, a_shape.worldBound.radius };
			}
			static float Scale(const RE::BSGeometry& a_shape) { return a_shape.world.scale; }
			static void  Write(RE::BSGeometry& a_shape, const Radii& a_radii)
			{
				a_shape.GetModelData().modelBound.radius = a_radii.model;
				a_shape.worldBound.radius = a_radii.world;
			}
			static bool Shared(const RE::BSGeometry& a_shape) { return a_shape.GetRefCount() > 1; }
		};
		using Ledger = BoundsLedger::Ledger<Shape, Access>;

		std::mutex g_lock;
		struct State
		{
			Ledger                              ledger;
			std::vector<std::pair<Shape, Kind>> noted;
			BoundsLedger::InUse                 inUse;
			size_t                              reported{};
		};
		// Never destroyed: the shapes it holds must not be let go of after the game has shut down.
		State& Held()
		{
			static auto* const state = new State();
			return *state;
		}

		void Note(RE::BSGeometry* a_geometry, Kind a_kind)
		{
			if (!a_geometry || !Settings::expandSnowWorldBounds) { return; }
			std::lock_guard guard(g_lock);
			auto&           state = Held();
			if (a_kind == Kind::kLand) { state.inUse.drawn.insert(a_geometry); }
			if (!state.ledger.Has(a_geometry)) { state.noted.emplace_back(Shape(a_geometry), a_kind); }
		}

		bool IsNearLand(RE::BSGeometry& a_geometry)
		{
			auto* property = a_geometry.GetGeometryRuntimeData().shaderProperty.get();
			auto* material = property ? property->GetBaseMaterial() : nullptr;
			return material && material->GetFeature() == RE::BSShaderMaterial::Feature::kMultiTexLandLODBlend;
		}

		void AddLand(RE::NiAVObject* a_object, State& a_state, uint32_t a_depth)
		{
			if (!a_object || a_depth > 8) { return; }
			if (auto* geometry = a_object->AsGeometry()) {
				const auto& bound = geometry->worldBound;
				if (bound.radius > 0.0f && std::isfinite(bound.radius) && IsNearLand(*geometry)) {
					a_state.inUse.loaded.insert(geometry);
					if (!a_state.ledger.Has(geometry)) { a_state.ledger.Add(Shape(geometry), Kind::kLand); }
				}
			} else if (auto* node = a_object->AsNode()) {
				for (const auto& child : node->GetChildren()) { AddLand(child.get(), a_state, a_depth + 1); }
			}
		}

		void AddLoadedLand(State& a_state)
		{
			auto* tes = RE::TES::GetSingleton();
			auto* grid = tes ? tes->gridCells : nullptr;
			if (!grid) { return; }
			for (uint32_t x = 0; x < grid->length; ++x) {
				for (uint32_t y = 0; y < grid->length; ++y) {
					auto* cell = grid->GetCell(x, y);
					if (!cell || cell->IsInteriorCell() || !cell->IsAttached()) { continue; }
					const auto* land = cell->GetRuntimeData().cellLand;
					const auto* loaded = land ? land->loadedData : nullptr;
					if (!loaded) { continue; }
					for (auto* quarter : loaded->mesh) { AddLand(quarter, a_state, 0); }
				}
			}
		}

		void Report(State& a_state, float a_pad)
		{
			if (!a_state.ledger.Size() || a_state.reported) { return; }
			a_state.reported = a_state.ledger.Size();
			float least = std::numeric_limits<float>::infinity(), most = 0.0f;
			a_state.ledger.Each([&](const RE::BSGeometry& a_shape, Kind) {
				const float radius = a_state.ledger.Own(a_shape).world;
				least = std::min(least, radius);
				most = std::max(most, radius);
			});
			logger::info("Snow bounds: {} shapes reach {:.0f} units further, as the snow on them does (their own radii {:.0f} to {:.0f})",
				a_state.ledger.Size(), a_pad, least, most);
		}
	}

	void Update(bool a_land)
	{
		const float pad = BoundsLedger::Pad(Settings::expandSnowWorldBounds,
			Settings::enableSnowRaise && Settings::useClipmap, Settings::snowRaiseHeight);
		if (pad <= 0.0f) {
			Release();
			return;
		}
		auto            meshes = AuthoredSnow::HeldMeshes();
		std::lock_guard guard(g_lock);
		auto&           state = Held();
		for (auto& [shape, kind] : state.noted) { state.ledger.Add(std::move(shape), kind); }
		state.noted.clear();
		state.inUse.meshes = std::move(meshes);
		if (a_land) {
			AddLoadedLand(state);
		} else {
			state.inUse.drawn.clear();
		}
		state.ledger.Update(pad, state.inUse);
		state.inUse.Clear();
		Report(state, pad);
	}

	void Release()
	{
		std::lock_guard guard(g_lock);
		auto&           state = Held();
		state.noted.clear();
		state.inUse.Clear();
		state.ledger.Release();
		state.reported = 0;
	}

	void NoteLand(RE::BSGeometry* a_geometry) { Note(a_geometry, Kind::kLand); }

	void NoteMesh(RE::BSGeometry* a_geometry) { Note(a_geometry, Kind::kMesh); }

	Radii Own(const RE::BSGeometry& a_geometry)
	{
		std::lock_guard guard(g_lock);
		return Held().ledger.Own(a_geometry);
	}
}
