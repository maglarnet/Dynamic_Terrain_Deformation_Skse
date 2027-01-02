// SPDX-License-Identifier: GPL-3.0-only
// Copyright (c) 2026 NearMidnightNow (NMN).

#pragma once

#include "SceneTops.h"

#include <d3d11.h>
#include <wrl/client.h>

#include <array>
#include <cstdint>
#include <string>
#include <vector>

struct CaptureMesh
{
	Microsoft::WRL::ComPtr<ID3D11Buffer> vertices, indices;
	uint32_t                             stride{}, indexCount{};
	bool                                 halves{};
	uint16_t                             object{};
	std::array<float, 12> rows{};
};

struct CapturedTile
{
	SceneTops::Cell cell;
	bool            lost{}, settled{};
	SceneTops::Tile tile;
};

class HeightCapture
{
public:
	static constexpr uint32_t kDrawsPerStep = 2048;
	static constexpr uint32_t kStaging = 3;
	static constexpr uint32_t kReadbackDelay = 3;
	static constexpr float    kDepthRange = 65536.0f;

	bool Create(ID3D11Device* a_device, std::string& a_error);

	bool CanBegin() const;
	bool Drawing() const { return _drawing; }

	// a_settled comes back with the tile: whether the cell had finished loading when its meshes were found.
	void Begin(SceneTops::Cell a_cell, float a_baseZ, std::vector<CaptureMesh> a_meshes, std::vector<SceneTops::Object> a_objects, bool a_settled = true);

	uint32_t Step(ID3D11DeviceContext* a_context);

	void Collect(ID3D11DeviceContext* a_context, std::vector<CapturedTile>& a_out);

	void Cancel();

private:
	template <class T>
	using ComPtr = Microsoft::WRL::ComPtr<T>;

	struct Staging
	{
		ComPtr<ID3D11Texture2D>        heights, objects;
		bool                           taken{}, copied{}, settled{};
		uint32_t                       copiedAt{};
		SceneTops::Cell                cell{};
		float                          baseZ{};
		std::vector<SceneTops::Object> list;
	};

	ComPtr<ID3D11Texture2D>         _heights, _objects, _depth;
	ComPtr<ID3D11RenderTargetView>  _heightView, _objectView;
	ComPtr<ID3D11DepthStencilView>  _depthView;
	ComPtr<ID3D11VertexShader>      _vertexShader;
	ComPtr<ID3D11PixelShader>       _pixelShader;
	ComPtr<ID3D11InputLayout>       _floatLayout, _halfLayout;
	ComPtr<ID3D11Buffer>            _instances, _constants;
	ComPtr<ID3D11RasterizerState>   _raster;
	ComPtr<ID3D11DepthStencilState> _depthState;
	ComPtr<ID3D11BlendState>        _blend;
	std::array<Staging, kStaging>   _staging{};
	std::vector<CaptureMesh>        _meshes;
	size_t                          _next{};
	uint32_t                        _slot{}, _collects{};
	bool                            _ready{}, _drawing{}, _cleared{};
};
