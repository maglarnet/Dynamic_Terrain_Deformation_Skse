// SPDX-License-Identifier: GPL-3.0-only
// Copyright (c) 2026 NearMidnightNow (NMN).

#pragma once

#include <spdlog/sinks/base_sink.h>
#include <spdlog/spdlog.h>

#include <cstddef>
#include <cstdio>
#include <filesystem>
#include <mutex>
#include <share.h>
#include <string>
#include <string_view>
#include <utility>

class LogSink final : public spdlog::sinks::base_sink<std::mutex>
{
public:
	static constexpr std::size_t kLines = 400;
	static constexpr std::size_t kWarnings = 200;

	LogSink(const std::filesystem::path& a_file, std::string a_off) :
		file_(_wfsopen(a_file.c_str(), L"wb", _SH_DENYNO)),
		offNote_(std::move(a_off))
	{}

	~LogSink() override
	{
		if (file_) {
			std::fclose(file_);
		}
	}

	void Write(bool a_on, spdlog::logger& a_log)
	{
		const std::lock_guard lock(state_);
		if (a_on == on_) {
			return;
		}
		on_ = a_on;
		lines_ = kLines;
		warnings_ = kWarnings;
		log_ = &a_log;
		a_log.set_level(spdlog::level::info);
	}

protected:
	void sink_it_(const spdlog::details::log_msg& a_message) override
	{
		spdlog::memory_buf_t text;
		formatter_->format(a_message, text);
		const std::string_view line(text.data(), text.size());

		if (Keep(a_message.level)) {
			if (!saidOff_) {
				saidOff_ = true;
				Put(offNote_);
			}
			kept_ += line;
			return;
		}
		if (!Wanted()) {
			return;
		}
		if (saidOff_) {
			saidOff_ = false;
			Put(kept_);
			Put("--- Logging was off until here. Above are the first lines from that time, and its warnings. ---\r\n");
			kept_ = {};
		}
		Put(line);
	}

	void flush_() override
	{
		if (file_) {
			std::fflush(file_);
		}
	}

private:
	bool Wanted()
	{
		const std::lock_guard lock(state_);
		return on_;
	}

	bool Keep(spdlog::level::level_enum a_level)
	{
		const std::lock_guard lock(state_);
		if (on_) {
			return false;
		}
		const bool warning = a_level >= spdlog::level::warn;
		auto&      room = !warning || lines_ ? lines_ : warnings_;
		if (room == 0) {
			return false;
		}
		if (--room == 0) {
			log_->set_level(lines_ ? spdlog::level::info : warnings_ ? spdlog::level::warn : spdlog::level::off);
		}
		return true;
	}

	void Put(std::string_view a_text)
	{
		if (file_) {
			std::fwrite(a_text.data(), 1, a_text.size(), file_);
		}
	}

	std::FILE*  file_;
	std::string offNote_;
	std::string kept_;
	bool        saidOff_{ false };

	std::mutex      state_;
	bool            on_{ true };
	std::size_t     lines_{ 0 }, warnings_{ 0 };
	spdlog::logger* log_{ nullptr };
};
