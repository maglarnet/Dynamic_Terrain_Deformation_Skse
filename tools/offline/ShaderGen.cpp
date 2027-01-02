// SPDX-License-Identifier: GPL-3.0-only
// Copyright (c) 2026 NearMidnightNow (NMN).

#include "PCH.h"

#include "ClipmapUpdateCS.h"
#include "ShaderReflection.cpp"
#include "Tessellation.cpp"

namespace ShaderRegistry
{
	Bytecode For(ID3D11VertexShader*) { return {}; }
}
#include "UtilityRouting.h"

#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <future>
#include <ranges>
#include <regex>
#include <set>
#include <sstream>
#include <stdexcept>
#include <utility>

namespace
{
	Reflection::SignatureElement Element(
		const char* a_semantic, uint32_t a_index, uint32_t a_reg, const char* a_type)
	{
		Reflection::SignatureElement e{};
		e.semanticName = a_semantic;
		e.semanticIndex = a_index;
		e.registerIndex = a_reg;
		e.hlslType = a_type;
		e.mask = std::string_view(a_type) == "float4" ? 0x0F :
		         std::string_view(a_type) == "float3" ? 0x07 :
		         std::string_view(a_type) == "float2" ? 0x03 :
		                                                0x01;
		e.componentType = 3;
		return e;
	}

	Reflection::Signature ColourSignature()
	{
		Reflection::Signature s{};
		s.valid = true;
		s.elements = {
			Element("SV_POSITION", 0, 0, "float4"),
			Element("TEXCOORD", 0, 1, "float4"),
			Element("TEXCOORD", 4, 2, "float3"),
			Element("TEXCOORD", 1, 3, "float3"),
			Element("TEXCOORD", 2, 4, "float3"),
			Element("TEXCOORD", 3, 5, "float3"),
			Element("TEXCOORD", 5, 6, "float3"),
			Element("TEXCOORD", 6, 7, "float4"),
			Element("TEXCOORD", 7, 8, "float4"),
			Element("TEXCOORD", 8, 9, "float3"),
			Element("TEXCOORD", 9, 10, "float3"),
			Element("TEXCOORD", 10, 11, "float3"),
			Element("POSITION", 1, 12, "float4"),
			Element("POSITION", 2, 13, "float4"),
			Element("COLOR", 0, 14, "float4"),
			Element("COLOR", 1, 15, "float4"),
		};
		return s;
	}

	Reflection::Signature DepthPrepassSignature()
	{
		Reflection::Signature s{};
		s.valid = true;
		s.elements = { Element("SV_POSITION", 0, 0, "float4") };
		return s;
	}

	Reflection::Signature ShadowMapSignature()
	{
		Reflection::Signature s{};
		s.valid = true;
		s.elements = {
			Element("SV_POSITION", 0, 0, "float4"),
			Element("TEXCOORD", 2, 1, "float3"),
		};
		return s;
	}

	int g_failures = 0;

	void Check(const std::string& a_source, const char* a_target, const std::string& a_label,
		const std::filesystem::path& a_outDir)
	{
		const auto path = a_outDir / (a_label + ".hlsl");
		std::ofstream(path) << a_source;

		ID3DBlob* code = nullptr;
		ID3DBlob* errors = nullptr;

		const HRESULT hr = D3DCompile(a_source.c_str(), a_source.size(), a_label.c_str(),
			nullptr, nullptr, "main", a_target, D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &errors);

		if (SUCCEEDED(hr)) {
			std::printf("  PASS  %-28s %-7s %6zu bytes -> %s\n", a_label.c_str(), a_target,
				code->GetBufferSize(), path.string().c_str());
			ID3DBlob* assembly = nullptr;
			if (SUCCEEDED(D3DDisassemble(code->GetBufferPointer(), code->GetBufferSize(),
				0, nullptr, &assembly))) {
				std::ofstream(a_outDir / (a_label + ".asm"))
					.write(static_cast<const char*>(assembly->GetBufferPointer()),
						static_cast<std::streamsize>(assembly->GetBufferSize() - 1));
				assembly->Release();
			}
		} else {
			++g_failures;
			std::printf("  FAIL  %-28s %-7s hr=0x%08X -> %s\n", a_label.c_str(), a_target,
				static_cast<uint32_t>(hr), path.string().c_str());
			if (errors) {
				std::printf("%.*s\n", static_cast<int>(errors->GetBufferSize()),
					static_cast<const char*>(errors->GetBufferPointer()));
			}
		}

		if (code) {
			code->Release();
		}
		if (errors) {
			errors->Release();
		}
	}

	void GenerateCompute(const std::filesystem::path& a_outDir)
	{
		const std::string maxStamps = std::to_string(Clipmap::kMaxStamps);
		const D3D_SHADER_MACRO defines[] = {
			{ "MAX_STAMPS", maxStamps.c_str() },
			{ nullptr, nullptr }
		};

		const std::string source(Clipmap::UpdateShaderSource());
		const auto        path = a_outDir / "clipmap_update.hlsl";
		std::ofstream(path) << source;

		ID3DBlob* code = nullptr;
		ID3DBlob* errors = nullptr;

		const HRESULT hr = D3DCompile(source.c_str(), source.size(), "ClipmapUpdateCS",
			defines, nullptr, "main", "cs_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code,
			&errors);

		if (SUCCEEDED(hr)) {
			std::printf("  PASS  %-28s %-7s %6zu bytes -> %s\n", "clipmap_update",
				"cs_5_0", code->GetBufferSize(), path.string().c_str());
		} else {
			++g_failures;
			std::printf("  FAIL  %-28s %-7s hr=0x%08X -> %s\n", "clipmap_update",
				"cs_5_0", static_cast<uint32_t>(hr), path.string().c_str());
			if (errors) {
				std::printf("%.*s\n", static_cast<int>(errors->GetBufferSize()),
					static_cast<const char*>(errors->GetBufferPointer()));
			}
		}

		if (code) {
			code->Release();
		}
		if (errors) {
			errors->Release();
		}
	}

	void Generate(const char* a_name, const Reflection::Signature& a_signature,
		const std::filesystem::path& a_outDir,
		Tessellation::Mode a_mode = Tessellation::Mode::kLandscape)
	{

		const bool displace = Tessellation::WantsDisplacement(a_mode);
		const bool tessellate = Tessellation::WantsSubdivision(a_mode);

		const std::string common = Tessellation::EmitStruct(a_signature) +
		                           Tessellation::EmitPrologue(displace, a_mode) +
		                           Tessellation::EmitPatchConstants(tessellate, a_mode);

		Check(common + Tessellation::EmitHull(Settings::tessellationWinding), "hs_5_0",
			std::string(a_name) + "_hs", a_outDir);
		Check(common + Tessellation::EmitDomain(a_signature, displace, a_mode), "ds_5_0",
			std::string(a_name) + "_ds", a_outDir);
	}
}

