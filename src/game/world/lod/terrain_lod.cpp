#include "world/lod/terrain_lod.hpp"

#include <algorithm>
#include <bit>
#include <cmath>
#include <limits>
#include <unordered_map>

#include "world/hydrology/lava_surface.hpp"
#include "world/topology/surface_topology.hpp"

namespace TerrainLod {
namespace {
// Canonical image of a signed square patch on the joint-parity sphere chart.
// A rotated block mirrors the whole square, so the canonical minimum corner is
// period - size - local, not period - 1 - local (that is the tile rule).
Patch canonicalPatchSphere(Patch p, int period) {
    if (period <= 0) return p;
    const int64_t bx = int64_t(std::floor(double(p.x) / period));
    const int64_t bz = int64_t(std::floor(double(p.z) / period));
    const int64_t lx = int64_t(p.x) - bx * period;
    const int64_t lz = int64_t(p.z) - bz * period;
    const bool rotate = WorldWrap::mod(bx + bz, 2) != 0;
    if (!rotate) return {int(lx), int(lz), p.spacing, 0};
    return {int(int64_t(period) - int64_t(p.size()) - lx),
            int(int64_t(period) - int64_t(p.zExtent()) - lz), p.spacing, 0};
}
float distance(const Patch& p, Vec3d eye) {
    return float(std::hypot(
        std::max({double(p.x) - eye.x, 0.0, eye.x - p.x - p.size()}),
        std::max({double(p.z) - eye.z, 0.0, eye.z - p.z - p.size()})));
}
void children(const Patch& p, const std::function<void(Patch)>& fn) {
    for (const auto& child : TerrainLod::children(p)) fn(child);
}
struct Point {
    double x;
    float y;
    double z;
};
Point terrainPoint(const Patch&, SurfaceSampler& sampler, float x, float z) {
    return {x, sampler.exteriorHeight(int(x), int(z)), z};
}
int channelSpacing(const Patch& p) {
    if (p.spacing >= RootSpacing) return 8;
    if (p.spacing >= 16) return 4;
    return p.spacing >= 4 ? 2 : 1;
}
constexpr int CliffSpacing = 4;

int cliffSample(int tile, int step) {
    return tile - WorldWrap::mod(tile, step) + step / 2;
}

float columnTop(const SurfaceColumn& column) {
    return column.snowTop ? column.snowTop : column.surfaceY + 1;
}

Point riverTerrainPoint(const Patch& p, SurfaceSampler& sampler, float x,
                        float z) {
    auto point = terrainPoint(p, sampler, x, z);
    const int level =
        sampler.channelFloorLevel(int(x), int(z), channelSpacing(p));
    if (level > 0)
        point.y =
            std::max(sampler.packTop(int(x), int(z)),
                     std::clamp(float(level - 1), point.y - 96.f, point.y));
    return point;
}
// Corners of one tessellation cell, counter-clockwise from (x, z).
std::array<Point, 4> terrainRing(const Patch& p, SurfaceSampler& sampler,
                                 float x, float z, float x1, float z1) {
    return {terrainPoint(p, sampler, x, z), terrainPoint(p, sampler, x, z1),
            terrainPoint(p, sampler, x1, z1), terrainPoint(p, sampler, x1, z)};
}
// top >= 0: the world Y of the column top above a stepped wall (fringe of
// ground cover); -1 elsewhere. Stored in u, which the block program reads as
// "no cover" when negative. The terrain program reads v as the edge kind:
// 0 ordinary face, 1 smooth skirt, 2 stepped boundary wall.
void triangle(Geometry& mesh, Point a, Point b, Point c, float layer,
              float top = -1, float edgeKind = 0, uint32_t tint = 0xffffffffu) {
    const Point u{b.x - a.x, b.y - a.y, b.z - a.z};
    const Point v{c.x - a.x, c.y - a.y, c.z - a.z};
    Point n{u.y * v.z - u.z * v.y, float(u.z * v.x - u.x * v.z),
            u.x * v.y - u.y * v.x};
    const float length = std::sqrt(n.x * n.x + n.y * n.y + n.z * n.z);
    if (length < .00001f) return;
    n = {n.x / length, n.y / length, n.z / length};
    const auto base = uint32_t(mesh.vertices.size());
    for (const auto& p : {a, b, c}) {
        mesh.vertices.push_back(
            {float(p.x - mesh.origin.x), p.y, float(p.z - mesh.origin.y),
             float(n.x), n.y, float(n.z), 1, 0, 0, top, edgeKind, layer, tint});
        mesh.bounds.minY = std::min(mesh.bounds.minY, p.y);
        mesh.bounds.maxY = std::max(mesh.bounds.maxY, p.y);
    }
    mesh.indices.insert(mesh.indices.end(), {base, base + 1, base + 2});
}
void quad(Geometry& mesh, Point a, Point b, Point c, Point d, float layer,
          float top = -1, float edgeKind = 0, uint32_t tint = 0xffffffffu) {
    triangle(mesh, a, b, c, layer, top, edgeKind, tint);
    triangle(mesh, a, c, d, layer, top, edgeKind, tint);
}
// Side quad with per-vertex rim heights for ground-cover fringes and an
// explicit outward normal, common to cube and shaped ground edges.
void shadeQuad(Geometry& mesh, std::array<Point, 4> p,
               std::array<float, 4> tops, Point normal, float layer,
               float edgeKind = 0) {
    const Point a{p[1].x - p[0].x, p[1].y - p[0].y, p[1].z - p[0].z};
    const Point b{p[2].x - p[0].x, p[2].y - p[0].y, p[2].z - p[0].z};
    const Point cross{a.y * b.z - a.z * b.y, float(a.z * b.x - a.x * b.z),
                      a.x * b.y - a.y * b.x};
    if (cross.x * normal.x + cross.y * normal.y + cross.z * normal.z < 0) {
        std::swap(p[1], p[3]);
        std::swap(tops[1], tops[3]);
    }
    for (unsigned i = 1; i + 1 < p.size(); ++i) {
        const auto base = uint32_t(mesh.vertices.size());
        const std::array<Point, 3> points{p[0], p[i], p[i + 1]};
        const std::array<float, 3> top{tops[0], tops[i], tops[i + 1]};
        for (unsigned v = 0; v < 3; ++v) {
            mesh.vertices.push_back(
                {float(points[v].x - mesh.origin.x), points[v].y,
                 float(points[v].z - mesh.origin.y), float(normal.x), normal.y,
                 float(normal.z), 1, 0, 0, top[v], edgeKind, layer,
                 0xffffffffu});
            mesh.bounds.minY = std::min(mesh.bounds.minY, points[v].y);
            mesh.bounds.maxY = std::max(mesh.bounds.maxY, points[v].y);
        }
        mesh.indices.insert(mesh.indices.end(), {base, base + 1, base + 2});
    }
}
void moltenTile(Mesh& patch, SurfaceSampler& sampler, int x, int z) {
    const auto lava = sampler.moltenAt(x, z);
    if (!lava.top) return;
    patch.lakeSurface.mixed = true;
    const double a = x, b = x + 1, c = z, d = z + 1;
    constexpr std::array<Vec2i, 4> sides{{{1, 0}, {-1, 0}, {0, 1}, {0, -1}}};
    std::array<SurfaceSampler::MoltenColumn, 4> neighbors;
    bool connected = false;
    Vec2 downhill{};
    const auto drops = [&](const auto& other) {
        return other.top > 0 && other.top < lava.bottom &&
               other.top > lava.bottom - Chunk::SIZE_Y &&
               std::floor(lava.bottom) == lava.bottom;
    };
    for (size_t i = 0; i < sides.size(); ++i) {
        const auto [dx, dz] = sides[i];
        neighbors[i] = sampler.moltenAt(x + dx, z + dz);
        if (drops(neighbors[i])) {
            downhill.x += dx;
            downhill.y += dz;
        }
        connected |= neighbors[i].top > 0 &&
                     std::abs(neighbors[i].top - lava.top) <= Chunk::SIZE_Y;
    }
    const bool trickle =
        connected && lava.top - lava.bottom <= LavaSurface::Film;
    const float y = trickle ? lava.bottom + LavaSurface::Film : lava.top;
    const auto layer = lava.falling || lava.flow.x || lava.flow.y || trickle ||
                               std::ranges::any_of(neighbors, drops)
                           ? LiquidLayer::LavaFlow
                           : LiquidLayer::Lava;
    const float slope = std::hypot(downhill.x, downhill.y);
    const Vec2 current =
        slope > 0 ? Vec2{downhill.x / slope, downhill.y / slope} : lava.flow;
    quad(patch.water, {a, y, c}, {a, y, d}, {b, y, d}, {b, y, c}, layer,
         current.x, current.y);
    for (size_t i = 0; i < sides.size(); ++i) {
        const auto [dx, dz] = sides[i];
        const auto neighbor = neighbors[i];
        const float neighborY =
            neighbor.top && std::abs(neighbor.top - lava.top) <= Chunk::SIZE_Y
                ? std::max(neighbor.top, neighbor.bottom + LavaSurface::Film)
                : neighbor.top;
        if (drops(neighbor)) {
            LavaSurface::spill(
                dx, dz, neighborY - lava.bottom, y - lava.bottom,
                [&](const auto& points, Vec3) {
                    const auto at = [&](Vec3 p) {
                        return Point{a + p.x, lava.bottom + p.y, c + p.z};
                    };
                    quad(patch.water, at(points[0]), at(points[1]),
                         at(points[2]), at(points[3]), layer, current.x,
                         current.y);
                });
            continue;
        }
        const float low = std::max(lava.bottom, neighborY);
        if (low >= y) continue;
        const double sx = a + (dx > 0 || dz > 0), sz = c + (dz > 0 || dx < 0);
        quad(patch.water, {sx, low, sz}, {sx, y, sz}, {sx - dz, y, sz + dx},
             {sx - dz, low, sz + dx},
             lava.falling ? LiquidLayer::LavaFlow : layer, current.x,
             current.y);
    }
}

void waterTile(Mesh& patch, SurfaceSampler& sampler, int x, int z,
               WaterSurface water, bool wrapX, bool wrapZ, bool top = true) {
    if (!water.wet()) return;
    patch.lakeSurface.include(water, x, z);
    auto& mesh = patch.water;
    const double a = x, b = x + 1, c = z, d = z + 1;
    const float y = water.height();
    const size_t start = mesh.vertices.size();
    std::array<Vec2, 4> currents;
    const auto corners = water.riverCorners(
        x, z, [&](int px, int pz) { return sampler.waterAt(px, pz); },
        &currents);
    if (top) {
        const bool flowing = water.flow.x || water.flow.y;
        const float layer = flowing ? (water.reach ? -3 : -4) : -2;
        const float u = flowing ? water.flow.x : -1;
        const int ground = sampler.groundBed(x, z);
        const auto tint = water.surfaceTint(y - ground - 1);
        const auto shape =
            water.topTile() == ground ? sampler.groundShape(x, z) : TileShape{};
        if (!shape.code()) {
            quad(mesh, {a, corners[0], c}, {a, corners[2], d},
                 {b, corners[3], d}, {b, corners[1], c}, layer, u, water.flow.y,
                 tint);
        } else {
            tile_geometry::CellGeometry solid;
            solid.tryAdd({1, 1, shape});
            const float head = water.topFill / 255.f;
            const auto filled = solid.freeSpaceBetween(0, head, 1, 1);
            for (const auto& face : filled.exteriorFaces()) {
                if (face.plane.normal.y < .999f ||
                    std::abs(face.plane.offset - head) > 1e-5f)
                    continue;
                const auto point = [&](size_t i) {
                    return Point{a + face.vertices[i].x, y,
                                 c + face.vertices[i].z};
                };
                for (size_t i = 1; i + 1 < face.vertices.size(); ++i)
                    triangle(mesh, point(0), point(i), point(i + 1), layer, u,
                             water.flow.y, tint);
            }
        }
    }
    const auto topEnd = mesh.vertices.size();
    // Sides wherever the neighbor stands lower: river steps, edits and two
    // standing bodies at different levels. A natural shore is higher ground.
    for (const auto& [dx, dz] :
         std::array<Vec2i, 4>{{{1, 0}, {-1, 0}, {0, 1}, {0, -1}}}) {
        if ((!wrapZ && (z + dz < 0 || z + dz >= sampler.depth())) ||
            (!wrapX && (x + dx < 0 || x + dx >= sampler.width())))
            continue;
        const auto other = sampler.waterAt(x + dx, z + dz);
        // Fade impact foam across the same landing edge as the detail mesh.
        if (!(water.gradedRiver && other.gradedRiver &&
              water.reach == other.reach) &&
            other.height() >= y + 1 &&
            other.flow.x * dx + other.flow.y * dz < 0) {
            for (auto& v :
                 std::span(mesh.vertices).subspan(start, topEnd - start))
                if ((dx && (v.x + mesh.origin.x > x) == (dx > 0)) ||
                    (dz && (v.z + mesh.origin.y > z) == (dz > 0)))
                    v.tint &= 0xffffff00u;
        }
        if (water.joinsPool(other) || other.joinsPool(water)) continue;
        if (water.gradedRiver && other.gradedRiver &&
            water.reach == other.reach && std::abs(y - other.height()) <= 1.01f)
            continue;
        if (other.height() >= water.height()) continue;
        float bottom =
            std::max(other.height(), sampler.exteriorHeight(x + dx, z + dz));
        if (water.reach && !water.fallsToward(other, dx, dz))
            bottom = std::max(bottom, float(sampler.height(x, z) + 1));
        if (bottom >= y) continue;
        const Vec2 flow = water.reach ? water.flow : Vec2(float(dx), float(dz));
        const float sx = a + (dx > 0 || dz > 0);
        const float sz = c + (dz > 0 || dx < 0);
        const int first = int(sx > a) + 2 * int(sz > c);
        const int last = int(sx - dz > a) + 2 * int(sz + dx > c);
        const auto firstSide = mesh.vertices.size();
        quad(mesh, {sx, bottom, sz}, {sx, std::max(bottom, corners[first]), sz},
             {sx - dz, std::max(bottom, corners[last]), sz + dx},
             {sx - dz, bottom, sz + dx},
             water.reach ? LiquidLayer::River : LiquidLayer::Current, flow.x,
             flow.y, WaterSurface::depthTint(y - sampler.groundBed(x, z) - 1));
        for (auto& v : std::span(mesh.vertices).subspan(firstSide)) {
            v.tx = y - v.y;
            v.ty = other.wet() ? v.y - other.height() : 1000.f;
        }
    }
    if (water.reach)
        for (auto& v : std::span(mesh.vertices).subspan(start)) {
            const auto current =
                currents[int(v.x + mesh.origin.x > x + .5f) +
                         2 * int(v.z + mesh.origin.y > z + .5f)];
            v.u = current.x;
            v.v = current.y;
            v.layer = LiquidLayer::River;
        }
}

void channelWater(Mesh& patch, SurfaceSampler& sampler, int x, int z, int x1,
                  int z1, bool wrapX, bool wrapZ) {
    constexpr int Side = 8;
    std::array<WaterSurface, Side * Side> samples;
    const auto at = [&](int xx, int zz) -> WaterSurface& {
        return samples[(zz - z) * Side + xx - x];
    };
    for (int zz = z; zz < z1; ++zz)
        for (int xx = x; xx < x1; ++xx) {
            auto& sample = at(xx, zz);
            sample = sampler.waterAt(xx, zz);
            waterTile(patch, sampler, xx, zz, sample, wrapX, wrapZ,
                      sample.reach != 0);
            if (sample.reach) sample = {};
        }
    const auto same = [](WaterSurface a, WaterSurface b) {
        return a.height() == b.height() && a.body == b.body &&
               a.reach == b.reach && a.flow == b.flow;
    };
    for (int zz = z; zz < z1; ++zz)
        for (int xx = x; xx < x1; ++xx) {
            const auto water = at(xx, zz);
            if (!water.wet()) continue;
            int endX = xx + 1, endZ = zz + 1;
            while (endX < x1 && same(water, at(endX, zz))) ++endX;
            for (; endZ < z1; ++endZ) {
                int probe = xx;
                while (probe < endX && same(water, at(probe, endZ))) ++probe;
                if (probe != endX) break;
            }
            const float a = xx, b = endX, c = zz, d = endZ, y = water.height();
            quad(patch.water, {a, y, c}, {a, y, d}, {b, y, d}, {b, y, c},
                 (water.flow.x || water.flow.y) ? (water.reach ? -3 : -4) : -2,
                 (water.flow.x || water.flow.y) ? water.flow.x : -1,
                 water.flow.y,
                 water.surfaceTint(y - sampler.height(xx, zz) - 1));
            for (int iz = zz; iz < endZ; ++iz)
                for (int ix = xx; ix < endX; ++ix) at(ix, iz) = {};
        }
}

// Shared vertices on adjoining adaptive cells keep the banks closed even
// where only one side of an edge needs tile-resolution terrain.
struct TerrainCells {
    struct Cell {
        int x0, z0, x1, z1;
        bool channel;
        bool cliff = false;
    };
    bool molten = false;
    std::vector<Cell> leaves;
    std::unordered_map<int, std::vector<int>> xs, zs;

