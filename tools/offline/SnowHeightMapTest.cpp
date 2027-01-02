// SPDX-License-Identifier: GPL-3.0-only
// Copyright (c) 2026 NearMidnightNow (NMN).

#include "HeightCapture.h"
#include "OutputStateGuard.h"
#include "SceneTops.h"
#include "ShelterQueue.h"
#include "ShelterTransition.h"

#include <DirectXPackedVector.h>
#include <chrono>
#include <cstdio>
#include <memory>
#include <random>
#include <set>
#include <stdexcept>

using Microsoft::WRL::ComPtr;
using SceneTops::Cell;
using SceneTops::Over;

namespace
{
	void Require(bool a_ok, const std::string& a_message)
	{
		if (!a_ok) { throw std::runtime_error(a_message); }
	}
	void Check(HRESULT a_result, const char* a_what) { Require(SUCCEEDED(a_result), std::string(a_what) + " failed"); }

	struct Vector { float x, y, z; };

	struct Device
	{
		ComPtr<ID3D11Device>        device;
		ComPtr<ID3D11DeviceContext> context;
		ComPtr<ID3D11InfoQueue>     messages;

		Device()
		{
			const auto make = [&](UINT a_flags) {
				return D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, a_flags, nullptr, 0, D3D11_SDK_VERSION, &device, nullptr, &context);
			};
			if (FAILED(make(D3D11_CREATE_DEVICE_DEBUG))) { Check(make(0), "software device"); }
			device.As(&messages);
			std::printf("Debug layer: %s\n", messages ? "on" : "not installed");
		}

		ComPtr<ID3D11Buffer> Buffer(const void* a_data, size_t a_bytes, UINT a_bind)
		{
			const D3D11_BUFFER_DESC      desc{ static_cast<UINT>(a_bytes), D3D11_USAGE_IMMUTABLE, a_bind, 0, 0, 0 };
			const D3D11_SUBRESOURCE_DATA data{ a_data, 0, 0 };
			ComPtr<ID3D11Buffer>         out;
			Check(device->CreateBuffer(&desc, &data, &out), "buffer");
			return out;
		}

