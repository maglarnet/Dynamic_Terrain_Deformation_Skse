// SPDX-License-Identifier: GPL-3.0-only
// Copyright (c) 2026 NearMidnightNow (NMN).

#include "PCH.h"

#include "ShaderReflection.cpp"
#include "ShaderRegistry.cpp"

#include <wrl/client.h>

using Microsoft::WRL::ComPtr;

namespace Tessellation
{
	ID3D11RasterizerState* RasterizerFor(ID3D11DeviceContext*, ID3D11RasterizerState* a_state) { return a_state; }
}

namespace
{
	int g_failures = 0;

	void Expect(bool a_ok, const char* a_what)
	{
		std::printf("  %s  %s\n", a_ok ? "PASS" : "FAIL", a_what);
		g_failures += !a_ok;
	}

	struct Pack
	{
		ComPtr<ID3D11Device>       device;
		ComPtr<ID3D11VertexShader> land;
		ComPtr<ID3DBlob>           code;
	};

	__declspec(noinline) Pack StartPack()
	{
		Pack pack;
		if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION,
				pack.device.GetAddressOf(), nullptr, nullptr))) {
			std::printf("  no WARP device\n");
			std::exit(1);
		}

		constexpr char source[] =
			"struct O { float4 clip : SV_POSITION; float4 w1 : TEXCOORD6; float4 w2 : TEXCOORD7; };"
			"O main(float4 p : POSITION0) { O o; o.clip = p; o.w1 = p.x; o.w2 = p.y; return o; }";
		if (FAILED(D3DCompile(source, sizeof(source) - 1, nullptr, nullptr, nullptr, "main", "vs_5_0", 0, 0,
				pack.code.GetAddressOf(), nullptr)) ||
			FAILED(pack.device->CreateVertexShader(pack.code->GetBufferPointer(), pack.code->GetBufferSize(), nullptr,
				pack.land.GetAddressOf()))) {
			std::printf("  no vertex shader\n");
			std::exit(1);
		}
		return pack;
	}
}

int main()
{
	std::printf("Shaders a pack makes on its own device\n");

	const Pack before = StartPack();
	Expect(!ShaderRegistry::For(before.land.Get()), "unwatched, the pack's land shader goes unseen");

	Expect(ShaderRegistry::WatchDeviceMadeBy(nullptr), "no pack loaded: nothing to watch");
	Expect(!ShaderRegistry::WatchDeviceMadeBy(GetModuleHandleW(L"kernel32.dll")),
		"a module that never makes a device is reported");
	Expect(ShaderRegistry::WatchDeviceMadeBy(GetModuleHandleW(nullptr)), "the pack's device call is watched");
	Expect(ShaderRegistry::Count() == 0, "nothing is recorded until it makes one");

	const Pack after = StartPack();
	const auto seen = ShaderRegistry::For(after.land.Get());
	Expect(seen && seen.size == after.code->GetBufferSize() &&
			   std::memcmp(seen.data, after.code->GetBufferPointer(), seen.size) == 0,
		"its first shader is recorded, byte for byte");
	Expect(seen && Reflection::ReflectOutputSignature(seen.data, seen.size).elements.size() == 3,
		"and reflects to the pack's own outputs");

	const auto count = ShaderRegistry::Count();
	Expect(ShaderRegistry::Install(after.device.Get()), "the game handing the device over later is harmless");
	const Pack again = StartPack();
	Expect(ShaderRegistry::For(again.land.Get()) && ShaderRegistry::Count() == count + 1,
		"a second device is recorded once, not twice");

	int a = 0, b = 0;
	Expect(ShaderRegistry::GameRecordDescribes(&a, &b, false), "no pack: the game's record is trusted as before");
	Expect(ShaderRegistry::GameRecordDescribes(&a, &a, true), "pack, game's own shader bound: trusted");
	Expect(!ShaderRegistry::GameRecordDescribes(&a, &b, true), "pack's shader bound: the game's record is refused");

	std::printf("%s, %d failure(s)\n", g_failures ? "FAILED" : "ALL PASS", g_failures);
	return g_failures ? 1 : 0;
}
