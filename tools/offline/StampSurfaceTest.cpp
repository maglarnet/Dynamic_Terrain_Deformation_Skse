// SPDX-License-Identifier: GPL-3.0-only
// Copyright (c) 2026 NearMidnightNow (NMN).

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <d3d11.h>
#include <d3dcompiler.h>
#include <wrl/client.h>
#include <array>
#include <format>
#include <cstdio>
#include <stdexcept>
#include <vector>
#include <string>
#include <string_view>
#include "ClipmapUpdateCS.h"
#include "ClipmapMetadata.h"
#include "ImpactPatterns.h"
#include "ShelterTransition.h"
#include "ShelterFadeCells.h"
#include "BoxFilter.h"
#include "CoverageFill.h"
#include "CoverageWorkQueue.h"
#include "CoverageShelterCombine.h"
#include <chrono>
#include <random>
#include "ShelterQueue.h"
#include "ShelterProbeCache.h"
#include "BlanketTessellation.h"
#include "PatchArea.h"
#include "TessellationResources.h"
#include "BloodDecalFilter.h"
#include "ObjectStampFilter.h"
#include "RoadSnowMask.h"
#include "ActorStampRange.h"
#include "ActorSnowHeightMath.h"
#include "TerrainCulling.h"
#include "TerrainActivityPolicy.h"
#include <limits>
#include <fstream>
#include <iterator>

using Microsoft::WRL::ComPtr;
constexpr UINT N = 64;
struct Params
{
	float window[4]{ 0, 0, 1, N };
	float control[4]{ 0, 1, N / 2 - 2, 0.55f };
	float weather[4]{ 0, 0, 0, 0.4f };
	float stamps[Clipmap::kMaxStamps][4]{};
	float stampParams[Clipmap::kMaxStamps][4]{};
	float stampShape[Clipmap::kMaxStamps][4]{};
	float stampMotion[Clipmap::kMaxStamps][4]{};
	float coarse[4]{ 0, N, 0, N / 2 - 2 };
	float rimShape[4]{ 0.5f, 0.45f, 0, 0 };
	float snowRim[4]{ 0.55f, 0.4f, 0.5f, 0.45f };

	float raise[4]{ 0, 1, 0, 0 };
	float raiseWindow[4]{ 0, 0, 1.0e6f, 2.0e6f };
	float stampBounds[Clipmap::kMaxStamps][4]{};
	float stampSurface[Clipmap::kMaxStamps][4]{};
	float meshSnow[4]{ 0, 0, 7700.0f, 7936.0f };
	Params()
	{
		stamps[0][2] = 5;
		stamps[0][3] = 2;
		stampParams[0][0] = 0.3f;
		stampParams[0][1] = 0.92f;
		stampParams[0][3] = 1;
	}
};
void Require(bool ok, const char* message) { if (!ok) { throw std::runtime_error(message); } }
void Check(HRESULT hr, const char* message) { Require(SUCCEEDED(hr), message); }

class Field
{
	ComPtr<ID3D11Device> device;
	ComPtr<ID3D11DeviceContext> context;
	ComPtr<ID3D11ComputeShader> shader;
	ComPtr<ID3D11Texture2D> height, metadata, activity, readHeight, readMeta, nextHeight;
	ComPtr<ID3D11ShaderResourceView> heightSRV, nextHeightSRV;
	ComPtr<ID3D11UnorderedAccessView> nextHeightUAV;
	ComPtr<ID3D11UnorderedAccessView> heightUAV, metaUAV, activityUAV;
	ComPtr<ID3D11ShaderResourceView> coarseHeight, coarseMeta;
	ComPtr<ID3D11Texture2D> coverage, meshCap;
	ComPtr<ID3D11ShaderResourceView> coverageSRV, meshCapSRV;
	ComPtr<ID3D11Texture2D> surface, nextSurface, readSurface;
	ComPtr<ID3D11ShaderResourceView> surfaceSRV, nextSurfaceSRV;
	ComPtr<ID3D11UnorderedAccessView> surfaceUAV, nextSurfaceUAV;
	ComPtr<ID3D11Buffer> cb;
	ComPtr<ID3D11SamplerState> sampler;
	DXGI_FORMAT metadataFormat;
public:
	explicit Field(DXGI_FORMAT format = Clipmap::kMetadataFormat) : metadataFormat(format)
	{
		const D3D_FEATURE_LEVEL level = D3D_FEATURE_LEVEL_11_0;
		Check(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, &level, 1,
			D3D11_SDK_VERSION, &device, nullptr, &context), "Create WARP device");
		ComPtr<ID3DBlob> code, errors;
		const auto source = Clipmap::UpdateShaderSource();
		const auto count = std::to_string(Clipmap::kMaxStamps);
		const D3D_SHADER_MACRO defines[]{ { "MAX_STAMPS", count.c_str() }, {} };
		const auto hr = D3DCompile(source.data(), source.size(), "StampSurfaceTest", defines,
			nullptr, "main", "cs_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &errors);
		if (FAILED(hr) && errors) { std::fprintf(stderr, "%s\n", static_cast<char*>(errors->GetBufferPointer())); }
		Check(hr, "Compile shipping stamp shader");
		Check(device->CreateComputeShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &shader), "Create shader");
		D3D11_TEXTURE2D_DESC desc{};
		desc.Width = desc.Height = N;
		desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
		desc.Format = DXGI_FORMAT_R32_FLOAT;
		desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
		Check(device->CreateTexture2D(&desc, nullptr, &height), "Create height");
		Check(device->CreateUnorderedAccessView(height.Get(), nullptr, &heightUAV), "Height UAV");
		Check(device->CreateShaderResourceView(height.Get(), nullptr, &heightSRV), "Height SRV");
		Check(device->CreateTexture2D(&desc, nullptr, &nextHeight), "Spare height");
		Check(device->CreateUnorderedAccessView(nextHeight.Get(), nullptr, &nextHeightUAV), "Spare UAV");
		Check(device->CreateShaderResourceView(nextHeight.Get(), nullptr, &nextHeightSRV), "Spare SRV");
		Check(device->CreateTexture2D(&desc, nullptr, &surface), "Create surface");
		Check(device->CreateUnorderedAccessView(surface.Get(), nullptr, &surfaceUAV), "Surface UAV");
		Check(device->CreateShaderResourceView(surface.Get(), nullptr, &surfaceSRV), "Surface SRV");
		Check(device->CreateTexture2D(&desc, nullptr, &nextSurface), "Spare surface");
		Check(device->CreateUnorderedAccessView(nextSurface.Get(), nullptr, &nextSurfaceUAV), "Spare surface UAV");
		Check(device->CreateShaderResourceView(nextSurface.Get(), nullptr, &nextSurfaceSRV), "Spare surface SRV");
		desc.Format = metadataFormat;
		Check(device->CreateTexture2D(&desc, nullptr, &metadata), "Create metadata");
		Check(device->CreateUnorderedAccessView(metadata.Get(), nullptr, &metaUAV), "Metadata UAV");
		desc.Format = DXGI_FORMAT_R32_UINT;
		desc.Width = desc.Height = Clipmap::kActivityTexels;
		Check(device->CreateTexture2D(&desc, nullptr, &activity), "Create activity");
		Check(device->CreateUnorderedAccessView(activity.Get(), nullptr, &activityUAV), "Activity UAV");
		desc.Width = desc.Height = N;
		desc.Usage = D3D11_USAGE_STAGING;
		desc.BindFlags = 0;
		desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
		desc.Format = DXGI_FORMAT_R32_FLOAT;
		Check(device->CreateTexture2D(&desc, nullptr, &readHeight), "Height readback");
		Check(device->CreateTexture2D(&desc, nullptr, &readSurface), "Surface readback");
		desc.Format = metadataFormat;
		Check(device->CreateTexture2D(&desc, nullptr, &readMeta), "Metadata readback");
		D3D11_BUFFER_DESC buffer{};
		buffer.ByteWidth = sizeof(Params);
		buffer.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
		Check(device->CreateBuffer(&buffer, nullptr, &cb), "Params buffer");
		D3D11_SAMPLER_DESC sd{};
		sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
		sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_WRAP;
		sd.MaxLOD = D3D11_FLOAT32_MAX;
		Check(device->CreateSamplerState(&sd, &sampler), "Sampler");

		D3D11_TEXTURE2D_DESC map{};
		map.Width = map.Height = 4;
		map.MipLevels = map.ArraySize = map.SampleDesc.Count = 1;
		map.Format = DXGI_FORMAT_R32_FLOAT;
		map.BindFlags = D3D11_BIND_SHADER_RESOURCE;
		Check(device->CreateTexture2D(&map, nullptr, &coverage), "Create coverage");
		Check(device->CreateTexture2D(&map, nullptr, &meshCap), "Create mesh cap");
		Check(device->CreateShaderResourceView(coverage.Get(), nullptr, &coverageSRV), "Coverage SRV");
		Check(device->CreateShaderResourceView(meshCap.Get(), nullptr, &meshCapSRV), "Mesh cap SRV");
		SetFloorMaps(1.0f, 1.0f);
		Clear();
	}
	void CheckTerrainCulling()
	{
		TerrainCulling::Bracket bracket;
		D3D11_RASTERIZER_DESC desc{};
		desc.FillMode = D3D11_FILL_WIREFRAME; desc.CullMode = D3D11_CULL_NONE;
		desc.FrontCounterClockwise = TRUE; desc.DepthBias = -9;
		desc.DepthBiasClamp = 0.5f; desc.SlopeScaledDepthBias = -1.2f;
		desc.DepthClipEnable = TRUE; desc.ScissorEnable = TRUE;
		desc.MultisampleEnable = TRUE;
		ComPtr<ID3D11RasterizerState> none, front;
		Check(device->CreateRasterizerState(&desc, &none), "Create no-cull test state");
		Require(bracket.Select(device.Get(), none.Get()) == none.Get(), "Inactive bracket preserves non-terrain state");
		context->RSSetState(nullptr);
		bracket.Begin(context.Get());
		auto* selected = bracket.Select(device.Get(), none.Get());
		Require(selected && selected != none.Get(), "No-cull terrain gets replacement");
		D3D11_RASTERIZER_DESC actual{}; selected->GetDesc(&actual);
		Require(actual.CullMode == D3D11_CULL_BACK && actual.FrontCounterClockwise == desc.FrontCounterClockwise &&
			actual.FillMode == desc.FillMode && actual.DepthBias == desc.DepthBias && actual.DepthBiasClamp == desc.DepthBiasClamp &&
			actual.SlopeScaledDepthBias == desc.SlopeScaledDepthBias && actual.DepthClipEnable == desc.DepthClipEnable &&
			actual.ScissorEnable == desc.ScissorEnable && actual.MultisampleEnable == desc.MultisampleEnable &&
			actual.AntialiasedLineEnable == desc.AntialiasedLineEnable, "Only cull mode changes");
		Require(bracket.Select(device.Get(), none.Get()) == selected, "Equivalent request reuses replacement");
		context->RSSetState(selected);
		bracket.End(context.Get());
		ComPtr<ID3D11RasterizerState> restored; context->RSGetState(&restored);
		Require(restored.Get() == none.Get(), "Restore latest renderer request, not initial null");
		desc.CullMode = D3D11_CULL_FRONT;
		Check(device->CreateRasterizerState(&desc, &front), "Create front-cull test state");
		bracket.Begin(context.Get());
		Require(bracket.Select(device.Get(), front.Get()) == front.Get(), "Intentional front-face culling preserved");
		context->RSSetState(bracket.Select(device.Get(), nullptr));
		bracket.End(context.Get());
		restored.Reset(); context->RSGetState(&restored);
		Require(!restored, "Restore late null/default request exactly");
		Require(bracket.Select(device.Get(), none.Get()) == none.Get(), "Subsequent object draw remains unmodified");
		bracket.Reset();
		std::puts("PASS terrain culling scope, descriptor preservation, cache and latest-state restoration");
	}

	void CheckTessellationResources()
	{
		ComPtr<ID3D11ShaderResourceView> view;
		Check(device->CreateShaderResourceView(height.Get(), nullptr, &view), "State test SRV");
		for (unsigned phase = 0; phase < 2; ++phase) {

			for (UINT slot = 0; slot < 14; ++slot) {
				auto* value = (slot + phase) % 2 ? cb.Get() : nullptr;
				context->DSSetConstantBuffers(slot, 1, &value);
				context->HSSetConstantBuffers(slot, 1, &value);
			}
			for (UINT slot = 0; slot < 8; ++slot) {
				auto* srv = (slot + phase) % 2 ? view.Get() : nullptr;
				auto* state = (slot + phase) % 2 ? sampler.Get() : nullptr;
				context->DSSetShaderResources(slot, 1, &srv);
				context->HSSetShaderResources(slot, 1, &srv);
				context->DSSetSamplers(slot, 1, &state);
			}
			Tessellation::SavedResources saved;
			saved.Capture(context.Get());
			for (UINT slot = 10; slot < 14; ++slot) {
				auto* value = (slot + phase) % 2 ? nullptr : cb.Get();
				context->DSSetConstantBuffers(slot, 1, &value);
				if (slot >= 10) { context->HSSetConstantBuffers(slot, 1, &value); }
			}
			for (UINT slot = 0; slot < 4; ++slot) {
				auto* srv = (slot + phase) % 2 ? nullptr : view.Get();
				auto* state = (slot + phase) % 2 ? nullptr : sampler.Get();
				context->DSSetShaderResources(slot, 1, &srv);
				if (slot < 2) { context->HSSetShaderResources(slot, 1, &srv); }
				if (slot < 3) { context->DSSetSamplers(slot, 1, &state); }
			}
			saved.Restore(context.Get());
			for (UINT slot = 0; slot < 14; ++slot) {
				ComPtr<ID3D11Buffer> domain, hull;
				context->DSGetConstantBuffers(slot, 1, &domain);
				context->HSGetConstantBuffers(slot, 1, &hull);
				auto* expected = (slot + phase) % 2 ? cb.Get() : nullptr;
				Require(domain.Get() == expected && hull.Get() == expected, "Restore HS/DS constant buffers");
			}
			for (UINT slot = 0; slot < 8; ++slot) {
				ComPtr<ID3D11ShaderResourceView> domain, hull;
				ComPtr<ID3D11SamplerState> state;
				context->DSGetShaderResources(slot, 1, &domain);
				context->HSGetShaderResources(slot, 1, &hull);
				context->DSGetSamplers(slot, 1, &state);
				auto* expected = (slot + phase) % 2 ? view.Get() : nullptr;
				Require(domain.Get() == expected && hull.Get() == expected, "Restore HS/DS resources");
				Require(state.Get() == ((slot + phase) % 2 ? sampler.Get() : nullptr), "Restore DS samplers");
			}
		}
		context->ClearState();
		std::puts("PASS tessellation resource restoration: occupied/null slots and untouched neighbours");
	}
	void CheckBlanketBudget()
	{
		const std::string source = std::string(BlanketTessellation::source) + R"(
RWTexture2D<float> Result : register(u0);
[numthreads(8,1,1)] void main(uint3 id : SV_DispatchThreadID) {
    float values[8] = {
        BlanketDetail(128, 2, 64, 8, 64, 0),
        BlanketDetail(128, 2, 64, 8, 64, 1),
        BlanketDetail(128, 2, 64, 8, 64, 0.5),
        BlanketDetail(128, 2, 64, 0, 64, 0),
        BlanketDetail(128, 2, 8, 8, 8, 0),
        BlanketDetail(128, 2, 4, 8, 64, 0),
        BlanketDetail(128, 32, 64, 8, 64, 0),
        BlanketDetail(128, 2, 64, 8, 64, -1)
    };
    Result[id.xy] = values[id.x];
})";
		ComPtr<ID3DBlob> code, errors;
		Check(D3DCompile(source.data(), source.size(), "BlanketBudgetTest", nullptr,
			nullptr, "main", "cs_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &errors), "Compile blanket budget");
		ComPtr<ID3D11ComputeShader> budget;
		Check(device->CreateComputeShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &budget), "Create blanket budget shader");
		context->CSSetShader(budget.Get(), nullptr, 0);
		context->CSSetUnorderedAccessViews(0, 1, heightUAV.GetAddressOf(), nullptr);
		context->Dispatch(1, 1, 1);
		ID3D11UnorderedAccessView* empty = nullptr;
		context->CSSetUnorderedAccessViews(0, 1, &empty, nullptr);
		const auto result = Read();
		const float expected[]{16, 64, 40, 2, 8, 4, 32, 16};
		for (size_t i = 0; i < 8; ++i) {
			Require(std::abs(result[i] - expected[i]) < 0.001f, "Blanket floor, detail limits and activity regression");
		}
		Clear();
		std::puts("PASS GPU blanket budget: empty snow, active marks, interpolation, off, caps and finer user baseline");
	}

	uint32_t PatchPixels(const std::vector<std::array<float, 3>>& a_points, bool a_cull)
	{
		const std::string common = R"(
struct CP { float3 world : POSITION; };
struct PatchConstants { float edges[3] : SV_TessFactor; float inside : SV_InsideTessFactor; };
)";
		std::string points;
		for (const auto& p : a_points) { points += std::format("float3({},{},{}),", p[0], p[1], p[2]); }
		const std::string vertex = common + std::format("static const float3 kPoints[{}] = {{ {} }};\n", a_points.size(), points) +
			"CP main(uint id : SV_VertexID) { CP o; o.world = kPoints[id]; return o; }";
		const std::string hull = common + PatchArea::source + R"(
