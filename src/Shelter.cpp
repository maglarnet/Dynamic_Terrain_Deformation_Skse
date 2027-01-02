// SPDX-License-Identifier: GPL-3.0-only
// Copyright (c) 2026 NearMidnightNow (NMN).

#include "PCH.h"
#include "BoxFilter.h"
#include "CoverageShelterCombine.h"
#include "SnowCoverage.h"

#include "Shelter.h"

#include "Clipmap.h"
#include "Globals.h"
#include "Profiler.h"
#include "SceneCapture.h"
#include "Settings.h"
#include "ShelterTransition.h"
#include "ShelterFadeCells.h"
#include "ShelterQueue.h"
#include "ShelterProbeCache.h"
#include "RoadSnowMask.h"
#include "SnowNear.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <format>
#include <limits>
#include <optional>
#include <string>
#include <vector>
#include <atomic>
#include <unordered_map>
#include <unordered_set>

namespace Shelter
{
	namespace
	{
		constexpr uint32_t kMask = kTexels - 1;
		static_assert((kTexels & kMask) == 0, "kTexels must be a power of two for the "
											  "toroidal index to be a bitmask");

		std::vector<uint8_t> g_raw;

		std::vector<uint8_t> g_smooth;

		using Spans = BoxFilter::Spans<kTexels>;
		struct Filter
		{
			std::vector<uint32_t> rowSums;
			Spans                 changed;
			int                   radius{ -1 };
		};
		Filter g_roofFilter, g_capFilter;

		std::vector<uint8_t> g_cap;
		std::vector<uint8_t> g_capSmooth;
		RoadSnowMask::Cache<SnowCoverage::kTexels> g_roadCache;
		static_assert(kTexels == SnowCoverage::kTexels);
		std::vector<uint8_t> g_roadKeep, g_roadKeepNext;
		bool g_roadsDirty{ true };
		std::vector<ShelterProbe::LandCell> g_roadLand;
		std::vector<double> g_roadRetryAt;
		struct RoadCell { int32_t x{}, y{}; };
		std::vector<RoadCell> g_roadCandidates;
		size_t g_roadCursor{};
		double g_roadScanAt{};
		RE::NiPoint3 g_roadPreviousPosition{};
		bool g_roadHavePosition{};
		uint32_t g_roadsLogged{};
		std::unordered_map<RE::FormID, bool> g_roadModels;
		std::vector<float> g_roofDisplay, g_capDisplay;
		std::vector<uint8_t> g_roofVisible, g_capVisible;
		bool g_transition{ false };
		ShelterTransition::FadeCells g_fadeCells;

		ID3D11Texture2D*          g_texture{ nullptr };
		ID3D11ShaderResourceView* g_srv{ nullptr };
		ID3D11SamplerState*       g_sampler{ nullptr };
		bool                      g_failed{ false };
		Spans                     g_capUpload;
		std::atomic<bool>          g_resetRequested{ false };

		using Window = ShelterQueue::Window<kTexels>;
		using Steady = std::chrono::steady_clock;
		Window g_window;
		ShelterQueue::Allowance g_allowance;
		uint32_t g_refreshOwed{ 0 };
		Steady::time_point g_lastUpdate{};
		std::vector<ShelterProbe::LandCell> g_landCache;
		std::vector<bool> g_valued;
		ShelterProbe::Clock g_probeClock;

		std::optional<bool> g_fromMap;

		constexpr float kRayReach = 63.0f * kTexelSize;
		constexpr float kRayFadeStart = 8192.0f * 0.39f;
		constexpr float kRayFadeEnd = 8192.0f * 0.47f;
		constexpr float kMapFadeStart = kWorldSize * 0.47f;
		constexpr float kMapFadeEnd = kWorldSize * 0.484375f;
		constexpr uint32_t kReadsPerProbe = 16;

		constexpr float kNearReach = kRayFadeEnd + kTexelSize;
		constexpr float kNearRefreshReach = 896.0f;
		constexpr uint32_t kFillRush = 4;
		constexpr uint32_t kMoveRush = 2;

		enum class Fill { kNone, kNear, kAll };
		Fill g_fill{ Fill::kNone };
		Steady::time_point g_fillStarted{};
		float g_nearestQueued{ std::numeric_limits<float>::infinity() };

		int32_t  g_centreCellX{ 0 };
		int32_t  g_centreCellY{ 0 };
		bool     g_haveCentre{ false };
		uint32_t g_revision{ 1 };

		bool g_allocated{ false };

		constexpr std::array<float, 5> kRings{ 512.0f, 1024.0f, 2048.0f, 4096.0f, 7936.0f };
		constexpr uint32_t kLinesPerReport = 24;
		struct Changes
		{
			std::array<uint32_t, kRings.size() + 1> entered{}, refreshed{}, roads{};
			uint32_t actors{};
		};
		Changes g_changes;
		struct Compared
		{
			uint32_t cells{}, agree{}, rayRoof{}, rayHigher{}, rayLower{}, road{};
		};
		Compared g_compared;
		uint32_t g_unsure{}, g_unsureRoofs{};
		uint32_t g_changeLines{};
		bool g_rayHitActor{};
		const RE::hkpCollidable* g_capObject{};

		float Reach(float a_dx, float a_dy)
		{
			return std::max(std::abs(a_dx), std::abs(a_dy));
		}

		size_t RingOf(float a_distance)
		{
			for (size_t i = 0; i < kRings.size(); ++i) {
				if (a_distance < kRings[i]) { return i; }
			}
			return kRings.size();
		}

		std::string RingCounts(const std::array<uint32_t, kRings.size() + 1>& a_counts)
		{
			return std::format("{}/{}/{}/{}/{}/{}", a_counts[0], a_counts[1], a_counts[2], a_counts[3], a_counts[4], a_counts[5]);
		}

		std::string Describe(const RE::hkpCollidable* a_object)
		{
			if (!a_object) { return "nothing"; }
			auto* ref = RE::TESHavokUtilities::FindCollidableRef(*a_object);
			auto* base = ref ? ref->GetBaseObject() : nullptr;
			auto* stat = base ? base->As<RE::TESObjectSTAT>() : nullptr;
			const char* path = stat ? stat->GetModel() : nullptr;
			return std::format("layer {} ref {:08X} base {:08X} {}", static_cast<int>(a_object->GetCollisionLayer()),
				ref ? ref->GetFormID() : 0, base ? base->GetFormID() : 0, path ? path : "");
		}

