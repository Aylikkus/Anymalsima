#include "world/lighting/light_volume_manager.hpp"

#include <chrono>
#include <cstring>
#include <iostream>
#include <stdexcept>

#include "world/lighting/diffuse_volumes.hpp"

namespace {
// Generous idle windows: re-acquiring a slot rebuilds it synchronously, so
// turning the camera back must not rebuild hundreds of volumes at once.
constexpr uint64_t SlotIdleFrames = 1800;
constexpr uint64_t CacheIdleFrames = 1800;
constexpr int RebuildsPerFrame = 64;
// Upper bound on waiting for a pending remesh, so light still updates when a
// chunk keeps being remeshed.
constexpr uint64_t MaxMeshWaitFrames = 30;
constexpr auto RebuildBudget = std::chrono::microseconds(1500);

// X wraps around the world (wrap disabled: plain offsets).
// Signed neighborhood through the shape topology. `turn` is the image frame
// of the neighbor relative to the centre chunk.
template <typename F>
void forNeighborhood(const SurfaceTopology& topology, const ChunkCoord& coord,
                     F&& fn) {
    for (int dz = -1; dz <= 1; ++dz)
        for (int dy = -1; dy <= 1; ++dy)
            for (int dx = -1; dx <= 1; ++dx) {
                const int64_t y = int64_t{coord.y} + dy;
                if (y < 0 || y >= Y_CHUNKS) continue;
                const ChunkImage image = topology.canonicalChunk(
                    int64_t{coord.x} + dx, y, int64_t{coord.z} + dz);
                const ChunkCoord n{image.canonical.x, unsigned(y),
                                   image.canonical.z};
                fn(n, dx, dy, dz, image.turn);
            }
}
}  // namespace

LightVolumeManager::LightVolumeManager(ChunkManager& chunks,
                                       const DataStorage<Block>& blocks,
                                       const BlockLightPropagator* blockLight,
                                       SunLightPropagator* sunLight)
    : chunks(chunks),
      blocks(blocks),
      blockLight(blockLight),
      sunLight(sunLight) {
    const auto* caps = bgfx::getCaps();
    if (!(caps->supported & BGFX_CAPS_TEXTURE_3D))
        throw std::runtime_error("Light volumes require 3D texture support");
    auto supports = [&](bgfx::TextureFormat::Enum f) {
        return (caps->formats[f] & BGFX_CAPS_FORMAT_TEXTURE_3D) != 0;
    };
    if (!supports(format))
        throw std::runtime_error("Light volumes require RGBA8 3D textures");
    if (sunLight) diffuse = std::make_unique<DiffuseVolumes>(*sunLight);
    readyConnection = chunks.becameReady.connect(
        [this](const ChunkCoord& coord) { changed(coord); });
    lightConnection = chunks.lightChanged.connect(
        [this](const ChunkCoord& coord) { changed(coord); });
    removedConnection = chunks.removed.connect(
        [this](const ChunkCoord& coord) { forget(coord); });
    // Reserve a small baseline before LOD textures can consume the bgfx
    // texture handle space. More pages are added lazily while available.
    addPage();
    addPage();
}

LightVolumeManager::~LightVolumeManager() {
    chunks.becameReady.disconnect(readyConnection);
    chunks.lightChanged.disconnect(lightConnection);
    chunks.removed.disconnect(removedConnection);
    // bgfx defers destruction until frames referencing the pages finish.
    for (auto& page : pages) {
        if (bgfx::isValid(page->texture)) bgfx::destroy(page->texture);
        if (bgfx::isValid(page->coverTexture))
            bgfx::destroy(page->coverTexture);
    }
}

void LightVolumeManager::changed(const ChunkCoord& coord) {
    if (auto it = cache.find(coord); it != cache.end())
        it->second.valid = false;
    // The chunk's cells appear in its own slot and in the border of every
    // neighbor (faces, edges and corners).
    forNeighborhood(chunks.topology(), coord,
                    [&](const ChunkCoord& n, int, int, int, SurfaceTurn) {
                        if (slots.contains(n)) dirty.insert(n);
                    });
}

