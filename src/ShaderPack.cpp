// SPDX-License-Identifier: GPL-3.0-only
// Copyright (c) 2026 NearMidnightNow (NMN).

#include "PCH.h"

#include "Settings.h"
#include "ShaderPack.h"

#include <filesystem>
#include <fstream>
#include <iterator>

namespace ShaderPack
{
	namespace
	{
		constexpr REL::Version kFirst{ 2, 1, 5, 0 };

		// From the game's own folder: a launcher may start the game in another one.
		std::filesystem::path Lighting()
		{
			std::wstring game(UNICODE_STRING_MAX_CHARS, L'\0');
			game.resize(GetModuleFileNameW(nullptr, game.data(), static_cast<DWORD>(game.size())));
			return std::filesystem::path(game).parent_path() / L"Data" / L"Shaders" / L"Lighting.hlsl";
		}
	}

	void Detect()
	{
		Settings::shaderPackDetected = false;

		const auto module = GetModuleHandleW(L"CommunityShaders.dll");
		if (!module) {
			logger::info("Shader pack: no Community Shaders, the land's snow values stay off");
			return;
		}
		const auto* data = reinterpret_cast<const SKSE::PluginVersionData*>(GetProcAddress(module, "SKSEPlugin_Version"));
		if (!data) {
			logger::info("Shader pack: Community Shaders does not tell its version, the land's snow values stay off");
			return;
		}
		const auto version = data->GetPluginVersion();
		if (version < kFirst) {
			logger::info("Shader pack: Community Shaders {} is older than {}, the land's snow values stay off",
				version.string("."sv), kFirst.string("."sv));
			return;
		}

		const auto        path = Lighting();
		std::ifstream     file(path, std::ios::binary);
		const std::string source((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
		Settings::shaderPackDetected = ReadsSnowValues(source);
		logger::info("Shader pack: Community Shaders {}, {} {}", version.string("."sv),
			SKSE::stl::utf16_to_utf8(path.wstring()).value_or("Lighting.hlsl"),
			source.empty()                 ? "could not be read, the land's snow values stay off" :
			Settings::shaderPackDetected ? "reads the land's snow values" :
											 "does not read the land's snow values in a way known to be safe, they stay off");
	}
}