		std::string Describe(const SceneCapture::Point& a_point)
		{
			const auto* object = a_point.tile ? a_point.tile->ObjectOf(a_point.spot) : nullptr;
			if (!object) { return "nothing on the height map"; }
			auto* ref = RE::TESForm::LookupByID<RE::TESObjectREFR>(object->form);
			auto* base = ref ? ref->GetBaseObject() : nullptr;
			auto* model = base ? base->As<RE::TESModel>() : nullptr;
			const char* path = model ? model->GetModel() : nullptr;
			return std::format("height map ref {:08X} base {:08X} {} at {:.0f}", object->form, base ? base->GetFormID() : 0, path ? path : "", a_point.spot.top);
		}

		bool TakeLine(float a_distance)
		{
			if (a_distance >= kNearReach || g_fill == Fill::kNear || g_changeLines >= kLinesPerReport) { return false; }
			++g_changeLines;
			return true;
		}

		template <class What>
		void NoteChange(const char* a_kind, bool a_entered, float a_distance, uint8_t a_from, uint8_t a_to,
			const RE::NiPoint3& a_at, What&& a_describe)
		{
			if (!Settings::logSnowCoverage) { return; }
			(a_entered ? g_changes.entered : g_changes.refreshed)[RingOf(a_distance)]++;
			if (!TakeLine(a_distance)) { return; }
			logger::info("Shelter near change: {} {} to {} on {}, {:.0f} units from the player at ({:.0f}, {:.0f}); {}",
				a_kind, static_cast<int>(a_from), static_cast<int>(a_to), a_entered ? "a new cell" : "a known one", a_distance,
				a_at.x, a_at.y, a_describe());
		}

		void Allocate()
		{
			if (g_allocated) {
				return;
			}

			const size_t total = static_cast<size_t>(kTexels) * kTexels;
			g_raw.assign(total, 0);
			g_fadeCells.Reset(static_cast<uint32_t>(total));
			g_smooth.assign(total, 0);
			g_cap.assign(total, 255);
			g_capSmooth.assign(total, 255);
			g_roadKeep.assign(total, 255);
			g_roadKeepNext.assign(total, 255);
			g_roadsDirty = true;
			g_roadLand.resize(total);
			g_roadRetryAt.assign(total, 0.0);
			g_roofDisplay.assign(total, 0.0f);
			g_capDisplay.assign(total, 255.0f);
			g_roofVisible.assign(total, 0);
			g_capVisible.assign(total, 255);
			g_roofFilter.rowSums.assign(total, 0);
			g_capFilter.rowSums.assign(total, 0);
			g_landCache.assign(total, {});
			g_valued.assign(total, false);
			g_allocated = true;
		}

		bool IsActorHit(const RE::hkpCollidable* a_collidable)
		{
			if (!a_collidable) {
				return false;
			}

			switch (a_collidable->GetCollisionLayer()) {
			case RE::COL_LAYER::kCharController:
			case RE::COL_LAYER::kBiped:
			case RE::COL_LAYER::kBipedNoCC:
			case RE::COL_LAYER::kDeadBip:
				return true;
			default:
				return false;
			}
		}

		float RayHeight(RE::TES* a_tes, float a_worldX, float a_worldY, float a_landZ,
			float a_fromAbove, float a_toAbove, const RE::hkpCollidable** a_hitObject = nullptr)
		{
			const float scale = RE::bhkWorld::GetWorldScale();

			RE::bhkPickData pick;
			pick.rayInput.from = RE::hkVector4(a_worldX * scale, a_worldY * scale,
				(a_landZ + a_fromAbove) * scale, 0.0f);
			pick.rayInput.to = RE::hkVector4(a_worldX * scale, a_worldY * scale,
				(a_landZ + a_toAbove) * scale, 0.0f);
			pick.rayInput.filterInfo.SetCollisionLayer(RE::COL_LAYER::kLOS);

			a_tes->Pick(pick);
			if (!pick.rayOutput.HasHit()) {
				return -1.0f;
			}
			if (IsActorHit(pick.rayOutput.rootCollidable)) {
				g_rayHitActor = true;
				return -1.0f;
			}
			if (a_hitObject) { *a_hitObject = pick.rayOutput.rootCollidable; }

			return a_fromAbove +
				(a_toAbove - a_fromAbove) * std::clamp(pick.rayOutput.hitFraction, 0.0f, 1.0f);
		}

		bool Occluded(RE::TES* a_tes, float a_worldX, float a_worldY, float a_landZ, const RE::hkpCollidable** a_hitObject = nullptr)
		{
			const float low = std::max(Settings::shelterClearance, 1.0f);
			return RayHeight(a_tes, a_worldX, a_worldY, a_landZ, low,
					   low + std::max(Settings::shelterHeight, 1.0f), a_hitObject) >= 0.0f;
		}

		SceneTops::Heights HeightsNow(bool a_caps)
		{
			const float low = std::max(Settings::shelterFloorTolerance, 1.0f);
			return { low, std::max(Settings::snowRaiseHeight, 1.0f) + low, std::max(Settings::shelterClearance, 1.0f), a_caps, Settings::excludeRoadSnow };
		}

		uint8_t CapOver(float a_aboveLand)
		{
			return static_cast<uint8_t>(std::clamp(a_aboveLand / std::max(Settings::snowRaiseHeight, 1.0f), 0.0f, 1.0f) * 255.0f + 0.5f);
		}

		bool IsRoad(const RE::TESBoundObject* a_base)
		{
			const auto* model = a_base ? a_base->As<RE::TESObjectSTAT>() : nullptr;
			if (!model) { return false; }
			const auto matches = [&] {
				const char* path = model->GetModel();
				return path && RoadSnowMask::IsRoadModel(path);
			};
			const auto form = model->GetFormID();
			if (form >> 24 == 0xFF) { return matches(); }
			const auto [it, added] = g_roadModels.try_emplace(form, false);
			if (added) { it->second = matches(); }
			return it->second;
		}

		uint8_t CapFor(RE::TES* a_tes, float a_worldX, float a_worldY, float a_landZ, bool& a_road)
		{
			const auto  heights = HeightsNow(true);
			const float low = heights.low, high = heights.high;

			const RE::hkpCollidable* object = nullptr;
			const float hit = RayHeight(a_tes, a_worldX, a_worldY, a_landZ, high,
				Settings::excludeRoadSnow ? 0.0f : low, &object);
			g_capObject = object;
			a_road = false;
			if (Settings::excludeRoadSnow && object &&
				(object->GetCollisionLayer() == RE::COL_LAYER::kStatic ||
					object->GetCollisionLayer() == RE::COL_LAYER::kAnimStatic)) {
				auto* ref = RE::TESHavokUtilities::FindCollidableRef(*object);
				auto* base = ref ? ref->GetBaseObject() : nullptr;
				if (IsRoad(base)) {
					a_road = true;
					if (g_roadsLogged < 16) {
						++g_roadsLogged;
						logger::info("Road snow exclusion: ref={:08X} model={} heightAboveLand={:.2f}",
							ref->GetFormID(), base->As<RE::TESObjectSTAT>()->GetModel(), hit);
					}
					return 255;
				}
			}
			if (!object || hit < low) {
				return 255;
			}

			return CapOver(hit);
		}