void LightVolumeManager::forget(const ChunkCoord& coord) {
    release(coord);
    cache.erase(coord);
    if (diffuse) diffuse->forget(coord);
    dirty.erase(coord);
    deferredSince.erase(coord);
    // Neighbors fall back to clamping their own edge cells.
    forNeighborhood(chunks.topology(), coord,
                    [&](const ChunkCoord& n, int, int, int, SurfaceTurn) {
                        if (slots.contains(n)) dirty.insert(n);
                    });
}

const LightVolumeManager::CachedCells* LightVolumeManager::cells(
    const ChunkCoord& coord) {
    auto it = cache.find(coord);
    if (it != cache.end() && it->second.valid) {
        it->second.lastUsed = frame;
        return &it->second;
    }
    if (!chunks.isReady(coord)) return nullptr;
    auto& entry = it != cache.end() ? it->second : cache[coord];
    if (!chunks.withChunkLocked(coord, [&](const Chunk& chunk) {
            const auto* chroma =
                blockLight ? blockLight->chroma(coord) : nullptr;
            LightVolume::encode(chunk, blocks,
                                chroma ? chroma->data() : nullptr, entry.cells);
            LightVolume::encodeCover(chunk, entry.cover);
        }))
        return nullptr;
    entry.valid = true;
    entry.lastUsed = frame;
    return &entry;
}

bool LightVolumeManager::addPage() {
    auto page = std::make_unique<Page>();
    page->texture = bgfx::createTexture3D(
        PageX, PageY, PageZ, false, format,
        BGFX_SAMPLER_U_CLAMP | BGFX_SAMPLER_V_CLAMP | BGFX_SAMPLER_W_CLAMP);
    if (!bgfx::isValid(page->texture)) {
        std::cerr << "Light volume page unavailable; using existing pages\n";
        pageUnavailable = true;
        return false;
    }
    page->sampler.initTexture("u_light_volume", VolumeStage, page->texture);
    page->coverTexture = bgfx::createTexture3D(
        PageX, PageY, PageZ, false, format,
        BGFX_SAMPLER_U_CLAMP | BGFX_SAMPLER_V_CLAMP | BGFX_SAMPLER_W_CLAMP);
    if (!bgfx::isValid(page->coverTexture)) {
        std::cerr << "Ground cover volume page unavailable; using existing "
                     "pages\n";
        bgfx::destroy(page->texture);
        pageUnavailable = true;
        return false;
    }
    page->coverSampler.initTexture("u_cover_volume", CoverStage,
                                   page->coverTexture);
    for (auto& binding : page->bindings) {
        binding.chunk.initVec4("u_light_chunk", {0, 0, 0, 0});
        binding.slot.initVec4("u_light_slot", {0, 0, 0, 0});
    }
    page->free.reserve(SlotsPerPage);
    for (int i = SlotsPerPage - 1; i >= 0; --i)
        page->free.push_back(static_cast<uint16_t>(i));
    pages.push_back(std::move(page));
    return true;
}

bool LightVolumeManager::allocate(const ChunkCoord& coord) {
    for (size_t p = 0; p < pages.size(); ++p) {
        auto& page = *pages[p];
        if (page.free.empty()) continue;
        slots[coord] = {static_cast<uint16_t>(p), page.free.back(), frame};
        page.free.pop_back();
        return true;
    }
    if (!pageUnavailable && pages.size() < MaxPages) {
        if (addPage()) return allocate(coord);
    }
    // Reuse the least recently drawn slot. A slot drawn this frame is never
    // stolen: its queued draw still reads the binding's current values.
    auto victim = slots.end();
    for (auto it = slots.begin(); it != slots.end(); ++it)
        if (it->second.lastUsed < frame &&
            (victim == slots.end() ||
             it->second.lastUsed < victim->second.lastUsed))
            victim = it;
    if (victim == slots.end()) return false;
    const auto reused = victim->second;
    dirty.erase(victim->first);
    deferredSince.erase(victim->first);
    slots.erase(victim);
    slots[coord] = {reused.page, reused.index, frame};
    return true;
}

