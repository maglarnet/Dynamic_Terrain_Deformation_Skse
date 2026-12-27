// SPDX-License-Identifier: GPL-3.0-only
// Copyright (c) 2026 NearMidnightNow (NMN).

#include "PCH.h"

#include "Globals.h"
#include "LogFile.h"
#include "LogSink.h"

#include <algorithm>
#include <dxgi.h>
#include <Psapi.h>
#include <spdlog/async.h>
#include <vector>
#include <wrl/client.h>

extern "C" IMAGE_DOS_HEADER __ImageBase;

namespace LogFile
{
	namespace
	{
		std::shared_ptr<LogSink> g_sink;
		std::string              g_place;

		std::string Narrow(std::wstring_view a_text)
		{
			std::string text;
			for (const auto c : a_text) {
				text += c >= 0x20 && c < 0x7F ? static_cast<char>(c) : '?';
			}
			return text;
		}

		std::string FileName(HMODULE a_module)
		{
			wchar_t name[MAX_PATH]{};
			K32GetModuleBaseNameW(GetCurrentProcess(), a_module, name, MAX_PATH);
			return Narrow(name);
		}

		void Graphics()
		{
			Microsoft::WRL::ComPtr<IDXGIDevice>  device;
			Microsoft::WRL::ComPtr<IDXGIAdapter> adapter;
			DXGI_ADAPTER_DESC                    card{};
			if (!globals::d3d::device || FAILED(globals::d3d::device->QueryInterface(IID_PPV_ARGS(&device))) ||
				FAILED(device->GetAdapter(&adapter)) || FAILED(adapter->GetDesc(&card))) {
				logger::info("About: graphics card not known");
				return;
			}
			LARGE_INTEGER driver{};
			adapter->CheckInterfaceSupport(__uuidof(IDXGIDevice), &driver);
			logger::info("About: {}, {} MB, driver {}.{}.{}.{}", Narrow(card.Description), card.DedicatedVideoMemory >> 20,
				HIWORD(driver.HighPart), LOWORD(driver.HighPart), HIWORD(driver.LowPart), LOWORD(driver.LowPart));
		}
	}

	void Open()
	{
		auto path = SKSE::log::log_directory();
		if (!path) {
			return;
		}
		*path /= std::format("{}.log", SKSE::PluginDeclaration::GetSingleton()->GetName());

		const auto whole = path->wstring();
		const auto from = whole.rfind(L"My Games");
		g_place = from == std::wstring::npos ? Narrow(path->filename().wstring()) : "Documents\\" + Narrow(std::wstring_view(whole).substr(from));

		g_sink = std::make_shared<LogSink>(*path,
			"Logging is off. For a report, switch on \"Write a log\" on the settings page in the game (it needs SKSE Menu "
			"Framework),\r\nor set EnableLogging = 1 and EnableProfiler = 1 in NMN_DeformableTerrain.ini. Then make the "
			"problem happen again and send this file.\r\n");

		constexpr std::size_t kQueue = 8192;
		spdlog::init_thread_pool(kQueue, 1);
		auto log = std::make_shared<spdlog::async_logger>("global", g_sink, spdlog::thread_pool(),
			spdlog::async_overflow_policy::overrun_oldest);
		log->set_level(spdlog::level::info);
		log->flush_on(spdlog::level::info);
		spdlog::set_default_logger(std::move(log));
		spdlog::set_pattern("[%T.%e] [%=5t] [%L] %v");
	}

	void Write(bool a_on)
	{
		if (auto* log = spdlog::default_logger_raw(); log && g_sink) {
			g_sink->Write(a_on, *log);
		}
	}

	void System()
	{
		const auto* plugin = SKSE::PluginDeclaration::GetSingleton();
		const auto  self = reinterpret_cast<HMODULE>(&__ImageBase);
		const auto* header = reinterpret_cast<const IMAGE_NT_HEADERS*>(reinterpret_cast<const std::byte*>(&__ImageBase) + __ImageBase.e_lfanew);
		logger::info("About: {} v{} as {}, build {:08X}, Skyrim {}", plugin->GetName(), plugin->GetVersion().string("."sv),
			FileName(self), header->FileHeader.TimeDateStamp, REL::Module::get().version().string("."sv));

		Graphics();

		std::vector<HMODULE> modules(2048);
		DWORD                needed = 0;
		if (!K32EnumProcessModules(GetCurrentProcess(), modules.data(), static_cast<DWORD>(modules.size() * sizeof(HMODULE)), &needed)) {
			logger::info("About: the loaded plugins could not be listed");
			return;
		}
		modules.resize(std::min<std::size_t>(modules.size(), needed / sizeof(HMODULE)));

		std::string renderer;
		std::string plugins;
		std::size_t count = 0;
		for (const auto module : modules) {
			if (!module) {
				continue;
			}
			if (!renderer.size() && GetProcAddress(module, "ENBGetSDKVersion")) {
				const auto version = reinterpret_cast<long (*)()>(GetProcAddress(module, "ENBGetVersion"));
				renderer = std::format("ENBSeries 0.{}", version ? version() : 0);
			}
			if (!GetProcAddress(module, "SKSEPlugin_Load")) {
				continue;
			}
			auto name = FileName(module);
			if (name.size() > 4) {
				name.resize(name.size() - 4);
			}
			if (const auto* data = reinterpret_cast<const SKSE::PluginVersionData*>(GetProcAddress(module, "SKSEPlugin_Version"))) {
				name += " " + data->GetPluginVersion().string("."sv);
			}
			if (module == GetModuleHandleW(L"CommunityShaders.dll")) {
				renderer += (renderer.empty() ? "" : " and ") + name;
			}
			plugins += (count++ ? ", " : "") + name;
		}
		logger::info("About: {}", renderer.empty() ? "neither ENBSeries nor Community Shaders" : renderer);
		logger::info("About: {} SKSE plugins: {}", count, plugins);
	}

	const std::string& Place()
	{
		return g_place;
	}
}