		uint8_t RoadCoverage(RE::TES* a_tes, int32_t a_cellX, int32_t a_cellY, float a_landZ, uint32_t& a_rays)
		{
			uint32_t hits = 1, points = 1;
			for (const float ox : { 0.25f, 0.75f }) {
				for (const float oy : { 0.25f, 0.75f }) {
					const RE::NiPoint3 at{ (static_cast<float>(a_cellX) + ox) * kTexelSize,
						(static_cast<float>(a_cellY) + oy) * kTexelSize, a_landZ };
					float landZ = a_landZ;
					if (!a_tes->GetLandHeight(at, landZ)) { landZ = a_landZ; }
					bool road = false;
					g_rayHitActor = false;
					CapFor(a_tes, at.x, at.y, landZ, road);
					++a_rays;
					if (g_rayHitActor) { continue; }
					++points;
					hits += road ? 1u : 0u;
				}
			}
			return static_cast<uint8_t>((hits * 255u + points / 2u) / points);
		}

		uint8_t RoadCoverage(RE::TES* a_tes, int32_t a_cellX, int32_t a_cellY, float a_landZ, const SceneCapture::Point& a_point, const SceneTops::Heights& a_heights)
		{
			uint32_t hits = 1, points = 1;
			for (uint32_t q = 0; a_point.quarters && q < 4; ++q) {
				const RE::NiPoint3 at{ (static_cast<float>(a_cellX) + (q < 2 ? 0.25f : 0.75f)) * kTexelSize,
					(static_cast<float>(a_cellY) + (q % 2 ? 0.75f : 0.25f)) * kTexelSize, a_landZ };
				float landZ = a_landZ;
				if (!a_tes->GetLandHeight(at, landZ)) { landZ = a_landZ; }
				const auto& spot = (*a_point.quarters)[q];
				++points;
				hits += SceneTops::Judge(spot, a_point.tile->Road(spot), landZ, a_heights) == SceneTops::Over::kRoad;
			}
			return static_cast<uint8_t>((hits * 255u + points / 2u) / points);
		}

		struct Sample
		{
			uint8_t roof{}, cap{ 255 };
			bool road{}, blocked{};
			const RE::hkpCollidable *roofObject{}, *capObject{};
		};

		Sample SampleAt(RE::TES* a_tes, float a_worldX, float a_worldY, float a_landZ, bool a_caps, uint32_t& a_rays)
		{
			Sample out;
			g_rayHitActor = false;
			out.roof = Occluded(a_tes, a_worldX, a_worldY, a_landZ, &out.roofObject) ? 255 : 0;
			++a_rays;
			if (a_caps) {
				out.cap = CapFor(a_tes, a_worldX, a_worldY, a_landZ, out.road);
				out.capObject = g_capObject;
				++a_rays;
			}
			out.blocked = g_rayHitActor;
			return out;
		}

		Sample SampleCell(RE::TES* a_tes, int32_t a_cellX, int32_t a_cellY, float a_landZ, bool a_caps, bool a_known, uint32_t& a_rays)
		{
			const auto centre = SampleAt(a_tes, (static_cast<float>(a_cellX) + 0.5f) * kTexelSize,
				(static_cast<float>(a_cellY) + 0.5f) * kTexelSize, a_landZ, a_caps, a_rays);
			if (!centre.blocked || a_known) { return centre; }
			for (const float ox : { 0.25f, 0.75f }) {
				for (const float oy : { 0.25f, 0.75f }) {
					const RE::NiPoint3 at{ (static_cast<float>(a_cellX) + ox) * kTexelSize,
						(static_cast<float>(a_cellY) + oy) * kTexelSize, a_landZ };
					float landZ = a_landZ;
					if (!a_tes->GetLandHeight(at, landZ)) { landZ = a_landZ; }
					const auto beside = SampleAt(a_tes, at.x, at.y, landZ, a_caps, a_rays);
					if (!beside.blocked) { return beside; }
				}
			}
			return centre;
		}

		void RememberRoad(int32_t x, int32_t y, uint8_t coverage, const char* a_via)
		{
			if (g_roadCache.Add(x, y, coverage)) {
				++g_revision;
				g_roadsDirty = true;
				if (Settings::logSnowCoverage) {
					const float distance = Reach(static_cast<float>(x - g_centreCellX), static_cast<float>(y - g_centreCellY)) * kTexelSize;
					g_changes.roads[RingOf(distance)]++;
					if (TakeLine(distance)) {
						logger::info("Shelter near change: road found by {}, share {}, {:.0f} units from the player at ({:.0f}, {:.0f}); snow clears at once",
							a_via, static_cast<int>(coverage), distance, (x + 0.5f) * kTexelSize, (y + 0.5f) * kTexelSize);
					}
				}
			}
		}