void LightVolumeManager::release(const ChunkCoord& coord) {
    const auto it = slots.find(coord);
    if (it == slots.end()) return;
    pages[it->second.page]->free.push_back(it->second.index);
    slots.erase(it);
}

void LightVolumeManager::rebuild(const ChunkCoord& coord, const Slot& slot) {
    std::array<const LightVolume::Cells*, 27> neighborhood{};
    std::array<const LightVolume::CoverCells*, 27> coverNeighborhood{};
    std::array<const LightVolume::Cells*, 27> sky{};
    static constexpr LightVolume::Cells missing{};
    std::array<bool, 27> rotated{};
    forNeighborhood(
        chunks.topology(), coord,
        [&](const ChunkCoord& n, int dx, int dy, int dz, SurfaceTurn turn) {
            const auto* entry = cells(n);
            const int i = LightVolume::neighbor(dx, dy, dz);
            neighborhood[i] = entry ? &entry->cells : nullptr;
            coverNeighborhood[i] = entry ? &entry->cover : nullptr;
            if (entry && diffuse) {
                diffuse->request(n);
                sky[i] = diffuse->cells(n);
            }
            if (!sky[i]) sky[i] = &missing;
            rotated[size_t(i)] = turn == SurfaceTurn::Rotate180;
        });
    if (!neighborhood[LightVolume::neighbor(0, 0, 0)]) return;
    LightVolume::build(neighborhood, scratch, rotated);
    LightVolume::buildCover(coverNeighborhood, coverScratch, rotated);
    LightVolume::build(sky, surfaceScratch, rotated);
    for (size_t i = 0; i < coverScratch.size(); ++i)
        surfaceScratch[4 * i] = coverScratch[i];

    const int sx = slot.index % SlotsX;
    const int sy = (slot.index / SlotsX) % SlotsY;
    const int sz = slot.index / (SlotsX * SlotsY);
    const auto texels =
        LightVolume::SizeX * LightVolume::SizeY * LightVolume::SizeZ;
    const bgfx::Memory* memory = bgfx::alloc(texels * LightVolume::Channels);
    std::memcpy(memory->data, scratch.data(), scratch.size());
    auto& page = *pages[slot.page];
    bgfx::updateTexture3D(page.texture, 0, uint16_t(sx * LightVolume::SizeX),
                          uint16_t(sy * LightVolume::SizeY),
                          uint16_t(sz * LightVolume::SizeZ), LightVolume::SizeX,
                          LightVolume::SizeY, LightVolume::SizeZ, memory);
    const auto start = std::chrono::steady_clock::now();
    bgfx::updateTexture3D(
        page.coverTexture, 0, uint16_t(sx * LightVolume::SizeX),
        uint16_t(sy * LightVolume::SizeY), uint16_t(sz * LightVolume::SizeZ),
        LightVolume::SizeX, LightVolume::SizeY, LightVolume::SizeZ,
        bgfx::copy(surfaceScratch.data(), uint32_t(surfaceScratch.size())));
    ++uploads;
    uploadMs += std::chrono::duration<double, std::milli>(
                    std::chrono::steady_clock::now() - start)
                    .count();
}

bool LightVolumeManager::diffuseIdle() const {
    return !diffuse || (diffuse->idle() && dirty.empty());
}