PatchConstants PatchConstantFn(InputPatch<CP, 3> patch)
{
	PatchConstants o;
	const float3 p0 = patch[0].world;
	const float3 p1 = patch[1].world;
	const float3 p2 = patch[2].world;
)" + (a_cull ? PatchArea::cull : "") + R"(
	o.edges[0] = 32.0f;
	o.edges[1] = 32.0f;
	o.edges[2] = 32.0f;
	o.inside   = 32.0f;
	return o;
}
[domain("tri")] [partitioning("integer")] [outputtopology("triangle_cw")] [outputcontrolpoints(3)]
[patchconstantfunc("PatchConstantFn")]
CP main(InputPatch<CP, 3> patch, uint i : SV_OutputControlPointID) { return patch[i]; }
)";
		const std::string domain = common + R"(
struct Out { float4 clip : SV_POSITION; };
[domain("tri")]
Out main(PatchConstants c, float3 b : SV_DomainLocation, const OutputPatch<CP, 3> p)
{
	float3 world = p[0].world * b.x + p[1].world * b.y + p[2].world * b.z;
	world.z += 8.0f * sin(world.x * 0.2f);
	Out o;
	o.clip = float4(world.x / 256.0f, world.z / 256.0f, 0.5f, 1.0f);
	return o;
}
)";
		const std::string pixel = "float4 main() : SV_TARGET { return 1.0f; }";
		const auto build = [](const std::string& a_source, const char* a_target) {
			ComPtr<ID3DBlob> code, errors;
			const auto hr = D3DCompile(a_source.data(), a_source.size(), "FlatPatchTest", nullptr, nullptr, "main", a_target, 0, 0, &code, &errors);
			if (FAILED(hr) && errors) { std::fprintf(stderr, "%s\n", static_cast<const char*>(errors->GetBufferPointer())); }
			Check(hr, "Compile flat patch test");
			return code;
		};
		const auto vsCode = build(vertex, "vs_5_0"), hsCode = build(hull, "hs_5_0"), dsCode = build(domain, "ds_5_0"), psCode = build(pixel, "ps_5_0");
		ComPtr<ID3D11VertexShader> vs;
		ComPtr<ID3D11HullShader> hs;
		ComPtr<ID3D11DomainShader> ds;
		ComPtr<ID3D11PixelShader> ps;
		Check(device->CreateVertexShader(vsCode->GetBufferPointer(), vsCode->GetBufferSize(), nullptr, &vs), "Flat patch VS");
		Check(device->CreateHullShader(hsCode->GetBufferPointer(), hsCode->GetBufferSize(), nullptr, &hs), "Flat patch HS");
		Check(device->CreateDomainShader(dsCode->GetBufferPointer(), dsCode->GetBufferSize(), nullptr, &ds), "Flat patch DS");
		Check(device->CreatePixelShader(psCode->GetBufferPointer(), psCode->GetBufferSize(), nullptr, &ps), "Flat patch PS");
		constexpr UINT size = 512;
		D3D11_TEXTURE2D_DESC desc{};
		desc.Width = desc.Height = size;
		desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
		desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
		desc.BindFlags = D3D11_BIND_RENDER_TARGET;
		ComPtr<ID3D11Texture2D> target, staging;
		Check(device->CreateTexture2D(&desc, nullptr, &target), "Flat patch target");
		desc.BindFlags = 0;
		desc.Usage = D3D11_USAGE_STAGING;
		desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
		Check(device->CreateTexture2D(&desc, nullptr, &staging), "Flat patch readback");
		ComPtr<ID3D11RenderTargetView> rtv;
		Check(device->CreateRenderTargetView(target.Get(), nullptr, &rtv), "Flat patch view");
		D3D11_RASTERIZER_DESC rasterDesc{};
		rasterDesc.FillMode = D3D11_FILL_SOLID;
		rasterDesc.CullMode = D3D11_CULL_NONE;
		rasterDesc.DepthClipEnable = TRUE;
		ComPtr<ID3D11RasterizerState> raster;
		Check(device->CreateRasterizerState(&rasterDesc, &raster), "Flat patch raster");
		const float black[4]{};
		context->ClearRenderTargetView(rtv.Get(), black);
		const D3D11_VIEWPORT viewport{ 0.0f, 0.0f, static_cast<float>(size), static_cast<float>(size), 0.0f, 1.0f };
		context->RSSetViewports(1, &viewport);
		context->RSSetState(raster.Get());
		context->OMSetRenderTargets(1, rtv.GetAddressOf(), nullptr);
		context->IASetInputLayout(nullptr);
		context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_3_CONTROL_POINT_PATCHLIST);
		context->VSSetShader(vs.Get(), nullptr, 0);
		context->HSSetShader(hs.Get(), nullptr, 0);
		context->DSSetShader(ds.Get(), nullptr, 0);
		context->PSSetShader(ps.Get(), nullptr, 0);
		context->Draw(static_cast<UINT>(a_points.size()), 0);
		context->VSSetShader(nullptr, nullptr, 0);
		context->HSSetShader(nullptr, nullptr, 0);
		context->DSSetShader(nullptr, nullptr, 0);
		context->PSSetShader(nullptr, nullptr, 0);
		context->RSSetState(nullptr);
		ID3D11RenderTargetView* noTarget = nullptr;
		context->OMSetRenderTargets(1, &noTarget, nullptr);
		context->CopyResource(staging.Get(), target.Get());
		D3D11_MAPPED_SUBRESOURCE mapped{};
		Check(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped), "Flat patch read");
		uint32_t pixels = 0;
		for (UINT y = 0; y < size; ++y) {
			const auto* row = reinterpret_cast<const uint32_t*>(static_cast<const uint8_t*>(mapped.pData) + y * mapped.RowPitch);
			for (UINT x = 0; x < size; ++x) { pixels += row[x] != 0; }
		}
		context->Unmap(staging.Get(), 0);
		return pixels;
	}
	void CheckFlatPatches()
	{
		const std::vector<std::array<float, 3>> flat{ { -96, 0, 0 }, { 96, 0, 0 }, { 96, 0, 0 }, { -96, 0, 60 }, { 96, 0, 60 }, { -96, 0, 60 } };
		const auto line = PatchPixels(flat, false);
		Require(line > 100, "Control: a triangle with no area, lifted unevenly, must draw the line");
		Require(PatchPixels(flat, true) == 0, "A triangle with no area is culled");
		Require(PatchPixels({ { -96, 0, 0 }, { 96, 0, 0 }, { 96, 0.01f, 0.01f } }, true) == 0, "Rounding does not save a flat patch");
		Require(PatchPixels({ { 5, 5, 5 }, { 5, 5, 5 }, { 5, 5, 5 } }, true) == 0, "A patch at one point is culled");
		const std::vector<std::array<float, 3>> thin{ { -96, 0, -60 }, { 96, 0, -60 }, { 96, 0, -57 } };
		const auto thinPixels = PatchPixels(thin, true);
		Require(thinPixels > 0 && thinPixels == PatchPixels(thin, false), "A thin but real triangle still draws, the same");
		const std::vector<std::array<float, 3>> little{ { 0, 0, 0 }, { 4, 0, 0 }, { 4, 0, 4 } };
		const auto littlePixels = PatchPixels(little, true);
		Require(littlePixels > 0 && littlePixels == PatchPixels(little, false), "A small real triangle still draws, the same");
		std::printf("PASS flat patches: the pool line drew %u pixels without the cull and none with it; thin and small real triangles unchanged\n", line);
	}

	void SetFloorMaps(float a_cover, float a_cap)
	{
		const float cover[16]{ a_cover, a_cover, a_cover, a_cover, a_cover, a_cover,
			a_cover, a_cover, a_cover, a_cover, a_cover, a_cover, a_cover, a_cover,
			a_cover, a_cover };
		const float cap[16]{ a_cap, a_cap, a_cap, a_cap, a_cap, a_cap, a_cap, a_cap,
			a_cap, a_cap, a_cap, a_cap, a_cap, a_cap, a_cap, a_cap };
		context->UpdateSubresource(coverage.Get(), 0, nullptr, cover, 4 * sizeof(float), 0);
		context->UpdateSubresource(meshCap.Get(), 0, nullptr, cap, 4 * sizeof(float), 0);
	}
	void Clear()
	{
		const float zero[4]{};
		context->ClearUnorderedAccessViewFloat(heightUAV.Get(), zero);
		context->ClearUnorderedAccessViewFloat(metaUAV.Get(), zero);
		context->ClearUnorderedAccessViewFloat(surfaceUAV.Get(), zero);
		context->ClearUnorderedAccessViewFloat(nextSurfaceUAV.Get(), zero);
	}
	void Step(Params params, bool seed = false)
	{
		Clipmap::FillStampBounds(params, static_cast<uint32_t>(params.control[1]));
		context->UpdateSubresource(cb.Get(), 0, nullptr, &params, 0, 0);
		const bool surfaces = params.meshSnow[0] > 0.5f;
		ID3D11UnorderedAccessView* uavs[]{ nextHeightUAV.Get(), metaUAV.Get(), activityUAV.Get(),
			surfaces ? nextSurfaceUAV.Get() : nullptr };
		ID3D11ShaderResourceView* srvs[]{ nullptr, seed ? coarseHeight.Get() : nullptr,
			seed ? coarseMeta.Get() : nullptr, coverageSRV.Get(), meshCapSRV.Get(), heightSRV.Get(),
			surfaces ? surfaceSRV.Get() : nullptr, nullptr };
		context->CSSetShader(shader.Get(), nullptr, 0);
		context->CSSetShaderResources(0, 8, srvs);
		context->CSSetSamplers(0, 1, sampler.GetAddressOf());
		context->CSSetConstantBuffers(0, 1, cb.GetAddressOf());
		context->CSSetUnorderedAccessViews(0, 4, uavs, nullptr);
		context->Dispatch(N / 8, N / 8, 1);
		ID3D11UnorderedAccessView* nullUAVs[4]{};
		ID3D11ShaderResourceView* nullSRVs[8]{};
		context->CSSetUnorderedAccessViews(0, 4, nullUAVs, nullptr);
		context->CSSetShaderResources(0, 8, nullSRVs);
		height.Swap(nextHeight);
		heightSRV.Swap(nextHeightSRV);
		heightUAV.Swap(nextHeightUAV);
		if (surfaces) {
			surface.Swap(nextSurface);
			surfaceSRV.Swap(nextSurfaceSRV);
			surfaceUAV.Swap(nextSurfaceUAV);
		}
	}
	std::vector<float> ReadSurface()
	{
		context->CopyResource(readSurface.Get(), surface.Get());
		D3D11_MAPPED_SUBRESOURCE mapped{};
		Check(context->Map(readSurface.Get(), 0, D3D11_MAP_READ, 0, &mapped), "Read surface");
		std::vector<float> result(N * N);
		for (UINT y = 0; y < N; ++y) {
			const auto row = reinterpret_cast<const float*>(static_cast<const char*>(mapped.pData) + y * mapped.RowPitch);
			std::copy_n(row, N, result.begin() + y * N);
		}
		context->Unmap(readSurface.Get(), 0);
		return result;
	}
	std::vector<float> Read()
	{
		context->CopyResource(readHeight.Get(), height.Get());
		D3D11_MAPPED_SUBRESOURCE mapped{};
		Check(context->Map(readHeight.Get(), 0, D3D11_MAP_READ, 0, &mapped), "Read height");
		std::vector<float> result(N * N);
		for (UINT y = 0; y < N; ++y) {
			const auto row = reinterpret_cast<const float*>(static_cast<const char*>(mapped.pData) + y * mapped.RowPitch);
			std::copy_n(row, N, result.begin() + y * N);
		}
		context->Unmap(readHeight.Get(), 0);
		return result;
	}
	float MetadataAtOrigin(unsigned channel)
	{
		context->CopyResource(readMeta.Get(), metadata.Get());
		D3D11_MAPPED_SUBRESOURCE mapped{};
		Check(context->Map(readMeta.Get(), 0, D3D11_MAP_READ, 0, &mapped), "Read metadata");
		const float value = metadataFormat == DXGI_FORMAT_R8G8_UNORM ?
			static_cast<const uint8_t*>(mapped.pData)[channel] / 255.0f :
			static_cast<const Clipmap::MetadataChannel*>(mapped.pData)[channel] / 65535.0f;
		context->Unmap(readMeta.Get(), 0);
		return value;
	}
	float SnowAtOrigin() { return MetadataAtOrigin(1); }
	void SaveCoarse()
	{
		D3D11_TEXTURE2D_DESC desc{};
		for (int i = 0; i < 2; ++i) {
			auto* source = i ? metadata.Get() : height.Get();
			source->GetDesc(&desc);
			ComPtr<ID3D11Texture2D> copy;
			Check(device->CreateTexture2D(&desc, nullptr, &copy), "Coarse copy");
			context->CopyResource(copy.Get(), source);
			Check(device->CreateShaderResourceView(copy.Get(), nullptr,
				i ? &coarseMeta : &coarseHeight), "Coarse SRV");
		}
	}
};

