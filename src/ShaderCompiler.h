// SPDX-License-Identifier: GPL-3.0-only
// Copyright (c) 2026 NearMidnightNow (NMN).

#pragma once

#include <d3dcompiler.h>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <vector>

namespace ShaderCompiler
{
	namespace detail
	{
		// FIPS 180-4 SHA-256, self-contained so the plugin and the offline tests need no extra library.
		class Sha256
		{
			static constexpr std::array<uint32_t, 64> kRound{
				0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
				0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
				0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
				0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
				0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
				0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
				0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
				0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2
			};
			std::array<uint32_t, 8> state{ 0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
				0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19 };
			std::array<uint8_t, 64> block{};
			size_t   used{};
			uint64_t bits{};

			static constexpr uint32_t Rotr(uint32_t x, int n) { return (x >> n) | (x << (32 - n)); }

			void Transform()
			{
				uint32_t w[64];
				for (int i = 0; i < 16; ++i) {
					w[i] = (uint32_t(block[i * 4]) << 24) | (uint32_t(block[i * 4 + 1]) << 16) |
					       (uint32_t(block[i * 4 + 2]) << 8) | uint32_t(block[i * 4 + 3]);
				}
				for (int i = 16; i < 64; ++i) {
					const uint32_t s0 = Rotr(w[i - 15], 7) ^ Rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
					const uint32_t s1 = Rotr(w[i - 2], 17) ^ Rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
					w[i] = w[i - 16] + s0 + w[i - 7] + s1;
				}
				uint32_t a = state[0], b = state[1], c = state[2], d = state[3];
				uint32_t e = state[4], f = state[5], g = state[6], h = state[7];
				for (int i = 0; i < 64; ++i) {
					const uint32_t t1 = h + (Rotr(e, 6) ^ Rotr(e, 11) ^ Rotr(e, 25)) + ((e & f) ^ (~e & g)) +
					                    kRound[i] + w[i];
					const uint32_t t2 = (Rotr(a, 2) ^ Rotr(a, 13) ^ Rotr(a, 22)) + ((a & b) ^ (a & c) ^ (b & c));
					h = g; g = f; f = e; e = d + t1;
					d = c; c = b; b = a; a = t1 + t2;
				}
				state[0] += a; state[1] += b; state[2] += c; state[3] += d;
				state[4] += e; state[5] += f; state[6] += g; state[7] += h;
			}

		public:
			using Digest = std::array<uint8_t, 32>;

			void Update(const void* data, size_t size)
			{
				const auto* bytes = static_cast<const uint8_t*>(data);
				bits += uint64_t(size) * 8;
				for (size_t i = 0; i < size; ++i) {
					block[used++] = bytes[i];
					if (used == block.size()) {
						Transform();
						used = 0;
					}
				}
			}

			template <class T>
			void UpdateValue(const T& value)
			{
				Update(&value, sizeof(value));
			}

			Digest Final()
			{
				const uint64_t length = bits;
				const uint8_t pad = 0x80;
				Update(&pad, 1);
				const uint8_t zero = 0;
				while (used != 56) { Update(&zero, 1); }
				for (int i = 7; i >= 0; --i) {
					block[used++] = uint8_t(length >> (i * 8));
				}
				Transform();
				Digest out{};
				for (int i = 0; i < 8; ++i) {
					out[i * 4] = uint8_t(state[i] >> 24);
					out[i * 4 + 1] = uint8_t(state[i] >> 16);
					out[i * 4 + 2] = uint8_t(state[i] >> 8);
					out[i * 4 + 3] = uint8_t(state[i]);
				}
				return out;
			}
		};

		inline std::string ToHex(const Sha256::Digest& digest)
		{
			static constexpr char kDigits[] = "0123456789abcdef";
			std::string out(digest.size() * 2, '0');
			for (size_t i = 0; i < digest.size(); ++i) {
				out[i * 2] = kDigits[digest[i] >> 4];
				out[i * 2 + 1] = kDigits[digest[i] & 0xF];
			}
			return out;
		}

