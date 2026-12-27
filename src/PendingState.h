// SPDX-License-Identifier: GPL-3.0-only
// Copyright (c) 2026 NearMidnightNow (NMN).
#pragma once
#include <d3d11.h>
#include <cstdint>

namespace PendingState
{
	inline constexpr uint32_t kTargetsPending = 0x1;
	inline constexpr uint32_t kTopologyPending = 0x800;

	inline bool IntoTextureTile(ID3D11DeviceContext* context, uint32_t pending)
	{
		ID3D11RenderTargetView* targets[2]{};
		ID3D11DepthStencilView* depth{};
		context->OMGetRenderTargets(2, targets, &depth);

		bool tile = false;
		if (!depth && targets[0]) {
			tile = (pending & kTargetsPending) == 0;
			if (!tile && targets[1]) {
				ID3D11Resource* first{};
				ID3D11Resource* second{};
				targets[0]->GetResource(&first);
				targets[1]->GetResource(&second);
				tile = first == second;
				if (first) { first->Release(); }
				if (second) { second->Release(); }
			}
		}

		for (auto* target : targets) {
			if (target) { target->Release(); }
		}
		if (depth) { depth->Release(); }
		return tile;
	}

	inline bool SettleTopology(ID3D11DeviceContext* context, uint32_t& pending, D3D11_PRIMITIVE_TOPOLOGY& engine)
	{
		if ((pending & kTopologyPending) == 0 && engine == D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST) {
			return false;
		}
		context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
		engine = D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST;
		pending &= ~kTopologyPending;
		return true;
	}
}