    void add(SurfaceSampler& sampler, int x, int z, int x1, int z1, int step,
             bool rivers, bool ice, bool cliffs = false) {
        const bool cliff = cliffs && sampler.needsSteppedGeometry(x, z, x1, z1);
        const bool pool = molten && !cliff && sampler.hasMolten(x, z, x1, z1);
        const int spacing = pool ? 1 : cliff ? CliffSpacing : step;
        const bool channel =
            rivers && sampler.hasChannel(x - 1, z - 1, x1 + 1, z1 + 1);
        if (x1 - x > spacing || z1 - z > spacing) {
            const int mx = std::max(x + 1, (x + x1) / 2);
            const int mz = std::max(z + 1, (z + z1) / 2);
            const bool frozen = ice && !cliff && sampler.iceTop(mx, mz) > 0;
            bool iceEdge = false;
            if (ice && !channel && !cliff)
                for (int sx : {x, mx, x1})
                    for (int sz : {z, mz, z1})
                        iceEdge |= (sampler.iceTop(sx, sz) > 0) != frozen;
            if (pool || channel || iceEdge || cliff) {
                add(sampler, x, z, mx, mz, step, rivers, ice, cliff);
                if (mx < x1)
                    add(sampler, mx, z, x1, mz, step, rivers, ice, cliff);
                if (mz < z1)
                    add(sampler, x, mz, mx, z1, step, rivers, ice, cliff);
                if (mx < x1 && mz < z1)
                    add(sampler, mx, mz, x1, z1, step, rivers, ice, cliff);
                return;
            }
        }
        leaves.push_back({x, z, x1, z1, channel, cliff});
        for (int u : {x, x1}) xs[u].insert(xs[u].end(), {z, z1});
        for (int v : {z, z1}) zs[v].insert(zs[v].end(), {x, x1});
    }

    void sortEdges() {
        const auto sort = [](auto& edges) {
            for (auto& [_, positions] : edges) {
                std::sort(positions.begin(), positions.end());
                positions.erase(std::unique(positions.begin(), positions.end()),
                                positions.end());
            }
        };
        sort(xs);
        sort(zs);
    }