		void DiscoverRoads(RE::TES* tes, RE::PlayerCharacter* player, const RE::NiPoint3& position, float delta)
		{
			if (!Settings::excludeRoadSnow || !Settings::shelterMeshCap || delta <= 0) { return; }
			auto ahead = position;
			if (g_roadHavePosition) {
				const float dx = position.x - g_roadPreviousPosition.x, dy = position.y - g_roadPreviousPosition.y;
				const float distance = std::hypot(dx, dy);
				if (distance > 0.01f && distance < 256.0f) {
					const float lead = std::min(distance / delta * 2.0f, 1536.0f);
					ahead.x += dx / distance * lead; ahead.y += dy / distance * lead;
				}
			}
			g_roadPreviousPosition = position; g_roadHavePosition = true;
			if (g_roadCursor >= g_roadCandidates.size() && g_probeClock.now >= g_roadScanAt) {
				g_roadCandidates.clear(); g_roadCursor = 0;
				g_roadScanAt = g_probeClock.now + 0.5;
				static std::unordered_set<uint64_t> queued;
				queued.clear();
				constexpr size_t limit = 8192;
				tes->ForEachReferenceInRange(player, 6144.0f, [&](RE::TESObjectREFR* ref) {
					if (g_roadCandidates.size() >= limit) { return RE::BSContainer::ForEachResult::kStop; }
					if (!ref || ref->IsDisabled() || ref->IsMarkedForDeletion()) { return RE::BSContainer::ForEachResult::kContinue; }
					auto* root = ref->Get3D();
					if (!root || !IsRoad(ref->GetBaseObject())) { return RE::BSContainer::ForEachResult::kContinue; }
					const auto& bound = root->worldBound;
					if (!std::isfinite(bound.radius) || bound.radius <= 0 || bound.radius > 2048.0f ||
						!std::isfinite(bound.center.x) || !std::isfinite(bound.center.y)) { return RE::BSContainer::ForEachResult::kContinue; }
					const int32_t x0 = static_cast<int32_t>(std::floor((bound.center.x - bound.radius) / kTexelSize));
					const int32_t x1 = static_cast<int32_t>(std::floor((bound.center.x + bound.radius) / kTexelSize));
					const int32_t y0 = static_cast<int32_t>(std::floor((bound.center.y - bound.radius) / kTexelSize));
					const int32_t y1 = static_cast<int32_t>(std::floor((bound.center.y + bound.radius) / kTexelSize));
					for (int32_t y = y0; y <= y1 && g_roadCandidates.size() < limit; ++y) {
						for (int32_t x = x0; x <= x1 && g_roadCandidates.size() < limit; ++x) {
							if (g_roadCache.Contains(x, y)) { continue; }
							const auto i = RoadSnowMask::Cache<SnowCoverage::kTexels>::Index(x, y);
							if (g_roadLand[i].Matches(x, y) && g_roadRetryAt[i] > g_probeClock.now) { continue; }
							const uint64_t key = (uint64_t{static_cast<uint32_t>(x)} << 32) | static_cast<uint32_t>(y);
							if (queued.insert(key).second) { g_roadCandidates.push_back({x, y}); }
						}
					}
					return RE::BSContainer::ForEachResult::kContinue;
				});
				std::sort(g_roadCandidates.begin(), g_roadCandidates.end(), [&](const RoadCell& a, const RoadCell& b) {
					const auto distance = [&](const RoadCell& c) {
						const float x = (c.x + 0.5f) * kTexelSize - ahead.x, y = (c.y + 0.5f) * kTexelSize - ahead.y;
						return x * x + y * y;
					};
					return distance(a) < distance(b);
				});
			}
			uint32_t attempts = 0, rays = 0;
			const auto budget = static_cast<uint32_t>(Settings::roadSnowProbeBudget);
			while (g_roadCursor < g_roadCandidates.size() && attempts < budget && rays < budget) {
				const auto cell = g_roadCandidates[g_roadCursor++];
				if (g_roadCache.Contains(cell.x, cell.y)) { continue; }
				++attempts;
				RE::NiPoint3 probe{(cell.x + 0.5f) * kTexelSize, (cell.y + 0.5f) * kTexelSize, position.z};
				const auto i = RoadSnowMask::Cache<SnowCoverage::kTexels>::Index(cell.x, cell.y);
				auto& land = g_roadLand[i];
				float landZ{};
				if (!land.Get(cell.x, cell.y, landZ)) {
					Profiler::Tally(Profiler::Count::kShelterLandAttempts);
					if (!tes->GetLandHeight(probe, landZ)) {
						land.Miss(cell.x, cell.y, g_probeClock.now);
						g_roadRetryAt[i] = g_probeClock.now + 0.5;
						continue;
					}
					land.Store(cell.x, cell.y, landZ);
				}
				bool road = false;
				CapFor(tes, probe.x, probe.y, landZ, road); ++rays;
				g_roadRetryAt[i] = g_probeClock.now + 2.0;
				if (road) { RememberRoad(cell.x, cell.y, RoadCoverage(tes, cell.x, cell.y, landZ, rays), "the road scan"); }
			}
			Profiler::Tally(Profiler::Count::kShelterRays, rays);
		}

		void KeepRoads(int32_t a_baseX, int32_t a_baseY)
		{
			if (!g_roadsDirty) { return; }
			g_roadsDirty = false;
			RoadSnowMask::Keep<kTexels>(g_roadCache.Data(), g_roadKeepNext.data(), Settings::roadSnowMarginTexels, Settings::roadSnowSeamTexels,
				[&](uint32_t i) {
					const uint32_t tx = i & kMask, ty = i / kTexels;
					return g_roadCache.Contains(a_baseX + static_cast<int32_t>((tx - static_cast<uint32_t>(a_baseX)) & kMask),
						a_baseY + static_cast<int32_t>((ty - static_cast<uint32_t>(a_baseY)) & kMask));
				});
			for (uint32_t i = 0; i < kTexels * kTexels; ++i) {
				if (g_roadKeep[i] != g_roadKeepNext[i]) { g_capFilter.changed.Mark(i); }
			}
			g_roadKeep.swap(g_roadKeepNext);
		}

		bool ChooseSource()
		{
			const bool map = SceneCapture::Active();
			if (g_fromMap != map) {
				g_window.Start(map, map ? Window::kTotal : Window::CellsWithin(kRayReach / kTexelSize));
				logger::info("Shelter: floors, rocks and roads come from {}", map ? "the snow height map, with rays under anything higher" : "rays alone");
			}
			g_fromMap = map;
			return map;
		}

		void Compare(const Sample& a_ray, const Sample& a_map, const SceneCapture::Point& a_point, const RE::NiPoint3& a_at, float a_distance)
		{
			if (a_ray.blocked) { return; }
			++g_compared.cells;
			const char* what = nullptr;
			constexpr int slack = 26;
			if (a_ray.roof != a_map.roof) {
				++g_compared.rayRoof;
				what = "a roof only the ray meets";
			} else if (a_ray.road != a_map.road) {
				++g_compared.road;
				what = a_ray.road ? "a road only the ray meets" : "a road only the height map shows";
			} else if (a_ray.cap > a_map.cap + slack) {
				++g_compared.rayHigher;
				what = "a floor the ray puts higher, or not at all";
			} else if (a_ray.cap + slack < a_map.cap) {
				++g_compared.rayLower;
				what = "a floor the ray puts lower, or the height map lacks";
			}
			if (!what) {
				++g_compared.agree;
			} else if (TakeLine(a_distance)) {
				logger::info("Shelter compare: {}, {:.0f} units from the player at ({:.0f}, {:.0f}); ray cap {} roof {} on {}; height map cap {} on {}", what,
					a_distance, a_at.x, a_at.y, static_cast<int>(a_ray.cap), a_ray.roof != 0, Describe(a_ray.roof ? a_ray.roofObject : a_ray.capObject),
					static_cast<int>(a_map.cap), Describe(a_point));
			}
		}

		Spans Smooth(Filter& a_filter, const std::vector<uint8_t>& a_src, std::vector<uint8_t>& a_dst)
		{
			const auto started = Profiler::Ticks();
			const int  radius = std::clamp(Settings::shelterSeamTexels, 0, static_cast<int>(kTexels / 4));
			if (a_filter.radius != radius) {
				a_filter.radius = radius;
				a_filter.changed.MarkAll();
			}
			const auto written = BoxFilter::ApplyChanged<kTexels>(a_src.data(), a_dst.data(), a_filter.rowSums.data(), radius, a_filter.changed);
			a_filter.changed.Clear();
			Profiler::AddCpuTicks(Profiler::CpuScope::kShelterFilter, Profiler::Ticks() - started);
			return written;
		}
	}