		inline constexpr char     kMagic[8]{ 'N', 'M', 'N', 'S', 'H', 'D', 'R', '1' };
		inline constexpr uint32_t kVersion = 2;
		// The release that wrote the file. It is part of the key, the header and the folder, so files from
		// other releases (1.3.0 wrote version 1 without it) are never read and never fill this one's cap.
		inline constexpr char     kRelease[16] = "1.4.0";
		inline constexpr uint32_t kFlags = D3DCOMPILE_OPTIMIZATION_LEVEL3;
		inline constexpr uint32_t kMinStageSize = 16;
		inline constexpr uint32_t kMaxStageSize = 4u * 1024 * 1024;
		inline constexpr size_t   kMaxCacheFiles = 512;

		struct CacheHeader
		{
			char     magic[8];
			uint32_t version;
			uint32_t flags;
			char     release[16];
			uint8_t  sourceSha[32];
			uint32_t hullSize;
			uint32_t domainSize;
			uint8_t  payloadSha[32];
		};
		static_assert(sizeof(CacheHeader) == 104, "the on-disk header layout is fixed");

		struct CacheState
		{
			std::mutex            lock;
			std::filesystem::path dir;
			bool                  set{};
		};

		inline CacheState& GetCacheState()
		{
			static CacheState state;
			return state;
		}
	}

	struct Job
	{
		std::string hullSource, domainSource, error;
		ID3DBlob* hull{};
		ID3DBlob* domain{};
		double milliseconds{};
		std::atomic<bool> ready{ false };
		bool useDiskCache{ true };
		bool bypassCacheRead{ false };
		bool fromCache{ false };
		std::string cacheKey;
		std::filesystem::path cacheFile;
		~Job()
		{
			if (hull) { hull->Release(); }
			if (domain) { domain->Release(); }
		}
	};

	// <LOCALAPPDATA>\NMN_DeformableTerrain\ShaderCache\<release>, or under TEMP when LOCALAPPDATA is unset. Kept out of
	// Skyrim's Data folder and MO2's overwrite. Environment lookup only (kernel32), so it is safe on the worker thread.
	inline std::filesystem::path DefaultCacheDirectory()
	{
		for (const wchar_t* name : { L"LOCALAPPDATA", L"TEMP" }) {
			const DWORD needed = GetEnvironmentVariableW(name, nullptr, 0);
			if (needed == 0) { continue; }
			std::wstring value(needed, L'\0');
			const DWORD written = GetEnvironmentVariableW(name, value.data(), needed);
			if (written == 0 || written >= needed) { continue; }
			value.resize(written);
			return std::filesystem::path(value) / L"NMN_DeformableTerrain" / L"ShaderCache" / detail::kRelease;
		}
		return {};
	}

	inline void SetCacheDirectory(const std::filesystem::path& dir)
	{
		auto& state = detail::GetCacheState();
		const std::scoped_lock guard(state.lock);
		state.dir = dir;
		state.set = true;
	}

	inline std::filesystem::path GetCacheDirectory()
	{
		auto& state = detail::GetCacheState();
		const std::scoped_lock guard(state.lock);
		if (!state.set) {
			state.dir = DefaultCacheDirectory();
			state.set = true;
		}
		return state.dir;
	}

	inline detail::Sha256::Digest ComputeCacheKey(const std::string& hullSource, const std::string& domainSource,
		uint32_t flags)
	{
		detail::Sha256 sha;
		sha.Update(detail::kMagic, sizeof(detail::kMagic));
		sha.UpdateValue(detail::kVersion);
		sha.Update(detail::kRelease, sizeof(detail::kRelease));
		sha.UpdateValue(flags);
		sha.UpdateValue(uint64_t(hullSource.size()));
		sha.Update(hullSource.data(), hullSource.size());
		sha.UpdateValue(uint64_t(domainSource.size()));
		sha.Update(domainSource.data(), domainSource.size());
		return sha.Final();
	}

	inline void InvalidateCacheFile(const std::filesystem::path& file)
	{
		if (file.empty()) { return; }
		std::error_code ec;
		std::filesystem::remove(file, ec);
	}

	inline void InvalidateCache(const std::string& cacheKeyHex)
	{
		if (cacheKeyHex.empty()) { return; }
		const auto dir = GetCacheDirectory();
		if (dir.empty()) { return; }
		InvalidateCacheFile(dir / (cacheKeyHex + ".dxbc"));
	}

	namespace detail
	{
		inline detail::Sha256::Digest PayloadSha(const void* hull, size_t hullSize, const void* domain,
			size_t domainSize)
		{
			Sha256 sha;
			sha.Update(hull, hullSize);
			sha.Update(domain, domainSize);
			return sha.Final();
		}

