#pragma once

#include <algorithm>
#include <deque>
#include <functional>
#include <string>
#include <unordered_map>
#include <vector>

#include "render/frustrum.hpp"
#include "render/render_target.hpp"
#include "world/chunk/chunk_manager.hpp"
#include "world/flora/flora_mesh_builder.hpp"
#include "world/lighting/block_light_propagator.hpp"
#include "world/lighting/light_renderer.hpp"
#include "world/lod/terrain_lod.hpp"

class GroundedProbe;
class SkyHeightMap;
class TerrainLodManager;

// Main-thread GPU side of plants (docs/handoff/flora.md, sections 5 and 6).
//
// Meshes come from FloraMeshBuilder, one per (species, variant, stage), built
// on demand within a per-frame budget and shared by every instance. Each
// chunk with plants keeps a cache of its instances (base position, yaw,
// scale, seed, growth stage, light at the base tile, ground colour), rebuilt
// when its plants, light or tiles change. Every frame, plants within
// their fade distance are grouped by mesh and drawn with one instanced draw
// per mesh in DrawLayer::GAME (the foliage program). Each plant fades out
// with a dither over the last fifth of a distance that grows with its
// height (fadeDistance): tufts and flowers end near 45-55 m, bushes at
// FadeEnd, inside the detailed-chunk radius. Small plants are the most
// numerous, so this bounds per-frame instance work.
class FloraRenderer {
   public:
    static constexpr float FadeEnd = 100;
    // Large plants (bushes, shrubs) continue beyond the detailed chunks as
    // billboards out to here, cross-fading with their detailed plants at
    // the detailed fade distance.
    static constexpr float BushBillboardEnd = 600;
    // Fade distance of a plant `height` metres tall.
    static float fadeDistance(float height) {
        return std::clamp(35.f + 35.f * height, 45.f, FadeEnd);
    }
    static constexpr int InstanceStride = 80;  // five vec4, foliage.vert

    FloraRenderer(ChunkManager& chunks, const IAssets& assets,
                  const World& world, IRenderer& renderer);
    ~FloraRenderer();
    FloraRenderer(const FloraRenderer&) = delete;
    FloraRenderer& operator=(const FloraRenderer&) = delete;

    // now: seconds (wind). today: game day for growth stages (day 0 until
    // the world clock exists).
    void render(RenderTarget& target, const Camera& camera,
                const Frustum& frustum, LightRenderer& lights, double now,
                double today, ShaderProperty& water,
                const GroundedProbe* probe = nullptr);

    // The map must outlive the renderer.
    void setSkyLight(SkyHeightMap& map);
    void snowChanged(const ChunkCoord& coord);
    // Optional block light chroma (coloured lamps tint plants).
    // The propagator must outlive the renderer.
    void setBlockLight(const BlockLightPropagator* light) {
        blockLight = light;
    }

    void setGrassEdits(const TerrainEdits* e) { grassEdits = e; }
    // Far-field standing grass clumps are read from the terrain LOD patches.
    void setTerrainLod(const TerrainLodManager* lod) { terrainLod = lod; }
    void setGrassQuality(int level) {
        const int quality = std::clamp(level, 0, 2);
        grassScale = quality * .125f + .75f;
        // Detailed chunk columns reach keepRadius around the camera's chunk;
        // blades must finish fading before that hand-over to the LOD canopy.
        const int keep =
            std::max(0, TerrainLod::Qualities[quality].chunkRadius - 1);
        grassReach = std::max(1.f, float(keep * Chunk::SIZE_X) - 2.f);
        grassLodDistance = TerrainLod::Qualities[quality].grassLodDistance;
    }
    // Skip chunks the terrain renderer is not drawing (distant LOD proxy).
    void setChunkDrawn(std::function<bool(const ChunkCoord&)> drawn) {
        chunkDrawn = std::move(drawn);
    }
    size_t grassBytes() const { return uploaded; }
    size_t grassTriangles() const { return triangles; }
    size_t drawnPlants() const { return drawn; }
    size_t drawnBillboards() const { return billboardsDrawn; }
    size_t drawCalls() const { return calls; }
    size_t meshCount() const { return meshes.size(); }
    // Main-thread time of the last render() (cache upkeep, grouping,
    // instance upload), in milliseconds.
    double cpuMilliseconds() const { return cpuMs; }

   private:
    struct MeshEntry {
        FloraMesh cpu;  // kept alive: the GPU mesh references its arrays
        MeshHandle gpu;
    };
    struct Plant {
        uint32_t mesh;
        double x, y, z;  // base, world (canonical X)
        // i_data0.w .. i_data3.z except the position; data[10] is the packed
        // block light (foliage_light::pack). diffuse is i_data4.x.
        float data[12];
        float diffuse;
        float fade;  // fade distance (also data[11])
    };
    struct ChunkPlants {
        std::vector<Plant> plants;
        uint64_t lastRefresh = 0;
        bool valid = false;
    };
    struct BillboardEntry {
        FloraMesh cpu;
        MeshHandle gpu;
        float height = 1;
        float radius = 1;
    };

    static uint32_t meshKey(uint8_t species, int variant, FloraStage stage) {
        return uint32_t(species) << 16 | uint32_t(variant) << 8 |
               uint32_t(stage);
    }
    const MeshEntry* mesh(uint32_t key, int& budget);
    void rebuild(const ChunkCoord& coord, ChunkPlants& cache, double today);
    void rebuildGrass(const ChunkCoord& coord, ChunkPlants& cache);
    const BillboardEntry* billboardMesh(uint8_t species);
    void drawBillboards(RenderTarget& target, const Camera& camera,
                        const Frustum& frustum,
                        const std::vector<ShaderProperty*>& base, double ex,
                        double ey, double ez, double today);
    ShaderProperty contact, body;
    std::string grassShader = "grass";
    void invalidate(const ChunkCoord& coord);

    ChunkManager& chunks;
    const IAssets& assets;
    const World& world;
    IRenderer& renderer;
    FloraMeshBuilder builder;
    std::unordered_map<uint32_t, MeshEntry> meshes;
    std::unordered_map<uint8_t, BillboardEntry> billboardMeshes;
    std::unordered_map<ChunkCoord, ChunkPlants> caches;
    uint64_t refreshSerial = 0;
    std::deque<bgfx::InstanceDataBuffer> instances;  // stable addresses
    ShaderProperty albedo, normals, eyeUniform, params;
    std::string shader = "foliage";
    Signal<const ChunkCoord&>::Connection readyConnection, floraConnection,
        lightConnection, removedConnection;
    std::vector<float> speciesFade;  // by Flora id - 1
    double lastToday = 0;
    SkyHeightMap* skyMap = nullptr;
    Signal<uint64_t>::Connection skyConnection;
    uint64_t skyOcclusionVersion = 0;
    const BlockLightPropagator* blockLight = nullptr;
    const TerrainEdits* grassEdits = nullptr;
    double grassDay = 0;
    float grassScale = 1;
    float grassReach = 118;
    float grassLodDistance = TerrainLod::Qualities[0].grassLodDistance;
    const TerrainLodManager* terrainLod = nullptr;
    std::function<bool(const ChunkCoord&)> chunkDrawn;
    size_t uploaded = 0, triangles = 0;
    size_t drawn = 0, billboardsDrawn = 0, calls = 0;
    double cpuMs = 0;
};
