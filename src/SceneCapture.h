// SPDX-License-Identifier: GPL-3.0-only
// Copyright (c) 2026 NearMidnightNow (NMN).

#pragma once

#include "SceneTops.h"

#include <array>
#include <cstdint>
#include <vector>

namespace SceneCapture
{
	inline constexpr int32_t kReach = 2;

	bool Active();

	void Walk(const RE::NiPoint3& a_player);

	void Draw();

	void Forget();

	struct Point
	{
		bool                                    known{};
		SceneTops::Spot                         spot{};
		bool                                    road{};
		const std::array<SceneTops::Spot, 4>*   quarters{};
		const SceneTops::Tile*                  tile{};
	};
	Point At(int32_t a_x, int32_t a_y);

	bool Covers(int32_t a_x0, int32_t a_y0, int32_t a_x1, int32_t a_y1);

	// guessed: what the map said of the place before, if anything, came from a cell still loading.
	struct Place { int32_t x, y; bool guessed; };
	std::vector<Place> TakeChanged();

	void Report();
}
