// SPDX-License-Identifier: GPL-3.0-only
// Copyright (c) 2026 NearMidnightNow (NMN).


#include "PCH.h"

#include "SettingsPage.h"
#include "ShaderPack.h"
#include "ShaderReflection.cpp"
#include "Tessellation.cpp"

namespace ShaderRegistry
{
	Bytecode For(ID3D11VertexShader*) { return {}; }
}
namespace globals
{
	bool Ready() { return d3d::device != nullptr; }
}
namespace Clipmap
{
	bool Ready() { return true; }
	void BindDomain(ID3D11DeviceContext*) {}
	void UnbindDomain(ID3D11DeviceContext*) {}
	void BindMeshDomain(ID3D11DeviceContext*) {}
}
namespace SnowCoverage
{
	void BindDomain(ID3D11DeviceContext*) {}
	void UnbindDomain(ID3D11DeviceContext*) {}
}
namespace Shelter
{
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

#include <chrono>
#include <fstream>
#include <iterator>
#include <thread>
#include <wrl/client.h>

namespace
{
	int g_failures = 0;

	void Check(bool a_ok, const std::string& a_what)
	{
		std::printf("%s %s\n", a_ok ? "PASS" : "FAIL", a_what.c_str());
		g_failures += a_ok ? 0 : 1;
	}

	void Writes(const char* a_what, std::string_view a_text, std::string_view a_key, std::string_view a_value, std::string_view a_expected)
	{
		const auto got = SettingsPage::WithValue(a_text, a_key, a_value);
		Check(got == a_expected, a_what);
		if (got != a_expected) {
			std::printf("  got:  [%s]\n  want: [%s]\n", got.c_str(), std::string(a_expected).c_str());
		}
	}

	void Ini()
	{
		Writes("a value alone changes", "A = 1\r\nB = 2\r\n", "A", "3", "A = 3\r\nB = 2\r\n");
		Writes("uneven spacing stays", "A= 0.35  \nB=2", "A", "0.5", "A= 0.5  \nB=2");
		Writes("the last line of a file without an end", "A = 1\nB=2", "B", "30", "A = 1\nB=30");
		Writes("a comment after the value stays", "A = 1 ; note = 5\n", "A", "2", "A = 2 ; note = 5\n");
		Writes("text after the value stays", "A = 1.1 (0-4)\n", "A", "1.25", "A = 1.25 (0-4)\n");
		Writes("the last line that sets a key counts", "A = 1\nA = 2\n", "A", "3", "A = 1\nA = 3\n");
		Writes("commented lines are left alone", ";A = 1\n# A = 1\n[A = 1]\nA = 1\n", "A", "2", ";A = 1\n# A = 1\n[A = 1]\nA = 2\n");
		Writes("a longer key is another key", "AB = 1\nXA = 1\nA B = 1\nA = 1\n", "A", "2", "AB = 1\nXA = 1\nA B = 1\nA = 2\n");
		Writes("an equals sign in a comment is no key", "words ; A = 1\nA = 1\n", "A", "2", "words ; A = 1\nA = 2\n");
		Writes("an empty value is filled in", "A =\r\nB = 1\r\n", "A", "2", "A =2\r\nB = 1\r\n");
		Writes("an empty value before a comment", "A = ; note\n", "A", "2", "A =2 ; note\n");
		Writes("a missing key goes to the end", "A = 1\r\n", "B", "2", "A = 1\r\nB = 2\r\n");
		Writes("a missing key after an unended line", "A = 1", "B", "2", "A = 1\nB = 2\n");
		Writes("indented keys are found", "\t A = 1\n", "A", "2", "\t A = 2\n");
	}

	std::string Shipped(const std::string& a_text, std::string_view a_key)
	{
		constexpr std::string_view mark = "\x01";
		const auto                 marked = SettingsPage::WithValue(a_text, a_key, mark);
		const auto                 at = marked.find(mark);
		if (marked.size() > a_text.size() + mark.size() || at == std::string::npos) {
			return {};
		}
		return a_text.substr(at, a_text.size() - (marked.size() - mark.size()));
	}