    template <typename PointAt>
    void ring(Cell cell, const PointAt& point, std::vector<Point>& out) const {
        out.clear();
        const auto [x, z, x1, z1, channel, cliff] = cell;
        const auto append = [&](const auto& list, int begin, int end,
                                auto position) {
            if (begin < end) {
                for (auto i = std::lower_bound(list.begin(), list.end(), begin);
                     i != list.end() && *i < end; ++i)
                    out.push_back(position(*i));
            } else {
                auto i = std::upper_bound(list.begin(), list.end(), begin);
                while (i != list.begin() && *--i > end)
                    out.push_back(position(*i));
            }
        };
        append(xs.at(x), z, z1, [&](int a) { return point(x, a); });
        append(zs.at(z1), x, x1, [&](int a) { return point(a, z1); });
        append(xs.at(x1), z1, z, [&](int a) { return point(x1, a); });
        append(zs.at(z), x1, x, [&](int a) { return point(a, z); });
    }
};
}  // namespace

std::array<Patch, 4> children(const Patch& p) {
    const int half = p.size() / 2, spacing = p.spacing / 2;
    const auto child = [&](int x, int z) {
        const int extent = p.z + p.zExtent() - z;
        // Children wholly beyond the polar seam are filtered by visibility.
        return Patch{x, z, spacing, extent > 0 && extent < half ? extent : 0};
    };
    return {child(p.x, p.z), child(p.x + half, p.z), child(p.x, p.z + half),
            child(p.x + half, p.z + half)};
}
Patch parent(const Patch& p, int depth) {
    const int size = p.size() * 2;
    const int z = p.z / size * size;
    const int extent = depth - z;
    return {p.x / size * size, z, p.spacing * 2,
            extent > 0 && extent < size ? extent : 0};
}

float horizontalDistance(const Patch& p, Vec3d focus, int periodX,
                         int periodZ) {
    const double halfX = p.size() * .5;
    const double halfZ = p.zExtent() * .5;
    const double dx = WorldWrap::deltaf(p.x + halfX, focus.x, periodX);
    const double dz = WorldWrap::deltaf(p.z + halfZ, focus.z, periodZ);
    return float(std::hypot(std::max(0.0, std::abs(dx) - halfX),
                            std::max(0.0, std::abs(dz) - halfZ)));
}

BuildPriority buildPriority(const Patch& p, Vec3d focus, float exactRadius,
                            int depth, int periodX, int periodZ) {
    const float distance = horizontalDistance(p, focus, periodX, periodZ);
    const bool root = p.spacing == RootSpacing;
    const float groupDistance =
        root ? distance
             : horizontalDistance(parent(p, depth), focus, periodX, periodZ);
    if (groupDistance < exactRadius)
        return {0, groupDistance, -p.spacing, distance};
    return {root ? 1 : 2, distance, 0, distance};
}

bool shareEdge(const Patch& a, const Patch& b, int periodX, int periodZ) {
    const auto at = [&](int shiftX, int shiftZ) {
        const int bx = b.x + shiftX;
        const int bz = b.z + shiftZ;
        const bool xOverlap = a.x < bx + b.size() && bx < a.x + a.size();
        const bool zOverlap = a.z < bz + b.zExtent() && bz < a.z + a.zExtent();
        return (zOverlap && (a.x + a.size() == bx || bx + b.size() == a.x)) ||
               (xOverlap &&
                (a.z + a.zExtent() == bz || bz + b.zExtent() == a.z));
    };
    const int xShifts[3] = {0, periodX, -periodX};
    const int zShifts[3] = {0, periodZ, -periodZ};
    for (int ix = 0; ix < (periodX > 0 ? 3 : 1); ++ix)
        for (int iz = 0; iz < (periodZ > 0 ? 3 : 1); ++iz)
            if ((ix || iz) || true) {
                if (at(xShifts[ix], zShifts[iz])) return true;
            }
    return false;
}

std::vector<Patch> select(int width, int depth, Vec3d eye, float viewportHeight,
                          const ErrorFn& error, bool coarse, float pixelError,
                          float exactRadius, std::optional<Vec3d> detailFocus,
                          float viewDistance, int periodX, int periodZ,
                          const std::set<Patch>* previousSplits, bool sphere) {
    std::vector<Patch> result;
    // A sphere is a single closed atlas: select in the signed unwrapped chart
    // on both axes and canonicalize the joint pair afterwards. A torus keeps
    // its independent X/Z wrap lattice.
    const bool sphereSelection = sphere && periodX > 0 && periodZ > 0;
    // A wrapping world is selected in the eye's frame, where patches may lie
    // past either end; they are made canonical at the end.
    const bool wrapX = !sphereSelection && periodX > 0;
    const bool wrapZ = !sphereSelection && periodZ > 0;
    if (wrapX && !wrapsExactly(periodX, viewDistance))
        throw std::invalid_argument("LOD wrap period does not fit the lattice");
    if (wrapX && detailFocus)
        detailFocus->x =
            WorldWrap::deltaf(detailFocus->x, eye.x, periodX) + eye.x;
    if (wrapZ && detailFocus)
        detailFocus->z =
            WorldWrap::deltaf(detailFocus->z, eye.z, periodZ) + eye.z;
    const auto nearestDistance = [&](const Patch& p, const Vec3d& ref) {
        const double cx = p.x + p.size() * .5;
        const double cz = p.z + p.zExtent() * .5;
        const double px =
            wrapX ? ref.x + WorldWrap::deltaf(cx, ref.x, periodX) : cx;
        const double pz =
            wrapZ ? ref.z + WorldWrap::deltaf(cz, ref.z, periodZ) : cz;
        const double dx =
            wrapX ? std::max(0.0, std::abs(px - ref.x) - p.size() * .5)
                  : std::max({p.x - ref.x, 0.0, ref.x - p.x - p.size()});
        const double dz =
            wrapZ ? std::max(0.0, std::abs(pz - ref.z) - p.zExtent() * .5)
                  : std::max({p.z - ref.z, 0.0, ref.z - p.z - p.zExtent()});
        return float(std::hypot(dx, dz));
    };
    const auto visible = [&](const Patch& p) {
        if (sphereSelection) return nearestDistance(p, eye) < viewDistance;
        return (wrapX || (p.x < width && p.x + p.size() > 0)) &&
               (p.z < depth && p.z + p.zExtent() > 0) &&
               nearestDistance(p, eye) < viewDistance;
    };
    const auto canonicalLookup = [&](Patch p) {
        if (sphereSelection) return canonicalPatchSphere(p, periodX);
        if (wrapX) p.x = int(WorldWrap::mod(p.x, periodX));
        return p;
    };
    std::function<void(Patch)> visit = [&](Patch p) {
        if (!visible(p)) return;
        bool wasSplit = false;
        if (previousSplits && p.spacing > 1)
            wasSplit = previousSplits->contains(canonicalLookup(p));
        const float range = std::max(32.f, nearestDistance(p, eye));
        const bool exact =
            nearestDistance(p, detailFocus.value_or(eye)) <
            exactRadius + (wasSplit && exactRadius > 0 ? Cells : 0);
        const float projected =
            // Error history is keyed by the built patch, even when this
            // visit is to its rotated image across the atlas boundary.
            (error ? error(sphereSelection ? canonicalLookup(p) : p) : 0.f) *
            viewportHeight * .8660254f /
            std::hypot(range, std::max(0.0, eye.y - HeightProfile::PlainsTopY));
        if (!coarse && p.spacing > 1 &&
            (exact || projected > (wasSplit ? pixelError * .8f : pixelError)))
            children(p, visit);
        else
            result.push_back(p);
    };
    constexpr int root = Cells * RootSpacing;
    if (sphereSelection) {
        // The signed chart has no bounded edge. Generate the root ring around
        // the eye on both axes and let the parity rule fold it back into the
        // canonical atlas.
        const int x0 = int(std::floor((eye.x - viewDistance) / root)) * root;
        const int x1 = int(std::ceil((eye.x + viewDistance) / root)) * root;
        const int z0 = int(std::floor((eye.z - viewDistance) / root)) * root;
        const int z1 = int(std::ceil((eye.z + viewDistance) / root)) * root;
        for (int z = z0; z < z1; z += root)
            for (int x = x0; x < x1; x += root) {
                Patch p{x, z, RootSpacing};
                visit(p);
            }
    } else {
        const int x0Unbounded =
            int(std::floor((eye.x - viewDistance) / root)) * root;
        const int x0 = wrapX ? x0Unbounded : std::max(0, x0Unbounded);
        const double x1 = wrapX ? eye.x + viewDistance
                                : std::min(double(width), eye.x + viewDistance);
        std::vector<std::pair<int, int>> zRoots;
        if (wrapZ) {
            const int count = std::max(1, (depth + root - 1) / root);
            const int eyeRoot =
                int(std::floor(WorldWrap::modf(eye.z, depth) / root));
            const int reach = int(std::ceil(viewDistance / root)) + 1;
            std::vector<bool> seen(size_t(count), false);
            for (int i = -reach; i <= reach; ++i) {
                const int index = int(WorldWrap::mod(eyeRoot + i, count));
                if (seen[size_t(index)]) continue;
                seen[size_t(index)] = true;
                const int start = index * root;
                zRoots.push_back({start, std::min(root, depth - start)});
            }
        } else {
            const int z0 = std::max(
                0, int(std::floor((eye.z - viewDistance) / root)) * root);
            for (int z = z0; z < std::min(double(depth), eye.z + viewDistance);
                 z += root)
                zRoots.push_back({z, std::min(root, depth - z)});
        }
        for (const auto& [z, zSize] : zRoots)
            for (int x = x0; x < x1; x += root) {
                Patch p{x, z, RootSpacing};
                p.sizeZ = zSize == root ? 0 : zSize;
                visit(p);
            }
    }
    // A small spatial ownership grid avoids quadratic neighbor scans on the
    // main thread. Its cells represent minimum-size patches, not voxels.
    struct Grid {
        int x = 0, z = 0, width = 0, depth = 0;
        std::vector<int> owners;
        int at(int px, int pz) const {
            px -= x;
            pz -= z;
            return px < 0 || pz < 0 || px >= width || pz >= depth
                       ? -1
                       : owners[pz * width + px];
        }
    };
    // Keep the dense grid near the eye even when selected patches straddle
    // canonical Z=0. A wrapped depth is a whole number of minimum patches.
    // The sphere selects in a signed chart on both axes, so cell ownership
    // must use floor division: truncation toward zero merges -1..31 into one
    // cell and can miss a >2:1 neighbour across a seam.
    const int zPeriodCells = wrapZ ? (depth + Cells - 1) / Cells : 0;
    const auto cellOf = [](int value) {
        return int(std::floor(double(value) / Cells));
    };
    const auto gridZ = [&](const Patch& p) {
        const int cell = cellOf(p.z);
        if (!wrapZ) return cell;
        const double centre = p.z + p.zExtent() * .5;
        const double shift =
            WorldWrap::deltaf(centre, eye.z, depth) + eye.z - centre;
        return cell + int(std::round(shift / depth)) * zPeriodCells;
    };
    const auto gridFor = [&]() {
        Grid grid;
        if (result.empty()) return grid;
        grid.x = cellOf(result[0].x);
        grid.z = gridZ(result[0]);
        int x1 = grid.x, z1 = grid.z;
        for (const auto& p : result) {
            grid.x = std::min(grid.x, cellOf(p.x));
            const int z = gridZ(p);
            grid.z = std::min(grid.z, z);
            x1 = std::max(x1, cellOf(p.x) + p.spacing);
            z1 = std::max(z1, z + (p.zExtent() + Cells - 1) / Cells);
        }
        grid.width = x1 - grid.x;
        grid.depth = z1 - grid.z;
        grid.owners.assign(grid.width * grid.depth, -1);
        for (size_t i = 0; i < result.size(); ++i) {
            const auto& p = result[i];
            const int z0 = gridZ(p);
            for (int z = z0; z < z0 + (p.zExtent() + Cells - 1) / Cells; ++z)
                for (int x = cellOf(p.x); x < cellOf(p.x) + p.spacing; ++x)
                    grid.owners[(z - grid.z) * grid.width + x - grid.x] =
                        int(i);
        }
        return grid;
    };
    const auto eachNeighbor = [&](const Grid& grid, const Patch& p,
                                  const auto& fn) {
        const int x = cellOf(p.x), z = gridZ(p), n = p.spacing;
        const int nz = (p.zExtent() + Cells - 1) / Cells;
        for (int t = 0; t < nz; ++t) {
            fn(0, grid.at(x - 1, z + t));
            fn(1, grid.at(x + n, z + t));
        }
        const auto row = [&](int cell) {
            return grid.z + int(WorldWrap::mod(cell - grid.z, zPeriodCells));
        };
        for (int t = 0; t < n; ++t) {
            fn(2, grid.at(x + t, row(z - 1)));
            fn(3, grid.at(x + t, row(z + nz)));
        }
    };
    // Enforce 2:1 balance in batches, at most one pass per tree level. A
    // clipped patch uses its actual Z extent.
    for (;;) {
        const auto grid = gridFor();
        std::vector<bool> split(result.size(), false);
        bool changed = false;
        for (size_t i = 0; i < result.size(); ++i) {
            eachNeighbor(grid, result[i], [&](int, int neighbor) {
                if (neighbor >= 0 &&
                    result[i].spacing > result[neighbor].spacing * 2)
                    split[i] = changed = true;
            });
        }
        if (!changed) break;
        std::vector<Patch> balanced;
        for (size_t i = 0; i < result.size(); ++i)
            if (split[i])
                children(result[i], [&](Patch p) {
                    if (visible(p)) balanced.push_back(p);
                });
            else
                balanced.push_back(result[i]);
        result = std::move(balanced);
    }
    // The X period is a whole number of roots, so every patch stays aligned.
    if (sphereSelection) {
        // Canonicalize the signed pair, not each axis separately: a rotated
        // image reflects both x and z. Two signed images of one canonical
        // patch (a side midpoint) collapse to one cache/build identity here;
        // drawing enumerates both required images again.
        for (auto& p : result) p = canonicalPatchSphere(p, periodX);
        std::sort(result.begin(), result.end());
        result.erase(std::unique(result.begin(), result.end()), result.end());
        return result;
    }
    if (wrapX)
        for (auto& p : result) p.x = int(WorldWrap::mod(p.x, periodX));
    std::sort(result.begin(), result.end());
    return result;
}

float skirtDepth(const Patch& p, float error) {
    return std::clamp(2 * error + p.spacing, 4.f, 256.f);
}

float shapeTopAt(SurfaceSampler& sampler, float x, float z);

float meshHeight(const Patch& p, SurfaceSampler& sampler, float x, float z) {
    if (p.spacing == 1) return shapeTopAt(sampler, x, z);
    const int endX = std::min(p.x + p.size(), sampler.width());
    const int endZ = std::min(p.z + p.zExtent(), sampler.depth());
    const int tx = std::clamp(int(x), p.x, endX - 1);
    const int tz = std::clamp(int(z), p.z, endZ - 1);
    if (sampler.needsSteppedGeometry(tx, tz, tx + 1, tz + 1)) {
        return sampler.exteriorHeight(cliffSample(tx, CliffSpacing),
                                      cliffSample(tz, CliffSpacing));
    }
    const int step = channelSpacing(p);
    const bool channel = sampler.hasChannel(
        int(x) - step, int(z) - step, int(x) + step + 1, int(z) + step + 1);
    const int spacing = channel ? step : p.spacing;
    const int ix =
        std::clamp(int((x - p.x) / spacing), 0, (endX - p.x - 1) / spacing);
    const int iz =
        std::clamp(int((z - p.z) / spacing), 0, (endZ - p.z - 1) / spacing);
    const float x0 = p.x + ix * spacing, z0 = p.z + iz * spacing;
    const float x1 = std::min(int(x0) + spacing, endX),
                z1 = std::min(int(z0) + spacing, endZ);
    const auto point = [&](float xx, float zz) {
        return channel ? riverTerrainPoint(p, sampler, xx, zz)
                       : terrainPoint(p, sampler, xx, zz);
    };
    const auto center = point((x0 + x1) * .5f, (z0 + z1) * .5f);
    const std::array ring{point(x0, z0), point(x0, z1), point(x1, z1),
                          point(x1, z0)};
    const float error = std::abs(center.y - (ring[0].y + ring[2].y) * .5f);
    const auto interpolate = [&](Point a, Point b,
                                 Point c) -> std::optional<float> {
        const float det = (b.z - c.z) * (a.x - c.x) + (c.x - b.x) * (a.z - c.z);
        if (std::abs(det) < .00001f) return std::nullopt;
        const float u =
            ((b.z - c.z) * (x - c.x) + (c.x - b.x) * (z - c.z)) / det;
        const float v =
            ((c.z - a.z) * (x - c.x) + (a.x - c.x) * (z - c.z)) / det;
        const float w = 1 - u - v;
        if (u < -.0001f || v < -.0001f || w < -.0001f) return std::nullopt;
        return u * a.y + v * b.y + w * c.y;
    };
    if (ring.size() == 4 && error <= 1) {
        if (const auto h = interpolate(ring[0], ring[1], ring[2])) return *h;
        if (const auto h = interpolate(ring[0], ring[2], ring[3])) return *h;
    } else
        for (size_t i = 0; i < ring.size(); ++i)
            if (const auto h =
                    interpolate(center, ring[i], ring[(i + 1) % ring.size()]))
                return *h;
    throw std::out_of_range("Point outside LOD surface");
}

Mesh joinDetails(std::span<const Patch> layout,
                 std::span<const SurfaceBand> columns, SurfaceSampler& sampler,
                 const DetailedFn& detailed, int periodX, int periodZ,
                 Vec2i origin, const SurfaceTopology* topology) {
    Mesh result;
    result.origin = origin;
    const bool globe = topology && topology->isSphere();
    const int dx[4] = {-1, 1, 0, 0}, dz[4] = {0, 0, -1, 1};
    if (!globe)
        for (const auto& band : columns)
            for (int edge = 0; edge < 4; ++edge) {
                const int outsideX = band.x + dx[edge],
                          outsideZ = band.z + dz[edge];
                // A wrapped axis has no outer edge.
                if (detailed(outsideX, outsideZ) ||
                    (periodZ <= 0 &&
                     (outsideZ < 0 || outsideZ * 16 >= sampler.depth())) ||
                    (periodX <= 0 &&
                     (outsideX < 0 || outsideX * 16 >= sampler.width())))
                    continue;
                for (int at = 0; at < 16; ++at) {
                    const int ix = band.x * 16 + (edge == 1  ? 15
                                                  : edge < 2 ? 0
                                                             : at);
                    const int iz = band.z * 16 + (edge == 3   ? 15
                                                  : edge >= 2 ? 0
                                                              : at);
                    const float x = ix + (edge == 1 ? 1 : 0),
                                z = iz + (edge == 3 ? 1 : 0);
                    const float x1 = x + (edge >= 2 ? 1 : 0),
                                z1 = z + (edge < 2 ? 1 : 0);
                    const float oxFrame = (x + x1) * .5f + dx[edge] * .5f;
                    const float ozFrame = (z + z1) * .5f + dz[edge] * .5f;
                    // Canonical layout: find the patch at the wrapped point and
                    // query its surface in its own frame.
                    const float ox = float(WorldWrap::modf(oxFrame, periodX));
                    const float oz = float(WorldWrap::modf(ozFrame, periodZ));
                    const float shift = oxFrame - ox, shiftZ = ozFrame - oz;
                    const auto patch = std::find_if(
                        layout.begin(), layout.end(), [&](const Patch& p) {
                            return ox >= p.x && ox < p.x + p.size() &&
                                   oz >= p.z && oz < p.z + p.zExtent();
                        });
                    if (patch == layout.end() || patch->spacing == 1) continue;
                    const auto inside = sampler.column(ix, iz);
                    // Cliff proxies already have exposed interval walls. A
                    // height-field join here would cover the opening again.
                    if (sampler.needsSteppedGeometry(
                            int(ox), int(oz), int(ox) + 1, int(oz) + 1) ||
                        inside.roofUnderY >= 0)
                        continue;
                    // Detailed chunks and shaped stepped patches expose their
                    // actual rim at the shared edge, not the nominal cube top.
                    const auto localTop = [&](float wx, float wz) {
                        if (inside.snowTop) return inside.snowTop;
                        const float lx = wx - float(ix);
                        const float lz = wz - float(iz);
                        const auto height = tile_geometry::supportHeight(
                            inside.groundShape, lx, lz);
                        return float(inside.surfaceY) + height.value_or(1.f);
                    };
                    const float top0 = localTop(x, z), top1 = localTop(x1, z1);
                    const float y0 =
                        meshHeight(*patch, sampler, x - shift, z - shiftZ);
                    const float y1 =
                        meshHeight(*patch, sampler, x1 - shift, z1 - shiftZ);
                    if (std::abs(top0 - y0) < .0001f &&
                        std::abs(top1 - y1) < .0001f)
                        continue;
                    const float sign = (top0 + top1) >= (y0 + y1) ? 1 : -1;
                    const float layer = inside.material;
                    const float water = inside.water.height();
                    const uint32_t base = uint32_t(result.vertices.size());
                    for (const auto& point :
                         std::array<Point, 4>{{{x, top0, z},
                                               {x1, top1, z1},
                                               {x1, y1, z1},
                                               {x, y0, z}}})
                        result.vertices.push_back(
                            {float(point.x - origin.x), point.y,
                             float(point.z - origin.y), dx[edge] * sign, 0,
                             dz[edge] * sign, 1, 0, 0, -2 - water, 3, layer,
                             0xffffffff});
                    result.indices.insert(
                        result.indices.end(),
                        {base, base + 1, base + 2, base, base + 2, base + 3});
                }
            }
    if (globe) {
        // Signed chart layout and columns. Every tile is mapped through the
        // joint-parity rule before it reaches the canonical sampler.
        const int period = periodX > 0 ? periodX : topology->tilesX();
        for (const auto& band : columns)
            for (int edge = 0; edge < 4; ++edge) {
                const int outsideX = band.x + dx[edge],
                          outsideZ = band.z + dz[edge];
                if (detailed(outsideX, outsideZ)) continue;
                for (int at = 0; at < 16; ++at) {
                    const int ix = band.x * 16 + (edge == 1  ? 15
                                                  : edge < 2 ? 0
                                                             : at);
                    const int iz = band.z * 16 + (edge == 3   ? 15
                                                  : edge >= 2 ? 0
                                                              : at);
                    const float x = ix + (edge == 1 ? 1 : 0),
                                z = iz + (edge == 3 ? 1 : 0);
                    const float x1 = x + (edge >= 2 ? 1 : 0),
                                z1 = z + (edge < 2 ? 1 : 0);
                    const float ox = (x + x1) * .5f + dx[edge] * .5f;
                    const float oz = (z + z1) * .5f + dz[edge] * .5f;
                    const auto patch = std::find_if(
                        layout.begin(), layout.end(), [&](const Patch& p) {
                            return ox >= p.x && ox < p.x + p.size() &&
                                   oz >= p.z && oz < p.z + p.zExtent();
                        });
                    if (patch == layout.end() || patch->spacing == 1) continue;
                    const auto tile = topology->canonicalTile(ix, iz);
                    const int cix = tile.canonical.x, ciz = tile.canonical.z;
                    const auto inside = sampler.column(cix, ciz);
                    const auto centre = topology->canonicalTile(
                        int(std::floor(ox)), int(std::floor(oz)));
                    if (sampler.needsSteppedGeometry(
                            centre.canonical.x, centre.canonical.z,
                            centre.canonical.x + 1, centre.canonical.z + 1) ||
                        inside.roofUnderY >= 0)
                        continue;
                    // Map chart offsets through the owning tile's image
                    // frame. canonicalPoint() alone is ambiguous exactly on
                    // a tile boundary and would pick the identity frame.
                    const bool rotate = tile.turn == SurfaceTurn::Rotate180;
                    const auto canonicalAt = [&](double sx, double sz) {
                        const double lx =
                            rotate ? double(tile.unwrapped.x) + 1 - sx
                                   : sx - double(tile.unwrapped.x);
                        const double lz =
                            rotate ? double(tile.unwrapped.z) + 1 - sz
                                   : sz - double(tile.unwrapped.z);
                        return std::pair<double, double>{double(cix) + lx,
                                                         double(ciz) + lz};
                    };
                    const auto [p0x, p0z] = canonicalAt(x, z);
                    const auto [p1x, p1z] = canonicalAt(x1, z1);
                    const auto localTop = [&](double px, double pz) {
                        if (inside.snowTop) return inside.snowTop;
                        const float lx = float(px) - float(cix);
                        const float lz = float(pz) - float(ciz);
                        const auto height = tile_geometry::supportHeight(
                            inside.groundShape, lx, lz);
                        return float(inside.surfaceY) + height.value_or(1.f);
                    };
                    const float top0 = localTop(p0x, p0z),
                                top1 = localTop(p1x, p1z);
                    const Patch canonical =
                        canonicalPatchSphere(*patch, period);
                    // The LOD side samples through its own signed image
                    // frame: at a seam the same chart point can name the
                    // upper alias of the canonical patch, not the identity
                    // coordinate the detailed column uses.
                    const bool lodRotate =
                        WorldWrap::mod(
                            int64_t(std::floor(double(patch->x) / period)) +
                                int64_t(std::floor(double(patch->z) / period)),
                            2) != 0;
                    const auto lodAt = [&](double sx, double sz) {
                        const double lx =
                            lodRotate ? double(patch->x + patch->size()) - sx
                                      : sx - double(patch->x);
                        const double lz =
                            lodRotate ? double(patch->z + patch->zExtent()) - sz
                                      : sz - double(patch->z);
                        return std::pair<double, double>{
                            double(canonical.x) + lx, double(canonical.z) + lz};
                    };
                    const auto [l0x, l0z] = lodAt(x, z);
                    const auto [l1x, l1z] = lodAt(x1, z1);
                    const float y0 =
                        meshHeight(canonical, sampler, float(l0x), float(l0z));
                    const float y1 =
                        meshHeight(canonical, sampler, float(l1x), float(l1z));
                    if (std::abs(top0 - y0) < .0001f &&
                        std::abs(top1 - y1) < .0001f)
                        continue;
                    const float sign = (top0 + top1) >= (y0 + y1) ? 1 : -1;
                    const float layer = inside.material;
                    const float water = inside.water.height();
                    const uint32_t base = uint32_t(result.vertices.size());
                    for (const auto& point :
                         std::array<Point, 4>{{{x, top0, z},
                                               {x1, top1, z1},
                                               {x1, y1, z1},
                                               {x, y0, z}}})
                        result.vertices.push_back(
                            {float(point.x - origin.x), point.y,
                             float(point.z - origin.y), dx[edge] * sign, 0,
                             dz[edge] * sign, 1, 0, 0, -2 - water, 3, layer,
                             0xffffffff});
                    result.indices.insert(
                        result.indices.end(),
                        {base, base + 1, base + 2, base, base + 2, base + 3});
                }
            }
    }
    return result;
}

ColumnBands sampleBands(int cx, int cz, SurfaceSampler& sampler) {
    constexpr int side = Chunk::SIZE_X, slab = Chunk::SIZE_Y;
    int lowGround = WORLD_HEIGHT_Y, highGround = 0;
    int lowWater = WORLD_HEIGHT_Y, highWater = -1;
    for (int z = -1; z <= side; ++z)
        for (int x = -1; x <= side; ++x) {
            const int tx = cx * side + x, tz = cz * side + z;
            const int ground = sampler.groundBed(tx, tz);
            lowGround = std::min(lowGround, ground);
            highGround = std::max(
                highGround, int(std::ceil(sampler.exteriorHeight(tx, tz))) - 1);
            if (x < 0 || x >= side || z < 0 || z >= side) continue;
            const auto lava = sampler.moltenAt(tx, tz);
            if (lava.top) {
                lowWater = std::min(lowWater, int(lava.bottom));
                highWater = std::max(highWater, int(std::ceil(lava.top)) - 1);
            }
            const auto water = sampler.waterAt(tx, tz);
            if (water.wet()) {
                lowWater = std::min(lowWater, water.topTile());
                // Side faces reach down to a lower neighbor. Sample ground
                // only where the neighboring water stands lower.
                for (const auto& [dx, dz] :
                     std::array<Vec2i, 4>{{{1, 0}, {-1, 0}, {0, 1}, {0, -1}}}) {
                    if (tz + dz < 0 || tz + dz >= sampler.depth()) continue;
                    const auto other = sampler.waterAt(tx + dx, tz + dz);
                    if (other.surfaceY >= water.surfaceY) continue;
                    int bed = sampler.height(tx + dx, tz + dz);
                    if (water.reach && !water.fallsToward(other, dx, dz))
                        bed = std::max(bed, ground);
                    lowWater = std::min(lowWater, water.dropBottom(other, bed));
                }
                highWater = std::max(highWater, water.topTile());
            }
        }
    ColumnBands result{{cx, cz, lowGround / slab, highGround / slab}, {}};
    if (highWater >= 0)
        result.water = SurfaceBand{cx, cz, lowWater / slab, highWater / slab};
    return result;
}

float shapeTopAt(SurfaceSampler& sampler, float x, float z) {
    const int ix = int(std::floor(x)), iz = int(std::floor(z));
    const auto column = sampler.column(ix, iz);
    if (column.snowTop) return column.snowTop;
    const auto height = tile_geometry::supportHeight(
        column.groundShape, x - float(ix), z - float(iz));
    return float(column.surfaceY) + height.value_or(1.f);
}

// Exact top and exposed sides of one shaped ground tile. Boundary sides are
// clipped against the neighbour's actual profile, so matching ramp edges
// disappear while a cube/ramp or ramp/ramp mismatch still closes the seam.
void shapedColumn(Mesh& mesh, SurfaceSampler& sampler, int x, int z,
                  const SurfaceColumn& column, const Patch& patch, bool wrapX,
                  bool wrapZ) {
    const auto shape = column.groundShape;
    if (!shape.code()) return;
    const float base = float(column.surfaceY);
    const auto surface = tile_geometry::surface(shape);
    const auto point = [&](Vec3 p) {
        return Point{double(x) + p.x, base + p.y, double(z) + p.z};
    };
    for (unsigned i = 0; i < surface.count; ++i) {
        const auto& polygon = surface.faces[i];
        const float ny = polygon.plane.normal.y;
        if (ny > .01f) {
            // Top wedges, including a corner's two planes and diagonal.
            for (unsigned v = 1; v + 1 < polygon.count; ++v)
                triangle(mesh, point(polygon.vertices[0]),
                         point(polygon.vertices[v]),
                         point(polygon.vertices[v + 1]), column.material);
        } else if (ny < -.01f) {
            continue;  // buried in the substrate below
        } else if (!tile_geometry::boundaryFace(polygon)) {
            // Inset faces (wall thickness, slab side) stay inside the cell.
            float rim = base;
            for (unsigned v = 0; v < polygon.count; ++v)
                rim = std::max(rim, base + polygon.vertices[v].y);
            for (unsigned v = 1; v + 1 < polygon.count; ++v)
                triangle(mesh, point(polygon.vertices[0]),
                         point(polygon.vertices[v]),
                         point(polygon.vertices[v + 1]), column.material, rim);
        }
    }
    constexpr std::array<Face, 4> faces{Face::PosX, Face::NegX, Face::PosZ,
                                        Face::NegZ};
    for (const auto face : faces) {
        const auto polygon = tile_geometry::boundaryFace(shape, face);
        if (!polygon) continue;
        const bool xAxis = face == Face::PosX || face == Face::NegX;
        float low = 1, high = 0;
        for (unsigned i = 0; i < polygon->count; ++i) {
            const float axis =
                xAxis ? polygon->vertices[i].z : polygon->vertices[i].x;
            low = std::min(low, axis);
            high = std::max(high, axis);
        }
        const auto ownTop = [&](float axis) -> std::optional<float> {
            const float lx = xAxis ? (face == Face::PosX ? 1.f : 0.f) : axis;
            const float lz = xAxis ? axis : (face == Face::PosZ ? 1.f : 0.f);
            const auto height = tile_geometry::supportHeight(shape, lx, lz);
            return height ? std::optional<float>(base + *height) : std::nullopt;
        };
        const auto top0 = ownTop(low), top1 = ownTop(high);
        if (!top0 || !top1) continue;

        int nx = x, nz = z;
        if (face == Face::PosX) ++nx;
        if (face == Face::NegX) --nx;
        if (face == Face::PosZ) ++nz;
        if (face == Face::NegZ) --nz;
        const bool outside = (!wrapZ && (nz < 0 || nz >= sampler.depth())) ||
                             (!wrapX && (nx < 0 || nx >= sampler.width()));
        std::optional<float> neighbour0, neighbour1;
        std::optional<SurfaceColumn> columnAt;
        if (!outside) {
            columnAt = sampler.column(nx, nz);
            // Where a partial neighbour does not reach the shared point, the
            // solid below its surface cell bounds the exposed wall.
            const float fallback =
                std::min(base, float(columnAt->surfaceY) + 1.f);
            const auto neighbour = [&](float axis) -> float {
                if (columnAt->roofUnderY > base + 1)
                    return columnAt->floorY + 1;
                if (columnAt->snowTop) return columnAt->snowTop;
                const float lx =
                    xAxis ? (face == Face::PosX ? 0.f : 1.f) : axis;
                const float lz =
                    xAxis ? axis : (face == Face::PosZ ? 0.f : 1.f);
                const auto height =
                    tile_geometry::supportHeight(columnAt->groundShape, lx, lz);
                return height ? float(columnAt->surfaceY) + *height : fallback;
            };
            neighbour0 = neighbour(low);
            neighbour1 = neighbour(high);
        }

        const float xw = float(x) + (face == Face::PosX ? 1.f : 0.f);
        const float zw = float(z) + (face == Face::PosZ ? 1.f : 0.f);
        const auto at = [&](unsigned endpoint) {
            return xAxis ? std::pair{xw, float(z) + (endpoint ? high : low)}
                         : std::pair{float(x) + (endpoint ? high : low), zw};
        };
        const Point normal = face == Face::PosX   ? Point{1, 0, 0}
                             : face == Face::NegX ? Point{-1, 0, 0}
                             : face == Face::PosZ ? Point{0, 0, 1}
                                                  : Point{0, 0, -1};
        const auto [x0, z0] = at(0);
        const auto [x1, z1] = at(1);
        const float bottom0 =
            std::max(base, std::min(*top0, neighbour0.value_or(base)));
        const float bottom1 =
            std::max(base, std::min(*top1, neighbour1.value_or(base)));
        if (*top0 > bottom0 + .0001f || *top1 > bottom1 + .0001f) {
            shadeQuad(mesh,
                      {{{x0, *top0, z0},
                        {x1, *top1, z1},
                        {x1, bottom1, z1},
                        {x0, bottom0, z0}}},
                      {*top0, *top1, *top1, *top0}, normal, column.material);
        }
        // Interior equal-height cubes rely on their shaped neighbour to
        // emit the exposed face. Across a patch edge the cube already has
        // a boundary wall. Face the cube's wall toward the shaped tile so
        // detail coverage masks it using the cube's column.
        const bool samePatch = nx >= patch.x && nx < patch.x + patch.size() &&
                               nz >= patch.z && nz < patch.z + patch.zExtent();
        if (samePatch && columnAt && !columnAt->groundShape.code() &&
            columnAt->surfaceY == column.surfaceY &&
            (*neighbour0 > *top0 + .0001f || *neighbour1 > *top1 + .0001f)) {
            shadeQuad(mesh,
                      {{{x0, *neighbour0, z0},
                        {x1, *neighbour1, z1},
                        {x1, *top1, z1},
                        {x0, *top0, z0}}},
                      {*neighbour0, *neighbour1, *top1, *top0},
                      {-normal.x, -normal.y, -normal.z}, columnAt->material);
        }
        // Below the shaped cell the substrate is a cube. Close the exposed
        // cliff down to the lower neighbour, as the stepped cube path does.
        const float lower0 = neighbour0.value_or(outside ? 0.f : base);
        const float lower1 = neighbour1.value_or(outside ? 0.f : base);
        const float floor0 = std::max(0.f, std::min(base, lower0));
        const float floor1 = std::max(0.f, std::min(base, lower1));
        if (floor0 < base - .0001f || floor1 < base - .0001f) {
            const float layer =
                sampler.materialAt(x, std::max(0, int(base) - 1), z);
            shadeQuad(mesh,
                      {{{x0, base, z0},
                        {x1, base, z1},
                        {x1, floor1, z1},
                        {x0, floor0, z0}}},
                      {base, base, base, base}, normal, layer);
        }
    }
}

// A cliff column has two occupied intervals. Draw the exposed part of
// each against its neighbour, including the wall behind an open recess.
template <typename Wall>
void cliffSide(const SurfaceColumn& column, const SurfaceColumn& neighbor,
               Wall wall) {
    const float top = columnTop(column);
    const float floor = column.roofUnderY < 0 ? top : column.floorY + 1;
    const float otherTop = columnTop(neighbor);
    const float otherFloor =
        neighbor.roofUnderY < 0 ? otherTop : neighbor.floorY + 1;
    const auto emit = [&](float bottom, float high, float rim) {
        if (neighbor.roofUnderY >= 0)
            wall(std::max(bottom, otherFloor),
                 std::min(high, float(neighbor.roofUnderY)), rim);
        wall(std::max(bottom, otherTop), high, rim);
    };
    emit(0, floor, floor);
    if (column.roofUnderY >= 0) emit(column.roofUnderY, top, top);
}

void cliffHorizontal(Mesh& mesh, int x, int z, float x1, float z1,
                     const SurfaceColumn& column, float floorLayer,
                     CoverTexel cover) {
    if (column.roofUnderY < 0) return;
    const float floor = float(column.floorY + 1);
    const float under = float(column.roofUnderY);
    // The patch texture holds the upper surface. Mark the lower face
    // with negative edge kind and carry its own CoverTexel in COLOR0.
    const uint32_t packed = uint32_t(cover.layer) |
                            (uint32_t(cover.density) << 8) |
                            (uint32_t(cover.tint) << 16);
    quad(mesh, {float(x), floor, float(z)}, {float(x), floor, z1},
         {x1, floor, z1}, {x1, floor, float(z)}, floorLayer, -1, -1, packed);
    quad(mesh, {float(x), under, float(z)}, {x1, under, float(z)},
         {x1, under, z1}, {float(x), under, z1}, column.rockMaterial);
}

// Stitch the outer edge of the stepped grid to the adjoining smooth terrain.
// The cliff fades inside its landmark cell, so this join crosses low ground.
void cliffGridEdge(Mesh& mesh, Point a, Point b, float top, float layer) {
    const Point lowA{a.x, top, a.z}, lowB{b.x, top, b.z};
    if ((a.y < top && b.y > top) || (a.y > top && b.y < top)) {
        const float t = (top - a.y) / (b.y - a.y);
        const Point mid{std::lerp(a.x, b.x, t), top, std::lerp(a.z, b.z, t)};
        triangle(mesh, a, mid, lowA, layer);
        triangle(mesh, mid, b, lowB, layer);
    } else {
        quad(mesh, a, b, lowB, lowA, layer);
    }
}

Mesh build(const Patch& p, SurfaceSampler& sampler,
           const std::atomic_bool& cancelled, int materialMap, bool wrapX,
           bool waterOnly, bool wrapZ, bool patchLocal) {
    if (cancelled.load(std::memory_order_relaxed)) return {};
    Mesh mesh;
    if (patchLocal) mesh.origin = {p.x, p.z};
    mesh.water.origin = mesh.origin;
    const int endX = std::min(p.x + p.size(), sampler.width());
    const int endZ = std::min(p.z + p.zExtent(), sampler.depth());
    if (endX <= p.x || endZ <= p.z) return mesh;
    mesh.provisionalWater = sampler.hasUnrefinedWater(p.x, p.z, endX, endZ);
    mesh.weatherAffectsWater = sampler.weatherAffectsWater(
        p.x - p.spacing, p.z - p.spacing, endX + p.spacing, endZ + p.spacing);
    mesh.bounds = {float(p.x - mesh.origin.x),
                   float(Y_CHUNKS * Chunk::SIZE_Y),
                   float(p.z - mesh.origin.y),
                   float(endX - mesh.origin.x),
                   0,
                   float(endZ - mesh.origin.y)};
    mesh.water.bounds = mesh.bounds;
    const bool stepped = p.spacing == 1;
    // Refine the shoreline at up to eight subdivisions per terrain cell.
    // Stepped and nearby patches can still represent each individual tile.
    // Coarse roots use half a terrain cell instead of eight subdivisions:
    // at that distance a 32-tile shoreline still reads correctly, while the
    // old 8-tile recursion produced tens of thousands of water samples per
    // root patch and kept the LOD queue from draining.
    const int waterSpacing =
        p.spacing == RootSpacing ? p.spacing / 2 : std::max(1, p.spacing / 8);
    const int step = channelSpacing(p);
    const bool riverPatch =
        !stepped &&
        sampler.hasChannel(p.x - step, p.z - step, endX + step, endZ + step);
    const bool icePatch = !stepped && sampler.weatherAffectsWater(
                                          p.x - step, p.z - step, endX + step,
                                          endZ + step, false);
    const bool moltenPatch = sampler.hasMolten(p.x, p.z, endX, endZ);
    bool adaptive = riverPatch || icePatch || (!stepped && moltenPatch);
    const bool regularAdaptive = adaptive;
    std::unordered_map<uint64_t, float> corrected;
    const auto point = [&](float x, float z) {
        if (moltenPatch &&
            sampler.hasMolten(int(x) - 1, int(z) - 1, int(x) + 1, int(z) + 1)) {
            auto pos = terrainPoint(p, sampler, x, z);
            for (int dx : {-1, 0})
                for (int dz : {-1, 0}) {
                    const auto lava =
                        sampler.moltenAt(int(x) + dx, int(z) + dz);
                    if (lava.top) pos.y = std::min(pos.y, lava.bottom);
                }
            return pos;
        }
        if (!riverPatch) return terrainPoint(p, sampler, x, z);
        const uint64_t key = (uint64_t(unsigned(x)) << 32) | unsigned(z);
        const auto [it, inserted] = corrected.try_emplace(key);
        if (inserted) it->second = riverTerrainPoint(p, sampler, x, z).y;
        return Point{x, it->second, z};
    };
    TerrainCells cells;
    cells.molten = moltenPatch;
    for (int z = p.z; z < endZ; z += p.spacing) {
        if (cancelled.load(std::memory_order_relaxed)) return {};
        for (int x = p.x; x < endX; x += p.spacing) {
            const bool cliff =
                !stepped && sampler.needsSteppedGeometry(
                                x, z, std::min(x + p.spacing, endX),
                                std::min(z + p.spacing, endZ));
            if (cliff && (x % CliffSpacing || z % CliffSpacing)) continue;
            const int spacing =
                cliff ? std::max(p.spacing, CliffSpacing) : p.spacing;
            const int x1 = std::min(x + spacing, endX);
            const int z1 = std::min(z + spacing, endZ);
            if (cliff) {
                adaptive = true;
                // River and ice refinement must not change the cliff grid:
                // adjacent spans need the same horizontal sample lattice.
                cells.add(sampler, x, z, x1, z1, step, riverPatch, icePatch,
                          true);
            } else if (regularAdaptive)
                cells.add(sampler, x, z, x1, z1, step, riverPatch, icePatch);
            else if (stepped)
                cells.leaves.push_back({x, z, x1, z1, false});
            else
                cells.add(sampler, x, z, x1, z1, p.spacing, false, false);
        }
    }
    if (adaptive) cells.sortEdges();
    std::vector<Point> ring;
    for (const auto cell : cells.leaves) {
        if (cancelled.load(std::memory_order_relaxed)) return {};
        const auto [x, z, endCellX, endCellZ, channel, cliff] = cell;
        const float x1 = endCellX, z1 = endCellZ;
        if (moltenPatch && sampler.hasMolten(x, z, endCellX, endCellZ))
            for (int az = z; az < endCellZ; ++az)
                for (int ax = x; ax < endCellX; ++ax)
                    moltenTile(mesh, sampler, ax, az);
        if (stepped || (cliff && !waterOnly)) {
            if (waterOnly) {
                waterTile(mesh, sampler, x, z, sampler.waterAt(x, z), wrapX,
                          wrapZ);
                continue;
            }
            const int mx = (x + endCellX) / 2, mz = (z + endCellZ) / 2;
            const auto column = sampler.column(mx, mz);
            if (stepped && !column.snowTop && column.groundShape.code()) {
                shapedColumn(mesh, sampler, x, z, column, p, wrapX, wrapZ);
                waterTile(mesh, sampler, x, z, column.water, wrapX, wrapZ);
                continue;
            }
            const float y = columnTop(column);
            quad(mesh, {float(x), y, float(z)}, {float(x), y, z1}, {x1, y, z1},
                 {x1, y, float(z)}, column.material, -1,
                 column.glacier ? -1.f : 0.f,
                 column.glacier ? 0u : 0xffffffffu);
            if (column.roofUnderY >= 0) {
                CoverTexel cover;
                const auto layer =
                    sampler.materialAt(mx, column.floorY, mz, &cover);
                cliffHorizontal(mesh, x, z, x1, z1, column, layer, cover);
            }
            const int dx[4] = {-1, 1, 0, 0}, dz[4] = {0, 0, -1, 1};
            for (int edge = 0; edge < 4; ++edge) {
                const bool boundary = edge == 0   ? x == p.x
                                      : edge == 1 ? x1 == endX
                                      : edge == 2 ? z == p.z
                                                  : z1 == endZ;
                const int nx = edge == 0 ? x - 1 : edge == 1 ? endCellX : mx;
                const int nz = edge == 2 ? z - 1 : edge == 3 ? endCellZ : mz;
                const bool outside =
                    (!wrapZ && (nz < 0 || nz >= sampler.depth())) ||
                    (!wrapX && (nx < 0 || nx >= sampler.width()));
                const Point a = edge == 0   ? Point{float(x), 0, float(z)}
                                : edge == 1 ? Point{x1, 0, z1}
                                : edge == 2 ? Point{x1, 0, float(z)}
                                            : Point{float(x), 0, z1};
                const Point b = edge == 0   ? Point{float(x), 0, z1}
                                : edge == 1 ? Point{x1, 0, float(z)}
                                : edge == 2 ? Point{float(x), 0, float(z)}
                                            : Point{x1, 0, z1};
                if (cliff && !outside &&
                    !sampler.needsSteppedGeometry(nx, nz, nx + 1, nz + 1)) {
                    const bool alongZ = edge < 2;
                    const auto& positions =
                        alongZ ? cells.xs.at(int(a.x)) : cells.zs.at(int(a.z));
                    const int start = int(alongZ ? a.z : a.x);
                    const int end = int(alongZ ? b.z : b.x);
                    const auto onEdge = [&](int pos) {
                        return alongZ ? point(a.x, pos) : point(pos, a.z);
                    };
                    auto prev =
                        std::lower_bound(positions.begin(), positions.end(),
                                         std::min(start, end));
                    for (auto next = prev + 1; *prev < std::max(start, end);
                         ++prev, ++next) {
                        const auto first = onEdge(*prev);
                        const auto second = onEdge(*next);
                        cliffGridEdge(mesh, start < end ? first : second,
                                      start < end ? second : first, y,
                                      column.rockMaterial);
                    }
                    continue;
                }
                const auto quadWall = [&](float low, float high, float rim,
                                          float layer, float kind) {
                    if (column.glacier) rim = -1;
                    shadeQuad(mesh,
                              {{{a.x, low, a.z},
                                {b.x, low, b.z},
                                {b.x, high, b.z},
                                {a.x, high, a.z}}},
                              {rim, rim, rim, rim},
                              {float(dx[edge]), 0, float(dz[edge])}, layer,
                              kind);
                };
                const int sampleX = cliff ? cliffSample(nx, CliffSpacing) : nx;
                const int sampleZ = cliff ? cliffSample(nz, CliffSpacing) : nz;
                const bool intervals =
                    column.roofUnderY >= 0 ||
                    (!outside && !cliff && sampler.hasCliffRoof(nx, nz));
                const auto wallLayer = [&](int tileY) {
                    // The top of an overlap wall is a continuation of the
                    // surface. Preserve the strata below it and on cliffs.
                    if (column.snowTop && tileY > column.surfaceY)
                        return column.material;
                    return !column.glacier && boundary && !outside &&
                                   tileY >= int(y) - 2
                               ? column.material
                               : sampler.materialAt(mx, tileY, mz);
                };
                const auto wall = [&](float bottom, float top, float rim) {
                    if (bottom >= top) return;
                    if (cliff) {
                        quadWall(bottom, top, rim, column.rockMaterial, 0);
                        return;
                    }
                    for (float y0 = bottom; y0 < top;) {
                        const float layer = wallLayer(y0);
                        int nextY = int(std::floor(y0)) + 1;
                        while (nextY < top && wallLayer(nextY) == layer)
                            ++nextY;
                        quadWall(y0, std::min(top, float(nextY)), rim, layer,
                                 boundary && !intervals ? 2.f : 0.f);
                        y0 = nextY;
                    }
                };
                if (cliff || intervals) {
                    SurfaceColumn neighbor{};
                    neighbor.surfaceY = -1;
                    if (!outside) neighbor = sampler.column(sampleX, sampleZ);
                    cliffSide(column, neighbor, wall);
                } else {
                    const float other = sampler.exteriorHeight(nx, nz);
                    const float bottom =
                        outside ? 0
                        : boundary
                            ? std::max(0.f, std::min(other, y) - SteppedSkirt)
                            : other;
                    wall(bottom, y, y);
                }
            }
            if (stepped) {
                waterTile(mesh, sampler, x, z, column.water, wrapX, wrapZ);
                continue;
            }
        }
        if (channel && waterOnly) {
            channelWater(mesh, sampler, x, z, endCellX, endCellZ, wrapX, wrapZ);
            continue;
        }
        const auto center = point((x + x1) * .5f, (z + z1) * .5f);
        if (adaptive)
            cells.ring(cell, point, ring);
        else {
            const auto corners = terrainRing(p, sampler, x, z, x1, z1);
            ring.assign(corners.begin(), corners.end());
        }
        const float error =
            std::abs(center.y - (ring[0].y + point(x1, z1).y) * .5f);
        if (!channel) mesh.error = std::max(mesh.error, error);
        const bool flat = ring.size() == 4 && error <= 1.f;
        if (!waterOnly && !cliff) {
            const int mx = int(center.x), mz = int(center.z);
            const bool iced = icePatch && sampler.iceTop(mx, mz) > 0;
            const float layer =
                iced ? float(sampler.column(mx, mz).material) : -1.f;
            if (flat)
                quad(mesh, ring[0], ring[1], ring[2], ring[3], layer);
            else
                for (size_t i = 0; i < ring.size(); ++i)
                    triangle(mesh, center, ring[i], ring[(i + 1) % ring.size()],
                             layer);
        }
        if (channel) {
            channelWater(mesh, sampler, x, z, endCellX, endCellZ, wrapX, wrapZ);
            continue;
        }
        const auto water = [&](auto&& self, int ax, int az, int bx,
                               int bz) -> void {
            const int mx = (ax + bx) / 2, mz = (az + bz) / 2;
            const auto sample = sampler.waterAt(mx, mz);
            if (bx - ax > waterSpacing || bz - az > waterSpacing) {
                // Refine shore cells and any edited footprint. Broad areas
                // of deep sea and high land keep the coarse tessellation.
                if (!sampler.uniformWater(ax, az, bx, bz, sample)) {
                    const int sx = std::max(ax + 1, mx);
                    const int sz = std::max(az + 1, mz);
                    self(self, ax, az, sx, sz);
                    if (sx < bx) self(self, sx, az, bx, sz);
                    if (sz < bz) self(self, ax, sz, sx, bz);
                    if (sx < bx && sz < bz) self(self, sx, sz, bx, bz);
                    return;
                }
            }
            if (!sample.wet()) return;
            mesh.lakeSurface.include(sample, mx, mz);
            const float level = sample.height();
            const auto cap = [&](Point a, Point b, Point c) {
                if (std::min({a.y, b.y, c.y}) >= level ||
                    std::max({a.x, b.x, c.x}) <= ax ||
                    std::min({a.x, b.x, c.x}) >= bx ||
                    std::max({a.z, b.z, c.z}) <= az ||
                    std::min({a.z, b.z, c.z}) >= bz)
                    return;
                std::array<Point, 8> polygon{a, b, c};
                size_t count = 3;
                const auto clip = [&](auto distance) {
                    std::array<Point, 8> next;
                    size_t n = 0;
                    for (size_t i = 0; i < count; ++i) {
                        const auto u = polygon[i], v = polygon[(i + 1) % count];
                        const float du = distance(u), dv = distance(v);
                        if (du >= 0) next[n++] = u;
                        if ((du < 0) != (dv < 0) && du != 0 && dv != 0) {
                            const float t = du / (du - dv);
                            next[n++] = {std::lerp(u.x, v.x, t),
                                         std::lerp(u.y, v.y, t),
                                         std::lerp(u.z, v.z, t)};
                        }
                    }
                    std::copy_n(next.begin(), n, polygon.begin());
                    count = n;
                };
                clip([&](Point v) { return level - v.y; });
                clip([&](Point v) { return v.x - ax; });
                clip([&](Point v) { return bx - v.x; });
                clip([&](Point v) { return v.z - az; });
                clip([&](Point v) { return bz - v.z; });
                for (size_t i = 1; i + 1 < count; ++i) {
                    const std::array points{polygon[0], polygon[i],
                                            polygon[i + 1]};
                    const auto surface = [level](Point p) {
                        p.y = level;
                        return p;
                    };
                    const size_t first = mesh.water.vertices.size();
                    triangle(mesh.water, surface(points[0]), surface(points[1]),
                             surface(points[2]), -2);
                    for (size_t v = first; v < mesh.water.vertices.size(); ++v)
                        mesh.water.vertices[v].tint =
                            sample.surfaceTint(level - points[v - first].y);
                }
            };
            if (cliff) {
                const float bed = sampler.groundBed(mx, mz) + 1;
                cap({float(x), bed, float(z)}, {float(x), bed, z1},
                    {x1, bed, z1});
                cap({float(x), bed, float(z)}, {x1, bed, z1},
                    {x1, bed, float(z)});
            } else if (flat) {
                cap(ring[0], ring[1], ring[2]);
                cap(ring[0], ring[2], ring[3]);
            } else
                for (size_t i = 0; i < ring.size(); ++i)
                    cap(center, ring[i], ring[(i + 1) % ring.size()]);
        };
        water(water, x, z, int(x1), int(z1));
    }
    if (!waterOnly) {
        // Smooth patches: skirts on inner edges hide cracks against neighbours
        // of any resolution; walls down to the floor close finite-world edges.
        for (int edge = 0; edge < 4; ++edge) {
            const bool outer = edge == 0   ? !wrapX && p.x == 0
                               : edge == 1 ? !wrapX && endX == sampler.width()
                               : edge == 2 ? !wrapZ && p.z == 0
                                           : !wrapZ && endZ == sampler.depth();
            if (stepped) continue;
            const float skirt = skirtDepth(p, mesh.error);
            const int length = edge < 2 ? endZ - p.z : endX - p.x;
            std::vector<int> offsets;
            if (adaptive) {
                const auto& edgeVertices =
                    edge < 2 ? cells.xs.at(edge == 0 ? p.x : endX)
                             : cells.zs.at(edge == 2 ? p.z : endZ);
                const int start = edge < 2 ? p.z : p.x;
                for (int coordinate : edgeVertices)
                    offsets.push_back(coordinate - start);
            } else {
                for (int at = 0; at < length; at += p.spacing)
                    offsets.push_back(at);
                offsets.push_back(length);
            }
            for (size_t i = 1; i < offsets.size(); ++i) {
                const int at = offsets[i - 1];
                if (cancelled.load(std::memory_order_relaxed)) return {};
                const int next = offsets[i];
                const float x = edge < 2 ? (edge == 0 ? p.x : endX) : p.x + at;
                const float z = edge < 2 ? p.z + at : (edge == 2 ? p.z : endZ);
                const float xx = edge < 2 ? x : p.x + next;
                const float zz = edge < 2 ? p.z + next : z;
                const int ix = edge < 2 ? (edge == 0 ? p.x : endX - 1)
                                        : int((x + xx) * .5f);
                const int iz = edge < 2 ? int((z + zz) * .5f)
                                        : (edge == 2 ? p.z : endZ - 1);
                if (sampler.needsSteppedGeometry(ix, iz, ix + 1, iz + 1))
                    continue;
                const auto a = point(x, z), b = point(xx, zz);
                const float bottom =
                    outer ? 0 : std::max(0.f, std::min(a.y, b.y) - skirt);
                const Point lowA{x, bottom, z}, lowB{xx, bottom, zz};
                const float edgeKind = outer ? 0.f : 1.f;
                // Outward normals are used to test detailed coverage on the
                // owning side, even when the skirt is shaded as top terrain.
                if (edge == 0 || edge == 3)
                    quad(mesh, b, a, lowA, lowB, -1, -1, edgeKind);
                else
                    quad(mesh, a, b, lowB, lowA, -1, -1, edgeKind);
            }
        }
        if (stepped) {
            for (int cz = p.z / 16; cz < (endZ + 15) / 16; ++cz)
                for (int cx = p.x / 16; cx < (endX + 15) / 16; ++cx) {
                    mesh.bands.push_back(sampleBands(cx, cz, sampler));
                }
        }
        // Ground cover: one texel per tile on stepped patches, so the hand-over
        // to detailed chunks matches; the material map's grid elsewhere.
        mesh.coverSize = stepped ? p.size() : std::max(1, materialMap);
        mesh.covers.resize(size_t(mesh.coverSize) * mesh.coverSize * 4);
        for (int z = 0; z < mesh.coverSize; ++z) {
            if (cancelled.load(std::memory_order_relaxed)) return {};
            for (int x = 0; x < mesh.coverSize; ++x) {
                const auto c = sampler.cover(
                    p.x + (x + .5) * p.size() / mesh.coverSize,
                    p.z + (z + .5) * p.zExtent() / mesh.coverSize);
                const size_t i = (size_t(z) * mesh.coverSize + x) * 4;
                mesh.covers[i] = c.layer;
                mesh.covers[i + 1] = c.density;
                mesh.covers[i + 2] = uint8_t(c.tint & 255);
                mesh.covers[i + 3] = uint8_t(c.tint >> 8);
            }
        }
        mesh.mapSize = stepped ? 1 : std::max(1, materialMap);
        mesh.materials.resize(mesh.mapSize * mesh.mapSize * 4);
        for (int z = 0; z < mesh.mapSize; ++z) {
            if (cancelled.load(std::memory_order_relaxed)) return {};
            for (int x = 0; x < mesh.mapSize; ++x) {
                const auto [surface, rock] = sampler.surfaceMaterials(
                    p.x + (x + .5) * p.size() / mesh.mapSize,
                    p.z + (z + .5) * p.zExtent() / mesh.mapSize);
                const int i = (z * mesh.mapSize + x) * 4;
                mesh.materials[i] = surface & 255;
                mesh.materials[i + 1] = surface >> 8;
                mesh.materials[i + 2] = rock & 255;
                mesh.materials[i + 3] = rock >> 8;
            }
        }
        // Far-field standing grass: a coarse fixed grid of grass clumps per
        // patch. Their scale follows the patch spacing (4 m at spacing 1,
        // 256 m at root spacing 64), so the far field is just enough
        // silhouette and colour to read as grass out to the preset range.
        for (int gz = 0; gz < GrassCells; ++gz) {
            if (cancelled.load(std::memory_order_relaxed)) return {};
            for (int gx = 0; gx < GrassCells; ++gx) {
                const double wx =
                    p.x + (gx + .5) * p.size() / double(GrassCells);
                const double wz =
                    p.z + (gz + .5) * p.zExtent() / double(GrassCells);
                if (wx >= endX || wz >= endZ) continue;
                const auto g = sampler.grassCanopy(int(std::floor(wx)),
                                                   int(std::floor(wz)));
                if (g.height <= 0 || g.coverage <= 0 || !g.species) continue;
                mesh.grass.push_back(
                    {float(wx - mesh.origin.x), g.baseY,
                     float(wz - mesh.origin.y), g.height, g.coverage, g.r, g.g,
                     g.b, uint16_t(g.seed), g.species, uint8_t(g.seed % 8)});
            }
        }
    }
    mesh.waterMapSize = stepped ? p.size() : std::max(1, materialMap);
    mesh.waterLevels.resize(size_t(mesh.waterMapSize) * mesh.waterMapSize * 2);
    for (int z = 0; z < mesh.waterMapSize; ++z) {
        if (cancelled.load(std::memory_order_relaxed)) return {};
        for (int x = 0; x < mesh.waterMapSize; ++x) {
            const int level = std::max(
                0,
                sampler
                    .waterAt(p.x + (x + .5) * p.size() / mesh.waterMapSize,
                             p.z + (z + .5) * p.zExtent() / mesh.waterMapSize)
                    .surfaceY);
            const size_t i = (size_t(z) * mesh.waterMapSize + x) * 2;
            mesh.waterLevels[i] = level & 255;
            mesh.waterLevels[i + 1] = level >> 8;
        }
    }
    // Share smooth normals and indexed vertices. Water and coplanar voxel
    // faces in particular should not consume six vertices per quad.
    for (auto& v : mesh.vertices)
        if (v.layer == -1 && v.ny > 0.01f && !riverPatch) {
            // Grid-aligned differences reuse the heights sampled for the
            // surface instead of four fresh off-grid samples per vertex.
            const int x = mesh.origin.x + int(v.x);
            const int z = mesh.origin.y + int(v.z), step = p.spacing;
            const float dx =
                (sampler.height(x + step, z) - sampler.height(x - step, z)) /
                (2.f * step);
            const float dz =
                (sampler.height(x, z + step) - sampler.height(x, z - step)) /
                (2.f * step);
            const float n = std::sqrt(dx * dx + dz * dz + 1);
            v.nx = -dx / n;
            v.ny = 1 / n;
            v.nz = -dz / n;
        }
    using Key = std::array<uint32_t, sizeof(BlockVertex) / sizeof(uint32_t)>;
    struct Hash {
        size_t operator()(const Key& k) const {
            size_t h = 0;
            for (auto n : k) h ^= size_t(n) + 0x9e3779b9 + (h << 6) + (h >> 2);
            return h;
        }
    };
    const auto indexVertices = [](Geometry& geometry) {
        std::unordered_map<Key, uint32_t, Hash> unique;
        std::vector<BlockVertex> vertices;
        unique.reserve(geometry.vertices.size() / 2);
        vertices.reserve(geometry.vertices.size() / 2);
        for (auto& index : geometry.indices) {
            const auto& v = geometry.vertices[index];
            const auto [it, inserted] = unique.emplace(
                std::bit_cast<Key>(v), uint32_t(vertices.size()));
            if (inserted) vertices.push_back(v);
            index = it->second;
        }
        geometry.vertices = std::move(vertices);
    };
    indexVertices(mesh);
    indexVertices(mesh.water);
    // The distant skin shares existing indexed vertices. Tangent Z is
    // unused by solid terrain. Sample adjoining cells at this elevation
    // only, including wall rims so silhouettes stay closed.
    if (!waterOnly) {
        std::unordered_map<uint64_t, float> heights;
        const int offset = std::max(1, p.spacing / 2);
        size_t n = 0;
        for (auto& v : mesh.vertices) {
            if (++n % 512 == 0 && cancelled.load(std::memory_order_relaxed))
                return {};
            if (v.layer < -1 || v.ny < 0 || v.v < 0) continue;
            const int x = mesh.origin.x + int(v.x),
                      z = mesh.origin.y + int(v.z);
            float sum = 0;
            for (int dx : {-offset, offset - 1})
                for (int dz : {-offset, offset - 1}) {
                    int sx = x + dx, sz = z + dz;
                    float delta =
                        std::abs(float(sampler.height(sx, sz) + 1) - v.y);
                    if (delta > (stepped ? .99f : 1.01f)) continue;
                    auto [it, added] = heights.try_emplace(editKey(sx, sz));
                    if (added) it->second = sampler.grassHeight(sx, sz);
                    sum += it->second;
                }
            v.tz = .21f * sum;
            mesh.bounds.maxY = std::max(mesh.bounds.maxY, v.y + v.tz * 1.1f);
        }
    }
    if (!mesh.water.vertices.empty()) {
        auto& bounds = mesh.water.bounds;
        bounds.minX = bounds.minZ = std::numeric_limits<float>::infinity();
        bounds.maxX = bounds.maxZ = -std::numeric_limits<float>::infinity();
        for (const auto& v : mesh.water.vertices) {
            bounds.minX = std::min(bounds.minX, v.x);
            bounds.maxX = std::max(bounds.maxX, v.x);
            bounds.minZ = std::min(bounds.minZ, v.z);
            bounds.maxZ = std::max(bounds.maxZ, v.z);
        }
    }
    return mesh;
}
}  // namespace TerrainLod
