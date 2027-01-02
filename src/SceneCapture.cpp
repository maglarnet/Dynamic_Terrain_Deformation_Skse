// SPDX-License-Identifier: GPL-3.0-only
// Copyright (c) 2026 NearMidnightNow (NMN).

#include "PCH.h"

#include "SceneCapture.h"

#include "Globals.h"
#include "HeightCapture.h"
#include "OutputStateGuard.h"
#include "Profiler.h"
#include "RoadSnowMask.h"
#include "Settings.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <memory>
#include <string>
#include <unordered_map>
#include <unordered_set>

namespace SceneCapture
{
	namespace
	{
		using SceneTops::Cell;
		using Steady = std::chrono::steady_clock;

		HeightCapture       g_gpu;
		ID3D11Device*       g_device{};
		bool                g_failed{};
		SceneTops::Schedule g_schedule;
		RE::FormID          g_world{};
		std::vector<Place>  g_changed;

		constexpr int32_t kSide = 8;
		static_assert(kSide > 2 * kReach);
		struct Held
		{
			Cell                             cell{};
			std::unique_ptr<SceneTops::Tile> tile;
		};
		std::array<Held, kSide * kSide> g_held;

		Held& SlotOf(Cell a_cell) { return g_held[(a_cell.y & (kSide - 1)) * kSide + (a_cell.x & (kSide - 1))]; }

		const SceneTops::Tile* TileOf(Cell a_cell)
		{
			const auto& held = SlotOf(a_cell);
			return held.tile && held.cell == a_cell ? held.tile.get() : nullptr;
		}

		enum class Kind : uint8_t { kOut, kSolid, kRoad };
		std::unordered_map<RE::FormID, Kind> g_kinds;
		std::unordered_set<RE::FormID>       g_solidStatics;

		struct Counts
		{
			uint32_t meshes{}, multipass{}, tested{};
			uint32_t blended{}, unlit{}, decals{}, skinned{}, otherShapes{}, noBuffers{}, badLayouts{}, noCollision{}, otherKinds{};
		};
		struct Stats
		{
			Counts   last;
			Cell     lastCell{};
			uint32_t walks{}, drawn{}, lost{}, changedLater{};
			double   walkMs{}, worstWalkMs{}, worstStepMs{}, worstCollectMs{};
		};
		Stats g_stats;

		float Now()
		{
			static const auto start = Steady::now();
			return std::chrono::duration<float>(Steady::now() - start).count();
		}

		double Since(Steady::time_point a_start)
		{
			return std::chrono::duration<double, std::milli>(Steady::now() - a_start).count();
		}

		Kind KindOf(const RE::TESBoundObject& a_base)
		{
			const auto [it, added] = g_kinds.try_emplace(a_base.GetFormID(), Kind::kOut);
			if (!added) { return it->second; }
			switch (a_base.GetFormType()) {
			case RE::FormType::Static:
			case RE::FormType::MovableStatic:
			case RE::FormType::Container:
			case RE::FormType::Door:
			case RE::FormType::Activator:
			case RE::FormType::TalkingActivator:
			case RE::FormType::Furniture:
			case RE::FormType::Light:
				break;
			default:
				return it->second;
			}
			const auto* model = a_base.As<RE::TESModel>();
			const char* path = model ? model->GetModel() : nullptr;
			if (!path || !*path) { return it->second; }
			if (RoadSnowMask::PathHas(path, "landscape/trees/") || RoadSnowMask::PathHas(path, "landscape/plants/")) { return it->second; }
			return it->second = a_base.Is(RE::FormType::Static) && RoadSnowMask::IsRoadModel(path) ? Kind::kRoad : Kind::kSolid;
		}

		bool HasCollision(RE::NiAVObject* a_object, uint32_t a_depth = 0)
		{
			if (!a_object || a_depth > 16) { return false; }
			if (a_object->collisionObject) { return true; }
			auto* node = a_object->AsNode();
			if (!node) { return false; }
			for (auto& child : node->GetChildren()) {
				if (child && HasCollision(child.get(), a_depth + 1)) { return true; }
			}
			return false;
		}

		// Every copy of a static has the collision of its one model, so a find deep in a copy is kept.
		// "None" is never kept: a copy still loading would leave the rest out.
		bool Collides(RE::NiAVObject& a_object, const RE::TESBoundObject& a_base)
		{
			if (a_object.collisionObject) { return true; }
			const auto form = a_base.GetFormID();
			const bool lasting = a_base.Is(RE::FormType::Static) && form >> 24 != 0xFF;
			if (lasting && g_solidStatics.contains(form)) { return true; }
			const bool found = HasCollision(&a_object);
			if (found && lasting) { g_solidStatics.insert(form); }
			return found;
		}

		struct Owner
		{
			RE::TESObjectREFR* ref{};
			bool               road{};
			uint16_t           number{};
		};