void CheckGroundFloor(Field& field)
{
	const auto deepest = [](const std::vector<float>& a_field) {
		return *std::min_element(a_field.begin(), a_field.end());
	};

	Params p;
	p.stampMotion[0][2] = 1;
	p.stamps[0][3] = 40.0f;
	field.SetFloorMaps(1.0f, 1.0f);

	field.Clear(); field.Step(p);
	const auto unfloored = field.Read();
	Require(deepest(unfloored) < -20.0f, "The test stamp must overshoot every blanket below");

	p.raise[0] = 10.0f;
	field.Clear(); field.Step(p);
	const float floored = deepest(field.Read());
	Require(floored > -10.001f, "A snow mark cut below the blanket standing over it");
	Require(floored < -9.999f, "The floor is not the blanket - the mark stopped short of the land");

	p.raise[2] = 3.0f;
	field.Clear(); field.Step(p);
	const float bitten = deepest(field.Read());
	Require(bitten > -13.001f && bitten < -12.999f, "SnowGroundBite is not the floor's slack");
	p.raise[2] = 0.0f;

	p.raise[3] = 1.0f;
	field.SetFloorMaps(1.0f, 0.5f);
	field.Clear(); field.Step(p);
	const float capped = deepest(field.Read());
	Require(capped > -5.001f && capped < -4.999f, "The mesh cap did not carry into the floor");
	p.raise[3] = 0.0f;

	field.SetFloorMaps(0.0f, 1.0f);
	field.Clear(); field.Step(p);
	Require(deepest(field.Read()) > -0.001f, "Ground with no blanket still took a snow cut");
	field.SetFloorMaps(1.0f, 1.0f);

	p.stampMotion[0][2] = 0;
	p.raise[0] = 0.0f;
	field.Clear(); field.Step(p);
	const auto mud = field.Read();
	p.raise[0] = 10.0f;
	field.Clear(); field.Step(p);
	Require(field.Read() == mud, "The floor reached ground that no snow stamp claimed");

	field.Clear();
	std::puts("PASS snow ground floor: blanket, bite, mesh cap, bare ground and other surfaces");
}

void CheckMeshSurfaces(Field& field)
{
	using namespace MeshSnowSurface;
	const auto deepest = [](const std::vector<float>& a_field) {
		return *std::min_element(a_field.begin(), a_field.end());
	};
	const auto within = [](float a, float b) { return std::abs(a - b) < 0.3f; };

	Params p;
	p.stampMotion[0][2] = 1;
	p.stamps[0][3] = 40.0f;
	p.raise[0] = 10.0f;
	field.SetFloorMaps(1.0f, 1.0f);
	p.meshSnow[0] = 1.0f;
	p.meshSnow[1] = 64.0f;

	p.stampSurface[0][0] = 100.0f;
	p.stampSurface[0][3] = 1.0f;
	field.Clear(); field.Step(p);
	Require(deepest(field.Read()) > -10.001f, "A dent on the land escaped the blanket floor");
	Require(within(field.ReadSurface()[0], Encode(Kind::kGround, 100.0f)), "A land dent did not keep its height");

	p.stampSurface[0][3] = 2.0f;
	p.stampSurface[0][1] = 0.5f;
	field.Clear(); field.Step(p);
	Require(deepest(field.Read()) < -20.0f, "A dent on a snow mesh was held by the land's blanket");
	const auto surfaces = field.ReadSurface();
	Require(within(surfaces[0], Encode(Kind::kMesh, 100.0f)), "A mesh dent did not keep its surface height");
	Require(within(surfaces[2], Encode(Kind::kMesh, 101.0f)), "A mesh dent's height ignored the slope");
	Require(surfaces[N / 2 * N + N / 2] == 0.0f, "A texel no stamp reached took a surface");
	p.stampSurface[0][1] = 0.0f;

	p.stamps[0][3] = 5.0f;
	p.stampSurface[0][0] = 110.0f;
	field.Step(p);
	Require(field.Read()[0] < -20.0f, "A shallower dent on the same surface replaced a deeper one");
	p.stampSurface[0][0] = 300.0f;
	field.Step(p);
	Require(field.Read()[0] > -7.5f && field.Read()[0] < -2.5f, "A dent on another surface did not replace the old one");
	Require(within(field.ReadSurface()[0], Encode(Kind::kMesh, 300.0f)), "The replacing surface was not kept");

	p.meshSnow[0] = 0.0f;
	p.stamps[0][3] = 40.0f;
	field.Clear(); field.Step(p);
	Require(deepest(field.Read()) > -10.001f, "With snow meshes off a mesh stamp escaped the blanket floor");
	Require(field.ReadSurface()[0] == 0.0f, "With snow meshes off a surface height was written");

	field.Clear();
	std::puts("PASS surface heights: land and mesh dents keep theirs, slope, floor only for the land, replacement, off");
}

void CheckMagicPatterns(Field& field)
{
	const auto draw = [&](const ImpactPatterns::Pattern& pattern, bool snow, float span, float lean) {
		Params p;
		p.control[1] = static_cast<float>(pattern.count);
		p.control[3] = span; p.rimShape[0] = lean;
		p.snowRim[0] = span; p.snowRim[2] = lean;
		for (size_t i = 0; i < pattern.count; ++i) {
			const auto& s = pattern.strokes[i];
			p.stamps[i][0] = s.x; p.stamps[i][1] = s.y;
			p.stamps[i][2] = ImpactPatterns::StampRadius(s.radius, 1.0f, span, lean);
			p.stamps[i][3] = s.strength * 3.0f;
			p.stampParams[i][0] = 0.25f; p.stampParams[i][1] = 0.92f;
			p.stampParams[i][3] = s.strength * 0.8f;
			p.stampMotion[i][0] = s.motionX; p.stampMotion[i][1] = s.motionY;
			p.stampMotion[i][2] = snow ? 1.0f : 0.0f;
		}
		field.Clear(); field.Step(p);
		const auto first = field.Read();
		field.Step(p);
		Require(field.Read() == first, "Repeated impact must not deepen or accumulate rims");
		return first;
	};
	Require(ImpactPatterns::BoundedRadius(100000, 2, 256) == 256, "Explosion radius cap failed");
	Require(ImpactPatterns::BoundedRadius(std::numeric_limits<float>::infinity(), 1, 256) == 0,
		"Non-finite explosion radius must be rejected");
	Require(ImpactPatterns::Directional(20, 8, 0, 0, true).count == 0 &&
		ImpactPatterns::Directional(0, 8, 0, 1, true).count == 0, "Invalid direction/range must not stamp");
	for (bool snow : { false, true }) {
		for (float span : { 0.0f, 0.8f, 4.0f }) {
			const auto explosion = draw(ImpactPatterns::Explosion(20), snow, span, 1);
			Require(*std::min_element(explosion.begin(), explosion.end()) < -0.1f,
				"Explosion must deform both land and snow");
			for (int y = 0; y < N; ++y) {
				for (int x = 0; x < N; ++x) {
					const float value = explosion[y * N + x];
					Require(std::isfinite(value), "Impact generated non-finite displacement");
					const int wx = x < N/2 ? x : x - N, wy = y < N/2 ? y : y - N;
					if (std::hypot(static_cast<float>(wx), static_cast<float>(wy)) > 21) {
						Require(value == 0, "Explosion affected ground beyond radius cap");
					}
				}
			}
		}
		const auto forward = draw(ImpactPatterns::Directional(20, 10, 0, 1, true), snow, 0.8f, 1);
		Require(forward[14 * N] < -0.1f && forward[(N - 10) * N] == 0,
			"Shout must disturb ground ahead, not behind");
		const auto sideways = draw(ImpactPatterns::Directional(20, 10, 1, 0, true), snow, 0.8f, 1);
		Require(sideways[14] < -0.1f && sideways[14 * N] == 0,
			"Shout pattern did not turn with casting direction");
	}
	std::puts("PASS magic impacts: land/snow, directional shouts, radius caps and idempotence");
}

void TestShelterQueue()
{
	using ShelterQueue::Result;
	using Window = ShelterQueue::Window<128>;
	constexpr uint32_t total = Window::kTotal;
	constexpr float texel = 64.0f;
	constexpr float shown = 8192.0f * 0.47f;
	const auto nearCells = Window::CellsWithin(shown / texel + 1.0f), nearRefresh = Window::CellsWithin(896.0f / texel);
	Require(Window::CellsWithin(0) == 1 && Window::CellsWithin(1) == 9 && Window::CellsWithin(1000) == total, "Ranks must count cells by distance");
	Require(nearCells == 123 * 123 && nearRefresh == 29 * 29, "The nearest cells must fill the square the shaders show and one cell more, corners too");

	for (const int fps : { 25, 30, 38, 60, 144, 300 }) {
		ShelterQueue::Allowance allowance;
		uint32_t cells = 0;
		for (int frame = 0; frame < fps * 10; ++frame) { cells += allowance.Take(1.0 / fps, 24); }
		Require(cells >= 14399 && cells <= 14400, "The probe budget must be 1440 cells a second at every tested FPS");
	}
	ShelterQueue::Allowance stalled;
	Require(stalled.Take(20, 24) == 72 && stalled.Take(-1, 24) == 0 && stalled.Take(std::numeric_limits<double>::quiet_NaN(), 24) == 0,
		"A stall brings at most three steps' work, invalid time none");

	const auto distance = [](int32_t x, int32_t y, int32_t cx, int32_t cy) {
		return static_cast<float>(std::max(std::abs(x - cx), std::abs(y - cy)));
	};
	auto window = std::make_unique<Window>();
	uint32_t entered = 0;
	const auto enter = [&](uint32_t, float) { ++entered; };
	Require(window->Move(-70, 200, enter) && entered == total && !window->Move(-70, 200, enter), "A first window is all new; the same cell is no move");
	float last = 0;
	std::vector<unsigned> visits(total);
	const auto nearest = [&](uint32_t i, int32_t x, int32_t y, bool known) {
		const float d = distance(x, y, -70, 200);
		Require(!known && i == Window::Index(x, y) && d >= last, "Unknown ground must be probed nearest first, at its own index");
		last = d;
		++visits[i];
		return Result::kDone;
	};
	uint32_t updates = 0;
	for (uint32_t asked = 1; asked; ++updates) {
		const bool rushed = !window->Reached(nearCells);
		asked = window->Run(24, 96, nearCells, nearest);
		Require(asked <= (rushed ? 96u : 24u), "Probing must keep to its budget");
		if (updates == (nearCells + 95) / 96) { Require(window->Reached(nearCells), "Near ground must be known at the rushed rate"); }
	}
	Require(std::all_of(visits.begin(), visits.end(), [](unsigned n) { return n == 1; }) && std::isinf(window->NearestQueued()),
		"Every cell must be probed once, and then none be queued");

	entered = 0;
	window->Move(-69, 201, [&](uint32_t, float away) { ++entered; Require(away >= 63, "A step must bring in ground at the edge only"); });
	Require(entered == 255, "A diagonal step brings in one row and one column");
	entered = 0;
	window->Recheck();
	uint32_t again = 0;
	window->Run(total, total, 0, [&](uint32_t, int32_t, int32_t, bool known) { again += !known; return Result::kDone; });
	Require(entered == 0 && again == total, "A recheck probes every cell without handing any to another place");

	bool streamed = false;
	std::vector<uint8_t> filled(total);
	window->Forget();
	window->Move(0, 0, enter);
	const auto patchy = [&](uint32_t i, int32_t, int32_t, bool) {
		if (!streamed && i % 3) { return i % 3 == 1 ? Result::kNoLand : Result::kWait; }
		filled[i] = 1;
		return Result::kDone;
	};
	Require(window->Run(48, 48, 0, [](uint32_t, int32_t, int32_t, bool) { return Result::kNoLand; }) == 48, "Missing land must use up the budget");
	while (!window->Reached(total)) { window->Run(48, 48, 0, patchy); }
	Require(window->Run(48, 48, 0, patchy) == 0, "Missing land waits for its retry");
	streamed = true;
	window->Retry();
	while (!window->Reached(total)) { window->Run(48, 48, 0, patchy); }
	Require(std::all_of(filled.begin(), filled.end(), [](uint8_t v) { return v; }), "Late land must be found without a reset");

	std::fill(visits.begin(), visits.end(), 0u);
	uint32_t close = 0;
	window->Refresh(total * 4, nearRefresh, [&](uint32_t i, int32_t x, int32_t y, bool known) {
		Require(known, "Only known ground is refreshed");
		++visits[i];
		close += distance(x, y, 0, 0) <= 14.0f;
		return Result::kDone;
	});
	Require(close == total && std::all_of(visits.begin(), visits.end(), [](unsigned n) { return n >= 3; }), "A quarter of the refresh goes round the near ground, the rest round all other");
	window->Recheck();
	window->Refresh(total, nearRefresh, [](uint32_t, int32_t, int32_t, bool) { Require(false, "Unknown ground must not be refreshed"); return Result::kDone; });

	window->Run(nearCells, nearCells, 0, [](uint32_t, int32_t, int32_t, bool) { return Result::kDone; });
	std::fill(visits.begin(), visits.end(), 0u);
	window->Refresh(nearRefresh, nearRefresh, [&](uint32_t i, int32_t x, int32_t y, bool) {
		Require(distance(x, y, 0, 0) <= 14.0f, "While ground is queued the refresh stays near the player");
		++visits[i];
		return Result::kDone;
	});
	Require(std::count(visits.begin(), visits.end(), 1u) == nearRefresh, "The near refresh must reach each near cell once a round");

	window->Forget();
	window->Move(0, 0, enter);
	uint32_t refreshed = 0, filling = 0, due = 1000;
	while (!window->Reached(nearCells)) {
		uint32_t asked = 0;
		const uint32_t before = refreshed;
		window->Update(24, 4, nearCells, nearRefresh, due, [&](uint32_t, int32_t, int32_t, bool known) { ++asked; refreshed += known; return Result::kDone; });
		Require(asked <= 96 && refreshed - before <= 3, "The rush must keep to its budget, the refresh's share included");
		++filling;
	}
	Require(refreshed + 3 * 24 >= filling * 3 && due + 3 * filling >= 1000, "The refresh must keep its share while near ground is filled in");

	const auto play = [&](int fps, float speed, float heading, float seconds, float& nearAt, float& allAt, uint32_t& most) {
		using Field = ShelterQueue::Window<256>;
		auto field = std::make_unique<Field>();
		field->Start(false, Field::CellsWithin(63));
		ShelterQueue::Allowance allowance;
		ShelterProbe::Clock clock;
		uint32_t owed = 0;
		float x = 1000.0f, y = -3000.0f, closest = std::numeric_limits<float>::infinity();
		nearAt = allAt = -1;
		uint32_t asked = 0;
		const auto done = [&](uint32_t, int32_t, int32_t, bool) { ++asked; return Result::kDone; };
		for (int frame = 0; frame < static_cast<int>(seconds * fps); ++frame) {
			asked = 0;
			if (allAt >= 0) {
				x += std::cos(heading) * speed / fps;
				y += std::sin(heading) * speed / fps;
			}
			field->Move(static_cast<int32_t>(std::floor(x / texel)), static_cast<int32_t>(std::floor(y / texel)), [](uint32_t, float) {});
			owed = std::min(owed + clock.Advance(1.0f / fps, 16, total).cells, total);
			field->Update(allowance.Take(1.0 / fps, 24), nearAt < 0 ? 4 : 2, nearCells, nearRefresh, owed, done);
			const float now = static_cast<float>(frame + 1) / fps;
			if (nearAt < 0 && field->Reached(nearCells)) { nearAt = now; }
			if (allAt < 0) {
				if (field->Reached(total)) { allAt = now; }
			} else {
				closest = std::min(closest, field->NearestQueued() * texel);
				most = std::max(most, asked);
				Require(asked <= 2 * (1440u / fps + 1), "Moving may at most double the probing");
			}
		}
		return closest;
	};
	for (const int fps : { 25, 30, 38, 60, 144 }) {
		float closest[3], nearAt = 0, allAt = 0;
		uint32_t most[3]{};
		constexpr float speeds[3]{ 370, 500, 750 };
		for (int s = 0; s < 3; ++s) {
			closest[s] = std::numeric_limits<float>::infinity();
			for (const float heading : { 0.0f, 0.785f, 2.2f }) {
				closest[s] = std::min(closest[s], play(fps, speeds[s], heading, 40, nearAt, allAt, most[s]));
			}
		}
		Require(closest[0] > shown && closest[1] > shown && closest[2] > shown, "Moving must never show ground that is not probed");
		Require(nearAt > 0 && nearAt < 3.0f && allAt < 6, "A load must be probed near the player first");
		std::printf("PASS shelter queue at %d FPS: nearest queued ground %.0f running, %.0f sprinting, %.0f riding; most cells in a frame %u, %u, %u; after a load the %.0f units that show known in %.2f s, all in %.1f s\n",
			fps, closest[0], closest[1], closest[2], most[0], most[1], most[2], shown, nearAt, allAt);
	}
	std::puts("PASS shelter queue: order, budget, moves, recheck, missing land and refresh");
}

