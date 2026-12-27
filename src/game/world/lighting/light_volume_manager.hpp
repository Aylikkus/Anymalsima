#pragma once

#include <memory>
#include <optional>
#include <unordered_map>
#include <vector>

#include "world/chunk/camera_work_queue.hpp"
#include "world/chunk/chunk_manager.hpp"
#include "world/lighting/block_light_propagator.hpp"
#include "world/lighting/diffuse_volumes.hpp"
#include "world/lighting/light_volume.hpp"

class SunLightPropagator;

// Main-thread owner of the GPU light volumes sampled by the block shader.
//
// Every drawn chunk owns one 18^3 slot inside a paged 3D atlas. A slot holds
// the chunk's light cells plus a one-cell border copied from its 26
// neighbors, so the trilinear filter interpolates identical values on both
// sides of a chunk face. Light changes only re-upload slots; they never
// remesh. Pages avoid one texture per chunk (bgfx caps textures at 4096).
//
// Each page has a second RGBA8 texture with the same slot layout holding
// ground-cover density, diffuse and direct sky, and validity, sampled as
// u_cover_volume through the same u_light_slot/u_light_chunk uniforms.
class LightVolumeManager {
   public:
    // Slots per page along each axis; keep in sync with LIGHT_PAGE_INV in
    // shaders/block/block.frag.
    static constexpr int SlotsX = 8, SlotsY = 8, SlotsZ = 4;
    static constexpr int SlotsPerPage = SlotsX * SlotsY * SlotsZ;
    static constexpr int PageX = SlotsX * LightVolume::SizeX;  // 144
    static constexpr int PageY = SlotsY * LightVolume::SizeY;  // 144
    static constexpr int PageZ = SlotsZ * LightVolume::SizeZ;  // 72
    static constexpr int MaxPages = 16;
    // Sampler stages of u_light_volume and u_cover_volume in the block
    // program (keep in sync with block.frag and TerrainLodManager's joins).
    static constexpr uint8_t VolumeStage = 2;
    static constexpr uint8_t CoverStage = 5;

    // blockLight: optional source of artificial light chroma; sunLight:
    // optional, tells which chunks still show estimated sky light (bound
    // with u_light_chunk.w = 2, darkened by the structure sky occlusion map
    // in block.frag). Both must outlive the manager.
    LightVolumeManager(ChunkManager& chunks, const DataStorage<Block>& blocks,
                       const BlockLightPropagator* blockLight = nullptr,
                       SunLightPropagator* sunLight = nullptr);
    ~LightVolumeManager();
    LightVolumeManager(const LightVolumeManager&) = delete;
    LightVolumeManager& operator=(const LightVolumeManager&) = delete;

    // Refreshes dirty slots near the focus within a frame budget and evicts
    // slots that have not been drawn recently. Call once per frame after
    // ChunkManager::uploadReadyMeshes and before drawing, so a volume that
    // waited for its chunk's new mesh changes in the same frame as it.
    void update(Vec3 focus);
    // Appends the light uniforms of a chunk about to be drawn, building its
    // volume immediately when it has none. Returns false when no slot is
    // available; the chunk must then be skipped this frame.
    bool prepare(const ChunkCoord& coord);
    // Faces meeting distant terrain this frame, bits -X, +X, -Z, +Z.
    void setLodEdges(ChunkCoord coord, uint8_t mask);
    bool bind(const ChunkCoord& coord, std::vector<ShaderProperty*>& uniforms);
    DiffuseVolumes::Stats diffuseStats() const {
        return diffuse ? diffuse->stats() : DiffuseVolumes::Stats{};
    }
    size_t surfaceUploads() const { return uploads; }
    double surfaceUploadMs() const { return uploadMs; }
    bool diffuseIdle() const;
    size_t pageCount() const { return pages.size(); }
    size_t slotCount() const { return slots.size(); }

   private:
    size_t uploads = 0;
    double uploadMs = 0;
    struct Binding {
        ShaderProperty
            chunk;            // u_light_chunk: XZ phase, slab y - 1, light mode
        ShaderProperty slot;  // u_light_slot: slot base texel in the page
    };
    // Pages are heap-pinned: ShaderProperty cannot be moved safely, and
    // queued draw commands keep pointers to these bindings.
    struct Page {
        bgfx::TextureHandle texture = BGFX_INVALID_HANDLE;
        bgfx::TextureHandle coverTexture = BGFX_INVALID_HANDLE;
        ShaderProperty sampler;
        ShaderProperty coverSampler;
        std::array<Binding, SlotsPerPage> bindings;
        std::vector<uint16_t> free;
    };
    struct Slot {
        uint16_t page = 0;
        uint16_t index = 0;
        uint64_t lastUsed = 0;
        uint8_t lodEdges = 0;
    };
    struct CachedCells {
        LightVolume::Cells cells;
        LightVolume::CoverCells cover;
        bool valid = false;
        uint64_t lastUsed = 0;
    };

    void changed(const ChunkCoord& coord);
    void forget(const ChunkCoord& coord);
    bool allocate(const ChunkCoord& coord);
    void release(const ChunkCoord& coord);
    void rebuild(const ChunkCoord& coord, const Slot& slot);
    const CachedCells* cells(const ChunkCoord& coord);
    bool addPage();
    bool pageUnavailable = false;

    ChunkManager& chunks;
    const DataStorage<Block>& blocks;
    const BlockLightPropagator* blockLight;
    const SunLightPropagator* sunLight;
    Signal<const ChunkCoord&>::Connection readyConnection;
    Signal<const ChunkCoord&>::Connection removedConnection;
    Signal<const ChunkCoord&>::Connection lightConnection;
    std::vector<std::unique_ptr<Page>> pages;
    std::unordered_map<ChunkCoord, Slot> slots;
    std::unordered_map<ChunkCoord, CachedCells> cache;
    CameraWorkQueue dirty;
    // Frame at which a dirty slot started waiting for its chunk's remesh.
    std::unordered_map<ChunkCoord, uint64_t> deferredSince;
    // R sun, G block light, BA block light chroma.
    bgfx::TextureFormat::Enum format = bgfx::TextureFormat::RGBA8;
    uint64_t frame = 1;
    LightVolume::Volume scratch;
    LightVolume::CoverVolume coverScratch;
    LightVolume::Volume surfaceScratch;
    std::unique_ptr<DiffuseVolumes> diffuse;
};