		struct Search
		{
			float                           minX{}, minY{}, maxX{}, maxY{};
			float                           originX{}, originY{}, baseZ{};
			std::vector<CaptureMesh>        meshes;
			std::vector<SceneTops::Object>  objects;
			std::unordered_set<const void*> seen;
			std::unordered_set<const void*> cellRoots;
			Counts                          counts;
		};

		bool Reaches(const RE::NiBound& a_bound, const Search& a_search)
		{
			if (!std::isfinite(a_bound.radius) || a_bound.radius <= 0 || !std::isfinite(a_bound.center.x) || !std::isfinite(a_bound.center.y)) { return true; }
			const float dx = a_bound.center.x - std::clamp(a_bound.center.x, a_search.minX, a_search.maxX);
			const float dy = a_bound.center.y - std::clamp(a_bound.center.y, a_search.minY, a_search.maxY);
			return dx * dx + dy * dy <= a_bound.radius * a_bound.radius;
		}

		void AddMesh(RE::BSGeometry& a_geometry, Owner& a_owner, Search& a_search)
		{
			using Type = RE::BSGeometry::Type;
			using Flag = RE::BSShaderProperty::EShaderPropertyFlag;
			auto&      counts = a_search.counts;
			const auto type = a_geometry.GetType();
			const bool multipass = type == Type::kMultiIndexTriShape;
			auto*      shape = type == Type::kTriShape || type == Type::kMeshLODTriShape || multipass ? a_geometry.AsTriShape() : nullptr;
			if (!shape) {
				++counts.otherShapes;
				return;
			}
			auto& data = a_geometry.GetGeometryRuntimeData();
			if (data.skinInstance) {
				++counts.skinned;
				return;
			}
			const auto* alpha = data.alphaProperty.get();
			const bool  tested = alpha && alpha->GetAlphaTesting();
			if (alpha && alpha->GetAlphaBlending() && !tested) {
				++counts.blended;
				return;
			}
			auto* lighting = netimmerse_cast<RE::BSLightingShaderProperty*>(data.shaderProperty.get());
			if (!lighting) {
				++counts.unlit;
				return;
			}
			if (lighting->flags.any(Flag::kDecal, Flag::kDynamicDecal, Flag::kMultiTextureLandscape, Flag::kLODLandscape, Flag::kLODObjects)) {
				++counts.decals;
				return;
			}
			const auto*    renderer = data.rendererData;
			const uint32_t triangles = shape->GetTrishapeRuntimeData().triangleCount;
			if (!renderer || !renderer->vertexBuffer || !renderer->indexBuffer || !triangles) {
				++counts.noBuffers;
				return;
			}
			uint64_t description{};
			static_assert(sizeof(data.vertexDesc) == sizeof(description));
			std::memcpy(&description, &data.vertexDesc, sizeof(description));
			const auto layout = SceneTops::DecodeVertexDesc(description);
			if (!layout.valid) {
				++counts.badLayouts;
				return;
			}
			if (!a_owner.number) {
				if (a_search.objects.size() >= 0xFFFF) { return; }
				a_search.objects.push_back({ a_owner.ref->GetFormID(), a_owner.road });
				a_owner.number = static_cast<uint16_t>(a_search.objects.size());
			}
			auto& mesh = a_search.meshes.emplace_back();
			mesh.vertices = reinterpret_cast<ID3D11Buffer*>(renderer->vertexBuffer);
			mesh.indices = reinterpret_cast<ID3D11Buffer*>(renderer->indexBuffer);
			mesh.stride = layout.stride;
			mesh.indexCount = triangles * 3;
			mesh.halves = layout.halves;
			mesh.object = a_owner.number;
			const auto& world = a_geometry.world;
			const float at[3]{ world.translate.x - a_search.originX, world.translate.y - a_search.originY, world.translate.z - a_search.baseZ };
			for (int row = 0; row < 3; ++row) {
				for (int column = 0; column < 3; ++column) { mesh.rows[row * 4 + column] = world.rotate.entry[row][column] * world.scale; }
				mesh.rows[row * 4 + 3] = at[row];
			}
			++counts.meshes;
			counts.multipass += multipass;
			counts.tested += tested;
		}