void CheckDecayPrecision(Field& field)
{
	Field legacy(DXGI_FORMAT_R8G8_UNORM);
	for (const float rate : {0.9999f, 0.999f, 0.99f}) {
		for (const float snow : {0.0f, 1.0f}) {
			Params p;
			p.stampParams[0][1] = rate;
			p.stampMotion[0][2] = snow;
			field.Clear(); field.Step(p);
			legacy.Clear(); legacy.Step(p);
			const float initial = field.Read()[0];
			const float oldInitial = legacy.Read()[0];
			const float stored = field.MetadataAtOrigin(0);
			Require(initial < -0.1f && stored < 1.0f, "Slow decay must be representable below one");
			Require(std::abs(stored - rate) <= 0.5f / 65535.0f + 1e-7f, "Decay rate quantization error");
			p.control[1] = 0; p.control[0] = 0.25f;
			for (int i = 0; i < 2400; ++i) { field.Step(p); legacy.Step(p); }
			const float recovered = field.Read()[0];
			const float expected = initial * std::pow(stored, 600.0f);
			Require(std::abs(recovered - expected) <= std::abs(expected) * 0.001f + 1e-6f,
				"Ten-minute recovery differs from stored-rate reference");
			Require(std::abs(recovered) < std::abs(initial) * 0.95f, "Mark did not recover");
			if (rate >= 0.999f) {
				Require(legacy.MetadataAtOrigin(0) == 1.0f && legacy.Read()[0] == oldInitial,
					"Legacy precision regression must reproduce a permanent mark");
			}
			Require(field.SnowAtOrigin() == snow, "Recovery changed snow classification");
			field.SaveCoarse(); field.Clear();
			p.control[0] = 0; p.coarse[0] = 1; p.coarse[3] = 0;
			field.Step(p, true);
			Require(std::abs(field.MetadataAtOrigin(0) - stored) < 1e-7f && field.SnowAtOrigin() == snow,
				"Coarse seeding changed recovery or snow classification");
			std::printf("PASS decay %.7f -> %.7f, snow %.0f, 600 s height %.7f (reference %.7f)\n",
				rate, stored, snow, recovered, expected);
		}
	}
	field.Clear();
}

void TestActiveShelterFades()
{
	for (const uint32_t size : {0u, 65u, 16384u}) {
		ShelterTransition::FadeCells active;
		active.Reset(size);
		std::vector<uint8_t> roof(size, 0), cap(size, 255);
		std::vector<float> oldRoof(size, 0), oldCap(size, 255), newRoof = oldRoof, newCap = oldCap;
		std::vector<uint8_t> oldRoofBytes = roof, oldCapBytes = cap, newRoofBytes = roof, newCapBytes = cap;
		std::mt19937 random(20260925);
		bool oldPending = false;
		uint64_t fullVisits = 0, activeVisits = 0;
		for (unsigned frame = 0; frame < 1200; ++frame) {
			if (frame == 600) {
				active.Reset(size);
				std::fill(roof.begin(), roof.end(), 0); std::fill(cap.begin(), cap.end(), 255);
				oldRoof.assign(size, 0); oldCap.assign(size, 255); newRoof = oldRoof; newCap = oldCap;
				oldRoofBytes = newRoofBytes = roof; oldCapBytes = newCapBytes = cap; oldPending = false;
			}
			if (frame == 400) {
				std::fill(roof.begin(), roof.end(), 0); std::fill(cap.begin(), cap.end(), 255);
				active.ActivateAll(); oldPending = true;
			}
			if (size && (frame < 20 || frame == 200 || frame == 401 || frame == 700)) {
				const auto changes = frame == 200 ? size : 24u;
				for (uint32_t j = 0; j < changes; ++j) {
					const auto i = frame == 200 ? j : random() % size;
					roof[i] = (random() & 1) ? 255 : 0; cap[i] = static_cast<uint8_t>(random());
					active.Activate(i); active.Activate(i); oldPending = true;
				}
			}
			const float dt = frame % 47 == 0 ? 0.0f : frame % 59 == 0 ?
				std::numeric_limits<float>::quiet_NaN() : frame % 3 == 0 ? 0.2f : 1.0f / 144;
			const float alpha = ShelterTransition::Alpha(dt);
			unsigned oldDirty = 0, newDirty = 0;
			const auto step = [&](uint32_t i, auto& r, auto& c, auto& rb, auto& cb, unsigned& dirty) {
				bool pending = ShelterTransition::Advance(r[i], roof[i], alpha);
				pending |= ShelterTransition::Advance(c[i], cap[i], alpha);
				const auto rByte = static_cast<uint8_t>(r[i] + 0.5f), cByte = static_cast<uint8_t>(c[i] + 0.5f);
				dirty |= (rByte != rb[i] ? 1u : 0u) | (cByte != cb[i] ? 2u : 0u);
				rb[i] = rByte; cb[i] = cByte;
				return pending;
			};
			if (oldPending) {
				oldPending = false; fullVisits += size;
				for (uint32_t i = 0; i < size; ++i) { oldPending |= step(i, oldRoof, oldCap, oldRoofBytes, oldCapBytes, oldDirty); }
			}
			bool newPending = false;
			activeVisits += active.Advance([&](uint32_t i) {
				Require(i < size, "Fade mask tail escaped cell array");
				const bool pending = step(i, newRoof, newCap, newRoofBytes, newCapBytes, newDirty);
				newPending |= pending; return pending;
			});
			Require(oldPending == newPending && oldDirty == newDirty, "Active fades changed pending/dirty state");
			Require(oldRoof == newRoof && oldCap == newCap && oldRoofBytes == newRoofBytes && oldCapBytes == newCapBytes,
				"Active fades differ from full sweep");
		}
		Require(!oldPending, "Fade test should finish fully settled");
		Require(activeVisits <= fullVisits, "Active fades increased cell visits");
		std::printf("PASS active shelter fades: %u cells, %llu visits vs %llu full, exact floats/bytes/dirty; sparse, dense, reset, reversal, pause\n",
			size, static_cast<unsigned long long>(activeVisits), static_cast<unsigned long long>(fullVisits));
	}
}

template <uint32_t Size>
__declspec(noinline) void FilterBefore(const uint8_t* src, uint8_t* dst, uint32_t* scratch, int radius)
{

	BoxFilter::detail::Sliding<Size>(src, dst, scratch, radius);
}
template <uint32_t Size>
__declspec(noinline) void FilterAfter(const uint8_t* src, uint8_t* dst, uint32_t* scratch, int radius)
{
	BoxFilter::Apply<Size>(src, dst, scratch, radius);
}
template <uint32_t Size>
void CheckBoxFilter(bool timing)
{
	std::vector<uint8_t> source(Size * Size), before(source.size()), after(source.size());
	std::vector<uint32_t> scratch(source.size());
	std::mt19937 rng(20260927);
	for (unsigned pattern = 0; pattern < 5; ++pattern) {
		for (size_t i = 0; i < source.size(); ++i) {
			source[i] = pattern == 0 ? 0 : pattern == 1 ? 255 : pattern == 2 ?
				static_cast<uint8_t>(rng()) : pattern == 3 ? ((i % Size + i / Size) % 2 ? 255 : 0) : 0;
		}
		if (pattern == 4) { source[0] = 255; source.back() = 131; }
		for (int radius = 0; radius <= static_cast<int>(Size / 4); ++radius) {
			FilterBefore<Size>(source.data(), before.data(), scratch.data(), radius);
			FilterAfter<Size>(source.data(), after.data(), scratch.data(), radius);
			Require(before == after, "Fixed filter differs from original sliding filter");

			for (uint32_t i = 0; i < source.size(); ++i) {
				if constexpr (Size > 16) {
					if (i != 0 && i != Size - 1 && i != Size && i != Size * Size - 1 && i != Size * Size / 2 + Size / 2) { continue; }
				}
				uint32_t sum = 0;
				for (int dy = -radius; dy <= radius; ++dy) {
					for (int dx = -radius; dx <= radius; ++dx) {
						const auto x = (i % Size + dx) & (Size - 1), y = (i / Size + dy) & (Size - 1);
						sum += source[y * Size + x];
					}
				}
				Require(after[i] == sum / ((2 * radius + 1) * (2 * radius + 1)), "Direct convolution disagrees at seam/interior");
			}
		}
	}
	std::printf("PASS box filter %ux%u: every radius 0..%u, five patterns, exact bytes and wrap checks\n", Size, Size, Size / 4);
	if (!timing) { return; }
	for (auto& value : source) { value = static_cast<uint8_t>(rng()); }
	for (int radius : {1, 2, 3}) {
		std::vector<double> times[2]; uint64_t checksum[2]{};
		for (unsigned round = 0; round < 11; ++round) {
			for (unsigned order = 0; order < 2; ++order) {
				const unsigned which = (round + order) % 2;
				const auto start = std::chrono::steady_clock::now();
				for (unsigned repeat = 0; repeat < 80; ++repeat) {
					if (which) { FilterAfter<Size>(source.data(), after.data(), scratch.data(), radius); }
					else { FilterBefore<Size>(source.data(), after.data(), scratch.data(), radius); }
					checksum[which] += after[(repeat * 7919u) % after.size()];
				}
				const double us = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - start).count() / 80;
				if (round) { times[which].push_back(us); }
			}
		}
		Require(checksum[0] == checksum[1], "Filter benchmark output mismatch");
		for (auto& values : times) { std::sort(values.begin(), values.end()); }
		std::printf("FILTER CPU %u radius %d: sliding %.3f us -> fixed/fallback %.3f us (median, 10 rounds x 80, checksum %llu)\n",
			Size, radius, times[0][5], times[1][5], static_cast<unsigned long long>(checksum[0]));
	}
}

