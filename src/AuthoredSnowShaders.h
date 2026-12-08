// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include <algorithm>
#include <format>
#include <string>

#include "Clipmap.h"
#include "MeshSnowSurface.h"
#include "Settings.h"

namespace AuthoredSnowShaders {
    inline std::string Source() {
        const bool coarse = Clipmap::LevelCount() > 1;
        std::string out = std::format(R"(
cbuffer ClipmapWindow : register(b{0}) {{ float4 Window; float4 Raise; float4 Window1; }};
cbuffer MeshDentBounds : register(b11) {{ float4 DentMin; float4 DentMax; }};
Texture2D<float> ClipmapHeight : register(t0);
Texture2D<float> ClipmapHeight1 : register(t{1});
Texture2D<float> ClipmapSurface : register(t{2});
Texture2D<float> ClipmapSurface1 : register(t{3});
SamplerState ClipmapSampler : register(s0);
Texture2D<uint> FieldActivity : register(t{4});
Texture2D<uint> FieldActivity1 : register(t{5});
static const float kFieldTexels = {6:.1f}f;
static const float kFieldWorld0 = {7:.4f}f;
static const float kFieldWorld1 = {8:.4f}f;
static const float kActivityCell0 = {9:.4f}f;
static const float kActivityCell1 = {10:.4f}f;
static const int kActivityMask = {11};
static const float kSurfaceBand = {12:.4f}f;
static const bool kCoarseLevel = {13};
static const float kMeshBoundDepth = {14:.4f}f;
static const float kMeshLevelScale = {15:.1f}f;
)",
            Clipmap::kParamsSlot, Clipmap::kLevel1Slot, Clipmap::kSurfaceSlot, Clipmap::kSurfaceSlot + 1,
            Clipmap::kActivitySlot, Clipmap::kActivity1Slot, float(Clipmap::kTexels), Clipmap::WorldSizeFor(0),
            Clipmap::WorldSizeFor(1), Clipmap::CellSizeFor(0) * float(Clipmap::kActivityRatio),
            Clipmap::CellSizeFor(1) * float(Clipmap::kActivityRatio), Clipmap::kActivityTexels - 1,
            Settings::meshSnowHeightBand, coarse ? "true" : "false",
            std::max(Settings::tessellationBoundDepth, 1e-4f), Clipmap::kLevelScale);
        out += MeshSnowSurface::hlsl;
        out += R"(
float InWindow(float2 xy, float4 window) {
 const float2 from = abs(xy - window.xy);
 return 1.0f - saturate((max(from.x, from.y) - window.z) / max(window.w - window.z, 1e-3f));
}
float BoxReachMin(float2 lo, float2 hi, float2 centre) {
 const float2 dMin = max(float2(0.0f, 0.0f), max(lo - centre, centre - hi));
 return max(dMin.x, dMin.y);
}
float BoxInWindow(float2 lo, float2 hi, float4 window) {
 return 1.0f - saturate((BoxReachMin(lo, hi, window.xy) - window.z) / max(window.w - window.z, 1e-3f));
}
float Displacement(float3 relativePosition) {
 const float3 p = relativePosition + CameraPosAdjust.xyz;
 const float inWindow = InWindow(p.xy, Window);
 const bool hasCoarse = kCoarseLevel && Raise.w > 0.5f;
 const float inWindow1 = hasCoarse ? InWindow(p.xy, Window1) : 0.0f;
 float fine = 0.0f, coarse = 0.0f;
 [branch] if (inWindow > 0.0f) {
  fine = GatedField(ClipmapHeight, ClipmapSurface, ClipmapSampler, p.xy / kFieldWorld0, kFieldTexels, p.z, kSurfaceBand, false);
 }
 [branch] if (hasCoarse && inWindow < 1.0f && inWindow1 > 0.0f) {
  coarse = GatedField(ClipmapHeight1, ClipmapSurface1, ClipmapSampler, p.xy / kFieldWorld1, kFieldTexels, p.z, kSurfaceBand, false);
 }
 return hasCoarse ? lerp(coarse, fine, inWindow) * inWindow1 : fine * inWindow;
}
float SnowRaise(float3 p) { return 0; }
float SurfaceOffset(float3 p) { return Displacement(p); }
float TileActivityClamped(Texture2D<uint> map, float cell, float2 lo, float2 hi, float4 win, out bool overflow) {
 overflow = false;
 const float2 cLo = max(lo, win.xy - win.w);
 const float2 cHi = min(hi, win.xy + win.w);
 if (any(cLo > cHi)) return 0.0f;
 const int2 a = int2(floor(cLo / cell)), b = int2(floor(cHi / cell));
 if (any(b - a > 11)) {
  overflow = true;
  return kMeshBoundDepth;
 }
 float activity = 0;
 [loop] for (int y = a.y; y <= b.y; ++y) {
  [loop] for (int x = a.x; x <= b.x; ++x) activity = max(activity, asfloat(map.Load(int3(int2(x, y) & kActivityMask, 0))));
 }
 return activity;
}
float MeshActivity(float2 lo, float2 hi) {
 const bool hasCoarse = kCoarseLevel && Raise.w > 0.5f;
 float activity = 0.0f;
 if (BoxReachMin(lo, hi, Window.xy) < Window.w) {
  bool overflow0 = false;
  const float a0 = TileActivityClamped(FieldActivity, kActivityCell0, lo, hi, Window, overflow0);
  if (!overflow0) {
   activity = max(activity, a0);
  } else if (hasCoarse) {
   bool overflow1 = false;
   activity = max(activity, TileActivityClamped(FieldActivity1, kActivityCell1, lo, hi, Window, overflow1));
  } else {
   return kMeshBoundDepth;
  }
 }
 if (hasCoarse && BoxReachMin(lo, hi, Window1.xy) < Window1.w) {
  const float2 dMax0 = max(abs(lo - Window.xy), abs(hi - Window.xy));
  if (max(dMax0.x, dMax0.y) > Window.z) {
   bool overflow1 = false;
   activity = max(activity, TileActivityClamped(FieldActivity1, kActivityCell1, lo, hi, Window1, overflow1));
  }
 }
 return activity;
}
float MeshDetail(float len, float2 lo, float2 hi) {
 const bool hasCoarse = kCoarseLevel && Raise.w > 0.5f;
 const float away = 1.0f - BoxInWindow(lo, hi, Window);
 const float within = hasCoarse ? BoxInWindow(lo, hi, Window1) : 1.0f - away;
 if (within <= 0.0f) return 1.0f;
 const float spacing = kTargetSpacing * lerp(1.0f, kMeshLevelScale, away);
 const float active = saturate(MeshActivity(lo, hi) / kMeshBoundDepth) * within;
 return lerp(1.0f, clamp(len / spacing, 1.0f, kMaxTess), active);
}
bool BoxHitsDent(float3 loW, float3 hiW) {
 if (DentMin.w <= 0.5f) return true;
 return !any(hiW < DentMin.xyz) && !any(loW > DentMax.xyz);
}
float MeshEdge(float3 a, float3 b) {
 const bool swap = (a.x > b.x) || (a.x == b.x && (a.y > b.y || (a.y == b.y && a.z > b.z)));
 const float3 pA = swap ? b : a, pB = swap ? a : b;
 const float3 aW = pA + CameraPosAdjust.xyz, bW = pB + CameraPosAdjust.xyz;
 const float3 loW = min(aW, bW), hiW = max(aW, bW);
 if (!BoxHitsDent(loW, hiW)) return 1.0f;
 return MeshDetail(length(pB - pA), loW.xy, hiW.xy);
}
)";
        return out;
    }
}