		void WalkNode(RE::NiAVObject* a_object, Owner& a_owner, Search& a_search, uint32_t a_depth)
		{
			if (!a_object || a_depth > 64 || a_object->GetFlags().any(RE::NiAVObject::Flag::kHidden) ||
				(a_depth && !a_owner.ref && a_search.cellRoots.contains(a_object))) { return; }
			if (auto* user = a_object->GetUserData(); user && user != a_owner.ref) {
				if (!Reaches(a_object->worldBound, a_search)) { return; }
				const auto* base = user->GetBaseObject();
				const auto  kind = base ? KindOf(*base) : Kind::kOut;
				if (kind == Kind::kOut) {
					++a_search.counts.otherKinds;
					return;
				}
				if (!Collides(*a_object, *base)) {
					++a_search.counts.noCollision;
					return;
				}
				Owner owner{ user, kind == Kind::kRoad };
				if (auto* node = a_object->AsNode()) {
					for (auto& child : node->GetChildren()) {
						if (child) { WalkNode(child.get(), owner, a_search, a_depth + 1); }
					}
				} else if (auto* geometry = a_object->AsGeometry(); geometry && a_search.seen.insert(geometry).second) {
					AddMesh(*geometry, owner, a_search);
				}
				return;
			}
			if (auto* node = a_object->AsNode()) {
				for (auto& child : node->GetChildren()) {
					if (child) { WalkNode(child.get(), a_owner, a_search, a_depth + 1); }
				}
				return;
			}
			auto* geometry = a_owner.ref ? a_object->AsGeometry() : nullptr;
			if (geometry && Reaches(geometry->worldBound, a_search) && a_search.seen.insert(geometry).second) { AddMesh(*geometry, a_owner, a_search); }
		}

		struct Loaded
		{
			Cell               key;
			RE::TESObjectCELL* cell;
		};
	}

	bool Active()
	{
		return Settings::enableShelter && Settings::snowHeightMap && !g_failed;
	}

	void Forget()
	{
		g_schedule.Clear();
		g_gpu.Cancel();
		for (auto& held : g_held) { held.tile.reset(); }
		g_changed.clear();
		g_kinds.clear();
		g_solidStatics.clear();
		g_world = 0;
	}

	void Walk(const RE::NiPoint3& a_player)
	{
		if (!Active()) {
			if (g_world) { Forget(); }
			return;
		}
		auto* tes = RE::TES::GetSingleton();
		auto* grid = tes ? tes->gridCells : nullptr;
		auto* world = globals::game::player ? globals::game::player->GetWorldspace() : nullptr;
		if (!grid || !world) { return; }
		if (world->GetFormID() != g_world) {
			Forget();
			g_world = world->GetFormID();
		}

		const Cell          centre{ static_cast<int32_t>(std::floor(a_player.x / SceneTops::kCell)), static_cast<int32_t>(std::floor(a_player.y / SceneTops::kCell)) };
		std::vector<Loaded> loaded;
		for (uint32_t x = 0; x < grid->length; ++x) {
			for (uint32_t y = 0; y < grid->length; ++y) {
				auto* cell = grid->GetCell(x, y);
				if (!cell || cell->IsInteriorCell() || !cell->IsAttached()) { continue; }
				const auto* at = cell->GetCoordinates();
				if (at && cell->GetRuntimeData().worldSpace == world) { loaded.push_back({ { at->cellX, at->cellY }, cell }); }
			}
		}
		std::vector<Cell> wanted;
		for (const auto& each : loaded) {
			if (std::max(std::abs(each.key.x - centre.x), std::abs(each.key.y - centre.y)) <= kReach) { wanted.push_back(each.key); }
		}
		const float now = Now();
		g_schedule.Sync(wanted, now, [](Cell a_gone) {
			if (auto& held = SlotOf(a_gone); held.cell == a_gone) { held.tile.reset(); }
		});

		Cell key;
		if (!g_gpu.CanBegin() || !g_schedule.Pick(now, a_player.x, a_player.y, key)) { return; }

		const auto     started = Steady::now();
		constexpr float margin = 2 * SceneTops::kTexel;
		Search          search;
		search.originX = static_cast<float>(key.x) * SceneTops::kCell;
		search.originY = static_cast<float>(key.y) * SceneTops::kCell;
		search.baseZ = a_player.z;
		search.minX = search.originX - margin;
		search.minY = search.originY - margin;
		search.maxX = search.originX + SceneTops::kCell + margin;
		search.maxY = search.originY + SceneTops::kCell + margin;
		const auto rootOf = [](const Loaded& a_each) -> RE::NiNode* {
			const auto* data = a_each.cell->GetRuntimeData().loadedData;
			return data ? data->cell3D.get() : nullptr;
		};
		for (const auto& each : loaded) {
			if (auto* root = rootOf(each)) { search.cellRoots.insert(root); }
		}
		Owner nobody;
		WalkNode(tes->objRoot, nobody, search, 0);
		for (const auto& each : loaded) {
			if (std::max(std::abs(each.key.x - key.x), std::abs(each.key.y - key.y)) <= 1) { WalkNode(rootOf(each), nobody, search, 0); }
		}
		const auto ms = Since(started);
		++g_stats.walks;
		g_stats.walkMs += ms;
		g_stats.worstWalkMs = std::max(g_stats.worstWalkMs, ms);

		if (g_schedule.Walked(key, search.counts.meshes, now)) {
			g_stats.last = search.counts;
			g_stats.lastCell = key;
			g_gpu.Begin(key, search.baseZ, std::move(search.meshes), std::move(search.objects));
		}
	}