		inline ID3DBlob* MakeBlob(const uint8_t* data, size_t size)
		{
			ID3DBlob* blob{};
			if (FAILED(D3DCreateBlob(size, &blob)) || !blob) { return nullptr; }
			std::memcpy(blob->GetBufferPointer(), data, size);
			return blob;
		}

		// Fills job.hull/job.domain only when every header field, the exact file size and the payload hash check out.
		inline bool TryLoad(Job& job, const std::filesystem::path& file, const Sha256::Digest& key)
		{
			std::error_code ec;
			const auto size = std::filesystem::file_size(file, ec);
			if (ec || size < sizeof(CacheHeader)) { return false; }
			std::ifstream in(file, std::ios::binary);
			if (!in) { return false; }
			CacheHeader header{};
			if (!in.read(reinterpret_cast<char*>(&header), sizeof(header))) { return false; }
			if (std::memcmp(header.magic, kMagic, sizeof(kMagic)) != 0 || header.version != kVersion ||
				header.flags != kFlags || std::memcmp(header.release, kRelease, sizeof(kRelease)) != 0 || std::memcmp(header.sourceSha, key.data(), key.size()) != 0 ||
				header.hullSize < kMinStageSize || header.hullSize > kMaxStageSize ||
				header.domainSize < kMinStageSize || header.domainSize > kMaxStageSize ||
				size != sizeof(CacheHeader) + uint64_t(header.hullSize) + header.domainSize) {
				return false;
			}
			std::vector<uint8_t> payload(size_t(header.hullSize) + header.domainSize);
			if (!in.read(reinterpret_cast<char*>(payload.data()), std::streamsize(payload.size()))) { return false; }
			if (in.peek() != std::ifstream::traits_type::eof()) { return false; }
			const auto sha = PayloadSha(payload.data(), header.hullSize, payload.data() + header.hullSize,
				header.domainSize);
			if (std::memcmp(header.payloadSha, sha.data(), sha.size()) != 0) { return false; }
			ID3DBlob* hull = MakeBlob(payload.data(), header.hullSize);
			ID3DBlob* domain = hull ? MakeBlob(payload.data() + header.hullSize, header.domainSize) : nullptr;
			if (!hull || !domain) {
				if (hull) { hull->Release(); }
				return false;
			}
			job.hull = hull;
			job.domain = domain;
			return true;
		}

		// Counts .dxbc files; stops at the cap. O(files in the cache folder).
		inline bool CacheFull(const std::filesystem::path& dir)
		{
			std::error_code ec;
			size_t count = 0;
			for (std::filesystem::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
				if (it->path().extension() == L".dxbc" && ++count >= kMaxCacheFiles) { return true; }
			}
			return false;
		}

		// Removes orphaned .tmp files left by crashes or locked renames once per process.
		inline void PruneStaleTemps(const std::filesystem::path& dir)
		{
			static std::atomic<bool> pruned{ false };
			if (pruned.exchange(true, std::memory_order_relaxed)) { return; }
			std::error_code ec;
			const auto cutoff = std::filesystem::file_time_type::clock::now() - std::chrono::minutes(5);
			for (std::filesystem::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
				if (it->path().extension() != L".tmp") { continue; }
				std::error_code tec;
				const auto mtime = it->last_write_time(tec);
				if (!tec && mtime < cutoff) {
					std::filesystem::remove(it->path(), tec);
				}
			}
		}

