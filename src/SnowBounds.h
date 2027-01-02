// SPDX-License-Identifier: GPL-3.0-only
// Copyright (c) 2026 NearMidnightNow (NMN).

#pragma once

#include "BoundsLedger.h"

namespace RE
{
	class BSGeometry;
}

// Snow is raised on the graphics card, so the game's own bounds do not know of it. Whatever leaves out hidden
// objects by their bounds then finds the land hidden behind its own snow. This widens the bounds to fit.
namespace SnowBounds
{
	// Once a frame, after the game's update and before anything is culled. Bounds change here and in Release alone,
	// so all passes of a frame see the same ones.
	void Update(bool a_land);

	// Gives every shape its own bounds back.
	void Release();

	// Widened from the next frame on, for as long as its cell is loaded or it goes on being drawn.
	void NoteLand(RE::BSGeometry* a_geometry);
	// Widened from the next frame on, for as long as AuthoredSnow holds the mesh.
	void NoteMesh(RE::BSGeometry* a_geometry);

	// The radii the shape has without the snow.
	BoundsLedger::Radii Own(const RE::BSGeometry& a_geometry);
}
