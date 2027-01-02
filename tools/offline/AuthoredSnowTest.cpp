// SPDX-License-Identifier: GPL-3.0-only
#include <d3d11.h>
#include <d3dcompiler.h>
#include <wrl/client.h>

#include <array>
#include <cmath>
#include <cstdio>
#include <memory>
#include <random>
#include <stdexcept>
#include <string>
#include <vector>

#include "AuthoredSnowMath.h"
#include "BoundsLedger.h"
#include "MeshSnowSurface.h"
#include "SnowMarkDepth.h"
using Microsoft::WRL::ComPtr;
void Require(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}

namespace {
    constexpr int kTexels = 8;
    constexpr float kBand = 64.0f;

    float Height(int x, int y) { return 1.0f + float(x * x) + 3.0f * float(y * y); }

    float Code(int x, int y) {
        using namespace MeshSnowSurface;
        if (x == 5 && y == 5) return Encode(Kind::kMesh, 300.0f);
        if (x == 1 && y == 6) return 0.0f;
        return x < 4 ? Encode(Kind::kGround, 100.0f) : Encode(Kind::kMesh, 100.0f);
    }

    float Expected(float u, float v, float z, bool land) {
        const float tx = u * kTexels - 0.5f, ty = v * kTexels - 0.5f;
        const int i = int(std::floor(tx)), j = int(std::floor(ty));
        const float fx = tx - float(i), fy = ty - float(j);
        const auto at = [&](int x, int y) {
            x &= kTexels - 1;
            y &= kTexels - 1;
            return Height(x, y) * MeshSnowSurface::Weight(Code(x, y), z, kBand, land);
        };
        const float top = at(i, j) + (at(i + 1, j) - at(i, j)) * fx;
        const float bottom = at(i, j + 1) + (at(i + 1, j + 1) - at(i, j + 1)) * fx;
        return top + (bottom - top) * fy;
    }
    // A shape as the engine keeps it: counted, with a world radius it works out from the shape's own.
    struct Shape : std::enable_shared_from_this<Shape> {
        Shape(float model, float scale) : model(model), scale(scale) { Place(); }
        void Place() { world = model * scale; }
        float model, scale, world{};
    };
    struct ShapeAccess {
        static BoundsLedger::Radii Read(const Shape& s) { return {s.model, s.world}; }
        static float Scale(const Shape& s) { return s.scale; }
        static void Write(Shape& s, const BoundsLedger::Radii& r) {
            s.model = r.model;
            s.world = r.world;
        }
        static bool Shared(const Shape& s) { return s.weak_from_this().use_count() > 1; }
    };