template <uint32_t S>
__declspec(noinline) float OldShelterLookup(const uint8_t* roof, int32_t cx, int32_t cy, int32_t x, int32_t y)
{
	if (!roof || std::abs(x - cx) >= static_cast<int32_t>(S / 2) || std::abs(y - cy) >= static_cast<int32_t>(S / 2)) { return 0.0f; }
	return static_cast<float>(roof[(static_cast<uint32_t>(y) & (S - 1)) * S + (static_cast<uint32_t>(x) & (S - 1))]) * (1.0f / 255.0f);
}
template <uint32_t S>
__declspec(noinline) void OldCoverageCombine(const uint8_t* src, uint8_t* dst, int32_t bx, int32_t by,
	const uint8_t* roof, int32_t cx, int32_t cy)
{
	for (uint32_t i = 0; i < 256 * 256; ++i) {
		const int32_t x = bx + static_cast<int32_t>(((i & 255) - static_cast<uint32_t>(bx)) & 255);
		const int32_t y = by + static_cast<int32_t>(((i / 256) - static_cast<uint32_t>(by)) & 255);
		const float open = 1.0f - OldShelterLookup<S>(roof, cx, cy, x, y);
		dst[i] = static_cast<uint8_t>(static_cast<float>(src[i]) * open);
	}
}
template <uint32_t S>
void CheckCoverageCombine(bool timing)
{
	std::vector<uint8_t> src(256 * 256), roof(S * S), old(src.size()), result(src.size(), 173);
	std::mt19937 rng(20260927);
	for (auto& v : src) { v = static_cast<uint8_t>(rng()); }
	for (auto& v : roof) { v = static_cast<uint8_t>(rng()); }
	const int offsets[]{-512, -256, -192, -191, -128, -64, -1, 0, 1, 63, 64, 127, 128, 191, 192, 256, 512};
	unsigned cases = 0;
	for (int centre : {-1000000, -257, -128, -1, 0, 127, 256, 1000000}) {
		for (int dx : offsets) {
			for (int dy : offsets) {
				const int cx = centre + dx, cy = -centre + dy;
				const uint8_t* view = cases % 7 == 0 ? nullptr : roof.data();
				OldCoverageCombine<S>(src.data(), old.data(), centre - 128, -centre - 128, view, cx, cy);
				const auto count = CoverageShelter::Combine<256, S>(src.data(), result.data(), centre - 128, -centre - 128, view, cx, cy);
				Require(old == result, "Coverage overlap changed map bytes");
				Require(count <= (S - 1) * (S - 1) && (view || count == 0), "Coverage overlap exceeded valid interior");
				++cases;
			}
		}
	}

	for (unsigned value = 0; value < 256; ++value) {
		std::fill(roof.begin(), roof.end(), static_cast<uint8_t>(value));
		for (size_t i = 0; i < src.size(); ++i) { src[i] = static_cast<uint8_t>((i % 256) + (i / 256) * 17); }
		if (value == 0) {
			std::array<bool, 256> seen{};
			for (int y = -63; y <= 63; ++y) {
				for (int x = -63; x <= 63; ++x) { seen[src[(static_cast<uint32_t>(y) & 255) * 256 + (static_cast<uint32_t>(x) & 255)]] = true; }
			}
			Require(std::all_of(seen.begin(), seen.end(), [](bool v) { return v; }), "Coverage test missed a byte value");
		}
		OldCoverageCombine<S>(src.data(), old.data(), -128, -128, roof.data(), 0, 0);
		CoverageShelter::Combine<256, S>(src.data(), result.data(), -128, -128, roof.data(), 0, 0);
		Require(old == result, "Coverage scaling rounding differs");
	}
	std::printf("PASS coverage combine at %u: %u moving/wrapped/negative/disabled windows, byte-pair rounding and stale-output replacement\n", S, cases);
	if (!timing) { return; }
	for (auto& v : src) { v = static_cast<uint8_t>(rng()); }
	for (auto& v : roof) { v = static_cast<uint8_t>(rng()); }
	for (int mode = 0; mode < 3; ++mode) {
		const auto* view = mode == 2 ? nullptr : roof.data();
		const int cx = mode == 1 ? 190 : 0;
		std::vector<double> times[2]; uint64_t sums[2]{};
		for (unsigned round = 0; round < 11; ++round) {
			for (unsigned order = 0; order < 2; ++order) {
				const unsigned which = (round + order) % 2;
				const auto start = std::chrono::steady_clock::now();
				for (unsigned k = 0; k < 80; ++k) {
					if (which) { CoverageShelter::Combine<256, S>(src.data(), result.data(), -128, -128, view, cx, 0); }
					else { OldCoverageCombine<S>(src.data(), result.data(), -128, -128, view, cx, 0); }
					sums[which] += result[k * 7919 % result.size()];
				}
				const auto us = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - start).count() / 80;
				if (round) { times[which].push_back(us); }
			}
		}
		Require(sums[0] == sums[1], "Combine benchmark checksum mismatch");
		for (auto& v : times) { std::sort(v.begin(), v.end()); }
		std::printf("COMBINE CPU mode %d (full/edge/disabled): %.3f -> %.3f us, checksum %llu\n", mode,
			times[0][5], times[1][5], static_cast<unsigned long long>(sums[0]));
	}
}

static void TestActorSnowHeight()
{
	const float nan = std::numeric_limits<float>::quiet_NaN();
	Require(ActorSnowHeightMath::Offset(110, 100, true) == 10, "Snow height is the surface above the root");
	Require(ActorSnowHeightMath::Offset(110, 100, false) == 0, "No snow means no height");
	Require(ActorSnowHeightMath::Offset(90, 100, true) == 0, "A surface below the root means no height");
	Require(ActorSnowHeightMath::Offset(nan, 100, true) == 0, "A height that is not finite reads zero");
	std::puts("PASS snow height: surface above the root, zero without snow, below the root or not finite");
}

void TestFirstSnowFill()
{
	constexpr uint32_t N = 256, budget = 2048, rush = 4;
	constexpr int32_t  half = N / 2;
	using Grid = CoverageWorkQueue::Grid<N>;
	const auto offset = [](uint32_t at, int32_t centre) { return static_cast<int32_t>((at - static_cast<uint32_t>(centre) + half) & (N - 1)) - half; };
	for (const auto& [cx, cy] : { std::pair{ 0, 0 }, std::pair{ -1000, 777 }, std::pair{ 129, -4097 } }) {
		auto     work = std::make_unique<Grid>();
		uint32_t entered = 0;
		work->Move(cx, cy, [&](uint32_t) { ++entered; });
		Require(entered == N * N && work->Count() == N * N, "Every slot enters once");
		std::vector<bool> seen(N * N);
		int32_t           last = 0, after[2]{};
		for (uint32_t n = 0; n < N * N; ++n) {
			const auto    i = work->Pop();
			const int32_t away = std::max(std::abs(offset(i % N, cx)), std::abs(offset(i / N, cy)));
			Require(!seen[i] && away >= last, "Snow is filled in from the player outwards, each cell once");
			seen[i] = true;
			last = away;
			if (n + 1 == budget * rush) { after[0] = away; }
			if (n + 1 == 2 * budget * rush) { after[1] = away; }
		}
		Require(after[0] >= 44 && after[1] >= 63, "The ground round the player must be known in the first two frames");
	}

	// Ground that never loads: one cell in seven, and one of them under the player.
	auto work = std::make_unique<Grid>();
	int32_t x = 40, y = -90;
	work->Move(x, y, [](uint32_t) {});
	std::vector<bool> looked(N * N);
	uint32_t          fast = 0, slow = 0;
	for (int frame = 0; frame < 200; ++frame) {
		if (frame % 5 == 4) { work->Move(++x, y, [](uint32_t) {}); }
		const uint32_t limit = work->Limit(budget, rush);
		if (limit > budget) {
			Require(!slow, "Once every cell has been looked at the pace must stay down");
			++fast;
		} else {
			if (!slow) { Require(std::all_of(looked.begin(), looked.end(), [](bool v) { return v; }), "The pace must stay up until every cell has been looked at"); }
			++slow;
		}
		for (uint32_t n = 0; n < limit; ++n) {
			const auto i = work->Pop();
			looked[i] = true;
			if (i % 7 == 0) { work->Push(i); }
		}
	}
	Require(fast == N * N / (budget * rush) && work->Count() > 0, "Cells that never load must not keep the fast pace on");
	work->Reset();
	work->Move(x, y, [](uint32_t) {});
	Require(work->Limit(budget, rush) == budget * rush, "A load starts the fast pace again");
	std::printf("PASS first snow fill: from the player outwards, 44 cells known in the first frame and 63 in the second; fast for %u frames, then the normal pace though %u cells never load\n", fast, N * N / 7);
}

// The mean over the known texels, added up one by one.
template <uint32_t N>
void CheckKnownFilter()
{
	std::mt19937          random(7);
	std::vector<uint8_t>  src(N * N), known(N * N), out(N * N), whole(N * N);
	std::vector<uint64_t> sums;
	std::vector<uint32_t> rowSums(N * N);
	for (const int radius : { 0, 1, 2, 3, 5 }) {
		for (const uint32_t share : { 0u, 1u, 50u, 99u, 100u }) {
			for (uint32_t i = 0; i < N * N; ++i) {
				src[i] = static_cast<uint8_t>(random());
				known[i] = random() % 100 < share;
			}
			BoxFilter::ApplyKnown<N>(src.data(), known.data(), out.data(), sums, radius);
			for (uint32_t i = 0; i < N * N; ++i) {
				uint32_t sum = 0, count = 0;
				for (int dy = -radius; dy <= radius; ++dy) {
					for (int dx = -radius; dx <= radius; ++dx) {
						const uint32_t at = ((i / N + dy) & (N - 1)) * N + ((i % N + dx) & (N - 1));
						sum += known[at] ? src[at] : 0;
						count += known[at];
					}
				}
				Require(out[i] == (count ? sum / count : 0), "The seam must be the mean of the known ground alone");
			}
			if (share == 100 && radius) {
				BoxFilter::Apply<N>(src.data(), whole.data(), rowSums.data(), radius);
				Require(out == whole, "With all ground known the seam must be the one it always was");
			}
		}
	}
}

