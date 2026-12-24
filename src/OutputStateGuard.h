// SPDX-License-Identifier: GPL-3.0-only
// Copyright (c) 2026 NearMidnightNow (NMN).

#pragma once

#include <d3d11.h>

#include <algorithm>
#include <iterator>

class OutputStateGuard
{
public:
	explicit OutputStateGuard(ID3D11DeviceContext* a_context) :
		_context(a_context)
	{
		_context->OMGetRenderTargetsAndUnorderedAccessViews(kTargets, _targets, &_depth, 0, D3D11_PS_CS_UAV_REGISTER_COUNT, _outputs);
		_context->OMGetDepthStencilState(&_depthState, &_stencil);
		_context->OMGetBlendState(&_blend, _factor, &_mask);
		_context->RSGetState(&_raster);
		_viewportCount = static_cast<UINT>(std::size(_viewports));
		_context->RSGetViewports(&_viewportCount, _viewports);
		_context->IAGetVertexBuffers(0, 2, _vertices, _strides, _offsets);
		_context->IAGetIndexBuffer(&_indices, &_indexFormat, &_indexOffset);
		_context->IAGetPrimitiveTopology(&_topology);
		_context->IAGetInputLayout(&_layout);
		_vertexInstanceCount = _pixelInstanceCount = kInstances;
		_context->VSGetShader(&_vertexShader, _vertexInstances, &_vertexInstanceCount);
		_context->PSGetShader(&_pixelShader, _pixelInstances, &_pixelInstanceCount);
		_context->GSGetShader(&_geometryShader, nullptr, nullptr);
		_context->HSGetShader(&_hullShader, nullptr, nullptr);
		_context->DSGetShader(&_domainShader, nullptr, nullptr);
		_context->VSGetConstantBuffers(0, 1, &_constants);
	}

	~OutputStateGuard()
	{
		UINT first = 0;
		while (first < kTargets && !_outputs[first]) { ++first; }
		if (first < kTargets) {
			UINT keep[kTargets];
			std::fill(std::begin(keep), std::end(keep), static_cast<UINT>(-1));
			_context->OMSetRenderTargetsAndUnorderedAccessViews(first, _targets, _depth, first, kTargets - first, _outputs + first, keep);
		} else {
			_context->OMSetRenderTargets(kTargets, _targets, _depth);
		}
		_context->OMSetDepthStencilState(_depthState, _stencil);
		_context->OMSetBlendState(_blend, _factor, _mask);
		_context->RSSetState(_raster);
		_context->RSSetViewports(_viewportCount, _viewportCount ? _viewports : nullptr);
		_context->IASetVertexBuffers(0, 2, _vertices, _strides, _offsets);
		_context->IASetIndexBuffer(_indices, _indexFormat, _indexOffset);
		_context->IASetPrimitiveTopology(_topology);
		_context->IASetInputLayout(_layout);
		_context->VSSetShader(_vertexShader, _vertexInstances, _vertexInstanceCount);
		_context->PSSetShader(_pixelShader, _pixelInstances, _pixelInstanceCount);
		_context->GSSetShader(_geometryShader, nullptr, 0);
		_context->HSSetShader(_hullShader, nullptr, 0);
		_context->DSSetShader(_domainShader, nullptr, 0);
		_context->VSSetConstantBuffers(0, 1, &_constants);

		for (auto* view : _targets) { Drop(view); }
		for (auto* view : _outputs) { Drop(view); }
		for (auto* buffer : _vertices) { Drop(buffer); }
		for (UINT i = 0; i < std::min(_vertexInstanceCount, kInstances); ++i) { Drop(_vertexInstances[i]); }
		for (UINT i = 0; i < std::min(_pixelInstanceCount, kInstances); ++i) { Drop(_pixelInstances[i]); }
		Drop(_depth);
		Drop(_depthState);
		Drop(_blend);
		Drop(_raster);
		Drop(_indices);
		Drop(_layout);
		Drop(_vertexShader);
		Drop(_pixelShader);
		Drop(_geometryShader);
		Drop(_hullShader);
		Drop(_domainShader);
		Drop(_constants);
	}

	OutputStateGuard(const OutputStateGuard&) = delete;
	OutputStateGuard& operator=(const OutputStateGuard&) = delete;

private:
	static constexpr UINT kTargets = D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT;
	static constexpr UINT kInstances = 256;

	static void Drop(IUnknown* a_object)
	{
		if (a_object) { a_object->Release(); }
	}

	ID3D11DeviceContext*       _context{};
	ID3D11RenderTargetView*    _targets[kTargets]{};
	ID3D11UnorderedAccessView* _outputs[D3D11_PS_CS_UAV_REGISTER_COUNT]{};
	ID3D11DepthStencilView*    _depth{};
	ID3D11DepthStencilState*   _depthState{};
	ID3D11BlendState*          _blend{};
	ID3D11RasterizerState*     _raster{};
	ID3D11InputLayout*         _layout{};
	ID3D11VertexShader*        _vertexShader{};
	ID3D11PixelShader*         _pixelShader{};
	ID3D11GeometryShader*      _geometryShader{};
	ID3D11HullShader*          _hullShader{};
	ID3D11DomainShader*        _domainShader{};
	ID3D11ClassInstance*       _vertexInstances[kInstances]{};
	ID3D11ClassInstance*       _pixelInstances[kInstances]{};
	UINT                       _vertexInstanceCount{}, _pixelInstanceCount{};
	ID3D11Buffer*              _constants{};
	ID3D11Buffer*              _vertices[2]{};
	UINT                       _strides[2]{}, _offsets[2]{};
	ID3D11Buffer*              _indices{};
	DXGI_FORMAT                _indexFormat{ DXGI_FORMAT_UNKNOWN };
	UINT                       _indexOffset{};
	D3D11_PRIMITIVE_TOPOLOGY   _topology{ D3D11_PRIMITIVE_TOPOLOGY_UNDEFINED };
	D3D11_VIEWPORT             _viewports[D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE]{};
	UINT                       _viewportCount{};
	UINT                       _stencil{};
	FLOAT                      _factor[4]{};
	UINT                       _mask{};
};
