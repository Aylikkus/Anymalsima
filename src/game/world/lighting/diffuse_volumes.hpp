#pragma once

#include <stop_token>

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
    struct Stats {
        size_t completed = 0, discarded = 0, cachedBytes = 0;
        double workerMs = 0, longestMs = 0;
    };
    Stats stats() const { return totals; }
    bool idle() const {
        return jobs.empty() && pending.empty() && changes.empty();
    }

   private:
    struct Input;
    using Columns = std::unordered_set<uint64_t>;
    struct Entry {
        uint64_t revision;
        std::unique_ptr<LightVolume::Cells> data;
        Columns dependencies;
        uint64_t readyFrame = 0, deadline = 0;
    };
    Stats totals;
    struct Result {
        std::unique_ptr<LightVolume::Cells> data;
        Columns dependencies;
        double ms;
    };
    struct Job {
        ChunkCoord coord;
        uint64_t revision;
        std::stop_source cancel;
        std::future<Result> future;
        Columns changed;
    };
    SunLightPropagator& sun;
    Signal<uint64_t>::Connection connection;
    uint64_t revision = 0, frame = 0;
    std::unordered_map<ChunkCoord, Entry> entries;
    std::unordered_set<uint64_t> changes;
    CameraWorkQueue pending;
    std::vector<Job> jobs;
    void invalidate();
    bool capture(ChunkCoord coord, Input& input) const;
};