	void Draw()
	{
		auto* device = globals::d3d::device;
		auto* context = globals::d3d::context;
		if (!Active() || !device || !context) { return; }
		if (device != g_device) {
			g_device = device;
			std::string error;
			if (!g_gpu.Create(device, error)) {
				g_failed = true;
				logger::error("Snow height map: {} - rays find the floors and roads instead", error);
				return;
			}
			logger::info("Snow height map ready: tiles of {} texels, {} units a texel, {} cells round the player's", SceneTops::kSize, SceneTops::kTexel, kReach);
		}

		auto                      started = Steady::now();
		std::vector<CapturedTile> arrived;
		g_gpu.Collect(context, arrived);
		for (auto& each : arrived) {
			if (!g_schedule.Holds(each.cell)) { continue; }
			if (each.lost) {
				++g_stats.lost;
				g_schedule.Lost(each.cell, Now());
				continue;
			}
			++g_stats.drawn;
			const auto*   before = TileOf(each.cell);
			const int32_t x0 = each.cell.x * static_cast<int32_t>(SceneTops::kPoints), y0 = each.cell.y * static_cast<int32_t>(SceneTops::kPoints);
			for (uint32_t i = 0; i < SceneTops::kPoints * SceneTops::kPoints; ++i) {
				if (before && !SceneTops::Changed(*before, each.tile, i)) { continue; }
				g_stats.changedLater += before != nullptr;
				g_changed.push_back({ x0 + static_cast<int32_t>(i % SceneTops::kPoints), y0 + static_cast<int32_t>(i / SceneTops::kPoints) });
			}
			auto& held = SlotOf(each.cell);
			held.cell = each.cell;
			held.tile = std::make_unique<SceneTops::Tile>(std::move(each.tile));
		}
		g_stats.worstCollectMs = std::max(g_stats.worstCollectMs, Since(started));

		if (g_gpu.Drawing()) {
			started = Steady::now();
			const OutputStateGuard guard(context);
			g_gpu.Step(context);
			g_stats.worstStepMs = std::max(g_stats.worstStepMs, Since(started));
		}
	}

	Point At(int32_t a_x, int32_t a_y)
	{
		Point       out;
		const auto* tile = TileOf(SceneTops::CellOf(a_x, a_y));
		if (!tile) { return out; }
		const auto i = SceneTops::PointIndex(a_x, a_y);
		out.known = true;
		out.spot = tile->points[i];
		out.road = tile->Road(out.spot);
		out.quarters = tile->quarterOf[i] ? &tile->quarters[tile->quarterOf[i] - 1] : nullptr;
		out.tile = tile;
		return out;
	}

	bool Covers(int32_t a_x0, int32_t a_y0, int32_t a_x1, int32_t a_y1)
	{
		const auto from = SceneTops::CellOf(a_x0, a_y0), to = SceneTops::CellOf(a_x1, a_y1);
		for (int32_t y = from.y; y <= to.y; ++y) {
			for (int32_t x = from.x; x <= to.x; ++x) {
				if (!TileOf({ x, y })) { return false; }
			}
		}
		return true;
	}

	std::vector<Place> TakeChanged()
	{
		return std::exchange(g_changed, {});
	}

	void Report()
	{
		const auto held = std::count_if(g_held.begin(), g_held.end(), [](const Held& a_held) { return a_held.tile != nullptr; });
		const auto& last = g_stats.last;
		logger::info("Snow height map: {} of {} cells held, {} drawn, {} lost, {} ground points read otherwise by a later drawing; "
					 "{} walks of {:.2f} ms (worst {:.2f}), worst draw {:.2f} ms, worst readback {:.2f} ms",
			held, g_schedule.Size(), g_stats.drawn, g_stats.lost, g_stats.changedLater, g_stats.walks,
			g_stats.walks ? g_stats.walkMs / g_stats.walks : 0.0, g_stats.worstWalkMs, g_stats.worstStepMs, g_stats.worstCollectMs);
		if (g_stats.drawn) {
			logger::info("Snow height map: cell ({}, {}) has {} meshes ({} multipass, {} cut-out); left out: objects of other kinds {}, without collision {}; "
						 "shapes blended {}, unlit {}, decals {}, skinned {}, other {}, without buffers {}, unreadable {}",
				g_stats.lastCell.x, g_stats.lastCell.y, last.meshes, last.multipass, last.tested, last.otherKinds, last.noCollision,
				last.blended, last.unlit, last.decals, last.skinned, last.otherShapes, last.noBuffers, last.badLayouts);
		}
		g_stats = { last, g_stats.lastCell };
	}
}