void LightVolumeManager::update(Vec3 focus) {
    if (diffuse)
        for (auto coord : diffuse->update(focus))
            forNeighborhood(chunks.topology(), coord,
                            [&](ChunkCoord n, int, int, int, SurfaceTurn) {
                                if (slots.contains(n)) dirty.insert(n);
                            });
    ++frame;
    dirty.setTopology(chunks.topology());
    dirty.setPeriodX(chunks.wrap().tiles);
    const auto started = std::chrono::steady_clock::now();
    int rebuilt = 0;
    for (const auto& coord : dirty.ordered(focus, false)) {
        if (rebuilt >= RebuildsPerFrame ||
            (rebuilt &&
             std::chrono::steady_clock::now() - started >= RebuildBudget))
            break;
        const auto it = slots.find(coord);
        if (it == slots.end()) {
            dirty.erase(coord);
            deferredSince.erase(coord);
            continue;
        }
        // An edit changes opacity before its new geometry is uploaded. The
        // drawn (old) faces next to a placed block would sample that now
        // opaque cell and turn black, so the volume waits for the mesh.
        if (chunks.hasUploadedMesh(coord) && !chunks.isMeshUploaded(coord)) {
            const auto since = deferredSince.try_emplace(coord, frame).first;
            if (frame - since->second < MaxMeshWaitFrames) continue;
        }
        dirty.erase(coord);
        deferredSince.erase(coord);
        rebuild(coord, it->second);
        ++rebuilt;
    }
    for (auto it = slots.begin(); it != slots.end();) {
        it->second.lodEdges = 0;
        if (it->second.lastUsed + SlotIdleFrames < frame) {
            pages[it->second.page]->free.push_back(it->second.index);
            dirty.erase(it->first);
            deferredSince.erase(it->first);
            it = slots.erase(it);
        } else {
            ++it;
        }
    }
    for (auto it = cache.begin(); it != cache.end();) {
        if (it->second.lastUsed + CacheIdleFrames < frame) {
            // A stationary view may draw for minutes without any uploads.
            // Keep watching edits in every slab used by a live slot.
            bool inUse = false;
            forNeighborhood(chunks.topology(), it->first,
                            [&](ChunkCoord n, int, int, int, SurfaceTurn) {
                                if (slots.contains(n)) inUse = true;
                            });
            if (inUse) {
                it->second.lastUsed = frame;
                ++it;
                continue;
            }
            if (diffuse) diffuse->forget(it->first);
            it = cache.erase(it);
        } else
            ++it;
    }
}

bool LightVolumeManager::prepare(const ChunkCoord& coord) {
    auto it = slots.find(coord);
    if (it == slots.end()) {
        if (!chunks.isReady(coord) || !allocate(coord)) return false;
        it = slots.find(coord);
        rebuild(coord, it->second);
        dirty.erase(coord);
        deferredSince.erase(coord);
    }
    it->second.lastUsed = frame;
    return true;
}

void LightVolumeManager::setLodEdges(ChunkCoord coord, uint8_t mask) {
    if (auto it = slots.find(coord); it != slots.end())
        it->second.lodEdges = mask;
}

bool LightVolumeManager::bind(const ChunkCoord& coord,
                              std::vector<ShaderProperty*>& uniforms) {
    if (!prepare(coord)) return false;
    const auto it = slots.find(coord);
    auto& page = *pages[it->second.page];
    auto& binding = page.bindings[it->second.index];
    // The shader samples the slot in chunk-local coordinates. Estimated sky
    // light ignores structures above the chunk; w = 2 lets the shader shade
    // it with the sky occlusion map, as distant terrain is, until the sweep
    // lands.
    const float estimated =
        sunLight && sunLight->isEstimated(coord) ? 2.f : 1.f;
    binding.chunk.setVec4({float((coord.x % CHUNKS_PER_REGION) * Chunk::SIZE_X),
                           float(coord.y) * Chunk::SIZE_Y - 1.f,
                           float((coord.z % CHUNKS_PER_REGION) * Chunk::SIZE_Z),
                           estimated});
    const int index = it->second.index;
    binding.slot.setVec4({float(index % SlotsX * LightVolume::SizeX),
                          float(index / SlotsX % SlotsY * LightVolume::SizeY),
                          float(index / (SlotsX * SlotsY) * LightVolume::SizeZ),
                          float(it->second.lodEdges)});
    uniforms.push_back(&binding.chunk);
    uniforms.push_back(&binding.slot);
    uniforms.push_back(&page.sampler);
    uniforms.push_back(&page.coverSampler);
    return true;
}
