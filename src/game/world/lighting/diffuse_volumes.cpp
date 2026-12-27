#include "world/lighting/diffuse_volumes.hpp"

#include "render/ui_context.hpp"
#include "world/lighting/diffuse_skylight.hpp"
#include "world/sky/sky_height_map.hpp"

namespace {
constexpr int Size = Chunk::SIZE_X;
static_assert(Size == Chunk::SIZE_Y && Size == Chunk::SIZE_Z);
constexpr int Radius = (sky::DiffuseSkylight::Reach + 4 + Size - 1) / Size;
// Leave workers available for incoming geometry and direct light.
constexpr int MaxJobs = 2;

// A free point inside the cell's air portion. Shaped and compound solids do
// not occupy the whole cell; tracing from its centre can start inside them.
std::optional<Vec3> airProbe(const voxel_light::Cell& material) {
    constexpr Vec2 Candidates[] = {{.5f, .5f},   {.25f, .5f},  {.75f, .5f},
                                   {.5f, .25f},  {.5f, .75f},  {.25f, .25f},
                                   {.75f, .25f}, {.25f, .75f}, {.75f, .75f}};
    if (material.compound) {
        tile_geometry::CellGeometry geometry;
        for (const auto& piece : material.compound->pieces)
            geometry.tryAdd(piece);
        if (material.compound->environment)
            geometry.append(*material.compound->environment);
        for (auto at : Candidates) {
            float bestLength = 0;
            tile_geometry::VerticalInterval best{};
            for (const auto& gap : geometry.freeIntervals(at)) {
                const float length = gap.high - gap.low;
                if (length > bestLength + 1e-5f ||
                    (std::abs(length - bestLength) <= 1e-5f &&
                     gap.high > best.high)) {
                    bestLength = length;
                    best = gap;
                }
            }
            if (bestLength > .02f)
                return Vec3{at.x, .5f * (best.low + best.high), at.y};
        }
        return std::nullopt;
    }
    if (!material.shape.code()) return std::nullopt;
    for (auto at : Candidates) {
        const auto height =
            tile_geometry::supportHeight(material.shape, at.x, at.y);
        if (!height) return Vec3{at.x, .5f, at.y};
        if (*height < 1 - 1e-3f) return Vec3{at.x, .5f * (*height + 1), at.y};
    }
    return std::nullopt;
}
}  // namespace

struct DiffuseVolumes::Input {
    ChunkCoord coord;
    SurfaceTopology topology;
    SunLightPropagator::Light direct;
    std::unordered_map<uint64_t, sky::TilePtr> maps;
    std::unordered_map<ChunkCoord,
                       std::shared_ptr<const SunLightPropagator::Opacity>>
        slabs;

