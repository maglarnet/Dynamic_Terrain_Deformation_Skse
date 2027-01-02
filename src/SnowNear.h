// SPDX-License-Identifier: GPL-3.0-only
// Copyright (c) 2026 NearMidnightNow (NMN).

#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>

namespace SnowNear
{
	// Cells round a roof, floor or road whose snow it can change: the seams it is smoothed
	// over, how far a road clears or is cut back, the snow's own seam, and one for filtering in the shader.
	inline int32_t Reach(int32_t a_shelterSeam, int32_t a_snowSeam, bool a_roads, float a_roadMargin, int32_t a_roadSeam)
	{
		const int32_t road = a_roads ? static_cast<int32_t>(std::ceil(std::abs(a_roadMargin))) + std::max(a_roadSeam, 0) : 0;
		return std::max(std::max(a_shelterSeam, 0), road) + std::max(a_snowSeam, 0) + 1;
	}

	// False only when every cell within a_reach has been looked at and none has snow.
	template <uint32_t N>
	bool Any(const uint8_t* a_snow, const int32_t* a_filledX, const int32_t* a_filledY, int32_t a_x, int32_t a_y, int32_t a_reach)
	{
		static_assert((N & (N - 1)) == 0);
		constexpr uint32_t mask = N - 1;
		if (a_reach > static_cast<int32_t>(N / 4)) { return true; }
		for (int32_t y = a_y - a_reach; y <= a_y + a_reach; ++y) {
			for (int32_t x = a_x - a_reach; x <= a_x + a_reach; ++x) {
				const size_t i = static_cast<size_t>(static_cast<uint32_t>(y) & mask) * N + (static_cast<uint32_t>(x) & mask);
				if (a_filledX[i] != x || a_filledY[i] != y || a_snow[i] != 0) { return true; }
			}
		}
		return false;
	}

	// A cell is always looked at the first time. Only the looks after that may be left out.
	template <class AnyNear>
	bool SkipsRefresh(bool a_enabled, bool a_known, AnyNear&& a_anyNear)
	{
		return a_enabled && a_known && !a_anyNear();
	}
}