	bool Ready()
	{
		return g_texture && g_srv && g_sampler;
	}

	bool Initialize()
	{
		if (g_failed || Ready()) {
			return Ready();
		}

		auto* device = globals::d3d::device;
		if (!device) {
			return false;
		}

		Allocate();

		D3D11_TEXTURE2D_DESC desc{};
		desc.Width = kTexels;
		desc.Height = kTexels;
		desc.MipLevels = 1;
		desc.ArraySize = 1;
		desc.Format = DXGI_FORMAT_R8_UNORM;
		desc.SampleDesc.Count = 1;
		desc.Usage = D3D11_USAGE_DEFAULT;
		desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;

		D3D11_SUBRESOURCE_DATA initial{};
		initial.pSysMem = g_capSmooth.data();
		initial.SysMemPitch = kTexels * sizeof(uint8_t);

		if (FAILED(device->CreateTexture2D(&desc, &initial, &g_texture))) {
			g_failed = true;
			logger::warn("Shelter: CreateTexture2D failed - the mesh cap is off");
			return false;
		}

		if (FAILED(device->CreateShaderResourceView(g_texture, nullptr, &g_srv))) {
			g_failed = true;
			logger::warn("Shelter: CreateShaderResourceView failed - the mesh cap is off");
			return false;
		}

		D3D11_SAMPLER_DESC samplerDesc{};
		samplerDesc.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
		samplerDesc.AddressU = D3D11_TEXTURE_ADDRESS_WRAP;
		samplerDesc.AddressV = D3D11_TEXTURE_ADDRESS_WRAP;
		samplerDesc.AddressW = D3D11_TEXTURE_ADDRESS_WRAP;
		samplerDesc.MaxLOD = D3D11_FLOAT32_MAX;

		if (FAILED(device->CreateSamplerState(&samplerDesc, &g_sampler))) {
			g_failed = true;
			logger::warn("Shelter: CreateSamplerState failed - the mesh cap is off");
			return false;
		}

		logger::info("Shelter ready: {}x{} texels over {} world units ({} per texel); 0.35s temporal response",
			kTexels, kTexels, kWorldSize, kTexelSize);
		return true;
	}

	ID3D11ShaderResourceView* View()
	{
		return Ready() ? g_srv : nullptr;
	}

	void BindDomain(ID3D11DeviceContext* a_context)
	{
		if (!a_context || !Ready()) {
			return;
		}
		a_context->DSSetShaderResources(kSlot, 1, &g_srv);
		a_context->DSSetSamplers(kSamplerSlot, 1, &g_sampler);
	}

	void UnbindDomain(ID3D11DeviceContext* a_context)
	{
		if (!a_context) {
			return;
		}
		ID3D11ShaderResourceView* nullSRV = nullptr;
		a_context->DSSetShaderResources(kSlot, 1, &nullSRV);
	}

	void Shutdown()
	{
		const auto drop = [](auto*& a_ptr) {
			if (a_ptr) {
				a_ptr->Release();
				a_ptr = nullptr;
			}
		};
		drop(g_srv);
		drop(g_sampler);
		drop(g_texture);
		g_failed = false;

		g_roofDisplay.clear();
		g_capDisplay.clear();
		g_roofVisible.clear();
		g_capVisible.clear();
		g_transition = false;
		g_fadeCells.Reset(0);
		g_cap.clear();
		g_capSmooth.clear();
		g_roadKeep.clear();
		g_roadKeepNext.clear();
		g_roadModels.clear();
		g_roadLand.clear();
		g_roadRetryAt.clear();
		g_roadCandidates.clear();
		g_roadCache.Reset();
		g_roadCursor = 0; g_roadScanAt = 0; g_roadHavePosition = false;
		g_raw.clear();
		g_smooth.clear();
		g_roofFilter = {};
		g_capFilter = {};
		g_window.Forget();
		SceneCapture::Forget();
		g_fill = Fill::kNone;
		g_landCache.clear();
		g_valued.clear();
		g_probeClock = {};
		g_allocated = false;
		g_haveCentre = false;
		g_capUpload.Clear();
		++g_revision;
	}

	void Reset()
	{
		if (!g_allocated) {
			return;
		}

		g_window.Recheck();
		g_refreshOwed = 0;
		g_fill = Fill::kNear;
		g_fillStarted = Steady::now();
		std::fill(g_landCache.begin(), g_landCache.end(), ShelterProbe::LandCell{});
		g_probeClock = {};

		std::fill(g_roadLand.begin(), g_roadLand.end(), ShelterProbe::LandCell{});
		std::fill(g_roadRetryAt.begin(), g_roadRetryAt.end(), 0.0);
		g_roadCandidates.clear();
		g_roadCursor = 0; g_roadScanAt = 0; g_roadHavePosition = false;

		g_roofFilter.changed.MarkAll();
		g_capFilter.changed.MarkAll();
		g_roadsDirty = true;
	}

	void ForgetWindow()
	{
		Reset();
		SceneCapture::Forget();
		if (!g_allocated) { return; }
		g_window.Forget();
		std::fill(g_valued.begin(), g_valued.end(), false);
		g_roadCache.Reset();
		g_roadModels.clear();
		std::fill(g_roadKeep.begin(), g_roadKeep.end(), uint8_t{255});
		g_roadsLogged = 0;
		std::fill(g_raw.begin(), g_raw.end(), static_cast<uint8_t>(0));
		std::fill(g_cap.begin(), g_cap.end(), static_cast<uint8_t>(255));
		std::fill(g_smooth.begin(), g_smooth.end(), 0);
		std::fill(g_roofDisplay.begin(), g_roofDisplay.end(), 0.0f);
		std::fill(g_roofVisible.begin(), g_roofVisible.end(), 0);
		std::fill(g_capSmooth.begin(), g_capSmooth.end(), 255);
		std::fill(g_capDisplay.begin(), g_capDisplay.end(), 255.0f);
		std::fill(g_capVisible.begin(), g_capVisible.end(), 255);
		g_fadeCells.Reset(static_cast<uint32_t>(g_raw.size()));
		g_transition = false;
		g_haveCentre = false;
		g_capUpload.MarkAll();
		++g_revision;
	}

	uint32_t Revision()
	{
		return g_revision;
	}

	float CapFadeStart()
	{
		return SceneCapture::Active() ? kMapFadeStart : kRayFadeStart;
	}

	float CapFadeEnd()
	{
		return SceneCapture::Active() ? kMapFadeEnd : kRayFadeEnd;
	}

