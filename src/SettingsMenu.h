// SPDX-License-Identifier: GPL-3.0-only
// Copyright (c) 2026 NearMidnightNow (NMN).

#pragma once

#include <string>

namespace SettingsMenu
{
	bool Register(std::string a_version, std::string& a_why);

	unsigned Update();
}
