// SPDX-License-Identifier: GPL-3.0-only
// Copyright (c) 2026 NearMidnightNow (NMN).

#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

namespace ShelterTransition
{
	inline float Alpha(float dt)
	{
		if (!std::isfinite(dt) || dt <= 0.0f) { return 0.0f; }
		return -std::expm1(-std::min(dt, 0.1f) / 0.35f);
	}

	inline bool Advance(float& value, uint8_t target, float alpha)
	{
		value += (static_cast<float>(target) - value) * alpha;
		if (std::abs(value - target) < 0.01f) {
			value = target;
			return false;
		}
		return true;
	}

	// What ground shows until it is checked: its full snow, or none where the check is soon to come.
	inline uint8_t InitialCap(bool a_flat, bool a_checkedSoon)
	{
		return a_flat && a_checkedSoon ? 0 : 255;
	}

	// The first answer for a cell corrects a guess, so it shows at once; a later one is a real change and fades.
	inline bool ShowsAtOnce(bool a_checkedBefore, bool a_firstAtOnce, bool a_outOfSight)
	{
		return a_outOfSight || (a_firstAtOnce && !a_checkedBefore);
	}

	// Has the places the height map reads otherwise now looked at again. Where it had only guessed before,
	// the next answer counts as the first one.
	template <class Window, class Places>
	void TakeChanges(Window& a_window, std::vector<bool>& a_checked, const Places& a_places)
	{
		for (const auto& place : a_places) {
			if (a_window.Reread(place.x, place.y) && place.guessed) { a_checked[Window::Index(place.x, place.y)] = false; }
		}
	}
}