    // The wider bounds: one pad and no more however often a shape is met or its bound worked out again, its own
    // radii back bit for bit, no shape kept alive or read after it is gone, and checks that see the own radii.
    void TestWiderBounds() {
        using namespace BoundsLedger;
        using Shapes = Ledger<std::shared_ptr<Shape>, ShapeAccess>;
        const auto land = [](std::initializer_list<const void*> shapes) { return InUse{shapes, {}, {}}; };
        const auto meshes = [](std::initializer_list<const void*> shapes) { return InUse{{}, {}, shapes}; };
        constexpr float raise = 35.0f;
        const float pad = Pad(true, true, raise);
        Require(pad == raise + 8.0f && Pad(true, true, -5.0f) == 8.0f && Pad(true, false, raise) == 8.0f && Pad(false, true, raise) == 0.0f,
                "the pad is the snow's height and a little over, and nothing when switched off");

        size_t checked = 0;
        for (const float scale : {0.5f, 1.0f, 3.0f}) {
            for (const float radius : {0.37f, 21.3f, 1448.1547f, 4090.7f}) {
                Shapes ledger;
                const auto shape = std::make_shared<Shape>(radius, scale);
                const auto other = std::make_shared<Shape>(radius, scale);
                const Radii own{shape->model, shape->world};
                float now = pad;
                for (int frame = 0; frame < 1000; ++frame) {
                    for (int again = 0; again < 3; ++again) ledger.Add(shape, Kind::kLand);
                    if (frame % 3 == 1) shape->Place();
                    if (frame % 7 == 2) shape->model = own.model;
                    if (frame % 11 == 3) { shape->model = own.model; shape->Place(); }
                    if (frame == 500) now = Pad(true, true, 80.0f);
                    ledger.Update(now, land({shape.get()}));
                    Require(std::abs(shape->world - own.world - now) < 0.01f + 2e-6f * own.world &&
                                std::abs((shape->model - own.model) * scale - now) < 0.01f + 2e-6f * own.world,
                            "a shape reaches one pad further, never two");
                    const auto seen = ledger.Own(*shape);
                    Require(std::abs(seen.model - own.model) < 0.01f && std::abs(seen.world - own.world) < 0.01f,
                            "the checks must go on seeing a shape's own radii");
                }
                Require(ledger.Size() == 1 && ledger.Own(*other) == own, "a shape is held once, and one not held reads as it is");
                // Snow lifted straight up off any point of the shape stays inside.
                for (int i = 0; i < 360; ++i) {
                    const float angle = float(i) * 0.0174533f, x = own.world * std::cos(angle), z = own.world * std::sin(angle);
                    Require(std::hypot(x, z + 80.0f) <= shape->world, "raised snow stays inside the wider bound");
                }
                ledger.Release();
                Require(Radii{shape->model, shape->world} == own && ledger.Size() == 0 && shape.use_count() == 1,
                        "switched off, a shape has its own radii back bit for bit");
                ++checked;
            }
        }

        // A mesh just small enough to be taken stays so, and a held one is known again by its bound.
        constexpr float most = 4096.0f, tolerance = 0.05f;
        {
            Shapes ledger;
            const auto mesh = std::make_shared<Shape>(4090.0f, 1.0f);
            ledger.Add(mesh, Kind::kMesh);
            ledger.Update(pad, meshes({mesh.get()}));
            Require(mesh->world > most && ledger.Own(*mesh).world <= most, "the size limit is held to a mesh's own radius");
            for (int i = 0; i < 1000; ++i) {
                mesh->Place();
                Require(std::abs(ledger.Own(*mesh).world - 4090.0f) <= tolerance, "a mesh is known again by its own bound");
                ledger.Update(pad, meshes({mesh.get()}));
            }
            ledger.Update(pad, land({mesh.get()}));
            Require(ledger.Size() == 0 && mesh->world == 4090.0f, "a mesh that no longer takes prints is let go of");
        }

        // Shapes that go: a cell let go of, a shape the game has dropped, one at the address of another.
        {
            Shapes ledger;
            auto kept = std::make_shared<Shape>(100.0f, 1.0f), left = std::make_shared<Shape>(200.0f, 1.0f);
            auto dropped = std::make_shared<Shape>(300.0f, 1.0f);
            for (const auto& shape : {kept, left, dropped}) ledger.Add(shape, Kind::kLand);
            ledger.Update(pad, land({kept.get(), left.get(), dropped.get()}));
            const std::weak_ptr<Shape> gone = dropped;
            const void* const goneAt = dropped.get();
            dropped.reset();
            Require(!gone.expired(), "a shape in the ledger is there to be read");
            // The land of a cell that has gone, which the game goes on holding in a cache.
            const std::vector<std::shared_ptr<Shape>> cache{left, left};
            ledger.Update(pad, land({kept.get(), goneAt}));
            Require(gone.expired() && ledger.Size() == 1, "a shape only the ledger holds is let go of");
            Require(left->model == 200.0f && left->world == 200.0f && left.use_count() == 3 && !ledger.Has(left.get()) &&
                        kept->world == 100.0f + pad,
                    "land whose cell has gone has its own radii back and is let go of, whoever else holds it");
            ledger.Add(left, Kind::kLand);
            for (int frame = 0; frame < 3; ++frame) {
                ledger.Update(pad, InUse{{kept.get()}, {left.get()}, {}});
                Require(left->world == 200.0f + pad, "land still being drawn stays wider");
            }
            ledger.Update(pad, land({kept.get()}));
            Require(left->world == 200.0f && ledger.Size() == 1, "and no longer once it is not drawn");
            ledger.Add(left, Kind::kLand);
            ledger.Update(pad, land({kept.get(), left.get()}));
            Require(left->world == 200.0f + pad && left->model == 200.0f + pad, "and is widened by one pad when it is back");

            alignas(Shape) std::byte place[sizeof(Shape)];
            const auto put = [&](float radius) {
                return std::shared_ptr<Shape>(new (place) Shape(radius, 1.0f), [](Shape* shape) { shape->~Shape(); });
            };
            auto first = put(500.0f);
            const auto here = land({kept.get(), left.get(), first.get()});
            ledger.Add(first, Kind::kLand);
            ledger.Update(pad, here);
            first.reset();
            ledger.Update(pad, here);
            const auto second = put(70.0f);
            ledger.Add(second, Kind::kLand);
            ledger.Update(pad, here);
            Require(second->world == 70.0f + pad && second->model == 70.0f + pad, "a new shape at an old address starts from its own radii");
            ledger.Release();
            Require(second->world == 70.0f && kept->world == 100.0f && left->world == 200.0f, "and gets those back");
        }
        std::printf("PASS wider bounds: %zu shapes, 1000 frames each at one pad, own radii back bit for bit, gone shapes let go of\n", checked);
    }

