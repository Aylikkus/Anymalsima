#include <cstdlib>
#include <fstream>

#include "world/lighting/diffuse_skylight.hpp"
#include "world/lighting/light_volume.hpp"
#include "world_fixture.hpp"

namespace {
constexpr int Side = 48;
constexpr int Base = test::SunlightFixture::BASE_Y;
constexpr TilePos Centre{24, Base + 1, 24};

// Fixed orthographic cut at eye level. Outside the loaded slabs the ground
// plane continues indefinitely. No generated obstructions or light sources.
struct Scene : test::SunlightFixture {
    std::vector<sky::Column> columns{Side * Side};
    std::vector<uint8_t> opacity = std::vector<uint8_t>(Side * Side * 32);
    sky::Column outside;

    Scene() {
        world.genSettings = WorldGenSettings::fromSeed(426);
        outside.opaque = Base;
        for (unsigned z = 0; z < 3; ++z)
            for (unsigned x = 0; x < 3; ++x)
                for (unsigned y = 0; y < 2; ++y) load({x, y, z});
        box(0, 0, 0, 47, 0, 47);
    }
    void box(int x0, int y0, int z0, int x1, int y1, int z1, int block = 1) {
        for (int z = z0; z <= z1; ++z)
            for (int y = y0; y <= y1; ++y)
                for (int x = x0; x <= x1; ++x) tile(x, y, z).block_id = block;
    }
    sky::DiffuseInputs capture() {
        const auto& blocks = assets.getStorage<Block>();
        for (int z = 0; z < Side; ++z)
            for (int x = 0; x < Side; ++x) {
                int i = z * Side + x;
                for (int y = 0; y < 32; ++y)
                    opacity[i * 32 + y] = tileOpacity(tile(x, y, z), blocks);
                columns[i] = sky::scanColumn(Base + 31, Base, [&](int y) {
                    return voxel_light::Cell(opacity[i * 32 + y - Base]);
                });
            }
        return {{},
                [this](int x, int z) {
                    return x < 0 || z < 0 || x >= Side || z >= Side
                               ? &outside
                               : &columns[z * Side + x];
                },
                [this](TilePos p) -> std::optional<voxel_light::Cell> {
                    if (p.x < 0 || p.z < 0 || p.x >= Side || p.z >= Side ||
                        p.y < Base || p.y >= Base + 32)
                        return std::nullopt;
                    return voxel_light::Cell(
                        opacity[(p.z * Side + p.x) * 32 + p.y - Base]);
                }};
    }

    // Optional PPM strips. Each pixel represents a horizontal white surface
    // under a vertical noon sun, before and after stage 3.
    void draw(std::ostream& out, sky::DiffuseSkylight& field) {
        for (int z = 0; z < Side; ++z)
            for (int panel = 0; panel < 5; ++panel)
                for (int x = 0; x < Side; ++x) {
                    const auto& t = tile(x, 1, z);
                    const float direct =
                        columns[z * Side + x].direct(Base + 1) / 15.f;
                    const float voxel = t.lightLevel.sun_exposure / 15.f;
                    const auto diffuse = field.sample({x, Base + 1, z});
                    const float levels[] = {direct, voxel, diffuse.visibility};
                    const float warm[] = {1, .97f, .91f},
                                baseline[] = {.49f, .53f, .63f},
                                cool[] = {.71f, .76f, .84f};
                    for (int c = 0; c < 3; ++c) {
                        const float daylight =
                            direct
                                ? warm[c]
                                : cool[c] *
                                      std::max(voxel,
                                               std::sqrt(diffuse.exposure()));
                        // Original voxel-only ramp on a flat top.
                        const float tSun =
                            std::clamp((voxel - .55f) / .4f, 0.f, 1.f);
                        const float original =
                            voxel * std::lerp(baseline[c], warm[c],
                                              tSun * tSun * (3 - 2 * tSun));
                        const float v = panel < 3    ? levels[panel]
                                        : panel == 3 ? original
                                                     : daylight;
                        out.put(char(t.isSolid() ? 24 : std::lround(v * 255)));
                    }
                }
    }
};
}  // namespace