	float CapAt(float a_worldX, float a_worldY)
	{

		if (!Settings::enableShelter || !Settings::shelterMeshCap || !g_allocated ||
			!g_haveCentre || g_capVisible.empty()) {
			return 1.0f;
		}

		const float u = (a_worldX / kWorldSize) * static_cast<float>(kTexels) - 0.5f;
		const float v = (a_worldY / kWorldSize) * static_cast<float>(kTexels) - 0.5f;

		const float u0f = std::floor(u);
		const float v0f = std::floor(v);

		const auto warp = [](float a_f) { return a_f * a_f * (3.0f - 2.0f * a_f); };
		const float fx = warp(u - u0f);
		const float fy = warp(v - v0f);

		const uint32_t x0 = static_cast<uint32_t>(static_cast<int32_t>(u0f)) & kMask;
		const uint32_t y0 = static_cast<uint32_t>(static_cast<int32_t>(v0f)) & kMask;
		const uint32_t x1 = (x0 + 1) & kMask;
		const uint32_t y1 = (y0 + 1) & kMask;

		const auto texel = [](uint32_t a_x, uint32_t a_y) {
			return static_cast<float>(
					   g_capSmooth[(static_cast<size_t>(a_y) * kTexels) + a_x]) /
			       255.0f;
		};

		const float top = texel(x0, y0) + (texel(x1, y0) - texel(x0, y0)) * fx;
		const float bottom = texel(x0, y1) + (texel(x1, y1) - texel(x0, y1)) * fx;
		float       cap = top + (bottom - top) * fy;

		float centreX = 0.0f, centreY = 0.0f, halfExtent = 0.0f;
		if (Clipmap::GetWindow(centreX, centreY, halfExtent)) {
			const float reach = std::max(std::fabs(a_worldX - centreX),
				std::fabs(a_worldY - centreY));
			const float release =
				std::clamp((reach - CapFadeStart()) / (CapFadeEnd() - CapFadeStart()), 0.0f, 1.0f);
			cap = cap + (1.0f - cap) * release;
		}

		return std::clamp(cap, 0.0f, 1.0f);
	}

	float AtCell(int32_t a_cellX, int32_t a_cellY)
	{
		if (!Settings::enableShelter || !g_allocated || !g_haveCentre) {
			return 0.0f;
		}

		const int32_t half = static_cast<int32_t>(kTexels / 2);
		if (std::abs(a_cellX - g_centreCellX) >= half ||
			std::abs(a_cellY - g_centreCellY) >= half) {
			return 0.0f;
		}

		const uint32_t tx = static_cast<uint32_t>(a_cellX) & kMask;
		const uint32_t ty = static_cast<uint32_t>(a_cellY) & kMask;
		return static_cast<float>(g_smooth[(static_cast<size_t>(ty) * kTexels) + tx]) *
			(1.0f / 255.0f);
	}

	uint32_t CombineCoverage(const uint8_t* source, uint8_t* output, int32_t baseX, int32_t baseY)
	{
		static_assert(kTexelSize == SnowCoverage::kTexelSize);
		const auto* roof = Settings::enableShelter && g_allocated && g_haveCentre ? g_smooth.data() : nullptr;
		const auto scaled = CoverageShelter::Combine<SnowCoverage::kTexels, kTexels>(source, output,
			baseX, baseY, roof, g_centreCellX, g_centreCellY);
		if (Settings::enableShelter && Settings::shelterMeshCap && Settings::excludeRoadSnow && g_allocated && g_haveCentre) {
			RoadSnowMask::KeepOnCoverage<kTexels>(g_roadKeep.data(), output);
		}
		return scaled;
	}

	void InvalidateCPU()
	{
		g_resetRequested.store(true, std::memory_order_release);
	}

