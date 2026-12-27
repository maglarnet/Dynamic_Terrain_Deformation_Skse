// SPDX-License-Identifier: GPL-3.0-only
// Copyright (c) 2026 NearMidnightNow (NMN).


#include "LogSink.h"

#include <spdlog/async.h>

#include <chrono>
#include <format>
#include <fstream>
#include <iterator>
#include <thread>

namespace
{
	int g_failures = 0;

	void Check(bool a_ok, const std::string& a_what)
	{
		std::printf("%s %s\n", a_ok ? "PASS" : "FAIL", a_what.c_str());
		g_failures += a_ok ? 0 : 1;
	}

	std::string Read(const std::filesystem::path& a_path)
	{
		std::ifstream file(a_path, std::ios::binary);
		return { std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>() };
	}

	std::size_t Count(const std::string& a_text, std::string_view a_what)
	{
		std::size_t count = 0;
		for (auto at = a_text.find(a_what); at != std::string::npos; at = a_text.find(a_what, at + a_what.size())) {
			++count;
		}
		return count;
	}

	constexpr const char* kOff = "OFF: how to switch it on\r\n";
	constexpr const char* kWas = "Logging was off until here";

	struct Log
	{
		explicit Log(const std::filesystem::path& a_path) :
			path(a_path), sink(std::make_shared<LogSink>(a_path, kOff)), logger("test", sink)
		{
			logger.set_level(spdlog::level::info);
			logger.flush_on(spdlog::level::info);
			logger.set_pattern("%v");
		}

		void        Write(bool a_on) { sink->Write(a_on, logger); }
		std::string Text() const { return Read(path); }

		std::filesystem::path    path;
		std::shared_ptr<LogSink> sink;
		spdlog::logger           logger;
	};

	void Switching(const std::filesystem::path& a_folder)
	{
		Log log(a_folder / L"\u0416\u4E2D log.txt");
		log.logger.info("loading");
		Check(log.Text() == "loading\r\n", "lines before the settings are read are written");

		log.Write(false);
		log.logger.info("installed");
		log.logger.warn("odd");
		Check(log.Text() == std::string("loading\r\n") + kOff, "off: only how to switch it on is added");

		log.Write(true);
		log.logger.info("now");
		const auto text = log.Text();
		Check(text.starts_with(std::string("loading\r\n") + kOff + "installed\r\nodd\r\n---") && text.ends_with("---\r\nnow\r\n"),
			"on: the kept lines come first, in order, then the mark, then the new line");

		log.Write(true);
		log.logger.info("more");
		Check(log.Text() == text + "more\r\n" && Count(log.Text(), kWas) == 1, "on again changes nothing");

		log.Write(false);
		log.logger.info("unseen");
		Check(log.Text() == text + "more\r\n" + kOff, "off again says so again");
		log.Write(true);
		log.logger.info("back");
		Check(log.Text().ends_with("back\r\n") && Count(log.Text(), "unseen\r\n") == 1 && Count(log.Text(), "installed\r\n") == 1,
			"and nothing comes twice");
	}

	void On(const std::filesystem::path& a_folder)
	{
		Log log(a_folder / "on.txt");
		log.logger.info("loading");
		log.Write(true);
		log.logger.info("settings");
		Check(log.Text() == "loading\r\nsettings\r\n", "on from the start: the plain log");
	}

	void Room(const std::filesystem::path& a_folder)
	{
		Log log(a_folder / "room.txt");
		log.Write(false);
		bool roomy = true;
		for (std::size_t i = 0; i < LogSink::kLines; ++i) {
			roomy = roomy && log.logger.level() == spdlog::level::info;
			log.logger.info("line {}.", i);
		}
		Check(roomy, "off, lines are kept while there is room");
		Check(log.logger.level() == spdlog::level::warn, "with the room for lines gone, only warnings are made into text");
		log.logger.info("too late.");
		for (std::size_t i = 0; i < LogSink::kWarnings + 5; ++i) {
			log.logger.warn("warning {}.", i);
		}
		Check(log.logger.level() == spdlog::level::off, "with that for warnings gone too, nothing is");

		log.Write(true);
		Check(log.logger.level() == spdlog::level::info, "switched on, everything is again");
		log.logger.info("now.");
		const auto text = log.Text();
		Check(Count(text, "line ") == LogSink::kLines && text.find("line 0.") != std::string::npos, "the first lines are the ones kept");
		Check(Count(text, "warning ") == LogSink::kWarnings && text.find("too late.") == std::string::npos, "and as many warnings as there is room for");
	}

	void Threads(const std::filesystem::path& a_folder)
	{
		const auto path = a_folder / "threads.txt";
		spdlog::init_thread_pool(8192, 1);
		auto sink = std::make_shared<LogSink>(path, kOff);
		auto log = std::make_shared<spdlog::async_logger>("async", sink, spdlog::thread_pool(), spdlog::async_overflow_policy::block);
		log->set_level(spdlog::level::info);
		log->flush_on(spdlog::level::info);

		std::vector<std::thread> threads;
		for (int t = 0; t < 3; ++t) {
			threads.emplace_back([&log, t] {
				for (int i = 0; i < 4000; ++i) {
					log->info("thread {} line {}", t, i);
				}
			});
		}
		for (int i = 0; i < 300; ++i) {
			sink->Write(i % 2 != 0, *log);
			std::this_thread::yield();
		}
		for (auto& thread : threads) {
			thread.join();
		}
		sink->Write(true, *log);
		Check(log->level() == spdlog::level::info, "however it was switched, on means on");
		log->info("the last line");
		log.reset();
		spdlog::shutdown();
		Check(Read(path).find("the last line") != std::string::npos, "and the next line is written");
	}
}

int main()
{
	const auto folder = std::filesystem::temp_directory_path() / std::format("nmn_logsink_{}", std::chrono::steady_clock::now().time_since_epoch().count());
	std::filesystem::create_directories(folder);
	Switching(folder);
	On(folder);
	Room(folder);
	Threads(folder);
	std::error_code ignored;
	std::filesystem::remove_all(folder, ignored);
	std::printf("%s\n", g_failures ? "LOG SINK: FAILED" : "LOG SINK: ALL PASS");
	return g_failures ? 1 : 0;
}
