// SPDX-License-Identifier: GPL-3.0-only
// Copyright (c) 2026 NearMidnightNow (NMN).
#pragma once

#include <algorithm>
#include <array>
#include <cctype>
#include <initializer_list>
#include <string_view>
#include <vector>

// From Community Shaders 2.1.5 the pack's Lighting.hlsl (Open Shaders and Bottled Shaders ship it too) reads two
// values from the land's vertices: how deep the land lies under snow, in WorldPosition.w above 1, and how hard it
// is pressed, in LandBlendWeights2.z, above 0 on snow and below 0 elsewhere.
namespace ShaderPack
{
	// Names, numbers and single signs; spaces, line breaks and comments are gone.
	inline std::vector<std::string_view> Tokens(std::string_view a_source)
	{
		const auto word = [](char a_char) { return std::isalnum(static_cast<unsigned char>(a_char)) || a_char == '_'; };
		std::vector<std::string_view> out;
		for (size_t i = 0; i < a_source.size();) {
			const auto two = a_source.substr(i, 2);
			if (std::isspace(static_cast<unsigned char>(a_source[i]))) {
				++i;
			} else if (two == "//") {
				i = std::min(a_source.find('\n', i), a_source.size());
			} else if (two == "/*") {
				const auto end = a_source.find("*/", i + 2);
				i = end == std::string_view::npos ? a_source.size() : end + 2;
			} else {
				const bool number = std::isdigit(static_cast<unsigned char>(a_source[i]));
				size_t     end = i + 1;
				while (word(a_source[i]) && end < a_source.size() && (word(a_source[end]) || (number && a_source[end] == '.'))) { ++end; }
				out.push_back(a_source.substr(i, end - i));
				i = end;
			}
		}
		return out;
	}

	// The call whose name stands just before a_open moves a point whose w is written out as 1: name(float4(..., 1.0), ...).
	inline bool MovesWholePoint(const std::vector<std::string_view>& a_tokens, size_t a_open)
	{
		constexpr std::array<std::string_view, 3> start{ "(", "float4", "(" };
		constexpr std::array<std::string_view, 5> one{ "1", "1.0", "1.0f", "1.f", "1." };
		if (a_open + start.size() > a_tokens.size() || !std::equal(start.begin(), start.end(), a_tokens.begin() + a_open)) {
			return false;
		}
		size_t comma = 0;
		int    depth = 1;
		for (size_t i = a_open + start.size(); i < a_tokens.size(); ++i) {
			const auto token = a_tokens[i];
			if (token == "," && depth == 1) {
				comma = i;
			} else if (token == "(") {
				++depth;
			} else if (token == ")" && --depth == 0) {
				return comma && i == comma + 2 && std::ranges::contains(one, a_tokens[comma + 1]) &&
				       i + 1 < a_tokens.size() && a_tokens[i + 1] == ",";
			}
		}
		return false;
	}

	// A w other than 1 is movement to whatever takes the whole WorldPosition, as older packs' motion vectors do. So
	// both values must be read, no other part of the shader may take w, and every motion vector must be seen to
	// write its own 1. Whatever cannot be told counts as no.
	inline bool ReadsSnowValues(std::string_view a_lightingSource)
	{
		const auto tokens = Tokens(a_lightingSource);
		const auto at = [&](size_t a_index) { return a_index < tokens.size() ? tokens[a_index] : std::string_view{}; };
		bool       depth = false, pressed = false, motion = false;
		for (size_t i = 0; i < tokens.size(); ++i) {
			if (tokens[i] == "GetSSMotionVector") {
				if (!MovesWholePoint(tokens, i + 1)) {
					return false;
				}
				motion = true;
			}
			if (tokens[i] != "input" || at(i + 1) != ".") {
				continue;
			}
			const auto part = at(i + 3) == "." ? at(i + 4) : std::string_view{};
			if (at(i + 2) == "LandBlendWeights2") {
				pressed |= part == "z";
			} else if (at(i + 2) == "WorldPosition") {
				if (part != "w" && (part.empty() || part.find_first_not_of("xyz") != std::string_view::npos)) {
					return false;
				}
				depth |= part == "w";
			}
		}
		return depth && pressed && motion;
	}

	// Sets Settings::shaderPackDetected. Every plugin must be loaded.
	void Detect();
}
