// SPDX-License-Identifier: GPL-3.0-only
// Copyright (c) 2026 NearMidnightNow (NMN).

#include "HeightCapture.h"

#include <d3dcompiler.h>

#include <algorithm>
#include <cstring>
#include <format>

namespace
{
	using SceneTops::kSize;

	constexpr UINT kInstanceBytes = 64, kObjectAt = 48;

	constexpr char kShader[] = R"(
cbuffer Tile : register(b0) { float InverseCell; float InverseDepth; float BaseZ; float Unused; };
struct Input
{
	float3 position : POSITION;
	float4 row0 : ROW0;
	float4 row1 : ROW1;
	float4 row2 : ROW2;
	uint object : OBJECT;
};
struct Varying
{
	float4 position : SV_Position;
	float top : TOP;
	nointerpolation uint object : OBJECT;
};
Varying VertexMain(Input input)
{
	const float4 model = float4(input.position, 1.0f);
	const float3 at = float3(dot(input.row0, model), dot(input.row1, model), dot(input.row2, model));
	Varying output;
	output.position = float4(at.x * InverseCell * 2.0f - 1.0f, 1.0f - at.y * InverseCell * 2.0f, 0.5f - at.z * InverseDepth, 1.0f);
	output.top = at.z + BaseZ;
	output.object = input.object;
	return output;
}
void PixelMain(Varying input, out float top : SV_Target0, out uint object : SV_Target1)
{
	top = input.top;
	object = input.object;
}
)";
}