void CheckAsyncCompiler()
{
    const auto signature = ColourSignature();
    const bool displace = Tessellation::WantsDisplacement(Tessellation::Mode::kLandscape);
    const auto common = Tessellation::EmitStruct(signature) +
        Tessellation::EmitPrologue(displace, Tessellation::Mode::kLandscape) +
        Tessellation::EmitPatchConstants(true);
    ShaderCompiler::Worker worker;
    auto job = std::make_shared<ShaderCompiler::Job>();
    job->hullSource = common + Tessellation::EmitHull(Settings::tessellationWinding);
    job->domainSource = common + Tessellation::EmitDomain(signature, displace, Tessellation::Mode::kLandscape);
    worker.Submit(job);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (!job->ready.load(std::memory_order_acquire) && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    if (!job->ready.load(std::memory_order_acquire) || !job->hull || !job->domain || !job->error.empty()) {
        ++g_failures;
        std::puts("FAIL asynchronous compiler publication");
    } else {
        std::printf("PASS asynchronous compiler publication (%.2f ms off caller thread)\n", job->milliseconds);
    }
    auto invalid = std::make_shared<ShaderCompiler::Job>();
    invalid->hullSource = "invalid shader";
    worker.Submit(invalid);
    const auto failureDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (!invalid->ready.load(std::memory_order_acquire) && std::chrono::steady_clock::now() < failureDeadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    if (!invalid->ready.load(std::memory_order_acquire) || invalid->error.empty()) {
        ++g_failures;
        std::puts("FAIL asynchronous compile failure reporting");
    } else {
        std::puts("PASS asynchronous compile failure reporting");
    }
    worker.CancelQueued();
}

namespace
{
	using Microsoft::WRL::ComPtr;
	using Vec3 = std::array<double, 3>;

	void Expect(bool a_ok, const std::string& a_what)
	{
		g_failures += a_ok ? 0 : 1;
		std::printf("  %s  %s\n", a_ok ? "PASS" : "FAIL", a_what.c_str());
	}

	// What Lighting.hlsl hands on for land in Community Shaders 2.x: twelve values, without the game's TEXCOORD8 to 10.
	Reflection::Signature PackSignature()
	{
		auto s = ColourSignature();
		std::erase_if(s.elements, [](const auto& e) {
			return e.semanticName == "TEXCOORD" && (e.semanticIndex == 4 || e.semanticIndex == 5 || (e.semanticIndex >= 8 && e.semanticIndex <= 10));
		});
		s.elements.push_back(Element("TEXCOORD", 12, 0, "float3"));
		for (uint32_t i = 0; i < s.elements.size(); ++i) { s.elements[i].registerIndex = i; }
		return s;
	}

	std::string BuildHull(const Reflection::Signature& a_signature, bool a_displace, bool a_tessellate, Tessellation::Mode a_mode)
	{
		return Tessellation::EmitStruct(a_signature) +
		       Tessellation::EmitPrologue(a_displace, a_mode) +
		       Tessellation::EmitPatchConstants(a_tessellate, a_mode) +
		       Tessellation::EmitHull(Settings::tessellationWinding);
	}

	std::string BuildDomain(const Reflection::Signature& a_signature, bool a_displace, Tessellation::Mode a_mode)
	{
		return Tessellation::EmitStruct(a_signature) +
		       Tessellation::EmitPrologue(a_displace, a_mode) +
		       Tessellation::EmitPatchConstants(Tessellation::WantsSubdivision(a_mode), a_mode) +
		       Tessellation::EmitDomain(a_signature, a_displace, a_mode);
	}

	// A piece of land in front of the player's camera, drawn by the generated shaders and read back.
	class LandScene
	{
	public:
		struct Vertex
		{
			float clip[4], world[4], weights1[4], weights2[4];
			float rows[3][3];
		};

		struct Shaders
		{
			ComPtr<ID3D11VertexShader>   vertex;
			ComPtr<ID3D11HullShader>     hull;
			ComPtr<ID3D11DomainShader>   domain;
			ComPtr<ID3D11GeometryShader> output;
			std::string                  assembly;
			uint32_t                     stride{};
		};

		static constexpr float  kFarOff = 3.0f;
		static constexpr double kEye[3]{ 1234.5, -876.0, 512.375 };
		static constexpr int    kAcross = 6, kDeep = 2;
		static constexpr double kTile = 128.0;
		static constexpr UINT   kCorners = kAcross * kDeep * 6, kMostVertices = 600000;

		LandScene()
		{
			Must(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION,
					 &device, nullptr, &context),
				"WARP device");
			const D3D11_VIEWPORT view{ 0, 0, 64, 64, 0, 1 };
			context->RSSetViewports(1, &view);
			context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_3_CONTROL_POINT_PATCHLIST);

			const std::vector<uint32_t> marked(Clipmap::kActivityTexels * Clipmap::kActivityTexels,
				std::bit_cast<uint32_t>(2.0f * Settings::tessellationBoundDepth));
			SetHullTexture(Clipmap::kActivitySlot, Clipmap::kActivityTexels, marked);

			D3D11_SAMPLER_DESC sampler{};
			sampler.Filter = D3D11_FILTER_MIN_MAG_LINEAR_MIP_POINT;
			sampler.AddressU = sampler.AddressV = sampler.AddressW = D3D11_TEXTURE_ADDRESS_WRAP;
			sampler.MaxLOD = D3D11_FLOAT32_MAX;
			ComPtr<ID3D11SamplerState> state;
			Must(device->CreateSamplerState(&sampler, &state), "sampler");
			for (const uint32_t slot : { 0u, SnowCoverage::kSamplerSlot, Shelter::kSamplerSlot }) { context->DSSetSamplers(slot, 1, state.GetAddressOf()); }

			const D3D11_BUFFER_DESC target{ kMostVertices * sizeof(Vertex), D3D11_USAGE_DEFAULT, D3D11_BIND_STREAM_OUTPUT, 0, 0, 0 };
			const D3D11_BUFFER_DESC copy{ kMostVertices * sizeof(Vertex), D3D11_USAGE_STAGING, 0, D3D11_CPU_ACCESS_READ, 0, 0 };
			Must(device->CreateBuffer(&target, nullptr, &streamed), "stream output");
			Must(device->CreateBuffer(&copy, nullptr, &readable), "readback");
			const D3D11_QUERY_DESC query{ D3D11_QUERY_SO_STATISTICS, 0 };
			Must(device->CreateQuery(&query, &written), "stream output query");
			SetMaterial(-1, -1);
			SetRaise(1.0f);
		}

		void SetCamera(bool a_reverse, double a_offset = 0.0, double a_pitch = -0.6)
		{
			const double     pitch = a_pitch;
			constexpr double jitter = 0.0004, nearZ = 15.0, farZ = 353800.0;
			const double     a = a_reverse ? -nearZ / (farZ - nearZ) : farZ / (farZ - nearZ), b = a_reverse ? nearZ * farZ / (farZ - nearZ) : -nearZ * a;
			const double     projection[4][4]{ { 1, 0, jitter, 0 }, { 0, 16.0 / 9.0, -jitter, 0 }, { 0, 0, a, b }, { 0, 0, 1, 0 } };
			const double     yaw = 0.01, cy = std::cos(yaw), sy = std::sin(yaw), cp = std::cos(pitch), sp = std::sin(pitch);
			const double     view[4][4]{ { cy, -sy, 0, 0 }, { -sy * sp, -cy * sp, cp, 0 }, { cp * sy, cp * cy, sp, 0 }, { 0, 0, 0, 1 } };
			float perFrame[44][4]{};
			for (int row = 0; row < 4; ++row) {
				for (int column = 0; column < 4; ++column) {
					viewProj[row][column] = 0.0;
					for (int i = 0; i < 4; ++i) { viewProj[row][column] += projection[row][i] * view[i][column]; }
					perFrame[4 + row][column] = static_cast<float>(projection[row][column]);
					perFrame[8 + row][column] = static_cast<float>(viewProj[row][column]);
				}
			}
			for (int i = 0; i < 3; ++i) { perFrame[40][i] = static_cast<float>(kEye[i]); }
			SetHullAndDomain(12, perFrame, sizeof(perFrame));
			offset = a_reverse ? -a_offset : a_offset;
		}

		void SetRaise(float a_scale)
		{
			const float x = static_cast<float>(kEye[0]), y = static_cast<float>(kEye[1]);
			const float data[3][4]{ { x, y, 700, 762 }, { a_scale, 5000, 6000, 0 }, { x, y, 2900, 3060 } };
			SetHullAndDomain(Clipmap::kParamsSlot, data, sizeof(data));
		}

		void SetMaterial(int a_reveal, int a_snow)
		{
			const float data[4]{ static_cast<float>(a_reveal), Settings::blendFullDepth, static_cast<float>(a_snow), Settings::blendStrength };
			SetHullAndDomain(Tessellation::kMaterialSlot, data, sizeof(data));
		}

		void SetMap(std::initializer_list<uint32_t> a_domainSlots, uint32_t a_texels, double a_worldSize, auto&& a_at)
		{
			std::vector<float> texels(static_cast<size_t>(a_texels) * a_texels);
			const auto fromEye = [&](uint32_t a_texel, double a_eye) {
				const double at = (a_texel + 0.5) * a_worldSize / a_texels - a_eye;
				return at - a_worldSize * std::round(at / a_worldSize);
			};
			std::vector<double> xs(a_texels), ys(a_texels);
			for (uint32_t i = 0; i < a_texels; ++i) { xs[i] = fromEye(i, kEye[0]); ys[i] = fromEye(i, kEye[1]); }
			for (uint32_t y = 0; y < a_texels; ++y) {
				for (uint32_t x = 0; x < a_texels; ++x) { texels[static_cast<size_t>(y) * a_texels + x] = static_cast<float>(a_at(xs[x], ys[y])); }
			}
			const D3D11_TEXTURE2D_DESC   desc{ a_texels, a_texels, 1, 1, DXGI_FORMAT_R32_FLOAT, { 1, 0 }, D3D11_USAGE_IMMUTABLE, D3D11_BIND_SHADER_RESOURCE, 0, 0 };
			const D3D11_SUBRESOURCE_DATA initial{ texels.data(), a_texels * 4, 0 };
			ComPtr<ID3D11Texture2D>          texture;
			ComPtr<ID3D11ShaderResourceView> view;
			Must(device->CreateTexture2D(&desc, &initial, &texture), "map");
			Must(device->CreateShaderResourceView(texture.Get(), nullptr, &view), "map view");
			for (const auto slot : a_domainSlots) { context->DSSetShaderResources(slot, 1, view.GetAddressOf()); }
		}

		void SetField(auto&& a_height)
		{
			SetMap({ 0u }, Clipmap::kTexels, Clipmap::WorldSizeFor(0), a_height);
			SetMap({ Clipmap::kLevel1Slot }, Clipmap::kTexels, Clipmap::WorldSizeFor(1), a_height);
		}

		void SetSurface(auto&& a_code)
		{
			SetMap({ Clipmap::kSurfaceSlot }, Clipmap::kTexels, Clipmap::WorldSizeFor(0), a_code);
			SetMap({ Clipmap::kSurfaceSlot + 1 }, Clipmap::kTexels, Clipmap::WorldSizeFor(1), a_code);
		}

		void SetSnow(auto&& a_cover, auto&& a_cap)
		{
			SetMap({ SnowCoverage::kSlot }, SnowCoverage::kTexels, SnowCoverage::kWorldSize, a_cover);
			SetMap({ Shelter::kSlot }, Shelter::kTexels, Shelter::kWorldSize, a_cap);
		}

		Shaders Build(const Reflection::Signature& a_signature)
		{
			std::string vs = Tessellation::EmitStruct(a_signature) + std::format(
				"cbuffer Land : register(b0) {{ float4 Clip[{0}]; float4 World[{0}]; float4 Weights1; float4 Weights2; float4 Row[3]; }};\n"
				"CP main(uint id : SV_VertexID) {{\n CP o = (CP){1:.1f}f;\n", kCorners, kFarOff);
			for (size_t i = 0; i < a_signature.elements.size(); ++i) {
				const auto& e = a_signature.elements[i];
				vs += e.semanticName == "SV_POSITION"                                                ? std::format(" o.f{} = Clip[id];\n", i) :
				      e.semanticName == "POSITION"                                                   ? std::format(" o.f{} = World[id];\n", i) :
				      e.semanticName != "TEXCOORD"                                                   ? std::string{} :
				      e.semanticIndex >= 1 && e.semanticIndex <= 3                                   ? std::format(" o.f{} = Row[{}].xyz;\n", i, e.semanticIndex - 1) :
				      e.semanticIndex == 6 || e.semanticIndex == 7                                   ? std::format(" o.f{} = Weights{};\n", i, e.semanticIndex - 5) :
				                                                                                       std::string{};
			}
			vs += " return o;\n}\n";
			const auto mode = Tessellation::Mode::kLandscape;
			auto hs = std::async(std::launch::async, Compile, BuildHull(a_signature, true, true, mode), "hs_5_0");
			auto ds = std::async(std::launch::async, Compile, BuildDomain(a_signature, true, mode), "ds_5_0");
			const auto vsCode = Compile(vs, "vs_5_0"), hsCode = hs.get(), dsCode = ds.get();

			Shaders out;
			Must(device->CreateVertexShader(vsCode->GetBufferPointer(), vsCode->GetBufferSize(), nullptr, &out.vertex), "vertex shader");
			Must(device->CreateHullShader(hsCode->GetBufferPointer(), hsCode->GetBufferSize(), nullptr, &out.hull), "hull shader");
			Must(device->CreateDomainShader(dsCode->GetBufferPointer(), dsCode->GetBufferSize(), nullptr, &out.domain), "domain shader");
			const D3D11_SO_DECLARATION_ENTRY entries[]{ { 0, "SV_POSITION", 0, 0, 4, 0 }, { 0, "POSITION", 1, 0, 4, 0 }, { 0, "TEXCOORD", 6, 0, 4, 0 },
				{ 0, "TEXCOORD", 7, 0, 4, 0 }, { 0, "TEXCOORD", 1, 0, 3, 0 }, { 0, "TEXCOORD", 2, 0, 3, 0 }, { 0, "TEXCOORD", 3, 0, 3, 0 } };
			const bool whole = Tessellation::IndexOf(a_signature, "POSITION", 1) >= 0;
			out.stride = whole ? sizeof(Vertex) : sizeof(Vertex::clip);
			Must(device->CreateGeometryShaderWithStreamOutput(dsCode->GetBufferPointer(), dsCode->GetBufferSize(), entries, whole ? 7u : 1u,
					 &out.stride, 1, D3D11_SO_NO_RASTERIZED_STREAM, nullptr, &out.output),
				"stream output shader");
			ComPtr<ID3DBlob> text;
			Must(D3DDisassemble(dsCode->GetBufferPointer(), dsCode->GetBufferSize(), 0, nullptr, &text), "disassembly");
			out.assembly.assign(static_cast<const char*>(text->GetBufferPointer()), text->GetBufferSize());
			return out;
		}

		std::vector<Vertex> Draw(const Shaders& a_shaders)
		{
			struct { float clip[kCorners][4], world[kCorners][4], weights1[4], weights2[4], rows[3][4]; } land{};
			UINT at = 0;
			for (int tile = 0; tile < kAcross * kDeep; ++tile) {
				const int column = tile % kAcross, row = tile / kAcross;
				for (const auto& [dx, dy] : { std::pair{ 0, 0 }, { 0, 1 }, { 1, 1 }, { 0, 0 }, { 1, 1 }, { 1, 0 } }) {
					const double x = (column + dx - kAcross / 2) * kTile, y = nearest + (row + dy) * kTile;
					const double point[4]{ x, y, Ground(x, y), 1.0 };
					for (int i = 0; i < 4; ++i) {
						double clip = i == 2 ? offset : 0.0;
						for (int j = 0; j < 4; ++j) { clip += viewProj[i][j] * point[j]; }
						land.clip[at][i] = static_cast<float>(clip);
						land.world[at][i] = static_cast<float>(point[i]);
					}
					++at;
				}
			}
			std::copy_n(weights1, 4, land.weights1);
			std::copy_n(weights2, 4, land.weights2);
			for (int i = 0; i < 3; ++i) {
				const float row[3]{ static_cast<float>(tangent[i]), static_cast<float>(bitangent[i]), static_cast<float>(normal[i]) };
				std::copy_n(row, 3, land.rows[i]);
			}
			const auto buffer = Buffer(&land, sizeof(land));
			context->VSSetConstantBuffers(0, 1, buffer.GetAddressOf());
			context->VSSetShader(a_shaders.vertex.Get(), nullptr, 0);
			context->HSSetShader(a_shaders.hull.Get(), nullptr, 0);
			context->DSSetShader(a_shaders.domain.Get(), nullptr, 0);
			context->GSSetShader(a_shaders.output.Get(), nullptr, 0);
			const UINT start = 0;
			context->SOSetTargets(1, streamed.GetAddressOf(), &start);
			context->Begin(written.Get());
			context->Draw(kCorners, 0);
			context->End(written.Get());
			context->SOSetTargets(0, nullptr, nullptr);
			D3D11_QUERY_DATA_SO_STATISTICS counted{};
			while (context->GetData(written.Get(), &counted, sizeof(counted), 0) == S_FALSE) { std::this_thread::yield(); }
			const auto count = static_cast<size_t>(counted.NumPrimitivesWritten) * 3;
			if (!count || counted.NumPrimitivesWritten != counted.PrimitivesStorageNeeded) {
				throw std::runtime_error(std::format("the land was not read back whole (written={}, needed={})",
					counted.NumPrimitivesWritten, counted.PrimitivesStorageNeeded));
			}
			context->CopyResource(readable.Get(), streamed.Get());
			D3D11_MAPPED_SUBRESOURCE mapped{};
			Must(context->Map(readable.Get(), 0, D3D11_MAP_READ, 0, &mapped), "readback map");
			std::vector<Vertex> out(count);
			for (size_t i = 0; i < count; ++i) { std::memcpy(&out[i], static_cast<const char*>(mapped.pData) + i * a_shaders.stride, a_shaders.stride); }
			context->Unmap(readable.Get(), 0);
			return out;
		}

		double ClipZ(double a_x, double a_y) const { return viewProj[2][0] * a_x + viewProj[2][1] * a_y + viewProj[2][2] * Ground(a_x, a_y) + viewProj[2][3] + offset; }
		double Ground(double a_x, double a_y) const { return -below + slope * (a_x + 0.5 * a_y); }

		void SetFrame(const Vec3& a_normal, bool a_mirrored)
		{
			const auto cross = [](const Vec3& a, const Vec3& b) { return Vec3{ a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0] }; };
			normal = a_normal;
			const double along = normal[0], length = std::sqrt(1.0 - along * along);
			tangent = { (1.0 - along * along) / length, -along * normal[1] / length, -along * normal[2] / length };
			bitangent = cross(normal, tangent);
			if (a_mirrored) { for (auto& value : bitangent) { value = -value; } }
		}

		float  weights1[4]{ 0, 1, 0, 0 }, weights2[4]{ 0, 0, 0, 0.75f };
		double slope{ 0.0 }, nearest{ 400.0 }, below{ 128.0 };

	private:
		static void Must(HRESULT a_hr, const char* a_what)
		{
			if (FAILED(a_hr)) { throw std::runtime_error(a_what); }
		}

		static ComPtr<ID3DBlob> Compile(const std::string& a_source, const char* a_target)
		{
			ComPtr<ID3DBlob> code, errors;
			if (FAILED(D3DCompile(a_source.c_str(), a_source.size(), a_target, nullptr, nullptr, "main", a_target,
					D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &errors))) {
				throw std::runtime_error(errors ? std::string(static_cast<const char*>(errors->GetBufferPointer()), errors->GetBufferSize()) : "compile failed");
			}
			return code;
		}

		ComPtr<ID3D11Buffer> Buffer(const void* a_data, UINT a_size)
		{
			const D3D11_BUFFER_DESC      desc{ a_size, D3D11_USAGE_IMMUTABLE, D3D11_BIND_CONSTANT_BUFFER, 0, 0, 0 };
			const D3D11_SUBRESOURCE_DATA initial{ a_data, 0, 0 };
			ComPtr<ID3D11Buffer>         out;
			Must(device->CreateBuffer(&desc, &initial, &out), "constant buffer");
			return out;
		}

		void SetHullAndDomain(uint32_t a_slot, const void* a_data, uint32_t a_size)
		{
			const auto buffer = Buffer(a_data, a_size);
			context->HSSetConstantBuffers(a_slot, 1, buffer.GetAddressOf());
			context->DSSetConstantBuffers(a_slot, 1, buffer.GetAddressOf());
		}

		void SetHullTexture(uint32_t a_slot, uint32_t a_size, const std::vector<uint32_t>& a_texels)
		{
			const D3D11_TEXTURE2D_DESC   desc{ a_size, a_size, 1, 1, DXGI_FORMAT_R32_UINT, { 1, 0 }, D3D11_USAGE_IMMUTABLE, D3D11_BIND_SHADER_RESOURCE, 0, 0 };
			const D3D11_SUBRESOURCE_DATA initial{ a_texels.data(), a_size * 4, 0 };
			ComPtr<ID3D11Texture2D>          texture;
			ComPtr<ID3D11ShaderResourceView> view;
			Must(device->CreateTexture2D(&desc, &initial, &texture), "texture");
			Must(device->CreateShaderResourceView(texture.Get(), nullptr, &view), "texture view");
			context->HSSetShaderResources(a_slot, 1, view.GetAddressOf());
		}

		double viewProj[4][4]{}, offset{ 0.0 };
		Vec3   tangent{ 1, 0, 0 }, bitangent{ 0, 1, 0 }, normal{ 0, 0, 1 };
		ComPtr<ID3D11Device>        device;
		ComPtr<ID3D11DeviceContext> context;
		ComPtr<ID3D11Buffer>        streamed, readable;
		ComPtr<ID3D11Query>         written;
	};

	struct Print { double x, y, radius, depth; };
	constexpr double kSnowEdge = 100.0;
	constexpr Print  kPrints[]{ { -250, 480, 20, 6 }, { -180, 560, 25, 45 }, { 250, 480, 20, 3 }, { 180, 560, 25, 12 }, { 20, 470, 30, 9 } };

	double Trodden(double a_x, double a_y)
	{
		double height = 0.0;
		for (const auto& print : kPrints) {
			const double away = std::hypot(a_x - print.x, a_y - print.y) / print.radius;
			height += away < 1.0 ? -print.depth * (1.0 - away * away) : away < 1.3 ? 1.5 * std::sin((away - 1.0) / 0.3 * 3.14159265) : 0.0;
		}
		return height;
	}

	bool FarFromPrints(double a_x, double a_y)
	{
		return std::ranges::all_of(kPrints, [&](const Print& a_print) { return std::hypot(a_x - a_print.x, a_y - a_print.y) > 1.3 * a_print.radius + 8.0; });
	}

	struct Sums { int precise = 0, loose = 0; };

	Sums BehindPosition(const std::string& a_assembly)
	{
		using Parts = std::set<std::string>;
		const std::set<std::string_view> sums{ "add", "mul", "mad", "div", "dp2", "dp3", "dp4", "sqrt", "rsq", "min", "max", "frc" };
		std::vector<std::string> lines;
		std::istringstream       text(a_assembly);
		for (std::string line; std::getline(text, line);) {
			line.erase(0, line.find_first_not_of(' '));
			if (!line.empty() && line.back() == '\r') { line.pop_back(); }
			if (!line.empty() && !line.starts_with("//") && !line.starts_with("dcl_") && !line.starts_with("ds_")) { lines.push_back(line); }
		}

		static const std::regex mark(R"(\s*\[precise(\(\w+\))?\])"), types(R"(^(\S+?)(_indexable)?(\([a-z0-9]+\))?(\([a-z0-9,]+\))?\s+)"),
			operand(R"((r\d+|o\d+)(?:\.([xyzw]+))?)");
		Parts needed{ "o0.x", "o0.y", "o0.z", "o0.w" };
		struct Branch { Parts after, elseNeeds; bool hasElse = false; };
		std::vector<Branch> open;
		Sums out;
		for (const auto& line : lines | std::views::reverse) {
			const bool precise = line.find("[precise") != std::string::npos;
			auto       plain = std::regex_replace(line, mark, "");
			const auto op = plain.substr(0, plain.find_first_of(" _("));
			if (plain.starts_with("endif")) { open.push_back({ needed }); continue; }
			if (plain.starts_with("else")) { open.back().elseNeeds = std::exchange(needed, open.back().after); open.back().hasElse = true; continue; }
			const auto use = [&](const std::string& a_text, const std::string& a_written) {
				for (std::sregex_iterator it(a_text.begin(), a_text.end(), operand), end; it != end; ++it) {
					const std::string name = (*it)[1], swizzle = (*it)[2].matched ? (*it)[2].str() : "xyzw";
					if (a_written.empty()) {
						for (const char part : swizzle) { needed.insert(name + '.' + part); }
					} else {
						for (const char part : a_written) { needed.insert(name + '.' + swizzle[std::min(std::string("xyzw").find(part), swizzle.size() - 1)]); }
					}
				}
			};
			if (op == "if") {
				const auto branch = open.back();
				open.pop_back();
				const auto& other = branch.hasElse ? branch.elseNeeds : branch.after;
				needed.insert(other.begin(), other.end());
				use(plain, {});
				continue;
			}
			plain = std::regex_replace(plain, types, "");
			std::smatch target;
			if (!std::regex_search(plain, target, operand, std::regex_constants::match_continuous)) { continue; }
			const std::string name = target[1], mask = target[2].matched ? target[2].str() : "xyzw";
			std::string       written;
			for (const char part : mask) { if (needed.erase(name + '.' + part)) { written += part; } }
			if (written.empty()) { continue; }
			if (sums.contains(op)) { ++(precise ? out.precise : out.loose); }
			const bool whole = op.starts_with("dp") || op == "sample" || op == "gather4";
			use(target.suffix(), whole ? std::string{} : written);
		}
		return out;
	}

	void CheckSamePosition(LandScene& a_scene)
	{
		constexpr double kGroundCode = 1.0e6, kMeshCode = 3.0e6;
		a_scene.slope = 0.11;
		a_scene.SetField(Trodden);
		a_scene.SetSurface([&](double x, double y) {
			const double z = a_scene.Ground(x, y) + LandScene::kEye[2];
			return y > 540.0 ? kMeshCode + z + 0.2 * x : kGroundCode + z;
		});
		a_scene.SetSnow([](double x, double) { return x < 0.0 ? 1.0 : 0.0; }, [](double, double y) { return y < 520.0 ? 1.0 : 0.6; });
		const auto depthSignature = DepthPrepassSignature(), shadowSignature = ShadowMapSignature(), gameSignature = ColourSignature(), packSignature = PackSignature();

		for (const bool meshField : { true, false }) {
			Settings::enableAuthoredMeshDeformation = meshField;
			Settings::shaderPackDetected = true;
			const auto depth = a_scene.Build(depthSignature), pack = a_scene.Build(packSignature);
			const auto shadow = a_scene.Build(shadowSignature), game = a_scene.Build(gameSignature);
			struct View { bool reverse; double offset; const char* name; };
			for (const auto& view : { View{ false, 0.0, "forward Z" }, View{ true, 0.0, "reverse Z" }, View{ true, 14.979, "reverse Z cut by the far plane" } }) {
				a_scene.SetCamera(view.reverse, view.offset);
				const auto first = a_scene.Draw(depth), second = a_scene.Draw(pack);
				size_t     different = 0, raised = 0, dented = 0, past = 0, moved = 0, front = 0, low = 0;
				for (const auto& other : { second, a_scene.Draw(shadow), a_scene.Draw(game) }) {
					different += other.size() != first.size();
					for (size_t i = 0; i < std::min(first.size(), other.size()); ++i) { different += std::memcmp(first[i].clip, other[i].clip, sizeof(first[i].clip)) != 0; }
				}
				for (const auto& vertex : second) {
					const double rise = vertex.world[2] - a_scene.Ground(vertex.world[0], vertex.world[1]);
					raised += rise > 1.0;
					dented += rise < -1.0;
					const double depthZ = a_scene.ClipZ(vertex.world[0], vertex.world[1]);
					if (view.offset != 0.0 && vertex.world[0] < -kSnowEdge && FarFromPrints(vertex.world[0], vertex.world[1]) && std::abs(depthZ) > 0.001) {
						const bool behind = depthZ < 0.0;
						++(behind ? past : front);
						moved += behind && (std::abs(rise) > 0.01 || vertex.clip[2] != 0.0f);
						low += !behind && (rise < 1.0 || vertex.clip[2] <= 0.0f);
					}
				}
				Expect(different == 0 && raised > 1000 && dented > 100,
					std::format("land {} snow meshes, {}: depth, shadow, pack and game shaders put all {} points on the same bits ({} differ; {} raised, {} dented)",
						meshField ? "with" : "without", view.name, first.size(), different, raised, dented));
				if (view.offset != 0.0) {
					Expect(past > 1000 && front > 1000 && moved == 0 && low == 0,
						std::format("  {} points past the far plane stay on it, not raised ({} did not); the {} before it rise and stay before it ({} did not)", past, moved, front, low));
				}
			}
			for (const auto& [shaders, name] : { std::pair{ &depth, "depth" }, std::pair{ &shadow, "shadow" }, std::pair{ &pack, "pack" }, std::pair{ &game, "game" } }) {
				const auto sums = BehindPosition(shaders->assembly);
				Expect(sums.loose == 0 && sums.precise > 50,
					std::format("  {}: no sum behind the position is left to the driver ({} precise, {} not)", name, sums.precise, sums.loose));
			}
		}
		Settings::enableAuthoredMeshDeformation = true;
		Settings::shaderPackDetected = false;
		a_scene.slope = 0.0;
	}

	void CheckSnowValues(LandScene& a_scene)
	{
		a_scene.SetCamera(false);
		a_scene.SetField(Trodden);
		a_scene.SetSurface([](double, double) { return 0.0; });
		a_scene.SetSnow([](double x, double) { return x < 0.0 ? 1.0 : 0.0; }, [](double, double) { return 1.0; });
		a_scene.SetRaise(1.0f);
		const std::array<float, 4> shares{ 0.5f, 0.25f, 0.0f, 0.125f }, rest{ 0.125f, 0.0f, 0.0f, 0.75f };
		std::ranges::copy(shares, a_scene.weights1);
		std::ranges::copy(rest, a_scene.weights2);
		a_scene.SetMaterial(2, 1);

		const auto pack = PackSignature(), game = ColourSignature();
		const auto source = [&](const Reflection::Signature& a_signature) { return BuildDomain(a_signature, true, Tessellation::Mode::kLandscape); };
		Settings::shaderPackDetected = false;
		const auto off = a_scene.Build(pack);
		const auto offSource = source(pack);
		Settings::shaderPackDetected = true;
		Settings::shaderPackLightingCompat = false;
		const bool settingOff = source(pack) == offSource;
		Settings::shaderPackLightingCompat = true;
		Expect(settingOff && offSource.find("kPack") == std::string::npos,
			"pack values: without such a pack, or with ShaderPackLightingCompat = 0, the shader is the same as before");
		const auto on = a_scene.Build(pack), onGame = a_scene.Build(game);
		Settings::shaderPackDetected = false;
		const auto offGame = a_scene.Build(game);

		const auto without = a_scene.Draw(off), with = a_scene.Draw(on);
		const auto isOne = [](float a_value) { return a_value == 1.0f; };
		Expect(std::ranges::all_of(without, [&](const auto& v) { return isOne(v.world[3]) && v.weights2[2] == 0.0f; }),
			std::format("pack values off: WorldPosition.w stays 1 and LandBlendWeights2.z stays 0 on all {} points", without.size()));

		const auto gameWithout = a_scene.Draw(offGame), gameWith = a_scene.Draw(onGame);
		Expect(gameWith.size() == gameWithout.size() && std::memcmp(gameWith.data(), gameWithout.data(), gameWith.size() * sizeof(gameWith[0])) == 0,
			"pack values on: land drawn by the game's own shader (16 values) keeps every bit");

		size_t others = with.size() != without.size();
		for (size_t i = 0; i < std::min(with.size(), without.size()); ++i) {
			auto a = with[i], b = without[i];
			a.world[3] = b.world[3] = a.weights2[2] = b.weights2[2] = 0.0f;
			others += std::memcmp(&a, &b, sizeof(a)) != 0;
		}
		Expect(others == 0, "pack values on: position, normal, both weights' other parts and the LOD blend keep every bit");

		size_t flatSnow = 0, flatBare = 0, printSnow = 0, printBare = 0, through = 0, wrong = 0;
		const auto about = [](double a, double b) { return std::abs(a - b) < 2e-3; };
		for (const auto& v : with) {
			const bool snow = v.world[0] < -kSnowEdge, bare = v.world[0] > kSnowEdge;
			if (!snow && !bare) { continue; }
			const double raise = snow ? Settings::snowRaiseHeight : 0.0, shift = v.world[2] + 128.0 - raise;
			const double pressed = std::clamp(-shift / Settings::blendFullDepth, 0.0, 1.0) * Settings::blendStrength;
			const float  w = v.world[3], z = v.weights2[2];
			if (FarFromPrints(v.world[0], v.world[1])) {
				wrong += z != 0.0f || w != (snow ? 2.0f : 1.0f);
				++(snow ? flatSnow : flatBare);
			} else if (shift < -0.05) {
				if (snow) {
					const double left = raise + shift;
					wrong += !about(z, pressed * std::clamp(left / Settings::blendFullDepth, 0.0, 1.0)) || !about(w, 1.0 + std::clamp(0.5 * left, 0.0, 1.0)) || w > 2.0f;
					wrong += left > 0.01 && !(z > 0.0f && w > 1.0f);
					wrong += left < -0.01 && (z != 0.0f || w != 1.0f);
					through += left < -9.0;
				} else {
					wrong += !(z < 0.0f) || !about(z, -0.65 * pressed) || w != 1.0f;
				}
				++(snow ? printSnow : printBare);
			}
		}
		Expect(wrong == 0 && flatSnow > 1000 && flatBare > 1000 && printSnow > 100 && printBare > 100 && through > 0,
			std::format("pack values on: {} wrong | untouched snow w 2 z 0 ({}), prints in snow w over 1 z over 0 ({}; {} of them 9 or more through to the ground, w 1 z 0), "
						"bare ground w 1 z 0 ({}), prints there w 1 z under 0 ({})",
				wrong, flatSnow, printSnow, through, flatBare, printBare));

		a_scene.SetRaise(0.0f);
		for (const bool painted : { true, false }) {
			const float share[4]{ painted ? 0.0f : 1.0f, painted ? 1.0f : 0.0f, 0, 0 };
			std::copy_n(share, 4, a_scene.weights1);
			std::fill_n(a_scene.weights2, 3, 0.0f);
			size_t prints = 0, bad = 0;
			for (const auto& v : a_scene.Draw(on)) {
				const bool pressed = v.world[2] < -128.05f;
				prints += pressed;
				bad += v.world[3] != 1.0f || (pressed && (painted ? !(v.weights2[2] > 0.0f) : !(v.weights2[2] < 0.0f)));
			}
			Expect(prints > 300 && bad == 0, std::format("pack values on, nothing raised: prints on a {} texture are {} ({} points, {} wrong)",
				painted ? "snow" : "ground", painted ? "packed snow" : "wet ground", prints, bad));
		}
		a_scene.SetRaise(1.0f);
	}

	void CheckNormals(LandScene& a_scene)
	{
		constexpr double wall = 60.0;
		a_scene.SetCamera(false);
		a_scene.SetRaise(0.0f);
		a_scene.SetSurface([](double, double) { return 0.0; });
		a_scene.SetField([](double x, double y) { return std::hypot(x - 60.0, y - 500.0) < 40.0 || std::abs(x + y - 300.0) < 6.0 ? -wall : 0.0; });
		const auto shaders = a_scene.Build(PackSignature());
		const auto dot = [](const std::array<double, 3>& a, const std::array<double, 3>& b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; };
		for (const double facing : { 1.0, 0.6, 0.12, 0.03 }) {
			for (const bool mirrored : { false, true }) {
				const double level = std::sqrt(1.0 - facing * facing);
				a_scene.SetFrame({ 0.6 * level, 0.8 * level, facing }, mirrored);
				const double least = std::min(0.25, facing);
				double       lowest = 1.0, skew = 0.0;
				size_t       turned = 0, held = 0, flipped = 0;
				const auto   drawn = a_scene.Draw(shaders);
				for (const auto& v : drawn) {
					const auto column = [&](int a_index) { return Vec3{ v.rows[0][a_index], v.rows[1][a_index], v.rows[2][a_index] }; };
					const Vec3 t = column(0), b = column(1), n = column(2);
					lowest = std::min(lowest, n[2]);
					for (const double error : { dot(t, t) - 1.0, dot(b, b) - 1.0, dot(n, n) - 1.0, dot(t, b), dot(t, n), dot(b, n) }) { skew = std::max(skew, std::isfinite(error) ? std::abs(error) : 1.0); }
					const Vec3 c{ n[1] * t[2] - n[2] * t[1], n[2] * t[0] - n[0] * t[2], n[0] * t[1] - n[1] * t[0] };
					flipped += (dot(c, b) < 0.0) != mirrored;
					turned += std::abs(n[0] - 0.6 * level) + std::abs(n[1] - 0.8 * level) > 0.05;
					held += std::abs(n[2] - least) < 1e-5 && std::abs(n[0] - 0.6 * level) + std::abs(n[1] - 0.8 * level) > 0.05;
				}
				const bool cliff = facing <= 0.05;
				Expect(lowest >= least - 1e-5 && skew < 1e-4 && flipped == 0 && (cliff ? turned == 0 : turned > 100 && held > 10),
					std::format("normals at a {:.0f} unit wall on land facing {:.2f} up{}: never below {:.2f} ({:.4f}), square to 0.0001 ({:.6f}), {} turned, {} held at the limit",
						wall, facing, mirrored ? ", mirrored" : "", least, lowest, skew, turned, held));
			}
		}

		a_scene.SetFrame({ 0, 0, 1 }, false);
		a_scene.SetField([](double x, double) { return -20.0 * std::max(0.0, 1.0 - std::abs(x) / 20.0); });
		size_t bottom = 0, sides = 0;
		double tilt = 0.0, uneven = 0.0;
		for (const auto& v : a_scene.Draw(shaders)) {
			const double x = v.world[0], across = v.rows[0][2];
			if (std::abs(x) < 0.01) { ++bottom; tilt = std::max(tilt, std::abs(across)); }
			if (std::abs(x) > 2.0 && std::abs(x) < 18.0) { ++sides; uneven = std::max(uneven, std::abs(across - (x > 0.0 ? -1.0 : 1.0) * std::sqrt(0.5))); }
		}
		Expect(bottom > 10 && sides > 100 && tilt < 0.02 && uneven < 0.02,
			std::format("normals of an even groove: its bottom faces straight up (tilt {:.4f}, {} points) and its sides mirror each other ({:.4f}, {} points)", tilt, bottom, uneven, sides));
		a_scene.SetRaise(1.0f);
	}

	void CheckLand()
	{
		std::printf("\nLand drawn on WARP and read back: position bits, values for a shader pack, normals\n");
		try {
			LandScene scene;
			CheckSamePosition(scene);
			CheckSnowValues(scene);
			CheckNormals(scene);
		} catch (const std::exception& e) {
			Expect(false, e.what());
		}
	}
}