    // A shape whose scale changes while it is wider: its world radius is worked out from the wider model at the new
    // scale, at once or some frames late, and by its size alone can pass for the shape's own.
    void TestRescaledBounds() {
        using namespace BoundsLedger;
        const auto follow = [](float own, float pad, const std::vector<float>& scales, int late) {
            Ledger<std::shared_ptr<Shape>, ShapeAccess> ledger;
            const auto shape = std::make_shared<Shape>(own, scales.front());
            const InUse inUse{{shape.get()}, {}, {}};
            ledger.Add(shape, Kind::kLand);
            ledger.Update(pad, inUse);
            for (const float scale : scales) {
                shape->scale = scale;
                for (int frame = 0; frame < late + 3; ++frame) {
                    if (frame == late) shape->Place();
                    if (frame >= late) {
                        const auto seen = ledger.Own(*shape);
                        if (seen.world != own * scale || seen.model != own) return false;
                    }
                    ledger.Update(pad, inUse);
                    if (frame >= late && (!Same(shape->world, own * scale + pad) || !Same(shape->model * scale, own * scale + pad))) return false;
                }
            }
            ledger.Release();
            return shape->model == own && shape->world == own * scales.back();
        };
        Require(follow(43.0f, 43.0f, {1.0f, 0.5f, 0.25f}, 0), "43 wide with a pad of 43, at half and then a quarter of its scale");
        Require(follow(86.0f, 43.0f, {1.0f, 0.5f, 0.25f, 1.0f}, 1), "86 wide with a pad of 43, its world radius a frame late");
        // So small a change that the new radius passes for the one before, and only the new one is past the size limit.
        constexpr float most = 4096.0f, hair = 1.00001f, grown = most * hair;
        Require(grown > most && Same(grown, most), "the change is one that Same does not tell");
        for (const int late : {0, 1, 2}) {
            Require(follow(most, 43.0f, {1.0f, hair}, late) && follow(most, 43.0f, {1.0f, hair, 1.0f, hair}, late),
                    "a hair's change of scale is a change of the own radius");
            // Late, the radius of before is not told apart from a new one in the first of these and is in the second.
            Require(follow(100.0f, 520.0f, {1.0f, 1.00002f}, late) && follow(100.0f, 520.0f, {1.0f, 1.00005f}, late),
                    "and stays one while the world radius is still the one of before");
        }
        for (const bool off : {true, false}) {
            Ledger<std::shared_ptr<Shape>, ShapeAccess> ledger;
            const auto mesh = std::make_shared<Shape>(most, 1.0f);
            const InUse inUse{{}, {}, {mesh.get()}};
            ledger.Add(mesh, Kind::kMesh);
            ledger.Update(43.0f, inUse);
            Require(ledger.Own(*mesh).world == most, "a mesh at the size limit is within it");
            mesh->scale = hair;
            mesh->Place();
            for (int frame = 0; frame < 5; ++frame) {
                Require(ledger.Own(*mesh).world > most, "a hair larger, it is past the limit in every frame");
                ledger.Update(43.0f, inUse);
            }
            if (off) ledger.Release();
            else ledger.Update(43.0f, InUse{});
            Require(mesh->model == most && mesh->world == grown, "and has the radius of its new scale back at once, to the bit");
        }
        std::mt19937 random(11);
        const auto   between = [&](float low, float high) { return std::uniform_real_distribution<float>(low, high)(random); };
        int          chance = 0;
        for (int i = 0; i < 2000; ++i) {
            const float own = between(5.0f, 3000.0f), pad = between(8.0f, 520.0f);
            std::vector<float> scales{between(0.1f, 4.0f)};
            for (int step = 0; step < 6; ++step) {
                const float last = scales.back(), passes = own * last / (own + pad / last);
                // Every other time the scale at which the wider model works out to the shape's own radius.
                const bool meant = step % 2 == 0 && passes > 0.05f;
                scales.push_back(meant ? passes : step == 3 || step == 5 ? last * between(0.99985f, 1.00015f) : between(0.1f, 4.0f));
                chance += meant;
            }
            Require(follow(own, pad, scales, i % 3), "any scale after any other keeps one pad and gives the own radii back");
        }
        std::printf("PASS rescaled bounds: 2000 shapes through 7 scales each, own radii known to the bit, %d times to where the wider radius passes for the own\n", chance);
    }
}