	void Defaults(const char* a_path)
	{
		std::ifstream     file(a_path, std::ios::binary);
		const std::string text((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
		Check(!text.empty(), std::string("the shipped INI is read"));

		for (const auto& item : SettingsPage::kItems) {
			const auto shipped = Shipped(text, item.key);
			const auto standard = SettingsPage::Text(item, item.standard);
			char*      end = nullptr;
			const auto value = std::strtof(shipped.c_str(), &end);
			Check(!shipped.empty() && end != shipped.c_str() && SettingsPage::Text(item, value) == standard,
				std::format("{}: Reset gives the shipped INI's value ({} and {})", item.key, standard, shipped));
			Check(SettingsPage::Text(item, item.read()) == standard, std::format("{}: and the plugin's own default", item.key));
			if (item.also) {
				Check(Shipped(text, item.also) == standard, std::format("{}: and {} is shipped with the same", item.key, item.also));
			}
			Check(item.least < item.most && item.standard >= item.least && item.standard <= item.most,
				std::format("{}: its default is on the slider", item.key));
		}
		Check(Shipped(text, "ShaderPackLightingCompat") == (Settings::shaderPackLightingCompat ? "1" : "0"),
			"ShaderPackLightingCompat: shipped as the plugin's own default");
	}

	void Pack()
	{
		const std::string w = "snowBuried = saturate(input.WorldPosition.w - 1.0);\n", z = "if (input.LandBlendWeights2.z > 0.0) {}\n";
		const std::string motion = "GetSSMotionVector(float4(input.WorldPosition.xyz, 1.0), input.PreviousWorldPosition);\n";
		const std::string wholeMotion = "GetSSMotionVector(input.WorldPosition, input.PreviousWorldPosition);\n";
		for (const auto& [source, reads, what] : std::initializer_list<std::tuple<std::string, bool, const char*>>{
				 { w + z + motion, true, "one that reads both of the land's snow values gets them" },
				 { motion, false, "one that reads neither does not" },
				 { w + motion, false, "nor one that reads only the depth" },
				 { z + motion, false, "nor one that reads only the pressing" },
				 { "// " + w + "/* " + z + "*/" + motion, false, "nor one that only mentions them" },
				 { "vsout.WorldPosition.w = 1;\n" + z + motion, false, "nor one that only writes the depth" },
				 { "input.WorldPosition.wzyx;\n" + z + motion, false, "nor one that reads another part" },
				 { w + z + wholeMotion, false, "nor one whose motion vectors take the depth for movement" },
				 { w + z + "GetSSMotionVector( input.WorldPosition , input.PreviousWorldPosition);\n", false, "nor with spaces in that call" },
				 { w + z + "GetSSMotionVector(/*world*/ input.WorldPosition, input.PreviousWorldPosition);\n", false, "nor with a comment in it" },
				 { w + z + "GetSSMotionVector(\r\n\t// world\r\n\tinput.WorldPosition,\r\n\tinput.PreviousWorldPosition);\n", false, "nor with line breaks in it" },
				 { w + z + "GetSSMotionVector /**/ (input . WorldPosition, input.PreviousWorldPosition);\n", false, "nor with the name set apart" },
				 { w + z + motion + wholeMotion, false, "nor one where only the first of two calls is safe" },
				 { w + z + "float4 world = input.WorldPosition;\nGetSSMotionVector(world, input.PreviousWorldPosition);\n", false, "nor one that copies the position first" },
				 { w + z + "GetSSMotionVector(world, input.PreviousWorldPosition);\n", false, "nor one whose call cannot be told" },
				 { w + z + "GetSSMotionVector(float4(input.WorldPosition.xyz, input.WorldPosition.w), input.PreviousWorldPosition);\n", false, "nor one that puts the depth back in" },
				 { w + z + "GetSSMotionVector(float4(input.WorldPosition.xyz, 1.0) * scale, input.PreviousWorldPosition);\n", false, "nor one that goes on after its 1" },
				 { w + z + "mul(ViewProj, input.WorldPosition);\n" + motion, false, "nor one that takes the whole position elsewhere" },
				 { w + z + "#define MOVE GetSSMotionVector\n" + motion, false, "nor one that gives the call another name" },
				 { w + z, false, "nor one without motion vectors to judge by" },
				 { "saturate( input.WorldPosition /*depth*/ .w - 1.0 );\nif (input.LandBlendWeights2 . z > 0.0) {}\nGetSSMotionVector(\r\n\tfloat4( input.WorldPosition.xyz, // whole\r\n\t1.0f ),\r\n\tinput.PreviousWorldPosition);\n",
					 true, "one that reads both and is safe gets them however it is laid out" },
				 { "", false, "nor one that cannot be read" } }) {
			Check(ShaderPack::ReadsSnowValues(source) == reads, std::format("shader pack: {}", what));
		}
		Check(!Settings::shaderPackDetected && !Settings::ShaderPackLightingActive(), "shader pack: until one is found the values stay off");
		Settings::shaderPackDetected = true;
		Check(Settings::ShaderPackLightingActive(), "shader pack: once found they are on");
		Settings::shaderPackLightingCompat = false;
		Check(!Settings::ShaderPackLightingActive(), "shader pack: ShaderPackLightingCompat = 0 keeps them off");
		Settings::shaderPackLightingCompat = true;
		Settings::shaderPackDetected = false;
	}

	Reflection::Signature Land()
	{
		const auto element = [](const char* a_semantic, uint32_t a_index, uint32_t a_register, const char* a_type, uint8_t a_mask) {
			Reflection::SignatureElement e{};
			e.semanticName = a_semantic;
			e.semanticIndex = a_index;
			e.registerIndex = a_register;
			e.hlslType = a_type;
			e.mask = a_mask;
			e.componentType = 3;
			return e;
		};
		Reflection::Signature s{};
		s.valid = true;
		s.elements = {
			element("SV_POSITION", 0, 0, "float4", 0x0F),
			element("TEXCOORD", 0, 1, "float4", 0x0F),
			element("POSITION", 1, 2, "float4", 0x0F),
			element("POSITION", 2, 3, "float4", 0x0F),
		};
		return s;
	}

	bool Settle()
	{
		const auto pending = [] {
			return std::ranges::any_of(Tessellation::g_cache, [](const auto& a_entry) { return a_entry.second.pending != nullptr; });
		};
		for (int i = 0; i < 2000 && pending(); ++i) {
			std::this_thread::sleep_for(std::chrono::milliseconds(10));
			Tessellation::PrepareFrame();
		}
		return !pending();
	}

	ULONG References(IUnknown* a_object)
	{
		a_object->AddRef();
		return a_object->Release();
	}

	void Shaders()
	{
		using Microsoft::WRL::ComPtr;
		ComPtr<ID3D11Device>        device;
		ComPtr<ID3D11DeviceContext> context;
		Check(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &device, nullptr, &context)),
			"a software device");
		if (!device) {
			return;
		}
		globals::d3d::device = device.Get();
		globals::d3d::context = context.Get();

		const auto land = Land();
		const auto draw = [&] { return Tessellation::GetOrCreate(1, land, Tessellation::Mode::kLandscape); };

		Check(!draw(), "a new shader pair is not drawn before it is ready");
		Check(Settle() && draw(), "then it is");
		if (!draw()) {
			return;
		}

		ComPtr<ID3D11HullShader>   hull = draw()->hs;
		ComPtr<ID3D11DomainShader> domain = draw()->ds;
		Settings::tessellationTargetSpacing = 4.0f;
		Check(draw()->hs == hull.Get() && !draw()->pending, "a setting alone changes nothing");

		Tessellation::Rebuild();
		const auto* rebuilding = draw();
		Check(rebuilding && rebuilding->hs == hull.Get() && rebuilding->ds == domain.Get(), "the old pair draws while the new one is made");
		Check(rebuilding && rebuilding->pending && rebuilding->pending->hullSource.find("kTargetSpacing = 4.0") != std::string::npos,
			"the new one has the new setting");

		Settings::tessellationTargetSpacing = 6.0f;
		Tessellation::Rebuild();
		rebuilding = draw();
		Check(rebuilding && rebuilding->hs == hull.Get() && rebuilding->pending &&
				  rebuilding->pending->hullSource.find("kTargetSpacing = 6.0") != std::string::npos,
			"a second change replaces the first");

		Check(Settle() && draw() && draw()->hs != hull.Get() && draw()->ds != domain.Get(), "then the new pair draws");
		Check(References(hull.Get()) == 1 && References(domain.Get()) == 1, "and the old one is let go");

		hull = draw()->hs;
		Tessellation::Rebuild();
		draw();
		for (auto& [key, pair] : Tessellation::g_cache) {
			while (pair.pending && !pair.pending->ready.load(std::memory_order_acquire)) {
				std::this_thread::sleep_for(std::chrono::milliseconds(1));
			}
			if (pair.pending) {
				pair.pending->error = "made to fail by this test";
			}
		}
		Tessellation::PrepareFrame();
		Check(!draw() && References(hull.Get()) == 1, "a failed one is not drawn, and the old one is let go");

		Tessellation::Rebuild();
		draw();
		Check(Settle() && draw(), "the next change tries again");
		hull = draw() ? draw()->hs : nullptr;
		Tessellation::Reset();
		Check(hull && References(hull.Get()) == 1 && Tessellation::g_cache.empty(), "a reset lets everything go");
	}
}

int main(int a_argc, char** a_argv)
{
	Ini();
	Defaults(a_argc > 1 ? a_argv[1] : SHIPPED_INI);
	Pack();
	Shaders();
	std::printf("%s\n", g_failures ? "SETTINGS PAGE: FAILED" : "SETTINGS PAGE: ALL PASS");
	return g_failures ? 1 : 0;
}