		// Writes <key>.<pid>.<tid>.tmp, then renames it over <key>.dxbc so readers never see a half-written file.
		inline void Store(const Job& job, const std::filesystem::path& dir, const Sha256::Digest& key)
		{
			std::error_code ec;
			std::filesystem::create_directories(dir, ec);
			if (ec) { return; }
			PruneStaleTemps(dir);
			const auto hex = job.cacheKey;
			const auto dst = dir / (hex + ".dxbc");
			std::error_code existEc;
			const bool overwriting = std::filesystem::exists(dst, existEc) && !existEc;
			if (!overwriting && CacheFull(dir)) { return; }
			const size_t hullSize = job.hull->GetBufferSize(), domainSize = job.domain->GetBufferSize();
			if (hullSize < kMinStageSize || hullSize > kMaxStageSize || domainSize < kMinStageSize ||
				domainSize > kMaxStageSize) {
				return;
			}
			CacheHeader header{};
			std::memcpy(header.magic, kMagic, sizeof(kMagic));
			header.version = kVersion;
			header.flags = kFlags;
			std::memcpy(header.release, kRelease, sizeof(kRelease));
			std::memcpy(header.sourceSha, key.data(), key.size());
			header.hullSize = uint32_t(hullSize);
			header.domainSize = uint32_t(domainSize);
			const auto sha = PayloadSha(job.hull->GetBufferPointer(), hullSize, job.domain->GetBufferPointer(),
				domainSize);
			std::memcpy(header.payloadSha, sha.data(), sha.size());

			const auto tmp = dir / (hex + "." + std::to_string(GetCurrentProcessId()) + "." +
				std::to_string(GetCurrentThreadId()) + ".tmp");
			bool ok = false;
			{
				std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
				if (out) {
					out.write(reinterpret_cast<const char*>(&header), sizeof(header));
					out.write(static_cast<const char*>(job.hull->GetBufferPointer()), std::streamsize(hullSize));
					out.write(static_cast<const char*>(job.domain->GetBufferPointer()), std::streamsize(domainSize));
					out.close();
					ok = !out.fail();
				}
			}
			if (!ok || !MoveFileExW(tmp.c_str(), dst.c_str(), MOVEFILE_REPLACE_EXISTING)) {
				std::filesystem::remove(tmp, ec);
			}
		}
	}

	inline void Compile(Job& job)
	{
		const auto start = std::chrono::steady_clock::now();
		const auto stage = [&](const std::string& source, const char* target, ID3DBlob** out) {
			ID3DBlob* errors{};
			const auto hr = D3DCompile(source.data(), source.size(), "NMN terrain",
				nullptr, nullptr, "main", target, D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, out, &errors);
			if (FAILED(hr)) {
				job.error = errors ? std::string(static_cast<const char*>(errors->GetBufferPointer()),
					errors->GetBufferSize()) : "D3DCompile failed without diagnostics";
			}
			if (errors) { errors->Release(); }
			return SUCCEEDED(hr);
		};
		const auto finish = [&] {
			job.milliseconds = std::chrono::duration<double, std::milli>(
				std::chrono::steady_clock::now() - start).count();
			job.ready.store(true, std::memory_order_release);
		};
		try {
			job.fromCache = false;
			const auto key = ComputeCacheKey(job.hullSource, job.domainSource, detail::kFlags);
			job.cacheKey = detail::ToHex(key);
			const auto dir = job.useDiskCache ? GetCacheDirectory() : std::filesystem::path{};
			const auto file = dir.empty() ? std::filesystem::path{} : (dir / (job.cacheKey + ".dxbc"));
			job.cacheFile = file;
			if (!job.bypassCacheRead && !file.empty() && detail::TryLoad(job, file, key)) {
				job.fromCache = true;
				finish();
				return;
			}
			if (stage(job.hullSource, "hs_5_0", &job.hull)) {
				stage(job.domainSource, "ds_5_0", &job.domain);
			}
			if (job.hull && job.domain && job.error.empty() && !dir.empty()) {
				detail::Store(job, dir, key);
			}
		} catch (const std::exception& e) {
			job.error = e.what();
		}
		finish();
	}

	class Worker
	{
		std::mutex lock;
		std::condition_variable wake;
		std::deque<std::shared_ptr<Job>> queue;
		bool stopping{};
		std::thread thread;
	public:
		Worker() : thread([this] {
			for (;;) {
				std::shared_ptr<Job> job;
				{
					std::unique_lock guard(lock);
					wake.wait(guard, [&] { return stopping || !queue.empty(); });
					if (stopping) { return; }
					job = std::move(queue.front());
					queue.pop_front();
				}
				Compile(*job);
			}
		}) {}
		~Worker()
		{
			{
				std::scoped_lock guard(lock);
				stopping = true;
				queue.clear();
			}
			wake.notify_one();
			thread.join();
		}
		void Submit(const std::shared_ptr<Job>& job)
		{
			{
				std::scoped_lock guard(lock);
				queue.push_back(job);
			}
			wake.notify_one();
		}
		void CancelQueued()
		{
			std::scoped_lock guard(lock);
			queue.clear();
		}
	};

	inline Worker& GetWorker()
	{
		static Worker worker;
		return worker;
	}
}