int main() {
    try {
        TestWiderBounds();
        TestRescaledBounds();
        using namespace AuthoredSnowMath;
        Require(std::abs(SnowMarkDepth::Resolve(4.7f, 35.0f, 0.5f) - 17.5f) < 1e-4f,
                "mesh and full terrain snow use identical trench depth");
        Require(SnowMarkDepth::Resolve(20.0f, 35.0f, 0.5f) == 20.0f &&
                    SnowMarkDepth::Resolve(4.7f, 0.0f, 0.5f) == 4.7f &&
                    SnowMarkDepth::Resolve(4.7f, 35.0f, 0.5f, 0.0f) == 4.7f,
                "profile depth, disabled blanket, and sink limits");
        std::puts("PASS shared terrain/mesh snow trench depth and ordinary-depth fallback");

        Require(Matches("Roof_NMN_aSnow_01") && Matches("nmn_asnow") && !Matches("SnowRoof"), "shape recognition");
        Require(MatchesTexture("textures\\landscape\\Snow01.dds", "landscape\\snow"), "snow diffuse");
        Require(MatchesTexture("Textures/Landscape/SNOW02.dds", "landscape\\snow"), "forward slashes and case");
        Require(MatchesTexture("textures\\mymod\\drift.dds", "landscape\\snow, mymod\\drift"), "second piece");
        Require(!MatchesTexture("textures\\dungeons\\RidgedStone05.dds", "landscape\\snow"), "stone is not snow");
        Require(!MatchesTexture("textures\\landscape\\Snow01.dds", ""), "an empty list matches nothing");
        Require(!MatchesTexture("textures\\landscape\\Snow01.dds", " , "), "blank pieces match nothing");
        Require(MatchesTexture("textures\\landscape\\Snow01.dds", "landscape\\snow0") &&
                    MatchesTexture("textures\\landscape\\snow02.dds", "landscape\\snow0") &&
                    !MatchesTexture("textures\\landscape\\SnowRocks01.dds", "landscape\\snow0"),
                "the default takes snow and leaves out snow rocks");
        std::puts("PASS snow mesh names and diffuse texture pieces");

        Triangle roof{{0, 0, 100}, {10, 0, 120}, {0, 10, 100}};
        float z{}, gx{}, gy{};
        Require(Height(roof, 2, 2, z, gx, gy) && std::abs(z - 104) < 1e-4f && std::abs(gx - 2) < 1e-4f &&
                    std::abs(gy) < 1e-4f,
                "sloping triangle plane");
        Require(!Height(roof, 9, 9, z, gx, gy), "outside triangle");
        Require(!Height({{0, 0, 0}, {0, 0, 10}, {0, 10, 0}}, 0, 0, z, gx, gy), "vertical wall");
        Require(!Height({{0, 0, 0}, {0, 0, 0}, {0, 0, 0}}, 0, 0, z, gx, gy), "degenerate triangle");
        Require(Contact(104, 100, 8) && !Contact(120, 100, 8) && !Contact(NAN, 100, 8),
                "contact clearance/airborne/invalid");
        std::puts("PASS finite triangle contacts, slope, walls, and airborne rejection");

        Require(std::abs(FloorDepth(12.25f, 104, 100) - 4) < 1e-5f, "print stops at the walkway");
        Require(std::abs(FloorDepth(2.1f, 104, 100) - 2.1f) < 1e-5f, "deep snow keeps the profile depth");
        Require(FloorDepth(12.25f, 100.2f, 100.2f) == 0.0f, "drift collision: rim only");
        Require(FloorDepth(12.25f, 98, 100) == 0.0f && FloorDepth(-3, 104, 100) == 0.0f, "never a raise");
        Require(FloorDepth(NAN, 104, 100) == 0.0f && FloorDepth(4, 104, INFINITY) == 0.0f, "invalid input");
        std::puts("PASS mesh prints stop at the floor the actor stands on");

        Require(ModelKey(" Meshes/Architecture\\Windhelm\\WHPrisonWall01.NIF ") ==
                    "architecture\\windhelm\\whprisonwall01.nif" &&
                    ModelKey("Data\\Meshes\\a\\b.nif") == "a\\b.nif" && ModelKey("x.nif") == "x.nif",
                "model keys: case, slashes, Data and Meshes prefixes");
        ModelList list;
        Require(AddListed("nsutr\\walk.nif, architecture/windhelm/wall.nif:Snow|SnowWalkway, rocks\\drift.nif:*, ,"
                          " empty.nif:",
                          list) == 4,
                "four entries read, blanks skipped");
        const auto& walk = list["nsutr\\walk.nif"];
        const auto& wall = list["architecture\\windhelm\\wall.nif"];
        const auto& drift = list["rocks\\drift.nif"];
        Require(walk.texture && !walk.all && walk.shapes.empty(), "a bare path takes its snow-textured shapes");
        Require(!wall.texture && wall.shapes.size() == 2 && wall.shapes[1] == "snowwalkway", "named shapes");
        Require(drift.all, "* takes every shape");
        Require(list["empty.nif"].texture, "an empty name list falls back to the texture rule");
        Require(Selects(walk, "Anything", true) && !Selects(walk, "Snow", false), "texture rule");
        Require(Selects(wall, "SNOW", false) && Selects(wall, "SnowWalkway:3", false) && !Selects(wall, "Wall", true) &&
                    !Selects(wall, "Snowy", false),
                "names: any case, exporter suffix, no partial match, texture ignored");
        Require(Selects(drift, "Rock", false), "every shape");
        AddListed("rocks\\drift.nif:Extra, nsutr\\walk.nif:Snow", list);
        Require(list.size() == 4 && drift.all && walk.texture && walk.shapes.size() == 1, "later files add to an entry");
        Require(!walk.through && !drift.through, "the floor holds unless a list says PressThrough");
        Require(AddListed("nsutr\\walk.nif, streets\\skin.nif", list, true) == 2 && walk.through &&
                    list["streets\\skin.nif"].through && list["streets\\skin.nif"].texture,
                "PressThrough marks its entries");
        AddListed("nsutr\\walk.nif", list);
        Require(walk.through && !drift.through, "a model listed once with PressThrough keeps it");
        std::puts("PASS CitySnow.ini entries: paths, shape names, *, texture rule, merging, PressThrough");

        ModelList city;
        size_t through = 0;
        std::vector<std::string> warnings;
        const size_t read = ParseCityText("\xEF\xBB\xBF; Windhelm\r\n"
                                          "PressThrough = 1\r\n"
                                          "Meshes=\r\n"
                                          "example01.nif,\r\n"
                                          "example02.nif,\r\n"
                                          "\r\n"
                                          "; the third\r\n"
                                          "example03.nif:snow1,\r\n"
                                          "example01.nif:snow1|snow2|snow3\r\n"
                                          "PressThrough = 0\r\n"
                                          "Meshes=\r\n"
                                          "example04.nif,\r\n"
                                          "example05.nif, ; a note\r\n"
                                          "example06.nif:snow1,\r\n"
                                          "example071.nif:snow1|snow2|snow3\r\n"
                                          "[Old style]\r\n"
                                          "stray.nif\r\n"
                                          "Meshes = one.nif, two.nif:Snow\n"
                                          "Colour = red\r\n"
                                          "after.nif",
                                          city, through, warnings);
        Require(read == 10 && through == 4 && city.size() == 9, "ten entries, four pressing through, nine models");
        const auto& first = city["example01.nif"];
        Require(first.through && first.texture && first.shapes.size() == 3 && first.shapes[2] == "snow3",
                "a model listed twice in one list merges");
        Require(city["example03.nif"].through && !city["example03.nif"].texture &&
                    city["example03.nif"].shapes.size() == 1,
                "a named shape below Meshes=");
        Require(!city["example04.nif"].through && !city["example071.nif"].through && city["example071.nif"].shapes.size() == 3,
                "PressThrough = 0 holds for the next list");
        Require(!city["one.nif"].through && city["two.nif"].shapes.size() == 1 && !city.contains("stray.nif") &&
                    !city.contains("after.nif"),
                "a [section] starts over; the one-line form still reads");
        Require(warnings.size() == 3, "warned: a line under no list, an unknown key, a line after it");
        std::puts("PASS CitySnow.ini file: Meshes= lists over several lines, PressThrough order, comments, old form");

        std::vector<Triangle> faces;
        for (int y = 0; y < 40; ++y)
            for (int x = 0; x < 40; ++x) {
                const float x0 = x * 50.0f, y0 = y * 50.0f, x1 = x0 + 50, y1 = y0 + 50;
                faces.push_back({{x0, y0, 10}, {x1, y0, 10}, {x0, y1, 10}});
                faces.push_back({{x1, y0, 10}, {x1, y1, 10}, {x0, y1, 10}});
            }
        FaceGrid grid;
        grid.Build(faces, 0, 0, 2000, 2000);
        Require(grid.width <= 64 && grid.height <= 64 && grid.cell >= 32, "grid bounds");
        size_t tested = 0, most = 0;
        for (float y = 1; y < 2000; y += 37)
            for (float x = 1; x < 2000; x += 41) {
                bool hit = false;
                size_t count = 0;
                grid.ForEach(x, y, [&](uint32_t i) {
                    ++count;
                    hit |= Height(faces[i], x, y, z, gx, gy);
                });
                Require(hit, "a point on the plane found no face");
                most = std::max(most, count);
                ++tested;
            }
        Require(most < 64, "a contact still tests a large part of the mesh");
        bool outside = false;
        grid.ForEach(-50, 100, [&](uint32_t) { outside = true; });
        grid.ForEach(100, 2100, [&](uint32_t) { outside = true; });
        Require(!outside, "a point off the mesh visited faces");
        std::vector<Triangle> huge{{{0, 0, 0}, {7500, 0, 0}, {0, 7500, 0}}, {{7500, 0, 0}, {7500, 7500, 0}, {0, 7500, 0}}};
        FaceGrid wide;
        wide.Build(huge, 0, 0, 7500, 7500);
        bool found = false;
        wide.ForEach(7400, 7400, [&](uint32_t i) { found |= Height(huge[i], 7400, 7400, z, gx, gy); });
        Require(found, "a face spanning the whole grid was lost");
        std::printf("PASS face grid: %zu points on 3,200 faces, at most %zu tested each; spanning faces kept\n", tested,
                    most);

        {
            using namespace MeshSnowSurface;
            Require(KindOf(0.0f) == Kind::kNone && KindOf(Encode(Kind::kGround, -30000.0f)) == Kind::kGround &&
                        KindOf(Encode(Kind::kGround, 30000.0f)) == Kind::kGround &&
                        KindOf(Encode(Kind::kMesh, -30000.0f)) == Kind::kMesh &&
                        KindOf(Encode(Kind::kMesh, 30000.0f)) == Kind::kMesh,
                    "surface kinds over the world's height range");
            Require(std::abs(HeightOf(Encode(Kind::kMesh, 1234.5f)) - 1234.5f) < 0.26f &&
                        std::abs(HeightOf(Encode(Kind::kGround, -987.25f)) + 987.25f) < 0.13f,
                    "surface heights survive the encoding");
            const float ground = Encode(Kind::kGround, 100), mesh = Encode(Kind::kMesh, 100);
            Require(!Differ(ground, Encode(Kind::kGround, 900), kBand), "two land dents never differ");
            Require(!Differ(ground, mesh, kBand) && Differ(mesh, Encode(Kind::kMesh, 300), kBand) &&
                        Differ(mesh, 0.0f, kBand) && !Differ(0.0f, ground, kBand),
                    "surfaces differ by height only when a mesh is involved");
            Require(Weight(0.0f, 100, kBand, true) == 1 && Weight(0.0f, 100, kBand, false) == 0 &&
                        Weight(ground, 900, kBand, true) == 1 && Weight(Encode(Kind::kMesh, 300), 100, kBand, true) == 0 &&
                        Weight(mesh, 140, kBand, false) == 1 && Weight(mesh, 170, kBand, false) == 0 &&
                        Weight(mesh, 156, kBand, false) > 0 && Weight(mesh, 156, kBand, false) < 1,
                    "surface weights for the land and for meshes");
            std::puts("PASS surface codes: kinds, heights, which surfaces differ, and weights");
        }

        ComPtr<ID3D11Device> device;
        ComPtr<ID3D11DeviceContext> ctx;
        Require(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION,
                                            &device, nullptr, &ctx)),
                "WARP device");
        std::string source = MeshSnowSurface::hlsl;
        source += R"(
