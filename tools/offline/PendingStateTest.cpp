// SPDX-License-Identifier: GPL-3.0-only
// Copyright (c) 2026 NearMidnightNow (NMN).
#include "PendingState.h"
#include <cstdio>
#include <cstring>
#include <d3dcompiler.h>
#include <wrl/client.h>

using Microsoft::WRL::ComPtr;

namespace
{
	constexpr UINT kSize = 32;
	int g_failures = 0;

	void Check(bool a_ok, const char* a_what)
	{
		std::printf("  %s  %s\n", a_ok ? "PASS" : "FAIL", a_what);
		g_failures += !a_ok;
	}

	ComPtr<ID3D11Texture2D> Texture(ID3D11Device* a_device, DXGI_FORMAT a_format, UINT a_layers, UINT a_bind)
	{
		D3D11_TEXTURE2D_DESC desc{};
		desc.Width = desc.Height = kSize;
		desc.MipLevels = 1;
		desc.ArraySize = a_layers;
		desc.Format = a_format;
		desc.SampleDesc.Count = 1;
		desc.BindFlags = a_bind;
		if (!a_bind) {
			desc.Usage = D3D11_USAGE_STAGING;
			desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
		}
		ComPtr<ID3D11Texture2D> texture;
		a_device->CreateTexture2D(&desc, nullptr, texture.GetAddressOf());
		return texture;
	}

	ULONG References(IUnknown* a_object)
	{
		a_object->AddRef();
		return a_object->Release();
	}

	ComPtr<ID3DBlob> Compile(const char* a_source, const char* a_entry, const char* a_profile)
	{
		ComPtr<ID3DBlob> code;
		ComPtr<ID3DBlob> errors;
		if (FAILED(D3DCompile(a_source, std::strlen(a_source), nullptr, nullptr, nullptr, a_entry, a_profile, 0, 0,
				code.GetAddressOf(), errors.GetAddressOf()))) {
			std::printf("%s\n", errors ? static_cast<const char*>(errors->GetBufferPointer()) : "compile failed");
		}
		return code;
	}
}