	void UpdateCPU()
	{
		if (g_resetRequested.exchange(false, std::memory_order_acq_rel)) { ForgetWindow(); }
		if (!Settings::enableShelter || !Settings::enableSnowRaise) {
			return;
		}

		auto* player = globals::game::player;
		auto* tes = RE::TES::GetSingleton();
		if (!player || !tes) {
			return;
		}

		Allocate();

		const int64_t started = Profiler::Ticks();
		Profiler::Tally(Profiler::Count::kShelterCPUUpdates);

		const RE::NiPoint3 position = player->GetPosition();

		g_centreCellX = static_cast<int32_t>(std::floor(position.x / kTexelSize));
		g_centreCellY = static_cast<int32_t>(std::floor(position.y / kTexelSize));

		const bool caps = Settings::shelterMeshCap && !g_failed;
		static const uint32_t nearCells = Window::CellsWithin(kNearReach / kTexelSize);
		static const uint32_t nearRefreshCells = Window::CellsWithin(kNearRefreshReach / kTexelSize);
		const auto walkStarted = Profiler::Ticks();
		SceneCapture::Walk(position);
		Profiler::AddCpuTicks(Profiler::CpuScope::kSceneWalk, Profiler::Ticks() - walkStarted);
		const bool map = ChooseSource();
		const auto updateAt = Steady::now();
		bool nearEntered = false;
		if (g_window.Move(g_centreCellX, g_centreCellY, [&](uint32_t index, float distance) {
			const bool close = distance <= kNearReach / kTexelSize;
			nearEntered |= close;
			g_valued[index] = false;
			g_raw[index] = 0;
			g_roofDisplay[index] = 0.0f;
			if (g_roofVisible[index]) { g_roofFilter.changed.Mark(index); }
			g_roofVisible[index] = 0;
			const uint8_t cap = caps && (close || map) ? 0 : 255;
			if (g_capVisible[index] != cap) { g_capFilter.changed.Mark(index); }
			g_cap[index] = g_capVisible[index] = cap;
			g_capDisplay[index] = cap;
			g_roadsDirty |= g_roadCache.Data()[index] != 0;
		})) {
			++g_revision;
		}
		if (nearEntered) {
			g_fill = Fill::kNear;
			g_fillStarted = updateAt;
		}
		g_haveCentre = true;

		const int32_t baseX = g_centreCellX - static_cast<int32_t>(kTexels / 2);
		const int32_t baseY = g_centreCellY - static_cast<int32_t>(kTexels / 2);

		const uint32_t total = static_cast<uint32_t>(g_raw.size());

		const bool paused = globals::game::ui && globals::game::ui->GameIsPaused();
		const float delta = !paused && globals::game::deltaTime ? *globals::game::deltaTime : 0.0f;
		const auto refresh = g_probeClock.Advance(delta,
			static_cast<uint32_t>(std::max(Settings::shelterRefresh, 0)), total);
		if (!map) { DiscoverRoads(tes, player, position, !paused && delta > 0 && delta < 0.25f ? delta : 0.0f); }

		static uint32_t reportedRays = 0, roofChanges = 0, capChanges = 0;
		uint32_t landQueries = 0, cachedHeights = 0, landMisses = 0, rays = 0;
		using ShelterQueue::Reading;
		using ShelterQueue::Result;
		const auto centreOf = [&](int32_t cellX, int32_t cellY) {
			return RE::NiPoint3{ (static_cast<float>(cellX) + 0.5f) * kTexelSize, (static_cast<float>(cellY) + 0.5f) * kTexelSize, position.z };
		};
		const auto landAt = [&](uint32_t index, int32_t cellX, int32_t cellY, float& landZ) {
			auto& land = g_landCache[index];
			if (!land.CanRetry(cellX, cellY, g_probeClock.now)) { return Result::kWait; }
			if (land.Get(cellX, cellY, landZ)) {
				++cachedHeights;
				return Result::kDone;
			}
			++landQueries;
			if (!tes->GetLandHeight(centreOf(cellX, cellY), landZ)) {
				land.Miss(cellX, cellY, g_probeClock.now);
				++landMisses;
				return Result::kNoLand;
			}
			land.Store(cellX, cellY, landZ);
			return Result::kDone;
		};
		const auto take = [&](uint32_t index, const RE::NiPoint3& at, const Sample& sample, const auto& describeRoof, const auto& describeCap) {
			const float distance = Reach(at.x - position.x, at.y - position.y);
			const bool  valued = g_valued[index];
			bool        changed = false;
			g_valued[index] = true;
			if (g_raw[index] != sample.roof) {
				NoteChange("roof", !valued, distance, g_raw[index], sample.roof, at, describeRoof);
				g_raw[index] = sample.roof;
				++roofChanges;
				changed = true;
			}
			if (caps && g_cap[index] != sample.cap) {
				if (valued || g_cap[index] != 0) { NoteChange("cap", !valued, distance, g_cap[index], sample.cap, at, describeCap); }
				g_cap[index] = sample.cap;
				++capChanges;
				changed = true;
			}
			if (!changed) { return; }
			if (distance >= Settings::snowRaiseDistance) {
				if (g_roofVisible[index] != sample.roof) { g_roofFilter.changed.Mark(index); }
				if (g_capVisible[index] != g_cap[index]) { g_capFilter.changed.Mark(index); }
				g_roofDisplay[index] = g_roofVisible[index] = g_raw[index];
				g_capDisplay[index] = g_capVisible[index] = g_cap[index];
			} else {
				g_fadeCells.Activate(index);
				g_transition = true;
			}
		};
		const auto heights = HeightsNow(caps);
		const auto readMap = [&](uint32_t index, int32_t cellX, int32_t cellY, const SceneCapture::Point& point, Sample& sample, uint8_t& road) {
			if (!point.spot.object) { return Reading::kKnown; }
			float landZ = 0.0f;
			if (const auto land = landAt(index, cellX, cellY, landZ); land != Result::kDone) {
				return land == Result::kWait ? Reading::kWait : Reading::kNoLand;
			}
			switch (SceneTops::Judge(point.spot, point.road, landZ, heights)) {
			case SceneTops::Over::kOpen:
				break;
			case SceneTops::Over::kFloor:
				sample.cap = CapOver(point.spot.top - landZ);
				break;
			case SceneTops::Over::kRoad:
				sample.road = true;
				road = RoadCoverage(tes, cellX, cellY, landZ, point, heights);
				break;
			case SceneTops::Over::kUnsure:
				return Reading::kProbe;
			}
			return Reading::kKnown;
		};
		const auto read = [&](uint32_t index, int32_t cellX, int32_t cellY) {
			const auto point = SceneCapture::At(cellX, cellY);
			if (!point.known) { return Reading::kLater; }
			Sample     sample;
			uint8_t    road = 0;
			const auto reading = readMap(index, cellX, cellY, point, sample, road);
			if (reading == Reading::kKnown) {
				if (sample.road) { RememberRoad(cellX, cellY, road, "the height map"); }
				const auto describe = [&] { return Describe(point); };
				take(index, centreOf(cellX, cellY), sample, describe, describe);
			}
			return reading;
		};
		const int32_t snowReach = SnowNear::Reach(Settings::shelterSeamTexels, Settings::snowSeamTexels,
			caps && Settings::excludeRoadSnow, Settings::roadSnowMarginTexels, Settings::roadSnowSeamTexels);
		const auto probe = [&](uint32_t index, int32_t cellX, int32_t cellY, bool known) {
			SceneCapture::Point point;
			Sample              mapped;
			uint8_t             mappedRoad = 0;
			bool                compare = false;
			if (map && known) {
				point = SceneCapture::At(cellX, cellY);
				compare = point.known && readMap(index, cellX, cellY, point, mapped, mappedRoad) == Reading::kKnown;
				if (compare && !Settings::logSnowCoverage) { return Result::kDone; }
			}
			if (!compare && SnowNear::SkipsRefresh(Settings::shelterRefreshSnowOnly, known, [&] { return SnowCoverage::MayHaveSnowNear(cellX, cellY, snowReach); })) {
				return Result::kDone;
			}

			float landZ = 0.0f;
			if (const auto land = landAt(index, cellX, cellY, landZ); land != Result::kDone) { return land; }
			const auto at = centreOf(cellX, cellY);
			const auto sample = SampleCell(tes, cellX, cellY, landZ, caps, known, rays);
			if (compare) {
				Compare(sample, mapped, point, at, Reach(at.x - position.x, at.y - position.y));
				return Result::kDone;
			}
			if (sample.blocked) {
				++g_changes.actors;
				if (known) { return Result::kDone; }
			}
			if (map && !known) {
				++g_unsure;
				g_unsureRoofs += sample.roof != 0;
			}
			if (sample.road && !g_roadCache.Contains(cellX, cellY)) {
				RememberRoad(cellX, cellY, RoadCoverage(tes, cellX, cellY, landZ, rays), "the sweep");
			}
			take(index, at, sample, [&] { return "ray " + Describe(sample.roofObject); }, [&] { return "ray " + Describe(sample.capObject); });
			return Result::kDone;
		};

		const double elapsed = g_lastUpdate == Steady::time_point{} ? 1.0 / 60.0 :
			std::chrono::duration<double>(updateAt - g_lastUpdate).count();
		g_lastUpdate = updateAt;
		const auto budget = static_cast<uint32_t>(std::max(Settings::shelterBudget, 1));
		const uint32_t cells = g_allowance.Take(elapsed, std::max(budget / (caps ? 2u : 1u), 1u));
		g_refreshOwed = std::min(g_refreshOwed + refresh.cells, total);
		if (refresh.due) { g_window.Retry(); }

		const auto rush = g_fill == Fill::kNone ? kMoveRush : kFillRush;
		if (map) {
			for (const auto& place : SceneCapture::TakeChanged()) { g_window.Reread(place.x, place.y); }
			g_window.ReadCells(cells * kReadsPerProbe * rush, read);
		}
		const bool filling = map ? g_fill != Fill::kNone : g_fill == Fill::kNear;
		g_window.Update(cells, filling ? kFillRush : kMoveRush, map && filling ? total : nearCells, nearRefreshCells, g_refreshOwed, probe);

		const auto covered = [&](int32_t reach) {
			return !map || SceneCapture::Covers(g_centreCellX - reach, g_centreCellY - reach, g_centreCellX + reach, g_centreCellY + reach);
		};
		if (g_fill == Fill::kNear && g_window.Reached(nearCells) && covered(static_cast<int32_t>(kNearReach / kTexelSize))) {
			g_fill = Fill::kAll;
			logger::info("Shelter: ground within {:.0f} units known after {:.2f} s", kNearReach,
				std::chrono::duration<double>(Steady::now() - g_fillStarted).count());
		} else if (g_fill == Fill::kAll && g_window.Reached(total) && covered(static_cast<int32_t>(kTexels / 2) - 1)) {
			g_fill = Fill::kNone;
			logger::info("Shelter: the whole window known after {:.1f} s",
				std::chrono::duration<double>(Steady::now() - g_fillStarted).count());
		}
		if (g_fill == Fill::kNone) { g_nearestQueued = std::min(g_nearestQueued, g_window.NearestQueued() * kTexelSize); }

		Profiler::Tally(Profiler::Count::kShelterLandAttempts, landQueries);
		Profiler::Tally(Profiler::Count::kShelterLandCached, cachedHeights);
		Profiler::Tally(Profiler::Count::kShelterLandMisses, landMisses);
		Profiler::Tally(Profiler::Count::kShelterRays, rays);

		if (g_transition) {
			const float alpha = ShelterTransition::Alpha(delta);
			bool pending = false;
			const auto visited = g_fadeCells.Advance([&](uint32_t i) {
				bool cellPending = ShelterTransition::Advance(g_roofDisplay[i], g_raw[i], alpha);
				cellPending |= ShelterTransition::Advance(g_capDisplay[i], g_cap[i], alpha);
				pending |= cellPending;
				const auto roof = static_cast<uint8_t>(g_roofDisplay[i] + 0.5f);
				const auto cap = static_cast<uint8_t>(g_capDisplay[i] + 0.5f);
				if (roof != g_roofVisible[i]) { g_roofFilter.changed.Mark(i); }
				if (cap != g_capVisible[i]) { g_capFilter.changed.Mark(i); }
				g_roofVisible[i] = roof;
				g_capVisible[i] = cap;
				return cellPending;
			});
			Profiler::Tally(Profiler::Count::kShelterFadeVisited, visited);
			Profiler::Tally(Profiler::Count::kShelterFadeFull, total);
			g_transition = pending;
		}

		if (g_roofFilter.changed.Any()) {
			Smooth(g_roofFilter, g_roofVisible, g_smooth);
			++g_revision;
		}

		KeepRoads(baseX, baseY);
		if (g_capFilter.changed.Any() && Settings::shelterMeshCap && !g_failed) {
			const auto written = Smooth(g_capFilter, g_capVisible, g_capSmooth);
			if (Settings::excludeRoadSnow) {
				written.Each([](uint32_t row, uint32_t first, uint32_t last) {
					for (uint32_t i = row * kTexels + first; i <= row * kTexels + last; ++i) { g_capSmooth[i] = std::min(g_capSmooth[i], g_roadKeep[i]); }
				});
			}
			g_capUpload.Add(written);
		}

		reportedRays += rays;
		static auto reportAt = std::chrono::steady_clock::now();
		const auto now = std::chrono::steady_clock::now();
		if (now - reportAt >= std::chrono::seconds(5)) {
			if (Settings::logSnowCoverage) {
				logger::info("Shelter transitions: {} rays, {} roof target changes, {} cap target changes; blending={}",
					reportedRays, roofChanges, capChanges, g_transition);
				logger::info("Shelter changes under 512/1024/2048/4096/7936/further units: new cells {}, known ones {}, roads {}; rays stopped by an actor {}",
					RingCounts(g_changes.entered), RingCounts(g_changes.refreshed), RingCounts(g_changes.roads), g_changes.actors);
				if (map) {
					SceneCapture::Report();
					logger::info("Shelter compare: {} settled cells checked by rays, {} agree; a roof only the ray meets {}, floor higher or missing by the ray {}, "
								 "lower {}, road on one side only {}; {} cells left to rays, {} of them roofed",
						g_compared.cells, g_compared.agree, g_compared.rayRoof, g_compared.rayHigher, g_compared.rayLower, g_compared.road, g_unsure, g_unsureRoofs);
				}
				g_compared = {};
				g_unsure = g_unsureRoofs = 0;
				logger::info("Shelter queue: {}", std::isfinite(g_nearestQueued) ?
					std::format("nearest unchecked ground {:.0f} units away", g_nearestQueued) :
					std::string("never behind"));
				g_changes = {};
				g_changeLines = 0;
			}
			g_nearestQueued = std::numeric_limits<float>::infinity();
			reportedRays = roofChanges = capChanges = 0;
			reportAt = now;
		}
		Profiler::AddCpuTicks(Profiler::CpuScope::kShelter, Profiler::Ticks() - started);
	}

