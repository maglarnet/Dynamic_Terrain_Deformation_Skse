// SPDX-License-Identifier: GPL-3.0-only
// Copyright (c) 2026 NearMidnightNow (NMN).

#pragma once

#include "Settings.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdio>
#include <string>
#include <string_view>

namespace SettingsPage
{
	enum Then : unsigned
	{
		kNothing = 0,
		kShaders = 1,
		kSnowCells = 2,
	};

	enum class Group
	{
		kSnow,
		kKicked,
		kPerformance,
		kReport,
	};

	struct Item
	{
		const char* key;
		const char* label;
		const char* note;
		Group       group;
		float       standard;
		float       least, most;
		const char* format;
		unsigned    then;
		float (*read)();
		const char* also{ nullptr };
	};

	inline constexpr std::array kItems{
		Item{ "EnableTessellation", "Deform the ground",
			"Raised snow, footprints and trails. Off leaves the ground as the game has it.",
			Group::kSnow, 1, 0, 1, nullptr, kNothing, [] { return Settings::enableTessellation ? 1.0f : 0.0f; } },
		Item{ "SnowRaiseHeight", "Snow height",
			"How high snow stands over the ground: 35 is about knee deep, 0 is no raised snow. It shows when you let go.",
			Group::kSnow, 35, 0, 100, "%.0f", kShaders | kSnowCells, [] { return Settings::snowRaiseHeight; } },
		Item{ "SnowTrenchDepth", "Track depth",
			"How deep legs sink into raised snow: 1 is down to the ground. Only new tracks change.",
			Group::kSnow, 0.35f, 0, 1, "%.2f", kNothing, [] { return Settings::snowTrenchDepth; } },
		Item{ "BlendStrength", "Ground in tracks",
			"How much of the ground shows through in tracks: 0 keeps tracks in snow white. No effect with "
			"Community Shaders 2.1.5 or newer.",
			Group::kSnow, 0.45f, 0, 1, "%.2f", kNothing, [] { return Settings::blendStrength; } },
		Item{ "ExcludeRoadSnow", "Clear roads",
			"Keeps raised snow off the roads.",
			Group::kSnow, 1, 0, 1, nullptr, kSnowCells, [] { return Settings::excludeRoadSnow ? 1.0f : 0.0f; } },

		Item{ "SnowSparkle", "Flying flakes",
			"Small flakes thrown up by running feet.",
			Group::kKicked, 1, 0, 1, nullptr, kNothing, [] { return Settings::snowSparkle ? 1.0f : 0.0f; } },

		Item{ "TessellationTargetSpacing", "Triangle size",
			"How fine the ground's shape is in tracks. Higher is coarser and faster: 4 costs about half as much as 2. "
			"It shows when you let go.",
			Group::kPerformance, 2, 1, 8, "%.1f", kShaders, [] { return Settings::tessellationTargetSpacing; } },
		Item{ "EnableExtendedActorRange", "Tracks far away",
			"People, animals and bodies also leave tracks farther from you, up to 2304 units instead of 576. Costs "
			"more where there are many of them.",
			Group::kPerformance, 0, 0, 1, nullptr, kNothing, [] { return Settings::enableExtendedActorRange ? 1.0f : 0.0f; } },

		Item{ "EnableLogging", "Write a log",
			"Writes what the mod is doing to a file, for problem reports. Leave it off otherwise. The file starts over "
			"each time the game starts.",
			Group::kReport, 0, 0, 1, nullptr, kNothing, [] { return Settings::enableLogging ? 1.0f : 0.0f; }, "EnableProfiler" },
	};

	inline std::string Text(const Item& a_item, float a_value)
	{
		if (!a_item.format) {
			return a_value != 0.0f ? "1" : "0";
		}
		char      text[32]{};
		const int size = std::snprintf(text, sizeof(text), a_item.format, static_cast<double>(a_value));
		return std::string(text, static_cast<std::size_t>(std::clamp(size, 0, static_cast<int>(sizeof(text)) - 1)));
	}

	inline std::string WithValue(std::string_view a_text, std::string_view a_key, std::string_view a_value)
	{
		constexpr auto             npos = std::string_view::npos;
		constexpr std::string_view kBlank = " \t\r\n";

		std::size_t at = 0, valueAt = npos, valueSize = 0;
		while (at < a_text.size()) {
			const auto stop = std::min(a_text.find('\n', at), a_text.size());
			const auto line = a_text.substr(at, stop - at);
			const auto first = line.find_first_not_of(kBlank);
			const auto equals = line.find('=');
			if (first != npos && equals != npos && equals > first && std::string_view(";#[").find(line[first]) == npos &&
				line.substr(first, line.find_last_not_of(kBlank, equals - 1) + 1 - first) == a_key) {
				const auto body = line.substr(0, line.find_first_of(";#", equals));
				const auto from = body.find_first_not_of(kBlank, equals + 1);
				if (from == npos) {
					valueAt = at + equals + 1;
					valueSize = 0;
				} else {
					valueAt = at + from;
					valueSize = std::min(body.find_first_of(kBlank, from), body.size()) - from;
				}
			}
			at = stop + 1;
		}

		std::string out(a_text);
		if (valueAt != npos) {
			out.replace(valueAt, valueSize, a_value);
			return out;
		}

		const std::string eol = a_text.find("\r\n") != npos ? "\r\n" : "\n";
		if (!out.empty() && out.back() != '\n') {
			out += eol;
		}
		out.append(a_key).append(" = ").append(a_value).append(eol);
		return out;
	}
}