TEST(diffuse_scenes) {
    std::ofstream image;
    if (const char* path = std::getenv("ANYM_DIFFUSE_PPM")) {
        image.open(path, std::ios::binary);
        CHECK(image.good());
        image << "P6\n" << Side * 5 << " " << Side * 6 << "\n255\n";
    }
    float branch = 0;
    for (std::string name :
         {"branch", "cliff", "roof", "shaft", "tunnel", "room"}) {
        Scene f;
        if (name == "branch") f.box(8, 22, 8, 40, 24, 40);
        if (name == "cliff") {
            f.box(0, 1, 0, 18, 24, 47);
            f.box(19, 13, 0, 34, 24, 47);
        }
        if (name == "roof") f.box(8, 4, 8, 40, 4, 40);
        if (name == "shaft") {
            f.box(8, 1, 8, 40, 24, 40);
            f.box(23, 1, 23, 25, 24, 25, 0);
        }
        if (name == "tunnel") {
            f.box(8, 1, 8, 40, 20, 40);
            f.box(23, 1, 23, 25, 4, 37, 0);
            f.box(25, 1, 35, 40, 4, 37, 0);
        }
        if (name == "room") {
            f.box(18, 1, 18, 30, 6, 30);
            f.box(19, 1, 19, 29, 5, 29, 0);
            f.tile(18, 2, 24).block_id = 4;
            f.tile(24, 1, 24).lightLevel.artificial_light = 15;
        }
        f.light();
        auto inputs = f.capture();
        const auto before = f.tile(24, 1, 24).lightLevel;
        CHECK(inputs.column(24, 24)->direct(Base + 1) ==
              (name == "shaft" ? 15 : 0));
        sky::DiffuseSkylight field(inputs);
        const auto s = field.sample(Centre);
        std::cout << name << " voxel " << int(before.sun_exposure)
                  << " visibility " << s.visibility << " bounce " << s.bounce
                  << "\n";
        CHECK(s.exposure() >= 0 && s.exposure() <= 1);
        if (image.is_open()) f.draw(image, field);
        const auto after = f.tile(24, 1, 24).lightLevel;
        CHECK(before.sun_exposure == after.sun_exposure);
        CHECK(before.artificial_light == after.artificial_light);
        CHECK(inputs.column(24, 24)->direct(Base + 1) ==
              (name == "shaft" ? 15 : 0));
        if (name == "branch") {
            branch = s.visibility;
            CHECK(branch > .4f && branch < 1);
            CHECK(before.sun_exposure == 0);
            const auto grid = field.slice(1, Base + 1, 1);
            CHECK(grid[10].exposure() == s.exposure());
            // The branch still obscures part of the sky from open ground.
            const TilePos beside{7, Base + 1, 24};
            const float suspended = field.sample(beside).visibility;
            CHECK(suspended > branch && suspended < 1);
            CHECK(field.sample({24, Base + 25, 24}).visibility == 1);
            inputs.loaded = {};
            CHECK(sky::DiffuseSkylight(inputs).sample(Centre).exposure() == 0);
            // Fill the gap without changing the top of any column.
            f.box(8, 1, 8, 40, 21, 40);
            sky::DiffuseSkylight pillar(f.capture());
            CHECK(pillar.sample(beside).visibility < suspended);
            CHECK(pillar.sample(Centre).exposure() == 0);
        }
        if (name == "cliff") CHECK(s.visibility > 0 && s.visibility < branch);
        if (name == "roof") CHECK(s.visibility < branch * .5f);
        if (name == "shaft") CHECK(s.visibility > 0 && s.visibility < .1f);
        if (name == "room" || name == "tunnel") CHECK(s.exposure() == 0);
        if (name == "tunnel") {
            CHECK(field.sample({40, Base + 1, 36}).exposure() > 0);
            CHECK(field.sample({36, Base + 1, 36}).bounce > 0);
        }
    }
    if (image.is_open()) {
        image.close();
        CHECK(image.good());
    }
}