    std::unique_ptr<LightVolume::Cells> build(std::stop_token stop,
                                              Columns& dependencies) const {
        // Unpack each visited column once. A ray often spends several
        // steps in the same column and neighbouring probes share paths.
        std::unordered_map<TilePos, sky::Column> columns;
        auto column = [&](int x, int z) -> const sky::Column* {
            if (x < 0 || z < 0) return nullptr;
            const TilePos key{x, 0, z};
            if (auto it = columns.find(key); it != columns.end())
                return &it->second;
            // Missing columns matter too. Their arrival can unblock a ray.
            auto id = SkyHeightMap::columnKey(x / Size, z / Size);
            dependencies.insert(id);
            auto map = maps.find(id);
            if (map == maps.end()) return nullptr;
            return &columns
                        .emplace(key, map->second->column(
                                          sky::Tile::index(x % Size, z % Size)))
                        .first->second;
        };
        auto loaded = [&](TilePos p) -> std::optional<voxel_light::Cell> {
            if (p.x < 0 || p.y < 0 || p.z < 0) return std::nullopt;
            auto it = slabs.find({unsigned(p.x / Size), unsigned(p.y / Size),
                                  unsigned(p.z / Size)});
            if (it == slabs.end()) {
                const auto map =
                    maps.find(SkyHeightMap::columnKey(p.x / Size, p.z / Size));
                if (map != maps.end() &&
                    map->second->clearAir(
                        sky::Tile::index(p.x % Size, p.z % Size), p.y))
                    return voxel_light::Cell{};
                return std::nullopt;
            }
            return it->second->at(
                Chunk::cell(p.x % Size, p.y % Size, p.z % Size));
        };
        sky::DiffuseSkylight field({topology, column, loaded});
        auto out = std::make_unique<LightVolume::Cells>();
        const auto& own = *slabs.at(coord);
        for (int i = 0; i < Chunk::CellCount; ++i) {
            if (stop.stop_requested()) return {};
            const auto material = own.at(i);
            (*out)[4 * i + 3] = 255;
            if (material.solidOpaque()) continue;
            (*out)[4 * i + 2] = direct[i] * 17;
            const bool partial = material.compound || material.shape.code();
            // Only shaded air beside a surface needs additional fill. Leave
            // full translucent cubes (liquids, leaves) to the voxel response,
            // but shaped cells hold open air beside their own geometry.
            if (direct[i] == 15 || (material.opacity && !partial)) continue;

            const TilePos p{int(coord.x) * Size + i % Size,
                            int(coord.y) * Size + (i / Size) % Size,
                            int(coord.z) * Size + i / (Size * Size)};
            const auto probe = partial ? airProbe(material) : std::nullopt;
            if (partial && !probe) continue;
            bool adjacent = bool(probe);
            if (!adjacent) {
                for (const auto& step : voxel_light::Steps) {
                    const auto q =
                        topology
                            .canonicalTile(p.x + step[0], p.z + step[2],
                                           p.y + step[1])
                            .canonical;
                    // Adjacency is the only lookup outside the ray field.
                    if (q.x >= 0 && q.z >= 0)
                        dependencies.insert(
                            SkyHeightMap::columnKey(q.x / Size, q.z / Size));
                    const auto neighbor = loaded(q);
                    if (neighbor && neighbor->opacity) {
                        adjacent = true;
                        break;
                    }
                }
            }
            if (!adjacent) continue;
            const auto sample =
                probe ? field.sampleAt(p, *probe) : field.sample(p);
            (*out)[4 * i + 1] = uint8_t(
                std::lround(255 * std::clamp(sample.exposure(), 0.f, 1.f)));
        }
        return out;
    }
};

DiffuseVolumes::DiffuseVolumes(SunLightPropagator& sun) : sun(sun) {
    pending.setTopology(sun.chunks.topology());
    pending.setPeriodX(sun.chunks.wrap().tiles);
    connection = sun.opacityChanged.connect(
        [this](uint64_t key) { changes.insert(key); });
}
DiffuseVolumes::~DiffuseVolumes() {
    sun.opacityChanged.disconnect(connection);
    // Workers own all their snapshots, including the shape coverage.
    for (auto& job : jobs) job.cancel.request_stop();
    for (auto& job : jobs) job.future.wait();
}

void DiffuseVolumes::request(ChunkCoord coord) {
    if (!sun.sky || entries.contains(coord)) return;
    entries.emplace(coord, Entry{++revision, {}, {}});
    pending.insert(coord);
}
void DiffuseVolumes::forget(ChunkCoord coord) {
    if (cells(coord)) totals.cachedBytes -= sizeof(LightVolume::Cells);
    entries.erase(coord);
    pending.erase(coord);
}
const LightVolume::Cells* DiffuseVolumes::cells(ChunkCoord coord) const {
    auto it = entries.find(coord);
    return it == entries.end() ? nullptr : it->second.data.get();
}

void DiffuseVolumes::invalidate() {
    if (changes.empty()) return;
    // The result knows which columns its rays actually read. Keep
    // concurrent changes until collection instead of cancelling a whole
    // neighbourhood for every arriving slab.
    for (auto& job : jobs) job.changed.insert(changes.begin(), changes.end());
    for (auto& [coord, entry] : entries) {
        const auto key = SkyHeightMap::columnKey(coord.x, coord.z);
        const bool own = changes.contains(key);
        if (!own && !std::ranges::any_of(entry.dependencies, [&](auto id) {
                return changes.contains(id);
            }))
            continue;
        // Coalesce bursts of streamed columns before capturing a new
        // neighbourhood. A single edit stays immediate. Bound the wait
        // even when the camera moves every frame.
        if (changes.size() > 1 || entry.deadline) {
            if (!entry.deadline) entry.deadline = frame + 12;
            entry.readyFrame = std::min(frame + 3, entry.deadline);
        }
        if (own) entry.revision = ++revision;
        pending.insert(coord);
    }
    changes.clear();
}

