// SPDX-License-Identifier: GPL-3.0-only
// Copyright (c) 2026 NearMidnightNow (NMN).

#pragma once

#include "ShaderReflection.h"

namespace RE { class BSGeometry; }

namespace Tessellation
{

	inline constexpr uint32_t kMaterialSlot = 11;


	enum class Mode
	{
		kLandscape,

		kStaticProbe,


		kBloodDecal,
		kAuthoredSnow,
	};

	bool WantsDisplacement(Mode a_mode);
	bool WantsSubdivision(Mode a_mode);

	struct DrawMaterial
	{

		int revealLayer{ -1 };


		int snowLayer{ -1 };

		float strengthScale{ 1.0f };

		float dentMin[4]{};
		float dentMax[4]{};

	};

	bool BeginDraw(uint64_t a_vertexDesc, const Reflection::Signature& a_signature,
		Mode a_mode, const DrawMaterial& a_material);

	void EndDraw();

	bool Active();

	ID3D11RasterizerState* RasterizerFor(ID3D11DeviceContext*, ID3D11RasterizerState*);

	void Reset();
	void Rebuild();
	void PrepareFrame();
}