	void Upload()
	{
		if (g_resetRequested.exchange(false, std::memory_order_acq_rel)) { ForgetWindow(); }
		if (!Settings::enableShelter || !Settings::enableSnowRaise) { return; }
		const auto drawStarted = Profiler::Ticks();
		SceneCapture::Draw();
		Profiler::AddCpuTicks(Profiler::CpuScope::kSceneDraw, Profiler::Ticks() - drawStarted);
		if (!Settings::shelterMeshCap) { return; }
		const auto started = Profiler::Ticks();
		if (auto* context = globals::d3d::context; Initialize() && context && g_capUpload.Any()) {
			uint32_t left = kTexels, right = 0, top = kTexels, bottom = 0;
			g_capUpload.Each([&](uint32_t row, uint32_t first, uint32_t last) {
				left = std::min(left, first);
				right = std::max(right, last);
				top = std::min(top, row);
				bottom = std::max(bottom, row);
			});
			const D3D11_BOX box{ left, top, 0, right + 1, bottom + 1, 1 };
			context->UpdateSubresource(g_texture, 0, &box, g_capSmooth.data() + static_cast<size_t>(top) * kTexels + left, kTexels, 0);
			g_capUpload.Clear();
			Profiler::Tally(Profiler::Count::kShelterUploads);
		}
		Profiler::AddCpuTicks(Profiler::CpuScope::kShelterUpload, Profiler::Ticks() - started);
	}
}