int main()
{
	ComPtr<ID3D11Device> device;
	ComPtr<ID3D11DeviceContext> context;
	if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION,
			device.GetAddressOf(), nullptr, context.GetAddressOf()))) {
		return 1;
	}

	const auto layers = Texture(device.Get(), DXGI_FORMAT_R8G8B8A8_UNORM, 4, D3D11_BIND_RENDER_TARGET);
	ID3D11RenderTargetView* tile[4]{};
	for (UINT slice = 0; slice < 4; ++slice) {
		D3D11_RENDER_TARGET_VIEW_DESC desc{};
		desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
		desc.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2DARRAY;
		desc.Texture2DArray.FirstArraySlice = slice;
		desc.Texture2DArray.ArraySize = 1;
		if (FAILED(device->CreateRenderTargetView(layers.Get(), &desc, &tile[slice]))) { return 1; }
	}
	const auto colour = Texture(device.Get(), DXGI_FORMAT_R8G8B8A8_UNORM, 1, D3D11_BIND_RENDER_TARGET);
	const auto motion = Texture(device.Get(), DXGI_FORMAT_R16G16_FLOAT, 1, D3D11_BIND_RENDER_TARGET);
	const auto depthTexture = Texture(device.Get(), DXGI_FORMAT_D24_UNORM_S8_UINT, 1, D3D11_BIND_DEPTH_STENCIL);
	ID3D11RenderTargetView* world[2]{};
	ID3D11DepthStencilView* depth{};
	if (FAILED(device->CreateRenderTargetView(colour.Get(), nullptr, &world[0])) ||
		FAILED(device->CreateRenderTargetView(motion.Get(), nullptr, &world[1])) ||
		FAILED(device->CreateDepthStencilView(depthTexture.Get(), nullptr, &depth))) {
		return 1;
	}

	using PendingState::IntoTextureTile;
	constexpr uint32_t pending = PendingState::kTargetsPending;
	std::printf("Which land draws are a shader pack's tiles\n");
	context->OMSetRenderTargets(4, tile, nullptr);
	Check(IntoTextureTile(context.Get(), 0), "a tile between two of its draws");
	Check(IntoTextureTile(context.Get(), pending), "a tile's first draw, the engine's own targets still pending");
	const auto held = References(tile[0]);
	const auto heldTexture = References(layers.Get());
	for (int i = 0; i < 8; ++i) { IntoTextureTile(context.Get(), pending); }
	Check(References(tile[0]) == held && References(layers.Get()) == heldTexture, "nothing is kept by asking");
	context->OMSetRenderTargets(0, nullptr, nullptr);
	Check(!IntoTextureTile(context.Get(), pending), "the first world draw after the tiles, nothing bound yet");
	context->OMSetRenderTargets(2, world, depth);
	Check(!IntoTextureTile(context.Get(), 0), "world land in the colour pass");
	Check(!IntoTextureTile(context.Get(), pending), "world land with a target change pending");
	context->OMSetRenderTargets(0, nullptr, depth);
	Check(!IntoTextureTile(context.Get(), 0), "world land in a depth pass");
	context->OMSetRenderTargets(2, world, nullptr);
	Check(!IntoTextureTile(context.Get(), pending), "world land right after a full screen pass with two targets");
	context->OMSetRenderTargets(1, world, nullptr);
	Check(!IntoTextureTile(context.Get(), pending), "world land right after a full screen pass with one target");
	Check(IntoTextureTile(context.Get(), 0), "a tile of a single colour target");

	const char* source =
		"struct P { float4 clip : SV_POSITION; };\n"
		"struct F { float edge[3] : SV_TessFactor; float inside : SV_InsideTessFactor; };\n"
		"P Vertex(uint id : SV_VertexID) { P o; o.clip = float4(id == 1 ? 3 : -1, id == 2 ? 3 : -1, 0.5, 1); return o; }\n"
		"F Factors(InputPatch<P, 3> p) { F f; f.edge[0] = f.edge[1] = f.edge[2] = f.inside = 2; return f; }\n"
		"[domain(\"tri\")][partitioning(\"integer\")][outputtopology(\"triangle_cw\")][outputcontrolpoints(3)][patchconstantfunc(\"Factors\")]\n"
		"P Hull(InputPatch<P, 3> p, uint i : SV_OutputControlPointID) { return p[i]; }\n"
		"[domain(\"tri\")] P Domain(F f, float3 b : SV_DomainLocation, const OutputPatch<P, 3> p)\n"
		"{ P o; o.clip = p[0].clip * b.x + p[1].clip * b.y + p[2].clip * b.z; return o; }\n"
		"float4 Pixel() : SV_Target { return 1; }\n";
	ComPtr<ID3D11VertexShader> vs;
	ComPtr<ID3D11HullShader> hs;
	ComPtr<ID3D11DomainShader> ds;
	ComPtr<ID3D11PixelShader> ps;
	ComPtr<ID3D11RasterizerState> raster;
	{
		const auto v = Compile(source, "Vertex", "vs_5_0");
		const auto h = Compile(source, "Hull", "hs_5_0");
		const auto d = Compile(source, "Domain", "ds_5_0");
		const auto p = Compile(source, "Pixel", "ps_5_0");
		if (!v || !h || !d || !p) { return 1; }
		device->CreateVertexShader(v->GetBufferPointer(), v->GetBufferSize(), nullptr, vs.GetAddressOf());
		device->CreateHullShader(h->GetBufferPointer(), h->GetBufferSize(), nullptr, hs.GetAddressOf());
		device->CreateDomainShader(d->GetBufferPointer(), d->GetBufferSize(), nullptr, ds.GetAddressOf());
		device->CreatePixelShader(p->GetBufferPointer(), p->GetBufferSize(), nullptr, ps.GetAddressOf());
		D3D11_RASTERIZER_DESC desc{};
		desc.FillMode = D3D11_FILL_SOLID;
		desc.CullMode = D3D11_CULL_NONE;
		device->CreateRasterizerState(&desc, raster.GetAddressOf());
	}

	constexpr int kInvalid = -2;
	const auto draw = [&](uint32_t a_pending, D3D11_PRIMITIVE_TOPOLOGY& a_engine, bool a_settle) {
		const float clear[4]{};
		context->ClearRenderTargetView(world[0], clear);
		context->OMSetRenderTargets(1, world, nullptr);
		const D3D11_VIEWPORT view{ 0, 0, kSize, kSize, 0, 1 };
		context->RSSetViewports(1, &view);
		context->RSSetState(raster.Get());
		context->VSSetShader(vs.Get(), nullptr, 0);
		context->PSSetShader(ps.Get(), nullptr, 0);
		context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);

		if (a_settle) { PendingState::SettleTopology(context.Get(), a_pending, a_engine); }
		context->HSSetShader(hs.Get(), nullptr, 0);
		context->DSSetShader(ds.Get(), nullptr, 0);
		context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_3_CONTROL_POINT_PATCHLIST);

		if (a_engine != D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST) {
			a_engine = D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST;
			a_pending |= PendingState::kTopologyPending;
		}
		if (a_pending & PendingState::kTopologyPending) { context->IASetPrimitiveTopology(a_engine); }
		D3D11_PRIMITIVE_TOPOLOGY bound{};
		context->IAGetPrimitiveTopology(&bound);
		const bool valid = bound == D3D11_PRIMITIVE_TOPOLOGY_3_CONTROL_POINT_PATCHLIST;
		if (valid) { context->Draw(3, 0); }
		context->HSSetShader(nullptr, nullptr, 0);
		context->DSSetShader(nullptr, nullptr, 0);
		if (!valid) { return kInvalid; }

		const auto staging = Texture(device.Get(), DXGI_FORMAT_R8G8B8A8_UNORM, 1, 0);
		context->CopyResource(staging.Get(), colour.Get());
		D3D11_MAPPED_SUBRESOURCE mapped{};
		if (FAILED(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped))) { return -1; }
		int covered = 0;
		for (UINT y = 0; y < kSize; ++y) {
			const auto* row = reinterpret_cast<const uint32_t*>(static_cast<const char*>(mapped.pData) + y * mapped.RowPitch);
			for (UINT x = 0; x < kSize; ++x) { covered += row[x] != 0; }
		}
		context->Unmap(staging.Get(), 0);
		return covered;
	};

	std::printf("Our patches against the engine's pending topology\n");
	constexpr int all = kSize * kSize;
	auto engine = D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST;
	Check(draw(0, engine, false) == all, "nothing pending: the land draws either way");
	Check(draw(PendingState::kTopologyPending, engine, false) == kInvalid, "a pending topology takes our patches away (what the tiles leave behind)");
	Check(draw(PendingState::kTopologyPending, engine, true) == all, "settled: the land draws in full");
	engine = D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP;
	Check(draw(0, engine, true) == all && engine == D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST, "settled after a strip: the land draws in full");
	uint32_t flags = 0x7FF | PendingState::kTopologyPending;
	PendingState::SettleTopology(context.Get(), flags, engine);
	Check(flags == 0x7FF, "every other pending change is left to the engine");

	for (auto* view : tile) { view->Release(); }
	for (auto* view : world) { view->Release(); }
	depth->Release();
	std::printf("%s\n", g_failures ? "FAILED" : "ALL PASS");
	return g_failures;
}
