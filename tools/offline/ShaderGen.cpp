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

#include <cmath>
#include <filesystem>
#include <fstream>
#include <limits>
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

	void Expect(bool a_ok, const std::string& a_what)
	{
		g_failures += a_ok ? 0 : 1;
		std::printf("  %s  %s\n", a_ok ? "PASS" : "FAIL", a_what.c_str());
	}

	// Runs the generated SnowRaise over points given from the eye, with snow everywhere.
	class RaiseProbe
	{
	public:
		struct Point { float x, y, z; };

		RaiseProbe()
		{
			Must(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION,
					 &device, nullptr, &context),
				"WARP device");
			const std::string source = Tessellation::EmitPrologue(true, Tessellation::Mode::kLandscape) +
				"StructuredBuffer<float3> Points : register(t100);\nRWStructuredBuffer<float> Out : register(u0);\n"
				"[numthreads(64, 1, 1)] void main(uint3 id : SV_DispatchThreadID) { Out[id.x] = SnowRaise(Points[id.x]); }\n";
			ComPtr<ID3DBlob> code, errors;
			const HRESULT hr = D3DCompile(source.c_str(), source.size(), "RaiseProbe", nullptr, nullptr, "main", "cs_5_0",
				D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &errors);
			if (FAILED(hr)) {
				throw std::runtime_error(errors ? std::string(static_cast<const char*>(errors->GetBufferPointer()), errors->GetBufferSize()) : "compile failed");
			}
			Must(device->CreateComputeShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &shader), "compute shader");
			context->CSSetShader(shader.Get(), nullptr, 0);

			constexpr float eye[2]{ 1234.5f, -876.0f };
			float           perFrame[44][4]{};
			std::copy_n(eye, 2, perFrame[40]);
			const float params[3][4]{ { eye[0], eye[1], 700, 762 }, { 1, 5000, 6000, 0 }, { eye[0], eye[1], 2900, 3060 } };
			const auto  frameBuffer = ConstantBuffer(perFrame, sizeof(perFrame));
			const auto  paramsBuffer = ConstantBuffer(params, sizeof(params));
			context->CSSetConstantBuffers(12, 1, frameBuffer.GetAddressOf());
			context->CSSetConstantBuffers(Clipmap::kParamsSlot, 1, paramsBuffer.GetAddressOf());

			const float                      whole = 1.0f;
			const D3D11_TEXTURE2D_DESC       desc{ 1, 1, 1, 1, DXGI_FORMAT_R32_FLOAT, { 1, 0 }, D3D11_USAGE_IMMUTABLE, D3D11_BIND_SHADER_RESOURCE, 0, 0 };
			const D3D11_SUBRESOURCE_DATA     initial{ &whole, 4, 0 };
			ComPtr<ID3D11Texture2D>          texture;
			ComPtr<ID3D11ShaderResourceView> view;
			Must(device->CreateTexture2D(&desc, &initial, &texture), "snow map");
			Must(device->CreateShaderResourceView(texture.Get(), nullptr, &view), "snow map view");
			D3D11_SAMPLER_DESC sampler{};
			sampler.Filter = D3D11_FILTER_MIN_MAG_LINEAR_MIP_POINT;
			sampler.AddressU = sampler.AddressV = sampler.AddressW = D3D11_TEXTURE_ADDRESS_WRAP;
			sampler.MaxLOD = D3D11_FLOAT32_MAX;
			ComPtr<ID3D11SamplerState> state;
			Must(device->CreateSamplerState(&sampler, &state), "sampler");
			for (const auto slot : { SnowCoverage::kSlot, Shelter::kSlot }) { context->CSSetShaderResources(slot, 1, view.GetAddressOf()); }
			for (const auto slot : { SnowCoverage::kSamplerSlot, Shelter::kSamplerSlot }) { context->CSSetSamplers(slot, 1, state.GetAddressOf()); }
		}

		std::vector<float> Run(std::vector<Point> a_points)
		{
			const size_t wanted = a_points.size();
			a_points.resize((wanted + 63) / 64 * 64);
			const auto count = static_cast<UINT>(a_points.size());
			if (!count || count / 64 > D3D11_CS_DISPATCH_MAX_THREAD_GROUPS_PER_DIMENSION) { throw std::runtime_error("too many points at once"); }
			const D3D11_BUFFER_DESC       inDesc{ count * 12, D3D11_USAGE_IMMUTABLE, D3D11_BIND_SHADER_RESOURCE, 0, D3D11_RESOURCE_MISC_BUFFER_STRUCTURED, 12 };
			const D3D11_BUFFER_DESC       outDesc{ count * 4, D3D11_USAGE_DEFAULT, D3D11_BIND_UNORDERED_ACCESS, 0, D3D11_RESOURCE_MISC_BUFFER_STRUCTURED, 4 };
			const D3D11_BUFFER_DESC       readDesc{ count * 4, D3D11_USAGE_STAGING, 0, D3D11_CPU_ACCESS_READ, 0, 0 };
			const D3D11_SUBRESOURCE_DATA  initial{ a_points.data(), 0, 0 };
			ComPtr<ID3D11Buffer>              in, out, read;
			ComPtr<ID3D11ShaderResourceView>  inView;
			ComPtr<ID3D11UnorderedAccessView> outView;
			Must(device->CreateBuffer(&inDesc, &initial, &in), "points");
			Must(device->CreateBuffer(&outDesc, nullptr, &out), "raises");
			Must(device->CreateBuffer(&readDesc, nullptr, &read), "raises read back");
			Must(device->CreateShaderResourceView(in.Get(), nullptr, &inView), "points view");
			Must(device->CreateUnorderedAccessView(out.Get(), nullptr, &outView), "raises view");
			context->CSSetShaderResources(100, 1, inView.GetAddressOf());
			context->CSSetUnorderedAccessViews(0, 1, outView.GetAddressOf(), nullptr);
			context->Dispatch(count / 64, 1, 1);
			context->CopyResource(read.Get(), out.Get());
			D3D11_MAPPED_SUBRESOURCE mapped{};
			Must(context->Map(read.Get(), 0, D3D11_MAP_READ, 0, &mapped), "raises map");
			const auto*        values = static_cast<const float*>(mapped.pData);
			std::vector<float> raises(values, values + wanted);
			context->Unmap(read.Get(), 0);
			return raises;
		}

	private:
		static void Must(HRESULT a_hr, const char* a_what)
		{
			if (FAILED(a_hr)) { throw std::runtime_error(a_what); }
		}

		ComPtr<ID3D11Buffer> ConstantBuffer(const void* a_data, UINT a_size)
		{
			const D3D11_BUFFER_DESC      desc{ a_size, D3D11_USAGE_IMMUTABLE, D3D11_BIND_CONSTANT_BUFFER, 0, 0, 0 };
			const D3D11_SUBRESOURCE_DATA initial{ a_data, 0, 0 };
			ComPtr<ID3D11Buffer>         out;
			Must(device->CreateBuffer(&desc, &initial, &out), "constant buffer");
			return out;
		}

		ComPtr<ID3D11Device>        device;
		ComPtr<ID3D11DeviceContext> context;
		ComPtr<ID3D11ComputeShader> shader;
	};

	// Snow near the camera sinks only where the near plane would cut into it, and never with the clearance at 0.
	void CheckCameraRaise()
	{
		std::printf("\nSnow under the camera: SnowRaise run on WARP\n");
		const float height = std::exchange(Settings::snowRaiseHeight, 35.0f);
		const float clearance = Settings::snowRaiseCameraClearance;
		try {
			constexpr int span = 80;
			const auto    around = [&](float a_eyeOverSnow) {
				std::vector<RaiseProbe::Point> points;
				for (int y = -span; y <= span; ++y) {
					for (int x = -span; x <= span; ++x) { points.push_back({ static_cast<float>(x), static_cast<float>(y), -(a_eyeOverSnow + Settings::snowRaiseHeight) }); }
				}
				return points;
			};
			struct Sunk { size_t area = 0; float reach = 0.0f, deepest = 0.0f; };
			const auto sunk = [&](RaiseProbe& a_probe, float a_eyeOverSnow) {
				const auto points = around(a_eyeOverSnow);
				const auto raises = a_probe.Run(points);
				Sunk       out;
				for (size_t i = 0; i < points.size(); ++i) {
					const float down = Settings::snowRaiseHeight - raises[i];
					out.deepest = std::max(out.deepest, down);
					if (down <= 0.5f) { continue; }
					++out.area;
					out.reach = std::max(out.reach, std::hypot(points[i].x, points[i].y));
				}
				return out;
			};

			Expect(clearance == 20.0f, "the clearance ships at 20");
			RaiseProbe probe;
			for (const float over : { 20.5f, 30.0f, 60.0f, 250.0f }) {
				const auto seen = sunk(probe, over);
				Expect(seen.deepest < 0.001f, std::format("the eye {:.1f} units over the snow, as in any third person view: no snow moves (at most {:.4f} units)", over, seen.deepest));
			}
			// What the camera used to press down, by area in square units and by reach.
			struct Before { float over; size_t area; };
			for (const auto& [over, area] : { Before{ 0, 11669 }, { 10, 11197 }, { 15, 10477 }, { 19, 7209 } }) {
				const auto seen = sunk(probe, over);
				Expect(seen.area > 0 && seen.area * 2 < area && seen.reach < 40.0f && std::abs(seen.deepest - (20.0f - over)) < 0.01f,
					std::format("the eye {:.0f} units over the snow: {} square units sink, {:.0f} units out and {:.1f} deep (it was {})", over, seen.area, seen.reach, seen.deepest, area));
			}

			// The near plane, 15 units ahead, against triangles 8 units across: no snow may stand through it.
			constexpr float nearZ = 15.0f, square = 8.0f, radians = 0.0174532925f;
			std::vector<RaiseProbe::Point> corners;
			struct Seen { float plane, land, along, across; };
			std::vector<Seen> seen;
			for (const float view : { 65.0f, 80.0f, 90.0f }) {
				for (const float aspect : { 16.0f / 9.0f, 1.6f }) {
					const float side = std::tan(0.5f * view * radians), up = side / aspect;
					for (int pitch = -90; pitch <= 30; pitch += 10) {
						const float cp = std::cos(pitch * radians), sp = std::sin(pitch * radians);
						for (int at = 0; at < 81; ++at) {
							const float u = -1.0f + 0.25f * (at % 9), v = -1.0f + 0.25f * (at / 9);
							const float x = nearZ * side * u, y = nearZ * (cp - sp * up * v), z = nearZ * (sp + cp * up * v);
							for (int step = 0; step <= 10; ++step) {
								const float land = -(-30.0f + 5.0f * step + Settings::snowRaiseHeight);
								const float shift = 0.8f * step, gx = std::floor((x - shift) / square), gy = std::floor((y - shift) / square);
								const float x0 = shift + gx * square, y0 = shift + gy * square, fx = (x - x0) / square, fy = (y - y0) / square;
								const bool  lower = fx >= fy;
								corners.push_back({ x0, y0, land });
								corners.push_back({ lower ? x0 + square : x0, lower ? y0 : y0 + square, land });
								corners.push_back({ x0 + square, y0 + square, land });
								seen.push_back({ z, land, lower ? fx - fy : fy - fx, lower ? fy : fx });
							}
						}
					}
				}
			}
			const auto raises = probe.Run(corners);
			float      through = -1e9f;
			for (size_t i = 0; i < seen.size(); ++i) {
				const auto& s = seen[i];
				const float a = raises[i * 3], b = raises[i * 3 + 1], c = raises[i * 3 + 2];
				const float raise = a * (1.0f - s.along - s.across) + b * s.along + c * s.across;
				// Land that is there already in the near plane's way is not the snow's doing.
				through = std::max(through, std::min(s.land + raise - s.plane, raise - 0.01f));
			}
			Expect(through < 0.25f, std::format("views up to 90 degrees wide, looking from straight down to up, the eye from 30 units in the snow to 20 over it: at most {:.2f} units of snow through the near plane ({} points)", through, seen.size()));

			// The shader is given four decimals: a clearance that comes out as 0 there must not be divided by.
			for (const float tiny : { 0.0f, 0.00001f, 0.00004f, 0.0099f, std::numeric_limits<float>::quiet_NaN() }) {
				Settings::snowRaiseCameraClearance = tiny;
				RaiseProbe off;
				bool       kept = true;
				for (const float over : { -40.0f, -20.0f, -1.0f, 0.0f, 10.0f, 100.0f }) {
					for (const float raise : off.Run(around(over))) { kept &= raise == Settings::snowRaiseHeight; }
				}
				Expect(kept, std::format("with the clearance at {} the snow keeps its height, the eye in it or not", tiny));
			}
			for (const float value : { Settings::kLeastCameraClearance, 0.5f, 256.0f }) {
				Settings::snowRaiseCameraClearance = value;
				RaiseProbe on;
				bool       sane = true;
				for (const float over : { -40.0f, 0.0f, 10.0f }) {
					for (const float raise : on.Run(around(over))) { sane &= raise >= 0.0f && raise <= Settings::snowRaiseHeight; }
				}
				Expect(sane, std::format("with the clearance at {} every raise is between the land and the full snow", value));
			}
			Settings::snowRaiseCameraClearance = 0.0f;
			const auto prologue = [] { return Tessellation::EmitPrologue(true, Tessellation::Mode::kLandscape); };
			Expect(!prologue().contains("kCameraDuck") && !prologue().contains("kCameraClearance"), "with the clearance at 0 the shader does not look at the camera");
			Settings::snowRaiseCameraClearance = clearance;
			Expect(prologue().contains("kCameraClearance"), "with a clearance it does");
		} catch (const std::exception& e) {
			Expect(false, e.what());
		}
		Settings::snowRaiseCameraClearance = clearance;
		Settings::snowRaiseHeight = height;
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
	Settings::enableAuthoredMeshDeformation = false;
	CheckCameraRaise();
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