bool HeightCapture::Create(ID3D11Device* a_device, std::string& a_error)
{
	*this = {};
	const auto failed = [&](HRESULT a_result, const char* a_what) {
		if (SUCCEEDED(a_result)) { return false; }
		a_error = std::format("{} failed ({:08X})", a_what, static_cast<uint32_t>(a_result));
		return true;
	};
	const auto compile = [&](const char* a_entry, const char* a_target, ComPtr<ID3DBlob>& a_code) {
		ComPtr<ID3DBlob> messages;
		const auto       result = D3DCompile(kShader, sizeof(kShader) - 1, "HeightCapture", nullptr, nullptr, a_entry, a_target,
				  D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &a_code, &messages);
		if (SUCCEEDED(result)) { return true; }
		a_error = std::format("{} did not compile: {}", a_entry, messages ? static_cast<const char*>(messages->GetBufferPointer()) : "no message");
		return false;
	};
	if (!a_device) {
		a_error = "no device";
		return false;
	}

	D3D11_TEXTURE2D_DESC desc{};
	desc.Width = desc.Height = kSize;
	desc.MipLevels = desc.ArraySize = 1;
	desc.SampleDesc.Count = 1;
	desc.BindFlags = D3D11_BIND_RENDER_TARGET;
	desc.Format = DXGI_FORMAT_R32_FLOAT;
	if (failed(a_device->CreateTexture2D(&desc, nullptr, &_heights), "height target") ||
		failed(a_device->CreateRenderTargetView(_heights.Get(), nullptr, &_heightView), "height view")) { return false; }
	desc.Format = DXGI_FORMAT_R16_UINT;
	if (failed(a_device->CreateTexture2D(&desc, nullptr, &_objects), "object target") ||
		failed(a_device->CreateRenderTargetView(_objects.Get(), nullptr, &_objectView), "object view")) { return false; }
	desc.Format = DXGI_FORMAT_D32_FLOAT;
	desc.BindFlags = D3D11_BIND_DEPTH_STENCIL;
	if (failed(a_device->CreateTexture2D(&desc, nullptr, &_depth), "depth target") ||
		failed(a_device->CreateDepthStencilView(_depth.Get(), nullptr, &_depthView), "depth view")) { return false; }
	desc.BindFlags = 0;
	desc.Usage = D3D11_USAGE_STAGING;
	desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
	for (auto& staging : _staging) {
		desc.Format = DXGI_FORMAT_R32_FLOAT;
		if (failed(a_device->CreateTexture2D(&desc, nullptr, &staging.heights), "height readback")) { return false; }
		desc.Format = DXGI_FORMAT_R16_UINT;
		if (failed(a_device->CreateTexture2D(&desc, nullptr, &staging.objects), "object readback")) { return false; }
	}

	ComPtr<ID3DBlob> vertexCode, pixelCode;
	if (!compile("VertexMain", "vs_5_0", vertexCode) || !compile("PixelMain", "ps_5_0", pixelCode)) { return false; }
	if (failed(a_device->CreateVertexShader(vertexCode->GetBufferPointer(), vertexCode->GetBufferSize(), nullptr, &_vertexShader), "vertex shader") ||
		failed(a_device->CreatePixelShader(pixelCode->GetBufferPointer(), pixelCode->GetBufferSize(), nullptr, &_pixelShader), "pixel shader")) { return false; }

	D3D11_INPUT_ELEMENT_DESC elements[]{
		{ "POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0 },
		{ "ROW", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 1, 0, D3D11_INPUT_PER_INSTANCE_DATA, 1 },
		{ "ROW", 1, DXGI_FORMAT_R32G32B32A32_FLOAT, 1, 16, D3D11_INPUT_PER_INSTANCE_DATA, 1 },
		{ "ROW", 2, DXGI_FORMAT_R32G32B32A32_FLOAT, 1, 32, D3D11_INPUT_PER_INSTANCE_DATA, 1 },
		{ "OBJECT", 0, DXGI_FORMAT_R32_UINT, 1, kObjectAt, D3D11_INPUT_PER_INSTANCE_DATA, 1 }
	};
	if (failed(a_device->CreateInputLayout(elements, static_cast<UINT>(std::size(elements)), vertexCode->GetBufferPointer(), vertexCode->GetBufferSize(), &_floatLayout), "input layout")) { return false; }
	elements[0].Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
	if (failed(a_device->CreateInputLayout(elements, static_cast<UINT>(std::size(elements)), vertexCode->GetBufferPointer(), vertexCode->GetBufferSize(), &_halfLayout), "half input layout")) { return false; }

	D3D11_BUFFER_DESC buffer{};
	buffer.Usage = D3D11_USAGE_DYNAMIC;
	buffer.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
	buffer.ByteWidth = kDrawsPerStep * kInstanceBytes;
	buffer.BindFlags = D3D11_BIND_VERTEX_BUFFER;
	if (failed(a_device->CreateBuffer(&buffer, nullptr, &_instances), "instance buffer")) { return false; }
	buffer.ByteWidth = 16;
	buffer.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
	if (failed(a_device->CreateBuffer(&buffer, nullptr, &_constants), "constant buffer")) { return false; }

	D3D11_RASTERIZER_DESC raster{};
	raster.FillMode = D3D11_FILL_SOLID;
	raster.CullMode = D3D11_CULL_NONE;
	raster.DepthClipEnable = TRUE;
	D3D11_DEPTH_STENCIL_DESC depth{};
	depth.DepthEnable = TRUE;
	depth.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ALL;
	depth.DepthFunc = D3D11_COMPARISON_LESS;
	D3D11_BLEND_DESC blend{};
	blend.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
	if (failed(a_device->CreateRasterizerState(&raster, &_raster), "rasterizer state") ||
		failed(a_device->CreateDepthStencilState(&depth, &_depthState), "depth state") ||
		failed(a_device->CreateBlendState(&blend, &_blend), "blend state")) { return false; }

	return _ready = true;
}

bool HeightCapture::CanBegin() const
{
	return _ready && !_drawing && std::any_of(_staging.begin(), _staging.end(), [](const Staging& a_s) { return !a_s.taken; });
}

void HeightCapture::Begin(SceneTops::Cell a_cell, float a_baseZ, std::vector<CaptureMesh> a_meshes, std::vector<SceneTops::Object> a_objects, bool a_settled)
{
	if (!CanBegin()) { return; }
	_slot = static_cast<uint32_t>(std::find_if(_staging.begin(), _staging.end(), [](const Staging& a_s) { return !a_s.taken; }) - _staging.begin());
	auto& staging = _staging[_slot];
	staging.taken = true;
	staging.copied = false;
	staging.settled = a_settled;
	staging.cell = a_cell;
	staging.baseZ = a_baseZ;
	staging.list = std::move(a_objects);
	_meshes = std::move(a_meshes);
	_next = 0;
	_cleared = false;
	_drawing = true;
}

uint32_t HeightCapture::Step(ID3D11DeviceContext* a_context)
{
	if (!_drawing || !a_context) { return 0; }
	auto&                    staging = _staging[_slot];
	D3D11_MAPPED_SUBRESOURCE mapped{};
	if (!_cleared) {
		if (FAILED(a_context->Map(_constants.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) { return 0; }
		const float tile[4]{ 1.0f / SceneTops::kCell, 1.0f / kDepthRange, staging.baseZ, 0.0f };
		std::memcpy(mapped.pData, tile, sizeof(tile));
		a_context->Unmap(_constants.Get(), 0);
		const float empty[4]{ SceneTops::kEmpty, 0, 0, 0 }, none[4]{};
		a_context->ClearRenderTargetView(_heightView.Get(), empty);
		a_context->ClearRenderTargetView(_objectView.Get(), none);
		a_context->ClearDepthStencilView(_depthView.Get(), D3D11_CLEAR_DEPTH, 1.0f, 0);
		_cleared = true;
	}

	const size_t end = std::min(_meshes.size(), _next + kDrawsPerStep);
	uint32_t     drawn = 0;
	if (end > _next) {
		if (FAILED(a_context->Map(_instances.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) { return 0; }
		for (size_t i = _next; i < end; ++i) {
			auto*          instance = static_cast<uint8_t*>(mapped.pData) + (i - _next) * kInstanceBytes;
			const uint32_t object = _meshes[i].object;
			std::memset(instance, 0, kInstanceBytes);
			std::memcpy(instance, _meshes[i].rows.data(), sizeof(_meshes[i].rows));
			std::memcpy(instance + kObjectAt, &object, sizeof(object));
		}
		a_context->Unmap(_instances.Get(), 0);

		ID3D11RenderTargetView* const targets[2]{ _heightView.Get(), _objectView.Get() };
		a_context->OMSetRenderTargets(2, targets, _depthView.Get());
		const D3D11_VIEWPORT viewport{ 0, 0, static_cast<float>(kSize), static_cast<float>(kSize), 0, 1 };
		a_context->RSSetViewports(1, &viewport);
		a_context->RSSetState(_raster.Get());
		a_context->OMSetDepthStencilState(_depthState.Get(), 0);
		const float factor[4]{};
		a_context->OMSetBlendState(_blend.Get(), factor, 0xFFFFFFFF);
		a_context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
		a_context->VSSetShader(_vertexShader.Get(), nullptr, 0);
		a_context->PSSetShader(_pixelShader.Get(), nullptr, 0);
		a_context->GSSetShader(nullptr, nullptr, 0);
		a_context->HSSetShader(nullptr, nullptr, 0);
		a_context->DSSetShader(nullptr, nullptr, 0);
		a_context->VSSetConstantBuffers(0, 1, _constants.GetAddressOf());
		ID3D11InputLayout* bound = nullptr;
		for (size_t i = _next; i < end; ++i) {
			const auto& mesh = _meshes[i];
			if (!mesh.vertices || !mesh.indices || !mesh.indexCount || !mesh.stride) { continue; }
			auto* layout = mesh.halves ? _halfLayout.Get() : _floatLayout.Get();
			if (layout != bound) {
				a_context->IASetInputLayout(layout);
				bound = layout;
			}
			ID3D11Buffer* const buffers[2]{ mesh.vertices.Get(), _instances.Get() };
			const UINT          strides[2]{ mesh.stride, kInstanceBytes }, offsets[2]{};
			a_context->IASetVertexBuffers(0, 2, buffers, strides, offsets);
			a_context->IASetIndexBuffer(mesh.indices.Get(), DXGI_FORMAT_R16_UINT, 0);
			a_context->DrawIndexedInstanced(mesh.indexCount, 1, 0, 0, static_cast<UINT>(i - _next));
			++drawn;
		}
		_next = end;
	}

	if (_next >= _meshes.size()) {
		a_context->CopyResource(staging.heights.Get(), _heights.Get());
		a_context->CopyResource(staging.objects.Get(), _objects.Get());
		staging.copied = true;
		staging.copiedAt = _collects;
		_meshes.clear();
		_next = 0;
		_drawing = false;
	}
	return drawn;
}

void HeightCapture::Collect(ID3D11DeviceContext* a_context, std::vector<CapturedTile>& a_out)
{
	++_collects;
	for (auto& staging : _staging) {
		if (!staging.taken || !staging.copied || _collects - staging.copiedAt < kReadbackDelay) { continue; }
		D3D11_MAPPED_SUBRESOURCE heights{}, objects{};
		const auto               heightResult = a_context->Map(staging.heights.Get(), 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &heights);
		if (heightResult == DXGI_ERROR_WAS_STILL_DRAWING) { continue; }
		const auto objectResult = SUCCEEDED(heightResult) ? a_context->Map(staging.objects.Get(), 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &objects) : heightResult;
		if (objectResult == DXGI_ERROR_WAS_STILL_DRAWING) {
			a_context->Unmap(staging.heights.Get(), 0);
			continue;
		}
		auto& out = a_out.emplace_back();
		out.cell = staging.cell;
		out.settled = staging.settled;
		out.lost = FAILED(heightResult) || FAILED(objectResult);
		if (!out.lost) {
			out.tile.objects = std::move(staging.list);
			SceneTops::Reduce({ static_cast<const std::byte*>(heights.pData), heights.RowPitch, static_cast<const std::byte*>(objects.pData), objects.RowPitch }, out.tile);
			a_context->Unmap(staging.objects.Get(), 0);
		}
		if (SUCCEEDED(heightResult)) { a_context->Unmap(staging.heights.Get(), 0); }
		staging.taken = staging.copied = false;
	}
}

void HeightCapture::Cancel()
{
	_meshes.clear();
	_next = 0;
	_drawing = false;
	for (auto& staging : _staging) { staging.taken = staging.copied = false; }
}
