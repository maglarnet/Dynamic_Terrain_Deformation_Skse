// SPDX-License-Identifier: GPL-3.0-only
// Copyright (c) 2026 NearMidnightNow (NMN).

#include "PCH.h"

#include "LogFile.h"
#include "Settings.h"
#include "SettingsMenu.h"
#include "SettingsPage.h"

#include <array>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace SettingsMenu
{
	namespace
	{
		using SettingsPage::Group;
		using SettingsPage::Item;
		using SettingsPage::kItems;

		struct Colour
		{
			float r, g, b, a;
		};

		struct Framework
		{
			void (*addSectionItem)(const char* a_path, void(__stdcall* a_render)()){};
			bool (*checkbox)(const char* a_label, bool* a_value){};
			bool (*sliderFloat)(const char* a_label, float* a_value, float a_least, float a_most, const char* a_format, int a_flags){};
			bool (*deactivatedAfterEdit)(){};
			void (*text)(const char* a_text, const char* a_end){};
			void (*textDisabled)(const char* a_format, ...){};
			void (*textColored)(Colour a_colour, const char* a_format, ...){};
			void (*setItemTooltip)(const char* a_format, ...){};
			bool (*collapsingHeader)(const char* a_label, int a_flags){};
			void (*sameLine)(float a_offset, float a_spacing){};
			void (*alignTextToFramePadding)(){};
			void (*setNextItemWidth)(float a_width){};
			bool (*smallButton)(const char* a_label){};
			void (*beginDisabled)(bool a_disabled){};
			void (*endDisabled)(){};
			void (*pushID)(const char* a_id){};
			void (*popID)(){};
			float (*fontSize)(){};
			void (*spacing)(){};
			void (*pushTextWrapPos)(float a_x){};
			void (*popTextWrapPos)(){};
		} ui;

		constexpr int    kDefaultOpen = 1 << 5;
		constexpr Colour kTitle{ 0.66f, 0.84f, 1.0f, 1.0f };
		constexpr Colour kProblem{ 1.0f, 0.55f, 0.35f, 1.0f };
		constexpr size_t kNone = kItems.size();

		struct Change
		{
			size_t item;
			float  value;
			bool   save;
		};

		bool        g_registered{ false };
		std::string g_version;

		std::mutex                        g_lock;
		std::array<float, kItems.size()>  g_shown{};
		std::vector<Change>               g_changes;
		size_t                            g_held{ kNone };
		bool                              g_raising{ true };
		std::string                       g_problem;

		void Wrapped(const char* a_text)
		{
			ui.pushTextWrapPos(0.0f);
			ui.textDisabled("%s", a_text);
			ui.popTextWrapPos();
		}

		void Row(size_t a_index, float a_em)
		{
			const auto& item = kItems[a_index];
			auto&       value = g_shown[a_index];

			ui.pushID(item.key);
			ui.alignTextToFramePadding();
			ui.text(item.label, nullptr);
			ui.setItemTooltip("%s", item.note);
			ui.sameLine(9.5f * a_em, -1.0f);

			if (!item.format) {
				bool on = value != 0.0f;
				if (ui.checkbox("##value", &on)) {
					value = on ? 1.0f : 0.0f;
					g_changes.push_back({ a_index, value, true });
				}
				ui.setItemTooltip("%s", item.note);
			} else {
				ui.setNextItemWidth(12.0f * a_em);
				if (ui.sliderFloat("##value", &value, item.least, item.most, item.format, 0)) {
					g_held = a_index;
					g_changes.push_back({ a_index, value, false });
				}
				if (ui.deactivatedAfterEdit()) {
					g_held = kNone;
					g_changes.push_back({ a_index, value, true });
				}
				ui.setItemTooltip("%s", item.note);

				const auto standard = SettingsPage::Text(item, item.standard);
				ui.sameLine(0.0f, -1.0f);
				ui.beginDisabled(SettingsPage::Text(item, value) == standard);
				if (ui.smallButton("Reset")) {
					value = item.standard;
					g_changes.push_back({ a_index, value, true });
				}
				ui.endDisabled();
			}
			ui.popID();
		}

		bool Section(const char* a_title, Group a_group, float a_em)
		{
			ui.spacing();
			if (!ui.collapsingHeader(a_title, kDefaultOpen)) {
				return false;
			}
			const bool deforming = g_shown[0] != 0.0f;
			for (size_t i = 0; i < kItems.size(); ++i) {
				if (kItems[i].group != a_group) {
					continue;
				}
				const bool idle = i != 0 && a_group != Group::kReport && (!deforming || (!g_raising && kItems[i].key == "SnowRaiseHeight"sv));
				ui.beginDisabled(idle);
				Row(i, a_em);
				ui.endDisabled();
			}
			return true;
		}

		void __stdcall Render()
		{
			const std::scoped_lock lock(g_lock);

			float em = ui.fontSize();
			if (!(em > 4.0f && em < 200.0f)) {
				em = 16.0f;
			}

			ui.textColored(kTitle, "%s", "Dynamic Terrain Deformation");
			ui.sameLine(0.0f, -1.0f);
			ui.textDisabled("%s", g_version.c_str());
			Wrapped("Point at a setting to read what it does. Changes are saved to NMN_DeformableTerrain.ini, which has "
					"all the other settings.");
			if (!g_problem.empty()) {
				ui.textColored(kProblem, "Not saved: %s", g_problem.c_str());
			}

			Section("Snow and tracks", Group::kSnow, em);
			Section("Kicked-up snow", Group::kKicked, em);
			Section("Performance", Group::kPerformance, em);
			if (Section("Reporting a problem", Group::kReport, em)) {
				Wrapped("When you report a problem, include the log: switch this on, play until the problem happens again, "
						"then send the file below. After a crash, send the crash log too.");
				Wrapped(LogFile::Place().c_str());
			}
		}

		void Show()
		{
			if (!g_changes.empty()) {
				return;
			}
			for (size_t i = 0; i < kItems.size(); ++i) {
				if (i != g_held) {
					g_shown[i] = kItems[i].read();
				}
			}
			g_raising = Settings::enableSnowRaise;
		}
	}

	bool Register(std::string a_version, std::string& a_why)
	{
		const auto module = GetModuleHandleW(L"SKSEMenuFramework");
		if (!module) {
			a_why = "SKSE Menu Framework is not installed";
			return false;
		}

		const char* missing = nullptr;
		const auto  take = [&](auto& a_function, const char* a_name) {
			a_function = reinterpret_cast<std::remove_reference_t<decltype(a_function)>>(
				reinterpret_cast<void*>(GetProcAddress(module, a_name)));
			if (!a_function && !missing) {
				missing = a_name;
			}
		};
		take(ui.addSectionItem, "AddSectionItem");
		take(ui.checkbox, "igCheckbox");
		take(ui.sliderFloat, "igSliderFloat");
		take(ui.deactivatedAfterEdit, "igIsItemDeactivatedAfterEdit");
		take(ui.text, "igTextUnformatted");
		take(ui.textDisabled, "igTextDisabled");
		take(ui.textColored, "igTextColored");
		take(ui.setItemTooltip, "igSetItemTooltip");
		take(ui.collapsingHeader, "igCollapsingHeader_TreeNodeFlags");
		take(ui.sameLine, "igSameLine");
		take(ui.alignTextToFramePadding, "igAlignTextToFramePadding");
		take(ui.setNextItemWidth, "igSetNextItemWidth");
		take(ui.smallButton, "igSmallButton");
		take(ui.beginDisabled, "igBeginDisabled");
		take(ui.endDisabled, "igEndDisabled");
		take(ui.pushID, "igPushID_Str");
		take(ui.popID, "igPopID");
		take(ui.fontSize, "igGetFontSize");
		take(ui.spacing, "igSpacing");
		take(ui.pushTextWrapPos, "igPushTextWrapPos");
		take(ui.popTextWrapPos, "igPopTextWrapPos");
		if (missing) {
			a_why = std::string("this version of SKSE Menu Framework has no ") + missing;
			return false;
		}

		g_version = "v" + std::move(a_version);
		{
			const std::scoped_lock lock(g_lock);
			Show();
		}
		ui.addSectionItem("Dynamic Terrain Deformation/Settings", Render);
		g_registered = true;
		return true;
	}

	unsigned Update()
	{
		if (!g_registered) {
			return SettingsPage::kNothing;
		}

		std::vector<Change> changes;
		{
			const std::scoped_lock lock(g_lock);
			changes.swap(g_changes);
		}

		unsigned    then = SettingsPage::kNothing;
		bool        saved = false;
		std::string problem;
		for (const auto& change : changes) {
			const auto& item = kItems[change.item];
			if (!change.save && item.then != SettingsPage::kNothing) {
				continue;
			}

			const float before = item.read();
			const auto  wanted = SettingsPage::Text(item, change.value);
			const bool  logging = Settings::enableLogging;
			Settings::Change(item.key, wanted);
			if (item.also) {
				Settings::Change(item.also, wanted);
			}
			if (Settings::enableLogging != logging) {
				Settings::ApplyLogLevel();
				std::string all;
				for (const auto& each : kItems) {
					all += std::format(" {}={}", each.key, SettingsPage::Text(each, each.read()));
				}
				logger::info("Settings page, now:{}", all);
			}
			if (item.read() != before) {
				then |= item.then;
			}
			if (change.save) {
				const auto text = SettingsPage::Text(item, item.read());
				auto       why = Settings::Save(item.key, text);
				if (why.empty() && item.also) {
					why = Settings::Save(item.also, text);
				}
				saved = true;
				if (why.empty()) {
					logger::info("Settings page: {} = {}", item.key, text);
				} else {
					logger::error("Settings page: {} = {} is in force but was not saved: {}", item.key, text, why);
					problem = why;
				}
			}
		}

		const std::scoped_lock lock(g_lock);
		if (saved) {
			g_problem = std::move(problem);
		}
		Show();
		return then;
	}
}