bool DiffuseVolumes::capture(ChunkCoord coord, Input& input) const {
    if (!sun.isComplete(coord)) return false;
    input.coord = coord;
    input.topology = sun.chunks.topology();
    input.direct = sun.states.at(coord).direct;
    for (int z = -Radius; z <= Radius; ++z)
        for (int x = -Radius; x <= Radius; ++x) {
            ChunkCoord n;
            if (!sun.offset(coord, x, 0, z, n)) continue;
            auto key = SkyHeightMap::columnKey(n.x, n.z);
            if (auto map = sun.sky->tile(n.x, n.z))
                input.maps.emplace(key, std::move(map));
            for (int dy = -1; dy <= sky::DiffuseSkylight::Reach / Size; ++dy) {
                if (!sun.offset(coord, x, dy, z, n)) continue;
                auto it = sun.states.find(n);
                if (it == sun.states.end()) continue;
                if (it->second.opacityStale || !it->second.opacity)
                    return false;
                input.slabs.emplace(n, it->second.opacity);
            }
        }
    return input.slabs.contains(coord);
}

std::vector<ChunkCoord> DiffuseVolumes::update(Vec3 focus) {
    using namespace std::chrono_literals;
    ++frame;
    invalidate();
    std::vector<ChunkCoord> published;
    for (size_t i = 0; i < jobs.size();) {
        const auto entry = entries.find(jobs[i].coord);
        if (entry == entries.end() ||
            entry->second.revision != jobs[i].revision)
            jobs[i].cancel.request_stop();
        if (jobs[i].future.wait_for(0s) != std::future_status::ready) {
            ++i;
            continue;
        }
        auto job = std::move(jobs[i]);
        jobs.erase(jobs.begin() + i);
        auto it = entries.find(job.coord);
        bool current =
            it != entries.end() && job.revision == it->second.revision;
        try {
            auto [result, dependencies, ms] = job.future.get();
            if (current) {
                current = !std::ranges::any_of(dependencies, [&](auto id) {
                    return job.changed.contains(id);
                });
                it->second.dependencies = std::move(dependencies);
                if (current)
                    pending.erase(job.coord);
                else
                    pending.insert(job.coord);
            }
            ++totals.completed;
            totals.discarded += !current;
            totals.workerMs += ms;
            totals.longestMs = std::max(totals.longestMs, ms);
            if (current && (!it->second.data || *it->second.data != *result)) {
                if (!it->second.data) totals.cachedBytes += sizeof(*result);
                it->second.data = std::move(result);
                published.push_back(job.coord);
            }
        } catch (...) {
            if (current) pending.insert(job.coord);
            throw;
        }
    }
    if (jobs.size() >= MaxJobs || pending.empty()) return published;
    const auto ordered = pending.ordered(focus, false);
    const auto start = std::chrono::steady_clock::now();
    for (auto coord : ordered) {
        if (jobs.size() >= MaxJobs ||
            std::chrono::steady_clock::now() - start > 750us)
            break;
        auto& entry = entries.at(coord);
        if (frame < entry.readyFrame) continue;
        if (std::any_of(jobs.begin(), jobs.end(),
                        [&](auto& job) { return job.coord == coord; }))
            continue;
        Input input;
        if (!capture(coord, input)) continue;
        std::stop_source cancel;
        entry.deadline = 0;
        jobs.push_back(
            {coord,
             entry.revision,
             cancel,
             sun.pool.submit_task([snapshot = std::move(input),
                                   stop = cancel.get_token()] {
                 using namespace std::chrono;
                 const auto start = steady_clock::now();
                 Columns dependencies;
                 auto data = snapshot.build(stop, dependencies);
                 return Result{
                     std::move(data), std::move(dependencies),
                     duration<double, std::milli>(steady_clock::now() - start)
                         .count()};
             }),
             {}});
        pending.erase(coord);
    }
    return published;
}