		CaptureMesh Quad(uint16_t a_object, bool a_halves, const std::array<float, 12>& a_rows)
		{
			const Vector      corners[4]{ { -0.5f, -0.5f, 0 }, { 0.5f, -0.5f, 0 }, { -0.5f, 0.5f, 0 }, { 0.5f, 0.5f, 0 } };
			const uint16_t    indices[6]{ 0, 1, 2, 2, 1, 3 };
			const uint32_t    stride = a_halves ? 16 : 32;
			std::vector<char> bytes(stride * 4);
			for (int i = 0; i < 4; ++i) {
				if (a_halves) {
					using DirectX::PackedVector::XMConvertFloatToHalf;
					const uint16_t half[4]{ XMConvertFloatToHalf(corners[i].x), XMConvertFloatToHalf(corners[i].y), XMConvertFloatToHalf(corners[i].z), 0 };
					std::memcpy(bytes.data() + i * stride, half, sizeof(half));
				} else {
					std::memcpy(bytes.data() + i * stride, &corners[i], sizeof(Vector));
				}
			}
			CaptureMesh mesh;
			mesh.vertices = Buffer(bytes.data(), bytes.size(), D3D11_BIND_VERTEX_BUFFER);
			mesh.indices = Buffer(indices, sizeof(indices), D3D11_BIND_INDEX_BUFFER);
			mesh.stride = stride;
			mesh.indexCount = 6;
			mesh.halves = a_halves;
			mesh.object = a_object;
			mesh.rows = a_rows;
			return mesh;
		}
	};

	std::array<float, 12> Flat(float a_x, float a_y, float a_width, float a_depth, float a_z, float a_slope = 0)
	{
		return { a_width, 0, 0, a_x, 0, a_depth, 0, a_y, a_width * a_slope, 0, 1, a_z };
	}

	const SceneTops::Tile& Only(const std::vector<CapturedTile>& a_tiles)
	{
		Require(a_tiles.size() == 1 && !a_tiles[0].lost, "One tile must come back");
		return a_tiles[0].tile;
	}

	std::vector<CapturedTile> Drawn(Device& a_device, HeightCapture& a_capture)
	{
		std::vector<CapturedTile> out;
		while (a_capture.Drawing()) { a_capture.Step(a_device.context.Get()); }
		for (int i = 0; i < 2000 && out.empty(); ++i) {
			a_capture.Collect(a_device.context.Get(), out);
			a_device.context->Flush();
			if (i > 10) { Sleep(1); }
		}
		return out;
	}

	void TestVertexDescriptions()
	{
		const auto seen = SceneTops::DecodeVertexDesc(0x0003B00007650408ull);
		Require(seen.valid && !seen.halves && seen.stride == 32, "A mesh kept as four floats must read as floats");
		const auto describe = [](uint64_t a_flags, uint64_t a_size, uint64_t a_offsets) { return a_flags << 44 | a_offsets << 8 | a_size / 4; };
		const auto halves = SceneTops::DecodeVertexDesc(describe(1 | 2 | 8 | 16, 20, 0x4302));
		Require(halves.valid && halves.halves && halves.stride == 20, "A half-precision mesh must read as halves");
		Require(!SceneTops::DecodeVertexDesc(describe(1 | 2 | 8 | 16, 24, 0x4302)).valid, "A size that disagrees with the flags must be left out");
		Require(!SceneTops::DecodeVertexDesc(describe(1 | 2 | 64, 20, 0x2)).valid && !SceneTops::DecodeVertexDesc(describe(2, 8, 0x2)).valid,
			"Skinned meshes and meshes without positions must be left out");
		std::puts("PASS vertex descriptions: floats, halves, disagreeing sizes, skinned");
	}

	void TestTile(Device& a_device)
	{
		HeightCapture capture;
		std::string   error;
		Require(!capture.CanBegin(), "Nothing may begin before the textures are made");
		Require(capture.Create(a_device.device.Get(), error), error);

		const Cell        cell{ -3, 7 };
		constexpr float   base = -12345.0f;
		CaptureMesh       broken;
		std::vector<CaptureMesh> meshes{
			a_device.Quad(1, false, Flat(512, 512, 1024, 1024, 20)),
			a_device.Quad(2, true, Flat(2048, 512, 512, 1024, 6, 0.25f)),
			a_device.Quad(3, false, Flat(512, 512, 256, 256, 300)),
			a_device.Quad(3, true, Flat(512, 512, 128, 128, 250)),
			a_device.Quad(4, false, Flat(4096 + 32, 3072, 128, 128, 9)),
			broken
		};
		auto turned = Flat(3072, 3072, 256, 256, -40);
		turned[0] = -turned[0];
		meshes.push_back(a_device.Quad(5, false, turned));
		capture.Begin(cell, base, meshes, { { 0x10, false }, { 0x20, true }, { 0x30, false }, { 0x40, false }, { 0x50, false } });
		Require(capture.Drawing() && !capture.CanBegin(), "One tile is drawn at a time");
		const auto  tiles = Drawn(a_device, capture);
		const auto& tile = Only(tiles);
		Require(tiles[0].cell == cell && capture.CanBegin(), "The tile must come back for its own cell and free the way");

		const auto at = [&](int x, int y) { return tile.points[y * SceneTops::kPoints + x]; };
		const auto close = [&](const SceneTops::Spot& a_spot, uint16_t a_object, float a_top) { return a_spot.object == a_object && std::abs(a_spot.top - (base + a_top)) < 0.01f; };
		uint32_t   floors = 0, roads = 0, roofs = 0, others = 0;
		for (int y = 0; y < 64; ++y) {
			for (int x = 0; x < 64; ++x) {
				const auto spot = at(x, y);
				floors += spot.object == 1;
				roads += spot.object == 2;
				roofs += spot.object == 3;
				others += spot.object > 3;
				if (x < 16 && y < 16) { Require(close(spot, x >= 6 && x < 10 && y >= 6 && y < 10 ? 3 : 1, x >= 6 && x < 10 && y >= 6 && y < 10 ? 300.0f : 20.0f), "A floor, and the roof over it, must read at their own heights"); }
				if (spot.object == 2) {
					Require(close(spot, 2, 6 + (x * 64 + 32 - 2048) * 0.25f), "A slope must be read at the point itself");
				}
			}
		}
		Require(floors == 240 && roofs == 16 && roads == 128 && others == 1 * 2 + 16, "Each object must cover its own points: " + std::to_string(floors) + " " + std::to_string(roofs) + " " + std::to_string(roads) + " " + std::to_string(others));
		Require(close(at(63, 47), 4, 9) && close(at(47, 47), 5, -40) && !at(40, 40).object, "Row 0 is the cell's south; what is empty reads as nothing");

		Require(tile.quarters.size() == 128, "Only road points keep their quarter points");
		const auto& quarters = tile.quarters[tile.quarterOf[5 * 64 + 30] - 1];
		const float x0 = 30 * 64.0f - 2048;
		Require(close(quarters[0], 2, 6 + (x0 + 16) * 0.25f) && close(quarters[1], 2, 6 + (x0 + 16) * 0.25f) &&
					close(quarters[2], 2, 6 + (x0 + 48) * 0.25f) && close(quarters[3], 2, 6 + (x0 + 48) * 0.25f),
			"Quarter points go west to east, south before north");
		Require(tile.Road(at(30, 5)) && !tile.Road(at(2, 2)) && tile.ObjectOf(at(2, 2))->form == 0x10, "Objects must be told apart");

		std::vector<CaptureMesh> later{
			a_device.Quad(1, false, Flat(512, 512, 1024, 1024, 20.2f)),
			a_device.Quad(2, true, Flat(2048 + 64, 512, 512, 1024, 6 + 16, 0.25f)),
			a_device.Quad(3, false, Flat(4096 + 32, 3072, 128, 128, 9)),
			a_device.Quad(4, false, turned)
		};
		capture.Begin(cell, base + 500, later, { { 0x10, false }, { 0x20, true }, { 0x40, false }, { 0x50, false } });
		for (auto& mesh : later) { mesh.rows[11] -= 500; }
		capture.Cancel();
		Require(!capture.Drawing() && capture.CanBegin(), "A cancelled tile must leave nothing behind");
		capture.Begin(cell, base + 500, later, { { 0x10, false }, { 0x20, true }, { 0x40, false }, { 0x50, false } });
		const auto  secondTiles = Drawn(a_device, capture);
		const auto& second = Only(secondTiles);
		uint32_t    changed = 0;
		for (uint32_t i = 0; i < 64 * 64; ++i) {
			const int x = i % 64, y = i / 64;
			const bool moved = SceneTops::Changed(tile, second, i);
			changed += moved;
			const bool roof = x >= 6 && x < 10 && y >= 6 && y < 10, road = y < 16 && (x == 28 || x == 36);
			Require(moved == (roof || road), std::format("Only points that read otherwise count as changed ({}, {})", x, y));
		}
		Require(changed == 16 + 32, "The roof's points and the road's two ends must have changed");
		std::printf("PASS tile: %u floor, %u road and %u roof points at their heights, base height and object numbers changed between drawings, %u points changed\n", floors, roads, roofs, changed);
	}

	void TestManyMeshes(Device& a_device)
	{
		HeightCapture capture;
		std::string   error;
		Require(capture.Create(a_device.device.Get(), error), error);
		constexpr int                  count = 4000;
		constexpr uint32_t             stepsEach = (count + HeightCapture::kDrawsPerStep - 1) / HeightCapture::kDrawsPerStep;
		static_assert(count <= 64 * 64 && stepsEach > 1);
		std::vector<CaptureMesh>       meshes;
		std::vector<SceneTops::Object> objects;
		const auto                     quad = a_device.Quad(1, false, {});
		for (int i = 0; i < count; ++i) {
			auto mesh = quad;
			mesh.object = static_cast<uint16_t>(i + 1);
			mesh.rows = Flat(32.0f + 64.0f * (i % 64), 32.0f + 64.0f * (i / 64), 60, 60, static_cast<float>(i));
			meshes.push_back(mesh);
			objects.push_back({ static_cast<uint32_t>(i), false });
		}
		uint32_t steps = 0, drawn = 0;
		for (uint32_t i = 0; i < HeightCapture::kStaging; ++i) {
			Require(capture.CanBegin(), "A tile must fit while a readback texture is free");
			capture.Begin({ static_cast<int32_t>(i), 0 }, 0, meshes, objects);
			while (capture.Drawing()) {
				drawn += capture.Step(a_device.context.Get());
				++steps;
			}
		}
		Require(!capture.CanBegin() && steps == stepsEach * HeightCapture::kStaging && drawn == count * HeightCapture::kStaging, "Drawing must keep to its share a step");
		std::vector<CapturedTile> tiles;
		capture.Collect(a_device.context.Get(), tiles);
		Require(tiles.empty(), "Nothing is asked back in the frame it was drawn");
		for (int i = 0; i < 2000 && tiles.size() < HeightCapture::kStaging; ++i) {
			capture.Collect(a_device.context.Get(), tiles);
			a_device.context->Flush();
			if (i > 10) { Sleep(1); }
		}
		Require(tiles.size() == HeightCapture::kStaging, "Every tile must come back");
		for (const auto& each : tiles) {
			for (int i = 0; i < count; ++i) {
				Require(each.tile.points[i].object == i + 1 && std::abs(each.tile.points[i].top - i) < 0.01f, "Each mesh must land on its own point");
			}
		}
		std::printf("PASS many meshes: %u drawn in %u steps, %u tiles in flight\n", drawn, steps, HeightCapture::kStaging);
	}

	void TestStateKept(Device& a_device)
	{
		auto* context = a_device.context.Get();
		D3D11_TEXTURE2D_DESC desc{ 64, 64, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, { 1, 0 }, D3D11_USAGE_DEFAULT, D3D11_BIND_RENDER_TARGET, 0, 0 };
		ComPtr<ID3D11Texture2D>           target, depth, written;
		ComPtr<ID3D11RenderTargetView>    targetView;
		ComPtr<ID3D11DepthStencilView>    depthView;
		ComPtr<ID3D11UnorderedAccessView> writtenView;
		Check(a_device.device->CreateTexture2D(&desc, nullptr, &target), "target");
		Check(a_device.device->CreateRenderTargetView(target.Get(), nullptr, &targetView), "target view");
		desc.Format = DXGI_FORMAT_D32_FLOAT;
		desc.BindFlags = D3D11_BIND_DEPTH_STENCIL;
		Check(a_device.device->CreateTexture2D(&desc, nullptr, &depth), "depth");
		Check(a_device.device->CreateDepthStencilView(depth.Get(), nullptr, &depthView), "depth view");
		desc.Format = DXGI_FORMAT_R32_FLOAT;
		desc.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
		Check(a_device.device->CreateTexture2D(&desc, nullptr, &written), "written");
		Check(a_device.device->CreateUnorderedAccessView(written.Get(), nullptr, &writtenView), "written view");
		const float          bytes[16]{};
		const auto           vertices = a_device.Buffer(bytes, sizeof(bytes), D3D11_BIND_VERTEX_BUFFER);
		const auto           indices = a_device.Buffer(bytes, sizeof(bytes), D3D11_BIND_INDEX_BUFFER);
		const auto           constants = a_device.Buffer(bytes, sizeof(bytes), D3D11_BIND_CONSTANT_BUFFER);
		ComPtr<ID3D11RasterizerState> raster;
		D3D11_RASTERIZER_DESC         rasterDesc{ D3D11_FILL_WIREFRAME, D3D11_CULL_FRONT };
		Check(a_device.device->CreateRasterizerState(&rasterDesc, &raster), "raster");

		const auto same = [&](bool a_writing) {
			ComPtr<ID3D11RenderTargetView>    nowTarget;
			ComPtr<ID3D11DepthStencilView>    nowDepth;
			ComPtr<ID3D11UnorderedAccessView> nowWritten;
			ComPtr<ID3D11Buffer>              nowVertices, nowIndices, nowConstants;
			ComPtr<ID3D11RasterizerState>     nowRaster;
			UINT                              stride{}, offset{}, indexOffset{}, viewports = 1;
			DXGI_FORMAT                       format{};
			D3D11_VIEWPORT                    viewport{};
			D3D11_PRIMITIVE_TOPOLOGY          topology{};
			context->OMGetRenderTargetsAndUnorderedAccessViews(1, &nowTarget, &nowDepth, 1, 1, &nowWritten);
			context->IAGetVertexBuffers(0, 1, &nowVertices, &stride, &offset);
			context->IAGetIndexBuffer(&nowIndices, &format, &indexOffset);
			context->IAGetPrimitiveTopology(&topology);
			context->VSGetConstantBuffers(0, 1, &nowConstants);
			context->RSGetState(&nowRaster);
			context->RSGetViewports(&viewports, &viewport);
			return nowTarget == targetView && nowDepth == depthView && nowWritten.Get() == (a_writing ? writtenView.Get() : nullptr) && nowVertices == vertices &&
			       stride == 12 && offset == 4 && nowIndices == indices && format == DXGI_FORMAT_R32_UINT && indexOffset == 8 && nowConstants == constants &&
			       nowRaster == raster && viewport.Width == 33 && topology == D3D11_PRIMITIVE_TOPOLOGY_LINESTRIP;
		};
		HeightCapture capture;
		std::string   error;
		Require(capture.Create(a_device.device.Get(), error), error);
		for (const bool writing : { false, true }) {
			context->OMSetRenderTargetsAndUnorderedAccessViews(1, targetView.GetAddressOf(), depthView.Get(), 1, writing ? 1 : 0, writing ? writtenView.GetAddressOf() : nullptr, nullptr);
			const UINT stride = 12, offset = 4;
			context->IASetVertexBuffers(0, 1, vertices.GetAddressOf(), &stride, &offset);
			context->IASetIndexBuffer(indices.Get(), DXGI_FORMAT_R32_UINT, 8);
			context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_LINESTRIP);
			context->VSSetConstantBuffers(0, 1, constants.GetAddressOf());
			context->RSSetState(raster.Get());
			const D3D11_VIEWPORT viewport{ 1, 2, 33, 44, 0, 1 };
			context->RSSetViewports(1, &viewport);
			Require(same(writing), "The made-up state must be set");
			capture.Begin({ 0, 0 }, 0, { a_device.Quad(1, false, Flat(512, 512, 1024, 1024, 20)) }, { { 1, false } });
			{
				const OutputStateGuard guard(context);
				Require(capture.Step(context) == 1 && !same(writing), "Drawing must change the state");
			}
			Require(same(writing), "The state must be put back");
		}
		context->ClearState();
		std::puts("PASS device state: put back after drawing, with and without views written from the pixel shader");
	}

	void TestJudging()
	{
		const SceneTops::Heights heights{ 8, 43, 48, true, true }, noCaps{ 8, 43, 48, false, true }, tall{ 8, 108, 48, true, true }, noRoads{ 8, 43, 48, true, false };
		const auto judge = [](float a_above, bool a_road, const SceneTops::Heights& a_heights) { return SceneTops::Judge({ 1000 + a_above, 1 }, a_road, 1000, a_heights); };
		Require(SceneTops::Judge({}, false, 0, heights) == Over::kOpen, "Nothing drawn is open ground");
		Require(judge(-5, false, heights) == Over::kOpen && judge(7, false, heights) == Over::kOpen, "What barely shows leaves its snow");
		Require(judge(8, false, heights) == Over::kFloor && judge(43, false, heights) == Over::kFloor, "A floor holds the snow down");
		Require(judge(44, false, heights) == Over::kUnsure && judge(300, false, heights) == Over::kUnsure && judge(44, true, heights) == Over::kUnsure, "Higher than the raise, a ray must tell");
		Require(judge(0.5f, true, heights) == Over::kRoad && judge(20, true, heights) == Over::kRoad && judge(-0.5f, true, heights) == Over::kOpen, "A road counts where it shows");
		Require(judge(0.5f, true, noRoads) == Over::kOpen && judge(20, true, noRoads) == Over::kFloor, "Without the road mask a road is a floor");
		Require(judge(30, false, noCaps) == Over::kOpen && judge(47, false, noCaps) == Over::kOpen && judge(49, false, noCaps) == Over::kUnsure, "Without caps only roofs matter");
		Require(judge(47, false, tall) == Over::kFloor && judge(60, false, tall) == Over::kUnsure, "Under a tall raise a roof still starts at the clearance");
		std::puts("PASS judging: open ground, floors, roads, roofs left to rays");
	}

	void TestSchedule()
	{
		SceneTops::Schedule schedule;
		std::vector<Cell>   gone, grid;
		for (int x = 0; x < 5; ++x) {
			for (int y = 0; y < 5; ++y) { grid.push_back({ x, y }); }
		}
		const auto leave = [&](Cell a_cell) { gone.push_back(a_cell); };
		schedule.Sync(grid, 10, leave);
		const float x = 2.5f * 4096, y = 2.5f * 4096;
		Cell        cell;
		Require(schedule.Pick(10, x, y, cell) && cell == Cell{ 2, 2 }, "The player's own cell comes first");
		Require(schedule.Walked(cell, 50, 10), "What has loaded is drawn on the first walk");
		for (int i = 0; i < 24; ++i) {
			Require(schedule.Pick(10.3f, x, y, cell) && cell != Cell{ 2, 2 }, "Cells without a tile go before one drawn in part");
			Require(schedule.Walked(cell, 5, 10.3f), "Each is drawn with what it has");
		}
		Require(schedule.Pick(10.3f, x, y, cell) && cell == Cell{ 2, 2 } && !schedule.Walked(cell, 60, 10.3f), "A cell still loading is walked again");
		Require(schedule.Pick(10.6f, x, y, cell) && cell == Cell{ 2, 2 } && schedule.Walked(cell, 60, 10.6f), "Two walks that agree draw the whole cell");
		for (int i = 0; i < 200 && schedule.Pick(13 + i * 0.01f, x, y, cell); ++i) { schedule.Walked(cell, 5, 13 + i * 0.01f); }
		uint32_t draws = 0;
		float    now = 20;
		for (; now < 200; now += 0.1f) {
			if (schedule.Pick(now, x, y, cell) && schedule.Walked(cell, 5, now)) { draws += cell == Cell{ 2, 2 }; }
		}
		Require(draws >= 3 && draws <= 6, "A settled cell is drawn again now and then");
		schedule.Lost({ 2, 2 }, now);
		Require(schedule.Pick(now, x, y, cell), "A lost tile is drawn again");
		grid.erase(grid.begin(), grid.begin() + 5);
		schedule.Sync(grid, now, leave);
		Require(gone.size() == 5 && gone[0].x == 0 && !schedule.Holds({ 0, 0 }) && schedule.Holds({ 1, 0 }), "Cells that go are dropped");
		SceneTops::Schedule restless;
		restless.Sync({ { 0, 0 } }, 0, leave);
		uint32_t walks = 1;
		Require(restless.Pick(0, 0, 0, cell) && restless.Walked(cell, 100 + walks, 0), "A restless cell is drawn with what it has");
		for (float at = 0.3f; ++walks, !(restless.Pick(at, 0, 0, cell) && restless.Walked(cell, 100 + walks, at)); at += 0.3f) { Require(walks < 100, "A restless cell must be drawn in the end"); }
		Require(walks == SceneTops::Schedule::kMostWalks, "A restless cell waits its walks out");
		std::puts("PASS schedule: nearest first, cells without a tile before the rest, redrawings, lost and dropped cells");
	}

	void TestFirstDrawings()
	{
		struct Walk { uint32_t meshes; bool drawn; };
		const auto run = [](const char* a_what, std::initializer_list<Walk> a_walks) {
			SceneTops::Schedule schedule;
			schedule.Sync({ { 0, 0 } }, 0, [](Cell) {});
			Cell  cell;
			float now = 0;
			for (const auto& walk : a_walks) {
				Require(schedule.Pick(now, 0, 0, cell) && schedule.Walked(cell, walk.meshes, now) == walk.drawn, std::format("{}: at {:.2f} s with {} meshes", a_what, now, walk.meshes));
				now += SceneTops::Schedule::kWalkAgain;
			}
			Require(!schedule.Pick(now, 0, 0, cell), std::format("{}: a settled cell rests", a_what));
			now += SceneTops::Schedule::kDrawAgain[0];
			Require(schedule.Pick(now, 0, 0, cell) && schedule.Walked(cell, a_walks.end()[-1].meshes, now), std::format("{}: and is drawn again later", a_what));
		};
		run("a cell all there", { { 100, true }, { 100, true } });
		run("an empty cell", { { 0, false }, { 0, true } });
		run("a cell that starts empty", { { 0, false }, { 40, true }, { 40, true } });
		run("a cell loading fast", { { 10, true }, { 25, true }, { 60, true }, { 60, true } });
		run("a cell loading slowly", { { 10, true }, { 15, false }, { 19, false }, { 20, true }, { 21, false }, { 21, true } });
		run("a cell that loses something", { { 100, true }, { 90, false }, { 90, true } });
		run("a cell that swaps some for others", { { 100, true }, { 90, false }, { 100, false }, { 100, true } });

		SceneTops::Schedule lost;
		lost.Sync({ { 0, 0 } }, 0, [](Cell) {});
		Cell cell;
		Require(lost.Pick(0, 0, 0, cell) && lost.Walked(cell, 100, 0) && !lost.Pick(0.1f, 0, 0, cell), "Drawn, the cell waits for its next walk");
		lost.Lost(cell, 0.1f);
		Require(lost.Pick(0.1f, 0, 0, cell) && lost.Walked(cell, 100, 0.1f), "A first tile that was lost is drawn again, though nothing changed");
		std::puts("PASS first drawings: at once with what has loaded, again when it doubles, always when it settles (100, 90, 100, 100 too); empty cells wait; lost tiles");
	}

	void TestLookingAhead()
	{
		std::vector<Cell> grid;
		for (int x = -2; x <= 2; ++x) {
			for (int y = -2; y <= 2; ++y) { grid.push_back({ x, y }); }
		}
		const auto order = [&](float a_x, float a_y, float a_forwardX, float a_forwardY, bool a_plain = false) {
			SceneTops::Schedule schedule;
			schedule.Sync(grid, 0, [](Cell) {});
			std::vector<Cell> out;
			Cell              cell;
			while (a_plain ? schedule.Pick(0, a_x, a_y, cell) : schedule.Pick(0, a_x, a_y, a_forwardX, a_forwardY, cell)) {
				schedule.Walked(cell, 1, 0);
				out.push_back(cell);
			}
			return out;
		};
		const float middle = 0.5f * SceneTops::kCell;
		for (const Cell ahead : { Cell{ 0, 1 }, Cell{ 1, 0 }, Cell{ 0, -1 }, Cell{ -1, 0 } }) {
			const auto seen = order(middle, middle, static_cast<float>(ahead.x), static_cast<float>(ahead.y));
			const auto rank = [&](Cell a_cell) { return std::find(seen.begin(), seen.end(), a_cell) - seen.begin(); };
			Require(seen.size() == grid.size() && seen[0] == Cell{ 0, 0 } && seen[1] == ahead, "The player's own cell comes first, then the one ahead");
			const Cell side{ ahead.y, ahead.x }, behind{ -ahead.x, -ahead.y };
			for (const int across : { -1, 0, 1 }) {
				for (const int along : { 1, 2 }) {
					Require(rank({ ahead.x * along + side.x * across, ahead.y * along + side.y * across }) < rank(behind), "Ground in view comes before ground behind");
				}
			}
		}
		const auto standing = [](float a_x, float a_y) { return Cell{ static_cast<int32_t>(std::floor(a_x / SceneTops::kCell)), static_cast<int32_t>(std::floor(a_y / SceneTops::kCell)) }; };
		uint32_t   edges = 0;
		const std::array<float, 9> lines{ -SceneTops::kCell, -SceneTops::kCell - 0.5f, -SceneTops::kCell + 0.5f, -0.001f, 0.0f, 0.001f, SceneTops::kCell - 0.5f, SceneTops::kCell, SceneTops::kCell + 0.5f };
		for (const float x : lines) {
			for (const float y : lines) {
				for (int turn = 0; turn < 16; ++turn, ++edges) {
					const float angle = static_cast<float>(turn) * 0.3926991f;
					Require(order(x, y, std::sin(angle), std::cos(angle))[0] == standing(x, y), std::format("On the line between cells, at ({}, {}), only the cell the player stands in is their own", x, y));
				}
			}
		}
		std::mt19937 rng(17);
		const auto   random = [&](float a_from, float a_to) { return a_from + (a_to - a_from) * static_cast<float>(rng() % 10001) / 10000.0f; };
		constexpr float nan = std::numeric_limits<float>::quiet_NaN();
		for (int round = 0; round < 2000; ++round) {
			const float x = random(0, SceneTops::kCell), y = random(0, SceneTops::kCell), angle = random(-7, 7);
			const auto  plain = order(x, y, 0, 0, true);
			const Cell  own = standing(x, y);
			for (size_t i = 1; i < plain.size(); ++i) {
				const auto away = [&](Cell a_cell) { return std::hypot((a_cell.x + 0.5f) * SceneTops::kCell - x, (a_cell.y + 0.5f) * SceneTops::kCell - y); };
				Require(away(plain[i - 1]) <= away(plain[i]), "Without a heading the nearest comes first, as before");
			}
			Require(order(x, y, 0, 0) == plain && order(x, y, nan, 1) == plain && order(x, y, std::numeric_limits<float>::infinity(), 0) == plain, "A heading that cannot be read changes nothing");
			const auto aimed = order(x, y, std::sin(angle), std::cos(angle));
			Require(aimed.size() == grid.size() && aimed[0] == own, "Whatever the heading, the own cell comes first and every cell gets its turn");
		}
		std::printf("PASS looking ahead: own cell, then the view, then behind; four headings, 2000 places, %u on the lines between cells; no heading is the old order\n", edges);
	}

	void TestWindowFindsAll()
	{
		using Window = ShelterQueue::Window<64>;
		std::mt19937 rng(5);
		for (const bool map : { true, false }) {
			auto       window = std::make_unique<Window>();
			const auto reach = map ? Window::kTotal : Window::CellsWithin(25);
			window->Start(map, reach);
			int x = -40, y = 90;
			std::set<std::pair<int, int>> answered;
			const auto                    random = [&](int a_n) { return static_cast<int>(rng() % a_n); };
			for (int round = 0; round < 1500; ++round) {
				const int jump = random(40) == 0 ? 200 : 4;
				x += random(jump * 2 + 1) - jump;
				y += random(jump * 2 + 1) - jump;
				uint32_t entering = 0;
				window->Move(x, y, [&](uint32_t, float a_distance) { ++entering; Require(a_distance <= 32, "Distances are in cells"); });
				std::erase_if(answered, [&](const auto& a_at) { return a_at.first < x - 32 || a_at.first >= x + 32 || a_at.second < y - 32 || a_at.second >= y + 32; });
				if (map && random(3) == 0) {
					for (int i = 0; i < 30; ++i) {
						const int rx = x + random(80) - 40, ry = y + random(80) - 40;
						window->Reread(rx, ry);
						answered.erase({ rx, ry });
					}
				}
				const uint32_t limit = random(4) ? 1000000 : 300;
				float          last = 0;
				const auto     away = [&](int a_x, int a_y) { return static_cast<float>(std::max(std::abs(a_x - x), std::abs(a_y - y))); };
				window->ReadCells(limit, [&](uint32_t a_i, int32_t a_x, int32_t a_y) {
					Require(map && a_i == Window::Index(a_x, a_y) && away(a_x, a_y) >= last, "Cells are read nearest first");
					last = away(a_x, a_y);
					if ((a_x * 7 + a_y * 13) % 5 == 0) { return ShelterQueue::Reading::kProbe; }
					Require(answered.insert({ a_x, a_y }).second, "A cell is read once");
					return ShelterQueue::Reading::kKnown;
				});
				last = 0;
				window->Run(limit, limit, 0, [&](uint32_t, int32_t a_x, int32_t a_y, bool) {
					Require(away(a_x, a_y) >= last && (!map || (a_x * 7 + a_y * 13) % 5 == 0), "Only cells the map leaves open are probed, nearest first");
					last = away(a_x, a_y);
					Require(answered.insert({ a_x, a_y }).second, "A cell is probed once");
					return ShelterQueue::Result::kDone;
				});
				if (limit > 1000) {
					uint32_t expected = 0;
					for (int cy = y - 32; cy < y + 32; ++cy) {
						for (int cx = x - 32; cx < x + 32; ++cx) {
							if (map || away(cx, cy) <= 25) {
								++expected;
								Require(answered.contains({ cx, cy }), "A cell was passed over");
							}
						}
					}
					Require(window->Reached(Window::kTotal) && std::isinf(window->NearestQueued()) && expected >= reach, "All must be known when there is time for all");
				}
			}
		}
		std::puts("PASS window: no cell passed over in 3000 moves, jumps and rereads, by map or by rays");
	}

	void TestPlay()
	{
		using Window = ShelterQueue::Window<256>;
		using ShelterQueue::Reading;
		using ShelterQueue::Result;
		constexpr float texel = 64.0f, raised = 7936.0f;
		const auto      nearCells = Window::CellsWithin(61);
		for (const int fps : { 30, 60, 144 }) {
			for (const float speed : { 370.0f, 750.0f }) {
				auto window = std::make_unique<Window>();
				window->Start(true, Window::kTotal);
				SceneTops::Schedule     schedule;
				ShelterQueue::Allowance allowance;
				std::map<Cell, int>     arriving;
				std::set<Cell>          tiles;
				float                   x = 1000, y = -3000, nearAt = -1, allAt = -1, closest = 1e9f;
				uint32_t                owed = 0, mostReads = 0, mostProbes = 0;
				const auto              cellOf = [](float a_at) { return static_cast<int32_t>(std::floor(a_at / 4096)); };
				for (int frame = 0; frame < 40 * fps; ++frame) {
					const float now = static_cast<float>(frame) / fps;
					if (allAt >= 0) {
						x += speed * 0.8f / fps;
						y += speed * 0.6f / fps;
					}
					std::vector<Cell> grid;
					for (int dx = -2; dx <= 2; ++dx) {
						for (int dy = -2; dy <= 2; ++dy) { grid.push_back({ cellOf(x) + dx, cellOf(y) + dy }); }
					}
					schedule.Sync(grid, now, [&](Cell a_cell) { tiles.erase(a_cell); arriving.erase(a_cell); });
					window->Move(static_cast<int32_t>(std::floor(x / texel)), static_cast<int32_t>(std::floor(y / texel)), [](uint32_t, float) {});
					for (auto it = arriving.begin(); it != arriving.end();) {
						if (it->second > frame) { ++it; continue; }
						if (tiles.insert(it->first).second) {
							for (int i = 0; i < 4096; ++i) { window->Reread(it->first.x * 64 + i % 64, it->first.y * 64 + i / 64); }
						}
						it = arriving.erase(it);
					}
					Cell cell;
					if (arriving.size() < 3 && schedule.Pick(now, x, y, 0.8f, 0.6f, cell) && schedule.Walked(cell, 100, now)) { arriving[cell] = frame + 5; }

					const uint32_t cells = allowance.Take(1.0 / fps, 24);
					uint32_t       probes = 0;
					const auto     reads = window->ReadCells(cells * 16 * (allAt < 0 ? 4 : 2), [&](uint32_t, int32_t a_x, int32_t a_y) {
                        if (!tiles.contains(SceneTops::CellOf(a_x, a_y))) { return Reading::kLater; }
                        return static_cast<uint32_t>(a_x * 73 + a_y * 151) % 100 < 15 ? Reading::kProbe : Reading::kKnown;
                    });
					window->Update(cells, allAt < 0 ? 4 : 2, allAt < 0 ? Window::kTotal : nearCells, 841, owed, [&](uint32_t, int32_t, int32_t, bool) { ++probes; return Result::kDone; });
					const auto covered = [&](int a_reach) {
						for (int dy = -1; dy <= 1; ++dy) {
							for (int dx = -1; dx <= 1; ++dx) {
								if (!tiles.contains({ cellOf(x + dx * a_reach * texel), cellOf(y + dy * a_reach * texel) })) { return false; }
							}
						}
						return true;
					};
					if (nearAt < 0 && window->Reached(nearCells) && covered(61)) { nearAt = now; }
					if (allAt < 0) {
						if (window->Reached(Window::kTotal) && tiles.size() == 25) { allAt = now; }
						continue;
					}
					closest = std::min(closest, window->NearestQueued() * texel);
					for (const auto& each : grid) {
						if (tiles.contains(each)) { continue; }
						const float ex = std::max({ each.x * 4096.0f - x, x - (each.x + 1) * 4096.0f, 0.0f }), ey = std::max({ each.y * 4096.0f - y, y - (each.y + 1) * 4096.0f, 0.0f });
						closest = std::min(closest, std::max(ex, ey));
					}
					mostReads = std::max(mostReads, reads);
					mostProbes = std::max(mostProbes, probes);
				}
				std::printf("Play at %d FPS, %.0f units a second: near ground known %.2f s after a load, all %.2f s; nearest unknown ground after that %.0f units; most in a frame %u read, %u probed\n",
					fps, speed, nearAt, allAt, closest, mostReads, mostProbes);
				Require(nearAt > 0 && nearAt < 1.5f && allAt > 0 && allAt < 4, "A load must be known soon");
				Require(closest > raised * 0.9f, "No snow may show on ground that is not known");
			}
		}
		std::puts("PASS play: loads and runs");
	}

	// A cell drawn while it loads, again once it is all there, and again after something in it has changed. What is
	// shown of it must jump to what the whole cell says, and fade only to what changes after that.
	void TestSettling()
	{
		using Window = ShelterQueue::Window<256>;
		using ShelterQueue::Reading;
		constexpr int     fps = 60;
		constexpr uint8_t open = 255, floor = 40;
		struct Seen { uint32_t jumps = 0, between = 0; float settledAt = -1; };
		// Half the points have a floor from the start, half get it only with the whole cell; at 6 s those of a_later change.
		const auto run = [&](bool a_snap, bool a_hadPartial, std::array<Seen, 2>& a_seen) {
			auto window = std::make_unique<Window>();
			window->Start(true, Window::kTotal);
			window->Move(32, 32, [](uint32_t, float) {});
			SceneTops::Schedule schedule;
			schedule.Sync({ { 0, 0 } }, 0, [](Cell) {});
			std::vector<bool>                checked(Window::kTotal);
			std::unique_ptr<SceneTops::Tile> held;
			bool                             heldSettled = false;
			struct Place { int32_t x, y; bool guessed; };
			const auto tileAt = [&](float a_now, bool a_whole) {
				auto tile = std::make_unique<SceneTops::Tile>();
				tile->objects = { { 0x10, false } };
				for (uint32_t i = 0; i < SceneTops::kPoints * SceneTops::kPoints; ++i) {
					const bool covered = a_now >= 6 ? i % 2 == 0 : a_whole && i % 2 == 1;
					if (covered) { tile->points[i] = { 5.0f, 1 }; }
				}
				return tile;
			};
			constexpr uint32_t watched[2]{ 10 * 64 + 11, 10 * 64 + 12 };
			std::array<float, 2> shown{ 255, 255 };
			std::array<uint8_t, 2> target{ open, open };
			for (int frame = 0; frame < 15 * fps; ++frame) {
				const float now = static_cast<float>(frame) / fps;
				Cell        cell;
				// The cell has 10 meshes, then 15, which it keeps.
				const uint32_t meshes = a_hadPartial && now < 0.2f ? 10u : 15u;
				if (schedule.Pick(now, 0, 0, cell) && schedule.Walked(cell, meshes, now)) {
					const bool settled = schedule.Settled(cell);
					auto       tile = tileAt(now, meshes == 15);
					std::vector<Place> places;
					SceneTops::ListChanges(held.get(), heldSettled, *tile, [&](uint32_t i, bool a_guessed) {
						places.push_back({ static_cast<int32_t>(i % SceneTops::kPoints), static_cast<int32_t>(i / SceneTops::kPoints), a_guessed });
					});
					held = std::move(tile);
					heldSettled = settled;
					ShelterTransition::TakeChanges(*window, checked, places);
					if (settled && a_seen[0].settledAt < 0) { a_seen[0].settledAt = now; }
				}
				std::array<bool, 2> jumped{};
				window->ReadCells(Window::kTotal, [&](uint32_t a_i, int32_t a_x, int32_t a_y) {
					if (!held || SceneTops::CellOf(a_x, a_y) != Cell{ 0, 0 }) { return Reading::kLater; }
					const bool valued = checked[a_i];
					checked[a_i] = true;
					for (size_t w = 0; w < 2; ++w) {
						const uint32_t i = a_y * SceneTops::kPoints + a_x;
						if (i != watched[w]) { continue; }
						target[w] = held->points[i].object ? floor : open;
						if (ShelterTransition::ShowsAtOnce(valued, a_snap, false)) {
							jumped[w] = shown[w] != target[w];
							shown[w] = target[w];
						}
					}
					return Reading::kKnown;
				});
				for (size_t w = 0; w < 2; ++w) {
					ShelterTransition::Advance(shown[w], target[w], ShelterTransition::Alpha(1.0f / fps));
					a_seen[w].jumps += jumped[w];
					const auto now8 = static_cast<uint8_t>(shown[w] + 0.5f);
					a_seen[w].between += now8 != open && now8 != floor;
				}
			}
			Require(std::abs(shown[0] - open) < 1 && std::abs(shown[1] - floor) < 1, "Every point must end at what the cell says last");
		};
		for (const bool partial : { true, false }) {
			std::array<Seen, 2> seen{};
			run(true, partial, seen);
			// Point 0 gets its floor with the whole cell and loses it at 6 s; point 1 gets one at 6 s.
			Require(seen[0].jumps == 1, std::format("What the whole cell says must show at once, {} ({} jumps)", partial ? "after a first guess too" : "drawn whole", seen[0].jumps));
			Require(seen[0].between > fps / 4 && seen[1].jumps == 0 && seen[1].between > fps / 4, "What changes in a cell already known must fade");
			Require(seen[0].between <= seen[1].between + 2, std::format("Only the later change may fade ({} and {} frames)", seen[0].between, seen[1].between));
			std::array<Seen, 2> off{};
			run(false, partial, off);
			Require(off[0].jumps == 0 && off[0].between > seen[0].between + fps / 4, "With the snap off everything must fade");
		}
		std::puts("PASS settling: a guess from a cell still loading is put right in one frame, later changes fade, all fades with the snap off");
	}

	void TestSettledComesBack(Device& a_device)
	{
		HeightCapture capture;
		std::string   error;
		Require(capture.Create(a_device.device.Get(), error), error);
		for (const auto& [x, settled] : { std::pair{ 1, false }, { 2, true }, { 3, false }, { 4, true } }) {
			capture.Begin({ x, 0 }, 0, { a_device.Quad(1, false, Flat(512, 512, 1024, 1024, 20)) }, { { 0x10, false } }, settled);
			const auto tiles = Drawn(a_device, capture);
			Only(tiles);
			Require(tiles[0].cell == Cell{ x, 0 } && tiles[0].settled == settled, "A tile must say whether its cell was all there");
		}
		std::puts("PASS a tile says whether its cell had finished loading");
	}

	void Timing(Device& a_device)
	{
		HeightCapture capture;
		std::string   error;
		Require(capture.Create(a_device.device.Get(), error), error);
		std::vector<std::byte> heights(512 * 2048), objects(512 * 1024);
		std::mt19937           rng(9);
		auto                   tile = std::make_unique<SceneTops::Tile>();
		for (int i = 0; i < 60; ++i) { tile->objects.push_back({ static_cast<uint32_t>(i), i % 6 == 0 }); }
		for (uint32_t y = 0; y < 512; ++y) {
			for (uint32_t x = 0; x < 512; ++x) {
				const float    height = static_cast<float>(rng() % 1000);
				const uint16_t object = static_cast<uint16_t>((x / 40 + y / 50 * 13) % 90);
				std::memcpy(&heights[y * 2048 + x * 4], &height, 4);
				std::memcpy(&objects[y * 1024 + x * 2], &object, 2);
			}
		}
		const auto  started = std::chrono::steady_clock::now();
		constexpr int rounds = 200;
		uint64_t    sum = 0;
		for (int i = 0; i < rounds; ++i) {
			SceneTops::Reduce({ heights.data(), 2048, objects.data(), 1024 }, *tile);
			sum += tile->quarters.size();
		}
		std::printf("Reducing a tile: %.3f ms (%llu road points)\n", std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count() / rounds,
			static_cast<unsigned long long>(sum / rounds));

		using Window = ShelterQueue::Window<256>;
		auto window = std::make_unique<Window>();
		window->Start(true, Window::kTotal);
		const auto known = [](uint32_t, int32_t, int32_t) { return ShelterQueue::Reading::kKnown; };
		window->Move(0, 0, [](uint32_t, float) {});
		window->ReadCells(~0u, known);
		const auto moving = std::chrono::steady_clock::now();
		for (int i = 1; i <= rounds; ++i) {
			window->Move(i, i / 2, [](uint32_t, float) {});
			window->ReadCells(~0u, known);
		}
		std::printf("Moving the window a cell and reading its edge: %.3f ms\n", std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - moving).count() / rounds);
	}
}

int main()
{
	try {
		TestVertexDescriptions();
		TestJudging();
		TestSchedule();
		TestFirstDrawings();
		TestLookingAhead();
		TestWindowFindsAll();
		TestPlay();
		TestSettling();
		Device device;
		TestTile(device);
		TestSettledComesBack(device);
		TestManyMeshes(device);
		TestStateKept(device);
		Timing(device);
		if (device.messages) {
			const auto count = device.messages->GetNumStoredMessages();
			for (UINT64 i = 0; i < count; ++i) {
				SIZE_T bytes = 0;
				device.messages->GetMessage(i, nullptr, &bytes);
				std::vector<char> storage(bytes);
				auto*             message = reinterpret_cast<D3D11_MESSAGE*>(storage.data());
				if (SUCCEEDED(device.messages->GetMessage(i, message, &bytes)) && message->Severity <= D3D11_MESSAGE_SEVERITY_WARNING) {
					throw std::runtime_error(std::string("The device complained: ") + message->pDescription);
				}
			}
			std::puts("PASS no complaint from the debug layer");
		}
		std::puts("ALL PASS");
		return 0;
	} catch (const std::exception& e) {
		std::printf("FAIL %s\n", e.what());
		return 1;
	}
}