int main(int a_argc, char** a_argv)
{
	const std::filesystem::path outDir = a_argc > 1 ? a_argv[1] : "generated_shaders";
	std::filesystem::create_directories(outDir);

	Settings::enableTessellation = true;
	Settings::useClipmap = true;
	Settings::recomputeNormals = true;
	Settings::enableSurfaceMaterial = true;

	std::printf("Clipmap update pass\n");
	GenerateCompute(outDir);

	std::printf("\nDefault configuration (clipmap, normals, surface material)\n");
	Generate("colour", ColourSignature(), outDir);
	Generate("depth_prepass", DepthPrepassSignature(), outDir);
	Settings::terrainBlendingCompatibility = true;
	Generate("tb_depth_correction", DepthPrepassSignature(), outDir);
	Generate("tb_colour_correction", ColourSignature(), outDir);
	Settings::terrainBlendingCompatibility = false;
	Generate("shadow_map", ShadowMapSignature(), outDir);

	std::printf("\nSnow raise (all three passes must build the same displacement)\n");
	Settings::enableSnowRaise = true;
	Settings::snowRaiseHeight = 24.0f;
	Generate("raise_colour", ColourSignature(), outDir);
	Generate("raise_depth_prepass", DepthPrepassSignature(), outDir);
	Generate("raise_shadow_map", ShadowMapSignature(), outDir);

	Settings::recomputeNormals = false;
	Generate("raise_nonormals", ColourSignature(), outDir);
	Settings::recomputeNormals = true;

	Settings::enableTessellationBounds = false;
	Generate("blanket_bounds_off", ColourSignature(), outDir);
	Settings::enableTessellationBounds = true;
	Settings::tessellationBlanketSpacing = 0.0f;
	Generate("blanket_floor_off", ColourSignature(), outDir);
	Settings::tessellationBlanketSpacing = 8.0f;
	Generate("blanket_floor_on", ColourSignature(), outDir);
	Generate("blanket_floor_depth", DepthPrepassSignature(), outDir);

	Settings::snowRaiseHeight = 0.0f;
	Generate("raise_zero", ColourSignature(), outDir);
	Settings::enableSnowRaise = false;

	std::printf("\nSurface material off (the proven-vanilla generated source)\n");
	Settings::enableSurfaceMaterial = false;
	Generate("nomaterial", ColourSignature(), outDir);
	Settings::enableSurfaceMaterial = true;

	std::printf("\nRecomputed normals off\n");
	Settings::recomputeNormals = false;
	Generate("noNormals", ColourSignature(), outDir);
	Settings::recomputeNormals = true;

	std::printf("\nAnalytic wave instead of the clipmap\n");
	Settings::useClipmap = false;
	Settings::debugWaveAmplitude = 8.0f;
	Generate("wave", ColourSignature(), outDir);
	Settings::useClipmap = true;
	Settings::debugWaveAmplitude = 0.0f;

	std::printf("\nField debug: ramp, bands, and the blend-weight fallback\n");
	for (int mode = 1; mode <= 3; ++mode) {
		Settings::debugFieldColour = mode;
		const std::string name = "fielddebug_" + std::to_string(mode);
		Generate(name.c_str(), ColourSignature(), outDir);
	}
	Settings::debugFieldColour = 0;

	std::printf("\nTrap 8 probe (displaces at factor 1, reads nothing)\n");
	Settings::enableStaticProbe = true;
	Settings::staticProbeOffset = 30.0f;
	Generate("probe_lit", ColourSignature(), outDir, Tessellation::Mode::kStaticProbe);
	Generate("probe_depth", DepthPrepassSignature(), outDir,
		Tessellation::Mode::kStaticProbe);
	Generate("probe_shadow", ShadowMapSignature(), outDir,
		Tessellation::Mode::kStaticProbe);

	Settings::staticProbeOffset = 0.0f;
	Generate("probe_zero", ColourSignature(), outDir, Tessellation::Mode::kStaticProbe);

	Settings::enableSnowRaise = true;
	Settings::snowRaiseHeight = 24.0f;
	Settings::staticProbeOffset = 30.0f;
	Generate("probe_with_raise", ColourSignature(), outDir,
		Tessellation::Mode::kStaticProbe);
	Settings::enableSnowRaise = false;
	Settings::snowRaiseHeight = 0.0f;
	Settings::staticProbeOffset = 0.0f;
	Settings::enableStaticProbe = false;

	std::printf("\nCounter-clockwise winding\n");
	Settings::tessellationWinding = "ccw";
	Generate("ccw", ColourSignature(), outDir);

	CheckAsyncCompiler();

	Settings::useClipmap = true;
	Settings::enableSnowRaise = true;
	Settings::snowRaiseHeight = 35.0f;
	Settings::shelterMeshCap = true;
	Settings::enableTessellationBounds = true;
	Settings::terrainBlendingCompatibility = true;
	Generate("authored_colour", ColourSignature(), outDir, Tessellation::Mode::kAuthoredSnow);
	Generate("authored_depth", DepthPrepassSignature(), outDir, Tessellation::Mode::kAuthoredSnow);
	const auto authoredSource = Tessellation::EmitPrologue(true, Tessellation::Mode::kAuthoredSnow);
	if (authoredSource.find("SnowCoverageMap") != std::string::npos ||
		authoredSource.find("TerrainDepthCorrection") != std::string::npos) {
		std::puts("FAIL: authored caps inherited terrain raising or clip bias");
		++g_failures;
	}
	if (Tessellation::EmitPrologue(true, Tessellation::Mode::kLandscape).find("ClipmapSurface") != std::string::npos) {
		std::puts("FAIL: with snow meshes off the land still reads surface heights");
		++g_failures;
	}
	Settings::enableAuthoredMeshDeformation = true;
	if (Tessellation::EmitPrologue(true, Tessellation::Mode::kLandscape).find("GatedField(ClipmapHeight1") ==
		std::string::npos) {
		std::puts("FAIL: with snow meshes on the land does not leave out other surfaces' dents");
		++g_failures;
	}
	Generate("mesh_field_authored_colour", ColourSignature(), outDir, Tessellation::Mode::kAuthoredSnow);
	Generate("mesh_field_authored_depth", DepthPrepassSignature(), outDir, Tessellation::Mode::kAuthoredSnow);
	Generate("mesh_field_land_colour", ColourSignature(), outDir);
	Generate("mesh_field_land_depth", DepthPrepassSignature(), outDir);
	Generate("mesh_field_blood", ColourSignature(), outDir, Tessellation::Mode::kBloodDecal);
	const auto levels = Settings::clipmapLevels;
	Settings::clipmapLevels = 1;
	Generate("mesh_field_one_level_land", ColourSignature(), outDir);
	Generate("mesh_field_one_level_authored", ColourSignature(), outDir, Tessellation::Mode::kAuthoredSnow);
	Settings::clipmapLevels = levels;
	Settings::shaderPackDetected = true;
	Generate("pack_land_colour", PackSignature(), outDir);
	Settings::shaderPackDetected = false;
	Generate("pack_land_colour_off", PackSignature(), outDir);
	CheckLand();
	Settings::enableAuthoredMeshDeformation = false;
	Generate("blood_colour", ColourSignature(), outDir, Tessellation::Mode::kBloodDecal);
	Generate("blood_depth", DepthPrepassSignature(), outDir, Tessellation::Mode::kBloodDecal);
	Settings::enableTessellationBounds = false;
	Generate("blood_unbounded", ColourSignature(), outDir, Tessellation::Mode::kBloodDecal);
	Settings::enableSnowRaise = false;
	Generate("blood_no_raise", ColourSignature(), outDir, Tessellation::Mode::kBloodDecal);
	Settings::useClipmap = false;
	Generate("blood_no_field", ColourSignature(), outDir, Tessellation::Mode::kBloodDecal);

	for (const auto& [technique, expected] : std::initializer_list<std::pair<uint32_t, bool>>{
		{ 0x2000u, true }, { 0x2081u, true },
		{ 0xC000u, false }, { 0x14000u, false },
		{ 0xE000u, false },
		{ 0x1200u, false }, { 0x3200u, false },
		{ 0x202000u, false }, { 0x402000u, false },
		{ 0x802000u, false }, { 0x1002000u, false },
		{ 0x10002000u, false }, { 0u, false } }) {
		if (UtilityRouting::IsCameraDepth(technique) != expected) {
			std::printf("FAIL: Utility routing %08X\n", technique);
			++g_failures;
		}
	}

	{

		const float orthographic[16] = {
			0.0004f, 0.0001f, 0.0000f, 0.0000f,
			0.0000f, 0.0003f, -0.0000f, 0.0000f,
			0.0001f, -0.0002f, -0.0000f, 0.0000f,
			-1.0000f, 1.0000f, -0.0001f, 1.0000f
		};
		const float perspective[16] = {
			1.2071f, 0.0000f, 0.0000f, 0.0000f,
			0.0000f, 0.0000f, 1.0000f, 1.0000f,
			0.0000f, 2.1445f, 0.0000f, 0.0000f,
			0.0000f, 0.0000f, 14.7349f, 0.0000f
		};

		if (UtilityRouting::IsPerspectiveProjection(orthographic)) {
			std::puts("FAIL: the orthographic terrain pass read as the player's camera");
			++g_failures;
		}
		if (!UtilityRouting::IsPerspectiveProjection(perspective)) {
			std::puts("FAIL: a perspective camera was refused");
			++g_failures;
		}

		if (!UtilityRouting::IsPerspectiveProjection(nullptr)) {
			std::puts("FAIL: a missing camera must not refuse the draw");
			++g_failures;
		}
	}

	std::printf("\n%s (%d failure%s)\n", g_failures == 0 ? "ALL PASS" : "FAILURES",
		g_failures, g_failures == 1 ? "" : "s");
	return g_failures == 0 ? 0 : 1;
}

namespace globals
{
	bool Ready()
	{
		return false;
	}
}

namespace Clipmap
{
	bool Ready()
	{
		return true;
	}

	void BindDomain(ID3D11DeviceContext*) {}
	void UnbindDomain(ID3D11DeviceContext*) {}
	void BindMeshDomain(ID3D11DeviceContext*) {}
	bool MeshFieldReady() { return true; }
}

namespace SnowCoverage
{
	bool Ready() { return true; }
	void BindDomain(ID3D11DeviceContext*) {}
	void UnbindDomain(ID3D11DeviceContext*) {}
}

namespace Shelter
{
	bool Ready() { return true; }
	bool Initialize() { return true; }
	void BindDomain(ID3D11DeviceContext*) {}
	void UnbindDomain(ID3D11DeviceContext*) {}
}

namespace Profiler
{
	void    GpuBegin(Scope) {}
	void    GpuEnd() {}
	void    Tally(Count, uint32_t) {}
	int64_t Ticks() { return 0; }
	void    AddCpuTicks(CpuScope, int64_t) {}
}
