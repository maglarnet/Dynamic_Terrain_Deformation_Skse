// SPDX-License-Identifier: GPL-3.0-only
// Copyright (c) 2026 NearMidnightNow (NMN).

#pragma once

#include <string>

namespace LogFile
{
	void Open();

	void Write(bool a_on);

	void System();

	const std::string& Place();
}