void TestSnowBurst()
{
	using Window = CoverageFill::Window<256>;
	using CoverageFill::Ground;
	constexpr uint32_t budget = 2048, rush = budget * CoverageFill::kFirstFillRush;
	constexpr double   frame = 1.0 / 60.0;
	const auto snow = [](uint32_t, int32_t, int32_t) { return Ground::kSnow; };
	// A clock that only the looks move, a_cost milliseconds each.
	const auto fillAt = [](uint32_t looks, Window& window, double now, double cost, auto&& look) {
		double spent = 0.0;
		return window.Fill(looks, now, [&](uint32_t i, int32_t x, int32_t y) { spent += cost; return look(i, x, y); }, [&] { return spent; });
	};
	const auto fill = [&](Window& window, double now, double cost, auto&& look) { return fillAt(budget, window, now, cost, look); };

	auto       window = std::make_unique<Window>(64.0f);
	const auto start = [&] { window->Forget(); window->Move(-37, 1201); };
	start();
	const auto fast = fill(*window, 0.0, 0.0001, snow);
	Require(fast.first && fast.filled == Window::kTotal && window->Pending() == 0 && window->KnownReach() == 127,
		"On a quick machine the first frame after a load must know all the snow");

	// Too slow for that: the first look is over once its 12 ms are, and goes on at the old pace.
	start();
	constexpr double slow = 0.0007;
	const auto       first = fill(*window, 0.0, slow, snow);
	const int32_t    reach = window->KnownReach();
	Require(first.looked > rush && first.looked * slow >= CoverageFill::kBurstMs && first.looked * slow <= CoverageFill::kBurstMs + CoverageFill::kLooksPerClock * slow,
		"The first look must take its 12 ms and no more");
	Require(reach >= 60, "Those 12 ms must reach past the near ground");
	Require(fill(*window, frame, slow, snow).looked == rush, "The burst is spent once, then the first look keeps its usual pace");
	// Ten times slower still, the time rules alone: no number of cells is owed first.
	start();
	const auto heavy = fill(*window, 0.0, 0.01, snow);
	Require(heavy.looked >= 1200 && heavy.looked <= 1280, std::format("At 10 us a look the first frame must stop at its 12 ms ({} looks)", heavy.looked).c_str());
	for (int i = 1; window->Pending(); ++i) { Require(fill(*window, i * frame, 0.01, snow).looked <= budget, "and no later frame may look at more than the budget"); }

	// A walk never bursts; a jump to new ground does.
	start();
	fill(*window, 0.0, 0.0001, snow);
	for (int i = 1; i <= 60; ++i) { window->Move(-37 + i, 1201); }
	Require(window->Pending() == 60 * 256 && fill(*window, frame, 0.0001, snow).looked == budget, "New ground on the way is filled at the normal pace");
	window->Move(4000, 1201);
	const auto jump = fill(*window, 2 * frame, 0.0001, snow);
	Require(jump.filled == Window::kTotal && window->KnownReach() == 127, "After a jump the first frame must know the snow again");

	// The land comes in a second after the window does.
	const auto loads = [&](double at, double until, int32_t within) {
		start();
		for (double now = 0.0; now < until; now += frame) {
			fill(*window, now, 0.0001, [&](uint32_t, int32_t, int32_t) { return now >= at ? Ground::kSnow : Ground::kNotLoaded; });
			if (now >= at && window->KnownReach() >= within) { return now - at; }
		}
		return 1e9;
	};
	constexpr int32_t nearCells = 45;
	double            latest = 0.0;
	for (const double at : { 0.02, 0.27, 1.02, 1.31 }) { latest = std::max(latest, loads(at, 3.0, nearCells)); }
	Require(latest < 0.25, std::format("Near ground must be snow within a quarter second of loading ({:.3f} s)", latest).c_str());
	start();
	const auto          isNear = [](int32_t x, int32_t y) { return std::hypot(x + 37.0f, y - 1201.0f) * 64.0f < CoverageFill::kNearReach; };
	std::vector<double> lastLook(Window::kTotal, -1.0);
	double              soonest = 1e9, farSoonest = 1e9, hurried = 0.0;
	for (double now = 0.0; now < 1.5; now += frame) {
		const auto missed = fill(*window, now, 0.0001, [&](uint32_t i, int32_t x, int32_t y) {
			auto& least = isNear(x, y) ? soonest : farSoonest;
			if (lastLook[i] >= 0.0) { least = std::min(least, now - lastLook[i]); }
			lastLook[i] = now;
			return Ground::kNotLoaded;
		});
		if (missed.looked > budget) { hurried += missed.looked * 0.0001; }
		Require(now < 1.0 || missed.looked <= budget, "Ground that never loads must cost no more than the budget in the end");
	}
	Require(hurried <= CoverageFill::kBurstMs + CoverageFill::kLooksPerClock * 0.0001, "The 12 ms are for a whole load, not for each frame of it");
	Require(soonest >= 0.05 - 1e-9 && soonest < 0.1 && farSoonest >= 0.5 - 1e-9 && farSoonest < 0.6, "Near ground is asked after every 0.05 s, far ground every 0.5 s");

	// Near ground that never loads must not keep far ground from being asked after.
	start();
	std::fill(lastLook.begin(), lastLook.end(), 0.0);
	std::vector<uint32_t> looks(Window::kTotal);
	double                nearWait = 0.0, farWait = 0.0;
	for (double now = 0.0; now < 10.0; now += frame) {
		fill(*window, now, 0.0001, [&](uint32_t i, int32_t x, int32_t y) {
			auto& wait = isNear(x, y) ? nearWait : farWait;
			wait = std::max(wait, now - lastLook[i]);
			lastLook[i] = now;
			++looks[i];
			return Ground::kNotLoaded;
		});
	}
	for (const double last : lastLook) { farWait = std::max(farWait, 10.0 - last); }
	const uint32_t fewest = *std::min_element(looks.begin(), looks.end());
	Require(fewest > 2 && farWait < 2.5 && nearWait < 0.25,
		std::format("With no near ground ever loading, far ground must be asked after all the same (the least {} times in 10 s, {:.2f} s apart at most; near {:.2f} s)", fewest, farWait, nearWait).c_str());

	// A walk at a budget the new ground alone takes whole: ground that had not loaded must be asked after all the same.
	struct Patch
	{
		int32_t  y;
		uint32_t looks{}, missing{ 64 };
		double   known{};
		bool     Has(int32_t a_x, int32_t a_y) const { return a_x >= 0 && a_x < 8 && a_y >= y && a_y < y + 8; }
	};
	constexpr uint32_t little = 32;
	constexpr double   loaded = 5.0;
	Patch              nearPatch{ 1201 + 20 }, farPatch{ 1201 + 100 };
	start();
	const auto walk = [&](double now, uint32_t looks) {
		return fillAt(looks, *window, now, 0.0002, [&](uint32_t, int32_t x, int32_t y) {
			for (auto* patch : { &nearPatch, &farPatch }) {
				if (!patch->Has(x, y)) { continue; }
				++patch->looks;
				if (now < loaded) { return Ground::kNotLoaded; }
				if (!--patch->missing) { patch->known = now - loaded; }
			}
			return Ground::kSnow;
		});
	};
	while (walk(0.0, budget).first) {}
	Require(nearPatch.looks == 64 && farPatch.looks == 64 && window->Pending() == 128, "All but the two patches is known before the walk");
	uint32_t behind = 0;
	for (int i = 1; i <= 600; ++i) {
		if (i % 8 == 1) { window->Move(-37 + i / 8 + 1, 1201); }
		const auto walked = walk(i * frame, little);
		Require(walked.looked == little, "The walk must leave nothing of the budget over");
		if (i * frame < loaded) { behind = std::max(behind, window->Pending() - 128); }
	}
	Require(nearPatch.looks > 64 && farPatch.looks > 64 && !nearPatch.missing && !farPatch.missing && nearPatch.known < 0.5 && farPatch.known < 2.0,
		std::format("On a walk at {} looks a frame, ground that had not loaded must be asked after (near {} times, {} cells missing, known {:.2f} s after it loads; far {} times, {} missing, {:.2f} s)",
			little, nearPatch.looks - 64, nearPatch.missing, nearPatch.known, farPatch.looks - 64, farPatch.missing, farPatch.known).c_str());
	// The same walk with no ground loading at all.
	start();
	std::fill(looks.begin(), looks.end(), 0);
	uint32_t again[2]{};
	const auto never = [&](uint32_t i, int32_t x, int32_t y) {
		if (looks[i]++) { ++again[isNear(x, y)]; }
		return Ground::kNotLoaded;
	};
	while (fill(*window, 0.0, 0.0002, never).first) {}
	for (int i = 1; i <= 600; ++i) {
		if (i % 8 == 1) {
			window->Move(-37 + i / 8 + 1, 1201);
			for (uint32_t y = 0; y < 256; ++y) { looks[Window::kTotal / 256 * y + ((-37 + i / 8 + 1 + 127) & 255)] = 0; }
		}
		fillAt(little, *window, i * frame, 0.0001, never);
	}
	Require(again[0] > 200 && again[1] > 200, std::format("nor may all of it waiting keep any kind of ground out ({} looks at far ground, {} at near)", again[0], again[1]).c_str());

	// While the window fills, ground not looked at yet must not drag down the snow beside it.
	const auto patchy = [](uint32_t, int32_t x, int32_t y) { return (x * 7 + y * 13) % 29 > 6 ? Ground::kSnow : Ground::kBare; };
	std::vector<uint8_t>  smooth(Window::kTotal), before;
	std::vector<uint32_t> rowSums(Window::kTotal);
	size_t                low = 0, steps = 0;
	start();
	while (window->Pending()) {
		fill(*window, steps++ * frame, 0.01, snow);
		window->Smooth(smooth.data(), rowSums.data(), 1);
		for (int32_t y = 1201 - 128; y < 1201 + 128; ++y) {
			for (int32_t x = -37 - 128; x < -37 + 128; ++x) { low += window->Filled(x, y) && smooth[CoverageWorkQueue::Grid<256>::Index(x, y)] != 255; }
		}
	}
	Require(steps > 4 && low == 0, std::format("No snow may stand lower at the edge of what is known and swell up later ({} cells did)", low).c_str());

	// Looked at again, known snow stands until the new answer; ground left behind gives the new ground nothing.
	start();
	while (window->Pending()) { fill(*window, 0.0, 0.0001, patchy); }
	window->Smooth(smooth.data(), rowSums.data(), 1);
	before = smooth;
	window->Recheck();
	window->Move(-37, 1201);
	for (int i = 0; window->Pending(); ++i) {
		fill(*window, i * frame, 0.01, patchy);
		window->Smooth(smooth.data(), rowSums.data(), 1);
		Require(smooth == before, "A second look at the same ground must not move the snow");
	}
	window->Move(-37 + 100, 1201);
	window->Smooth(smooth.data(), rowSums.data(), 0);
	for (int32_t y = 1201 - 128; y < 1201 + 128; ++y) {
		for (int32_t x = -37 + 128; x < -37 + 228; ++x) { Require(smooth[CoverageWorkQueue::Grid<256>::Index(x, y)] == 0, "New ground must not show the snow of the ground it replaced"); }
	}

	// A frame as SnowCoverage::Update goes. Onto ground that has not loaded, the snow left behind must go from the map.
	const auto update = [&](int32_t x, double now, double cost, auto&& look) {
		window->Move(x, 1201);
		if (!window->Dirty() && !window->Pending()) { return false; }
		fill(*window, now, cost, look);
		if (!window->Dirty()) { return false; }
		window->Smooth(smooth.data(), rowSums.data(), 1);
		window->Shown();
		return true;
	};
	const auto shown = [&](int32_t x, int32_t y) { return smooth[CoverageWorkQueue::Grid<256>::Index(x, y)]; };
	const auto nothing = [](uint32_t, int32_t, int32_t) { return Ground::kNotLoaded; };
	for (const int32_t steps2 : { 1, 100 }) {
		start();
		Require(update(-37, 0.0, 0.0001, snow) && !update(-37, frame, 0.0001, snow), "A window all known is shown once");
		for (int32_t i = 1; i <= 6; ++i) { Require(update(-37 + i * steps2, i * frame, 0.0001, nothing), "Ground that enters must change the map, loaded or not"); }
		size_t stale = 0, lost = 0;
		for (int32_t y = 1201 - 128; y < 1201 + 128; ++y) {
			for (int32_t x = -37 + 128 + 1; x < -37 + 128 + 6 * steps2 - 1; ++x) { stale += x >= -37 + 6 * steps2 - 128 && shown(x, y) != 0; }
			for (int32_t x = -37 + 6 * steps2 - 126; x < -37 + 127; ++x) { lost += shown(x, y) != 255; }
		}
		Require(stale == 0 && lost == 0, std::format("No snow of the ground left behind may be shown on new ground ({} cells), nor known snow be lost ({})", stale, lost).c_str());
	}

	// Gone elsewhere with the window half looked at: what was queued for the old place must not come before the new middle.
	const auto firstLooks = [&](int32_t toX, int32_t toY) {
		std::vector<std::pair<int32_t, int32_t>> order;
		window->Move(toX, toY);
		fill(*window, 1.0, 0.01, [&](uint32_t, int32_t x, int32_t y) { order.emplace_back(x - toX, y - toY); return Ground::kSnow; });
		return order;
	};
	for (const auto& [dx, dy] : { std::pair{ 256, 0 }, { 0, -256 }, { 5000, 3000 }, { 100, 0 }, { 40, -33 } }) {
		for (const bool loaded : { true, false }) {
			start();
			for (uint32_t looked = 0; looked < 8192;) { looked += fill(*window, 0.0, 0.01, [&](uint32_t, int32_t, int32_t) { return loaded ? Ground::kSnow : Ground::kNotLoaded; }).looked; }
			const auto order = firstLooks(-37 + dx, 1201 + dy);
			Require(!order.empty() && order.front() == std::pair{ 0, 0 } && window->KnownReach() >= 16,
				std::format("A jump of ({}, {}) from a window half known must start at the new middle ({} cells known round it)", dx, dy, window->KnownReach()).c_str());
		}
	}
	// One cell short of a leap the window goes on as on a walk; from a leap on it starts anew. All of it is known in the end.
	for (const auto& [dx, dy] : { std::pair{ 31, 0 }, { 32, 0 }, { 33, 0 }, { -31, 0 }, { -32, 0 }, { -33, 0 }, { 0, 31 }, { 0, -32 }, { 0, 33 }, { 31, -31 }, { 31, -32 }, { -33, 31 } }) {
		const int32_t  step = std::max(std::abs(dx), std::abs(dy));
		const bool     leap = step >= 32;
		const auto     what = [&](const char* must) { return std::format("A step of ({}, {}) {}", dx, dy, must); };
		const uint32_t entered = Window::kTotal - (256 - std::abs(dx)) * (256 - std::abs(dy));
		start();
		fill(*window, 0.0, 0.0001, snow);
		window->Move(-37 + dx, 1201 + dy);
		Require(window->Dirty() && window->Pending() == (leap ? Window::kTotal : entered), what("must queue the ground that entered, or all of it after a leap").c_str());
		window->Smooth(smooth.data(), rowSums.data(), 0);
		size_t kept = 0;
		for (const auto value : smooth) { kept += value == 255; }
		Require(kept == Window::kTotal - entered, what("must keep the snow of the ground that stays, and no other").c_str());
		const auto next = fill(*window, frame, 0.0001, snow);
		Require(leap ? next.looked == Window::kTotal : next.looked == budget, what("must burst from a leap on and not before").c_str());
		for (int i = 2; window->Pending(); ++i) { Require(i < 20 && fill(*window, i * frame, 0.0001, snow).looked <= budget, what("must be over soon").c_str()); }
		Require(window->KnownReach() == 127, what("must leave no cell out").c_str());

		start();
		for (uint32_t looked = 0; looked < 8192;) { looked += fill(*window, 0.0, 0.01, snow).looked; }
		const auto order = firstLooks(-37 + dx, 1201 + dy);
		Require((order.front() == std::pair{ 0, 0 }) == leap && window->Filled(-37 + dx, 1201 + dy), what("from a window half known must start anew from a leap on").c_str());
		for (int i = 1; window->Pending(); ++i) { Require(i < 60, what("must be over soon").c_str()); fill(*window, 1.0 + i * frame, 0.01, snow); }
		Require(window->KnownReach() == 127, what("from a window half known must leave no cell out").c_str());
	}
	{
		auto       queue = std::make_unique<CoverageWorkQueue::Grid<256>>();
		const auto none = [](uint32_t) {};
		queue->Move(0, 0, none);
		for (int i = 0; i < 8192; ++i) { queue->Pop(); }
		queue->Move(256, 0, none);
		Require(queue->Count() == Window::kTotal && queue->Pop() == queue->Index(256, 0), "The queue itself starts anew at the new middle too");
	}

	// A game loaded in the same world, a few steps away: looked at anew in one burst, and no known snow goes meanwhile.
	for (const bool whole : { true, false }) {
		start();
		if (whole) { update(-37, 0.0, 0.0001, snow); }
		else { update(-37, 0.0, 0.01, snow); }
		const int32_t known = window->KnownReach();
		window->RecheckSoon();
		const auto order = firstLooks(-37 + 10, 1201);
		Require(order.size() >= 1200 && order.front() == std::pair{ 0, 0 }, "A load must start a burst at the player, however near the last place was");
		window->Smooth(smooth.data(), rowSums.data(), 0);
		for (int32_t y = 1201 - known; y <= 1201 + known; ++y) {
			for (int32_t x = -37 + 10 - 128; x <= -37 + known; ++x) { Require(x < -37 - known || shown(x, y) == 255, "Snow known before the load must stand until it is looked at again"); }
		}
		const auto after = fill(*window, 1.0 + frame, 0.01, snow);
		Require(after.looked == budget, "and the load must start one burst, not one a frame");
	}

	start();
	while (window->Pending()) { fill(*window, 0.0, 0.0001, patchy); }
	window->Move(-37 + 100, 1201);
	const auto began = std::chrono::steady_clock::now();
	for (int i = 0; i < 20; ++i) { window->Smooth(smooth.data(), rowSums.data(), 1); }
	const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - began).count() / 20;
	std::printf("PASS snow burst: all 65536 cells in the first frame, or 12 ms of them (%d cells out at 0.7 us each); near ground %.3f s after it loads at the latest, far ground asked after within %.2f s though near ground never loads; on a walk that takes the whole budget near ground %.2f s and far ground %.2f s after it loads, %u cells behind at most; no swelling at the edge of a fill of %zu frames; seam over part-known ground %.2f ms\n",
		reach, latest, farWait, nearPatch.known, farPatch.known, behind, steps, ms);
}

void TestFirstAnswers()
{
	using namespace ShelterTransition;
	constexpr uint8_t open = 255, floor = 40;
	constexpr int     fps = 60, checkedAt = 30, frames = 240;
	const auto        run = [](bool flat, bool atOnce, uint8_t answer) {
		uint8_t              target = InitialCap(flat, true);
		float                shown = target;
		bool                 checked = false;
		std::vector<uint8_t> seen;
		for (int frame = 0; frame < frames; ++frame) {
			if (frame == checkedAt) {
				target = answer;
				if (ShowsAtOnce(checked, atOnce, false)) { shown = target; }
				checked = true;
			}
			Advance(shown, target, Alpha(1.0f / fps));
			seen.push_back(static_cast<uint8_t>(shown + 0.5f));
		}
		return seen;
	};
	const auto between = [](const std::vector<uint8_t>& seen, uint8_t from, uint8_t to) {
		return std::count_if(seen.begin(), seen.end(), [&](uint8_t value) { return value != from && value != to; });
	};
	const auto swell = run(true, false, open);
	Require(swell.front() == 0 && swell.back() == open && std::is_sorted(swell.begin(), swell.end()) && between(swell, 0, open) > fps / 2,
		"ShelterInitialFlat = 1 and ShelterInstantInitialSnap = 0 must swell as 1.4.0 did");
	const auto still = run(false, true, open);
	Require(std::all_of(still.begin(), still.end(), [](uint8_t value) { return value == open; }), "By default open snow must never move while it is checked");
	const auto slow = run(false, false, open);
	Require(slow == still, "Open snow keeps still without the snap too");
	const auto jump = run(true, true, open);
	Require(jump[checkedAt - 1] == 0 && jump[checkedAt] == open, "Laid flat, the first check must bring the snow back in one frame");
	const auto indoors = run(false, true, floor);
	Require(indoors[checkedAt - 1] == open && indoors[checkedAt] == floor && between(indoors, open, floor) == 0, "A floor must clear in the frame it is found");
	Require(between(run(false, false, floor), open, floor) > fps / 2, "With the snap off a floor must fade in");

	Require(!ShowsAtOnce(true, true, false) && !ShowsAtOnce(true, false, false), "A change to ground already checked must fade");
	Require(ShowsAtOnce(true, false, true) && ShowsAtOnce(false, false, true), "Out of sight nothing needs to fade");
	Require(InitialCap(true, false) == open && InitialCap(false, false) == open, "Ground no check is coming for keeps its snow");
	std::printf("PASS first answers: open snow moves in 0 of %d frames (%d the old way), a floor clears in one, later changes fade\n",
		frames, static_cast<int>(between(swell, 0, open)));
}

