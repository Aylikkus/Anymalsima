#pragma once

#include "world/lighting/light_volume.hpp"
#include "world/lighting/sunlight_propagator.hpp"

// Main thread. Requests come from drawn volumes, including their borders.
// R is reserved for cover at upload, G diffuse, B direct, A valid.
class DiffuseVolumes {
   public:
    explicit DiffuseVolumes(SunLightPropagator& sun);
    ~DiffuseVolumes();
    DiffuseVolumes(const DiffuseVolumes&) = delete;
    DiffuseVolumes& operator=(const DiffuseVolumes&) = delete;

    void request(ChunkCoord coord);
    void forget(ChunkCoord coord);
    const LightVolume::Cells* cells(ChunkCoord coord) const;
    std::vector<ChunkCoord> update(Vec3 focus);
    bool idle() const {
        return jobs.empty() && pending.empty() && changes.empty();
    }

   private:
    struct Input;
    struct Entry {
        uint64_t revision;
        std::unique_ptr<LightVolume::Cells> data;
    };
    struct Job {
        ChunkCoord coord;
        uint64_t revision;
        std::future<std::unique_ptr<LightVolume::Cells>> future;
    };
    SunLightPropagator& sun;
    Signal<uint64_t>::Connection connection;
    uint64_t revision = 0;
    std::unordered_map<ChunkCoord, Entry> entries;
    std::unordered_set<uint64_t> changes;
    CameraWorkQueue pending;
    std::vector<Job> jobs;
    void invalidate();
    bool capture(ChunkCoord coord, Input& input) const;
};