Texture2D<float> Heights : register(t0);
Texture2D<float> Surfaces : register(t1);
SamplerState Linear : register(s0);
StructuredBuffer<float4> Queries : register(t2);
RWStructuredBuffer<float2> Output : register(u0);
[numthreads(1,1,1)] void main(uint3 id : SV_DispatchThreadID) {
 const float4 q = Queries[id.x];
 Output[id.x] = float2(GatedField(Heights, Surfaces, Linear, q.xy, 8.0f, q.z, 64.0f, q.w > 0.5f),
  Heights.SampleLevel(Linear, q.xy, 0));
}
)";
        ComPtr<ID3DBlob> code, errors;
        const auto hr =
            D3DCompile(source.data(), source.size(), nullptr, nullptr, nullptr, "main", "cs_5_0", 0, 0, &code, &errors);
        if (FAILED(hr)) {
            if (errors) std::printf("%s", static_cast<const char*>(errors->GetBufferPointer()));
            throw std::runtime_error("gated field shader compile");
        }
        ComPtr<ID3D11ComputeShader> shader;
        Require(SUCCEEDED(device->CreateComputeShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &shader)),
                "shader creation");

        std::array<float, kTexels * kTexels> heights{}, codes{};
        for (int y = 0; y < kTexels; ++y)
            for (int x = 0; x < kTexels; ++x) {
                heights[y * kTexels + x] = Height(x, y);
                codes[y * kTexels + x] = Code(x, y);
            }
        const auto texture = [&](const float* data, ComPtr<ID3D11ShaderResourceView>& view) {
            D3D11_TEXTURE2D_DESC desc{};
            desc.Width = desc.Height = kTexels;
            desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
            desc.Format = DXGI_FORMAT_R32_FLOAT;
            desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
            D3D11_SUBRESOURCE_DATA initial{data, kTexels * sizeof(float), 0};
            ComPtr<ID3D11Texture2D> t;
            Require(SUCCEEDED(device->CreateTexture2D(&desc, &initial, &t)) &&
                        SUCCEEDED(device->CreateShaderResourceView(t.Get(), nullptr, &view)),
                    "test texture");
        };
        ComPtr<ID3D11ShaderResourceView> heightView, codeView;
        texture(heights.data(), heightView);
        texture(codes.data(), codeView);

        struct Query {
            float u, v, z, land;
        };
        std::vector<Query> queries;
        for (const float land : {1.0f, 0.0f})
            for (const float z : {100.0f, 150.0f, 300.0f})
                for (const auto& [u, v] : std::initializer_list<std::pair<float, float>>{
                         {0.23f, 0.31f}, {0.47f, 0.52f}, {0.61f, 0.66f}, {0.70f, 0.72f}, {0.19f, 0.83f},
                         {0.97f, 0.05f}, {0.53f, 0.13f}})
                    queries.push_back({u, v, z, land});
        D3D11_BUFFER_DESC qd{};
        qd.ByteWidth = UINT(queries.size() * sizeof(Query));
        qd.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        qd.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
        qd.StructureByteStride = sizeof(Query);
        D3D11_SUBRESOURCE_DATA qi{queries.data(), 0, 0};
        ComPtr<ID3D11Buffer> queryBuffer, outBuffer, readBuffer;
        Require(SUCCEEDED(device->CreateBuffer(&qd, &qi, &queryBuffer)), "query buffer");
        ComPtr<ID3D11ShaderResourceView> queryView;
        Require(SUCCEEDED(device->CreateShaderResourceView(queryBuffer.Get(), nullptr, &queryView)), "query view");
        D3D11_BUFFER_DESC od{};
        od.ByteWidth = UINT(queries.size() * 2 * sizeof(float));
        od.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
        od.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
        od.StructureByteStride = 2 * sizeof(float);
        Require(SUCCEEDED(device->CreateBuffer(&od, nullptr, &outBuffer)), "output buffer");
        ComPtr<ID3D11UnorderedAccessView> outView;
        Require(SUCCEEDED(device->CreateUnorderedAccessView(outBuffer.Get(), nullptr, &outView)), "output view");
        od.BindFlags = 0;
        od.MiscFlags = 0;
        od.Usage = D3D11_USAGE_STAGING;
        od.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        Require(SUCCEEDED(device->CreateBuffer(&od, nullptr, &readBuffer)), "readback buffer");
        D3D11_SAMPLER_DESC sd{};
        sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
        sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_WRAP;
        sd.MaxLOD = D3D11_FLOAT32_MAX;
        ComPtr<ID3D11SamplerState> sampler;
        Require(SUCCEEDED(device->CreateSamplerState(&sd, &sampler)), "sampler");

        ID3D11ShaderResourceView* views[]{heightView.Get(), codeView.Get(), queryView.Get()};
        ctx->CSSetShader(shader.Get(), nullptr, 0);
        ctx->CSSetShaderResources(0, 3, views);
        ctx->CSSetSamplers(0, 1, sampler.GetAddressOf());
        ctx->CSSetUnorderedAccessViews(0, 1, outView.GetAddressOf(), nullptr);
        ctx->Dispatch(UINT(queries.size()), 1, 1);
        ctx->CopyResource(readBuffer.Get(), outBuffer.Get());
        D3D11_MAPPED_SUBRESOURCE mapped{};
        Require(SUCCEEDED(ctx->Map(readBuffer.Get(), 0, D3D11_MAP_READ, 0, &mapped)), "map output");
        const auto* out = static_cast<const float*>(mapped.pData);
        float worst = 0;
        for (size_t i = 0; i < queries.size(); ++i) {
            const auto& q = queries[i];
            const float expected = Expected(q.u, q.v, q.z, q.land > 0.5f);
            const float gated = out[i * 2], plain = out[i * 2 + 1];
            const float tolerance = (q.land > 0.5f && gated == plain) ? 0.02f * std::max(1.0f, std::abs(expected)) : 1e-3f;
            if (std::abs(gated - expected) > tolerance) {
                std::printf("query %zu uv (%.2f, %.2f) z %.0f land %.0f: gated %.4f expected %.4f plain %.4f\n", i,
                            q.u, q.v, q.z, q.land, gated, expected, plain);
                ctx->Unmap(readBuffer.Get(), 0);
                throw std::runtime_error("gated field differs from the CPU");
            }
            worst = std::max(worst, std::abs(gated - expected));
        }
        ctx->Unmap(readBuffer.Get(), 0);
        std::printf("PASS gated field on the GPU: %zu samples, land and mesh, gather order and weights (worst %.5f)\n",
                    queries.size(), worst);
        std::puts("ALL PASS");
        return 0;
    } catch (const std::exception& e) {
        std::printf("FAIL: %s\n", e.what());
        return 1;
    }
}