TEST(diffuse_opening) {
    Scene f;
    f.box(18, 1, 18, 30, 6, 30);
    f.box(19, 1, 19, 29, 5, 29, 0);
    auto door = [&](int block) {
        f.box(30, 1, 22, 30, 5, 26, block);
        return sky::DiffuseSkylight(f.capture()).sample(Centre).exposure();
    };
    const float open = door(0);
    CHECK(open > 0);
    CHECK(door(1) == 0);
    CHECK(door(0) == open);
    auto inputs = f.capture();
    inputs.sunlit = false;
    CHECK(sky::DiffuseSkylight(inputs).sample(Centre).exposure() == 0);
}

TEST(diffuse_geometry) {
    using namespace tile_geometry;
    sky::Column sky;
    voxel_light::Cell roof;
    sky::DiffuseInputs inputs{
        SurfaceTopology::forTorus({128, 128}), [&](int, int) { return &sky; },
        [&](TilePos p) { return p.y == 2 ? roof : voxel_light::Cell{}; }};
    auto read = [&] {
        return sky::DiffuseSkylight(inputs).sample({0, 1, 0}).visibility;
    };
    CHECK(read() == 1);
    roof = {15, TileShape::make(TileShapeProfile::Slab)};
    CHECK(read() == 0);
    const std::array pieces{
        TilePiece::layer(1, 15, LayerThickness::Cm5),
        TilePiece::layer(2, 15, LayerThickness::Cm5, {0, .8f, 0})};
    roof = voxel_light::Cell(voxel_light::coverPieces(pieces));
    CHECK(read() == 0);
    roof = {8};
    // Oblique rays may cross several cells in the same layer.
    const float filtered = read();
    CHECK(filtered > 0 && filtered < 7.f / 15);
    inputs.loaded = [](TilePos p) {
        return voxel_light::Cell(p.x == 127 ? 15 : 0);
    };
    const float seam = read();
    CHECK(seam > 0 && seam < 1);
    CHECK(sky::DiffuseSkylight(inputs).sample({128, 1, 0}).visibility == seam);
    inputs.loaded = {};
    inputs.column = [](int, int) -> const sky::Column* { return nullptr; };
    CHECK(read() == 0);
}

TEST(diffuse_partial_geometry) {
    using namespace tile_geometry;
    sky::Column sky;
    voxel_light::Cell roof;
    sky::DiffuseInputs inputs{
        SurfaceTopology::forTorus({128, 128}), [&](int, int) { return &sky; },
        [&](TilePos p) { return p.y == 2 ? roof : voxel_light::Cell{}; }};
    auto read = [&](TilePos p, Vec3 local) {
        return sky::DiffuseSkylight(inputs).sampleAt(p, local).visibility;
    };
    CHECK(read({0, 1, 0}, {.5f, .5f, .5f}) == 1);
    roof = {15, TileShape::make(TileShapeProfile::Slab)};
    // A slab roof blocks the cell below, while the air above the slab inside
    // the roof cell still has an open sky path.
    CHECK(read({0, 1, 0}, {.5f, .75f, .5f}) == 0);
    CHECK(read({0, 2, 0}, {.5f, .75f, .5f}) == 1);
    CHECK(read({0, 2, 0}, {.5f, .25f, .5f}) == 0);

    // A compound thin floor does not leak to the cell below, and probes
    // above or inside it distinguish air from solid.
    const std::array pieces{TilePiece::layer(1, 15, LayerThickness::Cm5)};
    roof = voxel_light::Cell(voxel_light::coverPieces(pieces));
    CHECK(read({0, 1, 0}, {.5f, .9f, .5f}) == 0);
    CHECK(read({0, 2, 0}, {.5f, .5f, .5f}) == 1);
    CHECK(read({0, 2, 0}, {.5f, .02f, .5f}) == 0);
}