int main(int argc, char** argv)
{
	try {
		const bool combineTiming = argc > 1 && std::string_view(argv[1]) == "--combine-bench";
		CheckCoverageCombine<128>(combineTiming);
		CheckCoverageCombine<256>(combineTiming);
		if (combineTiming) { return 0; }
		const bool filterTiming = argc > 1 && std::string_view(argv[1]) == "--filter-bench";
		CheckBoxFilter<16>(false);
		CheckKnownFilter<16>();
		CheckBoxFilter<128>(filterTiming);
		CheckBoxFilter<256>(filterTiming);
		if (filterTiming) { return 0; }
		TestFirstSnowFill();
		TestSnowBurst();
		TestFirstAnswers();
		float at30 = 255.0f, at144 = 255.0f;
		for (int i = 0; i < 30; ++i) { ShelterTransition::Advance(at30, 0, ShelterTransition::Alpha(1.0f / 30)); }
		for (int i = 0; i < 144; ++i) { ShelterTransition::Advance(at144, 0, ShelterTransition::Alpha(1.0f / 144)); }
		Require(std::abs(at30 - at144) < 0.001f, "Shelter transition must be frame-rate independent");
		Require(at30 > 0 && at30 < 20, "Shelter must approach the target without snapping");
		const float shelterBefore = at30;
		ShelterTransition::Advance(at30, 255, ShelterTransition::Alpha(0));
		Require(at30 == shelterBefore, "Paused shelter must not move");
		ShelterTransition::Advance(at30, 255, ShelterTransition::Alpha(1.0f / 60));
		Require(at30 > shelterBefore && at30 < 255, "Reversing a ray answer must not snap or overshoot");
		Require(ShelterTransition::Alpha(std::numeric_limits<float>::quiet_NaN()) == 0, "Invalid delta must be ignored");
		std::puts("PASS shelter transitions: frame rate, pause, reversal and invalid time");
		TestActorSnowHeight();
		TestShelterQueue();
		{
			for (const int fps : { 30, 60, 144, 300 }) {
				ShelterProbe::Clock clock;
				uint32_t refreshed = 0, polls = 0;
				for (int frame = 0; frame < fps * 10; ++frame) {
					const auto tick = clock.Advance(1.0f / fps, 16, 16384);
					refreshed += tick.cells; polls += tick.due;
				}
				Require(refreshed >= 9599 && refreshed <= 9601 && polls == 40, "Refresh rate must be 960 cells/s at every tested FPS");
				const auto before = clock.now;
				Require(!clock.Advance(0, 16, 16384).due && clock.now == before, "Pause does not age shelter");
				Require(!clock.Advance(-1, 16, 16384).due && !clock.Advance(std::numeric_limits<float>::quiet_NaN(), 16, 16384).due && clock.now == before, "Invalid time cannot age shelter");
			}
			ShelterProbe::Clock clock;
			Require(!clock.Advance(20, 16, 16384).due && std::abs(clock.now - 0.1) < 1e-6, "Long stalls are clamped instead of producing a refresh spike");
			ShelterProbe::Clock disabled;
			for (int i = 0; i < 15; ++i) {
				const auto tick = disabled.Advance(1.0f / 60, 0, 16384);
				Require(tick.cells == 0, "Zero refresh never invalidates successful roof results");
			}
			ShelterProbe::LandCell cell;
			float height = 123;
			Require(!cell.Get(0, 0, height), "Empty height cache cannot impersonate zero-coordinate terrain");
			cell.Store(-65, 129, 0);
			Require(cell.Get(-65, 129, height) && height == 0, "Zero-height terrain is a valid cached sample");
			Require(!cell.Get(63, 129, height), "Toroidal index reuse must not return a different coordinate's height");
			cell.Miss(63, 129, 1);
			Require(!cell.Get(63, 129, height) && !cell.CanRetry(63, 129, 1.49) && cell.CanRetry(63, 129, 1.5), "Failed land retries after 0.5s, not every frame or never");
			Require(cell.CanRetry(-65, 129, 1.1), "Movement to different coordinates bypasses old retry delay");
			cell.Store(63, 129, -20);
			Require(cell.Get(63, 129, height) && height == -20, "Late-loaded land replaces a failed cache entry");
			cell = {};
			Require(!cell.Get(63, 129, height), "World/reset clears heights");
			std::puts("PASS shelter probe cache: 30/60/144/300 FPS cadence, pauses, stalls, coordinate wrap, misses and reset");
		}
		{
			struct Location {
				bool city;
				Location* parentLoc;
				bool HasKeywordString(std::string_view key) const { return city && key == "LocTypeCity"; }
			};
			Location city{ true, nullptr }, shop{ false, &city }, wild{ false, nullptr };
			Location cycle{ false, nullptr }; cycle.parentLoc = &cycle;
			Require(TerrainActivity::IsCity(&city) && TerrainActivity::IsCity(&shop), "City and nested city location excluded");
			Require(!TerrainActivity::IsCity(&wild) && !TerrainActivity::IsCity(&cycle) && !TerrainActivity::IsCity<Location>(nullptr), "Wilderness, missing and cyclic location handling");
			struct World { World* parentWorld; Location* location; };
			World tamriel{ nullptr, &wild }, cityWorld{ &tamriel, &city }, exterior{ &tamriel, &wild };
			World sharedCityTagged{ nullptr, &city }, unknownWorld{ &tamriel, nullptr };
			Require(TerrainActivity::IsCityWorld(&cityWorld), "Dedicated city world idles");
			Require(!TerrainActivity::IsCityWorld(&tamriel) && !TerrainActivity::IsCityWorld(&sharedCityTagged), "Shared exterior remains active even with a city tag");
			Require(!TerrainActivity::IsCityWorld(&exterior) && !TerrainActivity::IsCityWorld(&unknownWorld) && !TerrainActivity::IsCityWorld<World>(nullptr), "Exterior and unknown world locations are not city exclusions");
			TerrainActivity::Policy policy;
			Require(!policy.Update(false, false, false, 0) && !policy.active, "Startup without loaded world idles");
			Require(policy.Update(true, false, false, 1) && policy.active, "First exterior frame clears stale state");
			Require(!policy.Update(true, false, false, 1) && policy.active, "Stable exterior retains trails");
			Require(!policy.Update(true, false, TerrainActivity::IsCityWorld(&tamriel), 1) && policy.active, "Windhelm exterior city ancestry does not disable shared landscape");
			Require(policy.Update(true, false, true, 1) && !policy.active, "Dedicated city world idles");
			Require(!policy.Update(true, false, true, 1), "Stable city does not repeat resets");
			Require(policy.Update(true, false, false, 1) && policy.active, "Leaving city resumes");
			Require(policy.Update(true, true, false, 0) && !policy.active, "Interior transition idles");
			Require(!policy.Update(true, true, false, 0), "Stable interior does not repeat resets");
			Require(policy.Update(true, false, false, 2) && policy.active, "New exterior world resumes");
			Require(policy.Update(true, false, false, 3) && policy.active, "Direct exterior world change clears old state");
			Require(policy.Update(false, false, false, 3) && !policy.active, "Unloaded 3D idles even with old world pointer");
			std::puts("PASS terrain activity: city ancestry, malformed parents, interiors, unloads, resume and world changes");
		}
		TestActiveShelterFades();
		Require(BloodDecalFilter::Matches("textures/effects/BloodSplatter01.DDS", " blood "), "Blood basename matching");
		Require(BloodDecalFilter::Matches("custom/EBT_pool.dds", "blood,ebt_"), "Custom blood prefix");
		Require(!BloodDecalFilter::Matches("blood/scorch.dds", "blood"), "Blood directory is not identification");
		Require(!BloodDecalFilter::Matches("blood.dds", " , "), "Empty prefixes match nothing");
		Require(!BloodDecalFilter::Matches("arrow.dds", "blood"), "Non-blood decal isolation");
		const auto groundBloodPrefixes = "blood,decalsblood,bigspatter";
		Require(BloodDecalFilter::Matches("SanguineSymphony/Effects/Default/BloodSprayGroundImpactRegular.dds", groundBloodPrefixes), "Sanguine ground spray");
		Require(BloodDecalFilter::Matches("Blood/DecalsBloodSplatterBlend01.dds", groundBloodPrefixes), "Native ground splatter");
		Require(BloodDecalFilter::Matches("blood/bigspatter01.dds", groundBloodPrefixes), "Rip n Tear splatter");
		Require(!BloodDecalFilter::Matches("ImpactDecals/DecalFlameBurn01.dds", groundBloodPrefixes), "Observed scorch must not become blood");
		Require(!BloodDecalFilter::Matches("SanguineSymphony/Blood/Default/BladeCutLarge.dds", groundBloodPrefixes), "Wound texture is not a ground spray");
		std::puts("PASS blood texture identification and non-blood isolation");
		Require(BloodDecalFilter::Matches("Effects/BLOODSpray.DDS", " , scorch,\tBLOOD \t,"), "Mixed case and trimmed blood prefixes");
		Require(!BloodDecalFilter::Matches("blood/stone.dds", "blood"), "Blood directory alone does not match");
		Require(!BloodDecalFilter::Matches("blood.dds.tmp", "blood"), "Blood extension must end the filename");
		Require(!BloodDecalFilter::Matches("blood.dds", " , \t,"), "Empty prefixes match nothing");
		Require(BloodDecalFilter::IsPoolShapeName("Decal:01") && BloodDecalFilter::IsPoolShapeName("Decal:04") &&
			BloodDecalFilter::IsPoolShapeName("DecalExt:01") && BloodDecalFilter::IsPoolShapeName("DecalExt:04"), "Both of the framework's pool layers");
		Require(!BloodDecalFilter::IsPoolShapeName("") && !BloodDecalFilter::IsPoolShapeName("Decal") &&
			!BloodDecalFilter::IsPoolShapeName("BloodDecal:01") && !BloodDecalFilter::IsPoolShapeName("NPC Body"), "Other shapes are not pools");
		Require(BloodDecalFilter::IsPoolRootName("DynamicDecal") && !BloodDecalFilter::IsPoolRootName("Root") &&
			!BloodDecalFilter::IsPoolRootName("RootExt") && !BloodDecalFilter::IsPoolRootName("NPC Root [Root]"), "Only the mesh's root marks a pool");
		Require(BloodDecalFilter::PoolLiesOnLand(100, 100) && BloodDecalFilter::PoolLiesOnLand(106, 100) &&
			BloodDecalFilter::PoolLiesOnLand(94, 100), "A pool near the land follows it");
		Require(!BloodDecalFilter::PoolLiesOnLand(106.5f, 100) && !BloodDecalFilter::PoolLiesOnLand(93.5f, 100) &&
			!BloodDecalFilter::PoolLiesOnLand(std::nanf(""), 100), "A pool on a rock or a bridge, or with no height, stays native");
		std::puts("PASS Dynamic Bloodpool Framework pool identification and the land test");
		{
			BloodDecalFilter::PointerWatch watch;
			const int a{}, b{}, c{}, d{};
			const auto pass = [&](std::initializer_list<const void*> run) {
				watch.Begin();
				for (const auto* pointer : run) { watch.Note(pointer); }
				return watch.End();
			};
			Require(!pass({}), "An empty run after nothing is no change");
			Require(pass({ &a, &b }), "A first sight is a change");
			Require(!pass({ &a, &b }), "The same run is no change");
			Require(pass({ &a, &b, &c }), "An added pointer is a change");
			Require(!pass({ &a, &b, &c }), "The longer run is then remembered");
			Require(pass({ &a, &c }), "A removed pointer is a change");
			Require(pass({ &a, &d }), "A pointer replaced in its slot is a change");
			Require(pass({ &d, &a }), "A new order is a change");
			Require(pass({ &d }), "A shorter run is a change");
			Require(pass({}), "An emptied run is a change");
			Require(!pass({}), "It stays empty");
			Require(pass({ &a, &b, &c, &d }), "It fills again");
			Require(pass({ &a, &b, &c, &d }) == false, "Nothing moved yet");
			Require(pass({ &a, &c, &b, &d }), "A moved pointer is a change");
			watch.Clear();
			Require(pass({ &a, &c, &b, &d }), "After Clear everything is new");
			std::puts("PASS decal list watch: same, added, removed, replaced in place, reordered, emptied, cleared");
		}
		Require(ObjectStampFilter::IsVisualBloodProjectile("SanguineSymphony\\Effects\\Default\\BloodSprayProjectileRegular.nif"), "Blood spray must not stamp snow");
		Require(ObjectStampFilter::IsVisualBloodProjectile("SanguineSymphony/Effects/Insect/BLOODSPRAYPROJECTILESUBTLE.NIF"), "Insect spray and case handling");
		Require(!ObjectStampFilter::IsVisualBloodProjectile("weapons/iron/ironarrow.nif"), "Arrow stamps preserved");
		Require(!ObjectStampFilter::IsVisualBloodProjectile("BloodSprayProjectileRegular/ironarrow.nif"), "Spray directory must not exclude solid projectile");
		Require(!ObjectStampFilter::IsVisualBloodProjectile("magic/fireball.nif"), "Unrelated projectiles preserved");
		Require(!ObjectStampFilter::IsVisualBloodProjectile(""), "Missing model keeps existing classification");
		std::puts("PASS visual blood projectile exclusion and ordinary projectile preservation");
		Require(RoadSnowMask::IsRoadModel("landscape\\roads\\snow\\roadstraight01.nif"), "Vanilla snow road recognition");
		Require(RoadSnowMask::IsRoadModel("WiZkiD/ROADCHUNKS02.NIF"), "Replacement road recognition and case handling");
		Require(RoadSnowMask::IsRoadModel("NorthernRoads/NR_RoadCurve01.nif"), "Custom road recognition");
		Require(!RoadSnowMask::IsRoadModel("clutter/roadsigns/roadsign01.nif") &&
			!RoadSnowMask::IsRoadModel("NorthernRoads/clutter/barrel01.nif") &&
			!RoadSnowMask::IsRoadModel("landscape/roads/roadstraight01_lod.nif"), "Road clutter and LOD exclusion");
		{
			constexpr uint32_t side = 16, count = side * side;
			std::array<uint8_t, count> roads{}, caps{}, expanded{};
			roads[0] = 255; caps.fill(255);
			RoadSnowMask::Apply<side>(roads.data(), caps.data(), expanded.data(), 0, 1,
				[](uint32_t) { return true; });
			Require(caps[0] == 0 && caps[1] > 0 && caps[1] < 255 && caps[2] == 255,
				"Zero road margin must blend immediately beside detected road samples");
			caps.fill(255);
			RoadSnowMask::Apply<side>(roads.data(), caps.data(), expanded.data(), 1, 1,
				[](uint32_t) { return true; });
			Require(caps[0] == 0 && caps[1] == 0 && caps[side - 1] == 0 && caps[count - 1] == 0,
				"Road interior and edge margin must stay snow-free across texture wrap");
			Require(caps[2] > 0 && caps[2] < 255 && caps[3] == 255, "Road edge feather must remain local");
			caps.fill(255);
			RoadSnowMask::Apply<side>(roads.data(), caps.data(), expanded.data(), 1, 2, [](uint32_t) { return true; });
			Require(caps[1] == 0 && caps[2] > 0 && caps[2] < caps[3] && caps[3] < caps[4] && caps[4] == 255,
				"Road seam must ramp monotonically from the clear margin to full snow");
			const auto narrow = caps;
			caps.fill(255);
			RoadSnowMask::Apply<side>(roads.data(), caps.data(), expanded.data(), 1, 6, [](uint32_t) { return true; });
			Require(caps[2] < narrow[2] && caps[4] < 255 && caps[8] == 255,
				"Increasing RoadSnowSeamTexels must widen the transition without lifting the road interior");
			caps.fill(255);
			RoadSnowMask::Apply<side>(roads.data(), caps.data(), expanded.data(), 1, 0, [](uint32_t) { return true; });
			Require(caps[1] == 0 && caps[2] == 255, "Zero seam must give a hard edge outside the clear margin");
			roads[0] = 128; caps.fill(255);
			RoadSnowMask::Apply<side>(roads.data(), caps.data(), expanded.data(), 0, 1, [](uint32_t) { return true; });
			const auto half = caps;
			roads[0] = 255; caps.fill(255);
			RoadSnowMask::Apply<side>(roads.data(), caps.data(), expanded.data(), 0, 1, [](uint32_t) { return true; });
			Require(half[0] > caps[0] && half[0] < 255 && half[1] > caps[1] && half[2] == 255,
				"A texel only partly covered by road must keep its uncovered share of snow");
			{
				std::array<uint8_t, count> strip{};
				for (uint32_t y = 0; y < side; ++y) {
					for (uint32_t x = 4; x <= 10; ++x) { strip[y * side + x] = 255; }
				}
				const auto always = [](uint32_t) { return true; };
				caps.fill(255);
				RoadSnowMask::Apply<side>(strip.data(), caps.data(), expanded.data(), -1.0f, 0, always);
				Require(caps[3] == 255 && caps[4] == 255 && caps[5] == 0 && caps[9] == 0 && caps[10] == 255,
					"A negative road margin must pull snow in by that many texels on each side");
				caps.fill(255);
				RoadSnowMask::Apply<side>(strip.data(), caps.data(), expanded.data(), -2.0f, 0, always);
				Require(caps[5] == 255 && caps[6] == 0 && caps[8] == 0 && caps[9] == 255,
					"A larger negative road margin must pull snow further in");
				caps.fill(255);
				RoadSnowMask::Apply<side>(strip.data(), caps.data(), expanded.data(), -0.5f, 0, always);
				Require(caps[4] > 0 && caps[4] < 255 && caps[5] == 0 && caps[3] == 255,
					"A fractional negative road margin must clear the edge texel in part");
				caps.fill(255);
				RoadSnowMask::Apply<side>(strip.data(), caps.data(), expanded.data(), -1.0f, 1, always);
				Require(caps[3] == 255 && caps[4] > 0 && caps[4] < 255 && caps[5] == 0,
					"The road seam must ramp from the pulled-in edge");
				caps.fill(255);
				RoadSnowMask::Apply<side>(strip.data(), caps.data(), expanded.data(), -3.0f, 0, always);
				Require(caps[6] == 255 && caps[7] == 0 && caps[8] == 255,
					"The largest negative road margin must leave the middle of a wide road clear");
				caps.fill(255);
				RoadSnowMask::Apply<side>(strip.data(), caps.data(), expanded.data(), -1.0f, 0,
					[](uint32_t i) { return i % side != 6; });
				Require(caps[6] == 255 && caps[7] == 255 && caps[8] == 0,
					"Stale neighbours must count as no road when pulling snow in");
			}
			Require(RoadSnowMask::CoverageFor(255) == 255 && RoadSnowMask::CoverageFor(0) == 128,
				"Road coverage must leave full snow alone and clear a covered texel to the raise threshold");
			uint8_t previous = 0;
			for (uint32_t k = 0; k < 256; ++k) {
				const uint8_t cover = RoadSnowMask::CoverageFor(static_cast<uint8_t>(k));
				const float t = std::clamp((static_cast<float>(cover) / 255.0f - 0.5f) / 0.5f, 0.0f, 1.0f);
				const float snowy = t * t * (3.0f - 2.0f * t);
				Require(cover >= previous && std::abs(snowy - static_cast<float>(k) / 255.0f) < 0.02f,
					"Road clearing through coverage must match the mesh cap through the raise smoothstep");
				previous = cover;
			}
			{
				std::array<uint8_t, count> cover{};
				cover.fill(255); cover[2] = 40;
				RoadSnowMask::ApplyToCoverage<side>(roads.data(), cover.data(), expanded.data(), 0, 2,
					[](uint32_t) { return true; });
				Require(cover[0] == 128 && cover[1] > 128 && cover[1] < 255 && cover[2] == 40 && cover[3] == 255,
					"Roads must lower coverage only toward the raise threshold and never lift bare ground");
			}
			caps.fill(255); caps[7] = 42;
			RoadSnowMask::Apply<side>(roads.data(), caps.data(), expanded.data(), 1, 3,
				[](uint32_t) { return false; });
			Require(caps[0] == 255 && caps[7] == 42, "Stale road cells must not affect a new window or unrelated mesh caps");
			roads.fill(0); caps.fill(255);
			RoadSnowMask::Apply<side>(roads.data(), caps.data(), expanded.data(), 1, 3,
				[](uint32_t) { return true; });
			Require(std::all_of(caps.begin(), caps.end(), [](uint8_t value) { return value == 255; }),
				"Empty road mask must preserve surrounding snow");
		}
		std::puts("PASS road snow exclusion: model recognition, wrap, interior suppression, feather, partial texels, coverage inverse, stale cells and empty mask");
		{
			RoadSnowMask::Cache<16> roads;
			Require(roads.Add(-3, 5) && !roads.Add(-3, 5), "Road discoveries must persist and deduplicate");
			std::array<uint8_t, 256> cover{}, expanded{};
			for (int32_t baseX = -15; baseX <= -3; ++baseX) {
				cover.fill(255);
				RoadSnowMask::Apply<16>(roads.Data(), cover.data(), expanded.data(), 1, 3,
					[&](uint32_t i) {
						const int32_t x = baseX + static_cast<int32_t>(((i & 15) - static_cast<uint32_t>(baseX)) & 15);
						return roads.Contains(x, static_cast<int32_t>(i / 16));
					});
				Require(cover[roads.Index(-3, 5)] == 0, "A moving coverage window must keep discovered roads clear");
			}
			Require(roads.Contains(-3, 5) && !roads.Contains(13, 5), "Cached road must not alias a recycled slot");
			Require(roads.Add(13, 5) && !roads.Contains(-3, 5) && roads.Contains(13, 5), "Road cache must replace recycled world cells");
			roads.Reset();
			Require(!roads.Contains(13, 5), "Load and world reset must clear road discoveries");
			Require(!roads.Add(2, 2, 0) && !roads.Contains(2, 2), "A texel with no visible road must not be stored");
			Require(roads.Add(2, 2, 102) && roads.Coverage(2, 2) == 102 && !roads.Add(2, 2, 102) &&
				roads.Add(2, 2, 204) && roads.Coverage(2, 2) == 204, "Road discoveries must keep and update their visible share");
		}
		std::puts("PASS persistent road discoveries: moving windows, duplicate probes, negative coordinates, slot reuse and world reset");
		Field field;
		Require(ActorStampRange::Resolve(false, 2304, 1536, 6144) == 576, "Extended actor range must be off by default");
		Require(ActorStampRange::Resolve(true, 2304, 1536, 6144) == 2304, "Extended actor range must use the outer field");
		Require(ActorStampRange::Resolve(true, 10000, 1536, 6144) == 2304 &&
			ActorStampRange::Resolve(true, 2304, 1536, 1536) == 576, "Actor range must respect actual clipmap coverage");
		Require(ActorStampRange::Resolve(true, -1, 1536, 6144) == 576 &&
			ActorStampRange::Resolve(true, std::numeric_limits<float>::infinity(), 1536, 6144) == 576,
			"Invalid actor range must retain the ordinary safe range");
		{
			Params distant;
			distant.stamps[0][0] = 60; distant.stampParams[0][3] = 0;
			distant.stampMotion[0][2] = 1;
			field.Clear(); field.Step(distant);
			const auto fine = field.Read();
			Require(std::all_of(fine.begin(), fine.end(), [](float v) { return v == 0; }),
				"Distant actor must not wrap a dent into the fine field");
			distant.window[2] = 4;
			field.Clear(); field.Step(distant);
			Require(field.Read()[15] < -0.1f && field.SnowAtOrigin() == 0,
				"Outer field must store a distant actor dent at its actual location");
			field.SaveCoarse(); field.Clear();
			Params approach;
			approach.window[0] = 60; approach.control[1] = 0;
			approach.coarse[0] = 1; approach.coarse[1] = N * 4; approach.coarse[3] = 0;
			field.Step(approach, true);
			Require(field.Read()[60] < -0.1f, "Approaching a corpse must seed its existing outer dent into the fine field");
		}
		std::puts("PASS optional actor range: disabled defaults, coverage limits, distant snow dent and coarse-to-fine approach");
		CheckDecayPrecision(field);
		field.CheckTessellationResources();
		field.CheckTerrainCulling();
		field.CheckBlanketBudget();
		field.CheckFlatPatches();
		CheckMagicPatterns(field);
		// Exercise small rimless impact marks through the shipping GPU shader,
		// including aggressive rim settings that must not enlarge an arrow dent.
		for (bool snow : { false, true }) {
			for (float radius : { 3.0f, 6.0f, 12.0f }) {
				Params arrow;
				arrow.stamps[0][2] = radius;
				arrow.stamps[0][3] = 2.0f;
				arrow.stampParams[0][0] = 0.25f;
				arrow.stampParams[0][3] = 0;
				arrow.stampMotion[0][2] = snow ? 1.0f : 0.0f;
				arrow.control[3] = arrow.snowRim[0] = 4.0f;
				field.Clear(); field.Step(arrow);
				const auto dent = field.Read();
				Require(*std::min_element(dent.begin(), dent.end()) < -0.1f, "Small arrow dent must remain visible");
				for (int y = 0; y < N; ++y) {
					for (int x = 0; x < N; ++x) {
						const float value = dent[y * N + x];
						Require(std::isfinite(value) && value >= -2.001f && value <= 0.001f, "Arrow dent exceeded depth or raised a rim");
						const int dx = x < N / 2 ? x : x - N, dy = y < N / 2 ? y : y - N;
						if (std::hypot(static_cast<float>(dx), static_cast<float>(dy)) > radius + 1.0f) {
							Require(std::abs(value) < 0.001f, "Arrow dent escaped its small radius");
						}
					}
				}
				field.Step(arrow);
				Require(field.Read() == dent, "Repeated arrow contact deepened the dent");
			}
		}
		std::puts("PASS small arrow dents: visibility, radius, depth and repeated contact on snow and ground");
		CheckGroundFloor(field);
		CheckMeshSurfaces(field);
		field.Clear();
		Params p;
		field.Step(p);
		const auto ordinary = field.Read();
		field.Clear(); p.stampMotion[0][2] = 1; field.Step(p);
		Require(field.Read() == ordinary, "Inherited snow values must match global geometry");
		Require(field.SnowAtOrigin() == 1.0f, "Snow classification must be written");
		std::puts("PASS inherited snow settings preserve global geometry");
		p.control[3] = 0; p.weather[3] = 0; p.rimShape[1] = 0;
		p.snowRim[0] = 1;
		field.Clear(); p.stampMotion[0][2] = 0; field.Step(p);
		const auto noRim = field.Read();
		Require(*std::max_element(noRim.begin(), noRim.end()) == 0, "Global zero span must suppress other-ground rim");
		field.Clear(); p.stampMotion[0][2] = 1; field.Step(p);
		const auto snowRim = field.Read();
		Require(*std::max_element(snowRim.begin(), snowRim.end()) > 0.1f, "Snow span must work with global span zero");
		std::puts("PASS independent snow rim span, including global span zero");
		field.Clear(); p.stampMotion[0][2] = 0; field.Step(p);
		p.snowRim[1] = 1; p.snowRim[2] = 1; p.snowRim[3] = 1;
		field.Clear(); field.Step(p);
		Require(field.Read() == noRim, "Snow noise/lean/churn leaked into non-snow stamp");
		std::puts("PASS snow noise/lean/churn do not alter other ground");
		for (int parameter = 1; parameter <= 3; ++parameter) {
			p = Params{};
			field.Clear(); field.Step(p);
			const auto baseline = field.Read();
			p.snowRim[parameter] = parameter == 2 ? 1.0f : 0.0f;
			field.Clear(); field.Step(p);
			Require(field.Read() == baseline, "Snow override changed a non-snow rim");
			p.stampMotion[0][2] = 1;
			field.Clear(); field.Step(p);
			Require(field.Read() != baseline, "Snow override has no effect on snow");
		}
		std::puts("PASS each noise/lean/churn override changes only snow with both rims active");
		p = Params{}; p.stampMotion[0][2] = 1;
		p.snowRim[0] = 1; p.snowRim[1] = 0; p.snowRim[2] = 1;
		field.Clear(); field.Step(p);
		Require(field.Read()[12] > 0.1f, "Outward lean rim was clipped by early bounds");
		std::puts("PASS wide outward rims survive the stamp bounds check");
		p = Params{}; p.stampMotion[0][2] = 1;
		field.Clear(); field.Step(p);
		const auto before = field.Read();
		p.control[1] = 0; p.weather[1] = 0.1f; p.weather[2] = 0; p.rimShape[2] = 1;
		field.Step(p);
		Require(field.Read() != before && field.SnowAtOrigin() == 1.0f,
			"Snow must keep its own repose rate after the stamp leaves");
		p = Params{}; field.Clear(); field.Step(p);
		const auto nonSnow = field.Read();
		p.control[1] = 0; p.weather[1] = 0.1f; p.weather[2] = 0; p.rimShape[2] = 1;
		field.Step(p);
		Require(field.Read() == nonSnow, "Snow repose rate affected old non-snow marks");
		std::puts("PASS persistent snow/non-snow repose isolation");
		p = Params{}; p.stampMotion[0][2] = 1;
		field.Clear(); field.Step(p); field.SaveCoarse(); field.Clear();
		p.control[1] = 0; p.coarse[0] = 1; p.coarse[3] = 0;
		field.Step(p, true);
		Require(field.SnowAtOrigin() == 1.0f && field.Read()[0] < 0,
			"Coarse seeding lost mark or snow classification");
		std::puts("PASS coarse-to-fine seeding retains snow classification");
		std::puts("ALL STAMP SURFACE TESTS PASS");
		return 0;
	} catch (const std::exception& e) {
		std::fprintf(stderr, "FAIL: %s\n", e.what());
		return 1;
	}
}
