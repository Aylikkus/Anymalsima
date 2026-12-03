#pragma once

// Lightweight wall/CPU/phase instrumentation for player-visible paths.
//
// Everything is disabled unless ANYM_MEASURE is set in the environment, so a
// normal build pays only one boolean check per instrumented scope. A run
// records aggregate phases (wall time, process CPU time, call count and work
// units), named counters/scalars, process RSS snapshots and per-run wall-clock
// traces. The table is printed at exit (or by an explicit dump()).
//
// Process CPU time is used so parallel worker scopes can be summed: the total
// CPU column exceeding wall time is the parallelism actually obtained.

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#if defined(__linux__)
#include <ctime>
#endif

namespace anym::measure {

namespace detail {

inline uint64_t processCpuNanos() {
#if defined(__linux__)
    timespec ts{};
    if (clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &ts) == 0)
        return uint64_t(ts.tv_sec) * 1000000000ull + uint64_t(ts.tv_nsec);
#endif
    return 0;
}

inline uint64_t wallNanos() {
    return uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
                        std::chrono::steady_clock::now().time_since_epoch())
                        .count());
}

struct MemoryReading {
    uint64_t resident = 0;
    uint64_t peak = 0;
};

inline MemoryReading readMemory() {
    MemoryReading reading;
#if defined(__linux__)
    if (FILE* file = std::fopen("/proc/self/status", "r")) {
        char line[256];
        while (std::fgets(line, sizeof(line), file)) {
            unsigned long long kb = 0;
            if (std::sscanf(line, "VmRSS: %llu kB", &kb) == 1)
                reading.resident = kb * 1024ull;
            else if (std::sscanf(line, "VmHWM: %llu kB", &kb) == 1)
                reading.peak = kb * 1024ull;
        }
        std::fclose(file);
    }
#endif
    return reading;
}

struct PhaseRecord {
    std::string name;
    uint64_t wallNs = 0;
    uint64_t cpuNs = 0;
    uint64_t calls = 0;
    uint64_t work = 0;
};

struct SnapshotRecord {
    std::string label;
    uint64_t resident = 0;
    uint64_t peak = 0;
    uint64_t ownerBytes = 0;
};

struct Recorder {
    std::mutex mutex;
    std::vector<PhaseRecord> phases;
    std::unordered_map<std::string, size_t> phaseIndex;
    std::unordered_map<std::string, uint64_t> counters;
    std::unordered_map<std::string, double> scalars;
    std::vector<SnapshotRecord> snapshots;
    bool dumped = false;
    bool enabled = false;

    Recorder() {
        const char* value = std::getenv("ANYM_MEASURE");
        enabled = value && value[0] && std::strcmp(value, "0") != 0;
    }

    static Recorder& instance() {
        static Recorder recorder;
        // Registered after the recorder so its atexit handler runs before the
        // recorder's destructor still owns the phase storage.
        static const int dumpRegistered = [] {
            std::atexit([] { Recorder::instance().dump(); });
            return 0;
        }();
        (void)dumpRegistered;
        return recorder;
    }

    PhaseRecord& phaseFor(std::string_view name) {
        auto found = phaseIndex.find(std::string(name));
        if (found != phaseIndex.end()) return phases[found->second];
        const size_t index = phases.size();
        phases.push_back(PhaseRecord{std::string(name)});
        phaseIndex.emplace(std::string(name), index);
        return phases.back();
    }

    void addPhase(std::string_view name, uint64_t wall, uint64_t cpu,
                  uint64_t work) {
        std::lock_guard lock(mutex);
        PhaseRecord& record = phaseFor(name);
        record.wallNs += wall;
        record.cpuNs += cpu;
        record.calls += 1;
        record.work += work;
    }

    void addCount(std::string_view name, uint64_t amount) {
        std::lock_guard lock(mutex);
        counters[std::string(name)] += amount;
    }

    void noteScalar(std::string_view name, double value) {
        std::lock_guard lock(mutex);
        double& slot = scalars[std::string(name)];
        slot = std::max(slot, value);
    }

    void addSnapshot(std::string_view label, uint64_t ownerBytes) {
        const MemoryReading memory = readMemory();
        std::lock_guard lock(mutex);
        snapshots.push_back(
            {std::string(label), memory.resident, memory.peak, ownerBytes});
    }

    void dump() {
        if (!enabled) return;
        std::vector<PhaseRecord> phaseCopy;
        std::vector<SnapshotRecord> snapshotCopy;
        std::vector<std::pair<std::string, uint64_t>> counterCopy;
        std::vector<std::pair<std::string, double>> scalarCopy;
        {
            std::lock_guard lock(mutex);
            if (dumped) return;
            dumped = true;
            phaseCopy = phases;
            snapshotCopy = snapshots;
            counterCopy.assign(counters.begin(), counters.end());
            scalarCopy.assign(scalars.begin(), scalars.end());
        }
        std::sort(counterCopy.begin(), counterCopy.end());
        std::sort(scalarCopy.begin(), scalarCopy.end());

        const MemoryReading memory = readMemory();
        std::fprintf(stderr,
                     "\n=== Anymalsima measurements ===\n"
                     "process RSS now %.1f MiB (%llu bytes), peak %.1f MiB "
                     "(%llu bytes)\n\n",
                     double(memory.resident) / (1024.0 * 1024.0),
                     (unsigned long long)memory.resident,
                     double(memory.peak) / (1024.0 * 1024.0),
                     (unsigned long long)memory.peak);

        std::fprintf(stderr, "%-44s %10s %10s %8s %14s\n", "phase", "wall s",
                     "cpu s", "calls", "work");
        for (const auto& phase : phaseCopy) {
            std::fprintf(stderr, "%-44s %10.3f %10.3f %8llu %14llu\n",
                         phase.name.c_str(), double(phase.wallNs) / 1e9,
                         double(phase.cpuNs) / 1e9,
                         (unsigned long long)phase.calls,
                         (unsigned long long)phase.work);
        }

        if (!counterCopy.empty()) {
            std::fprintf(stderr, "\ncounters\n");
            for (const auto& [name, value] : counterCopy)
                std::fprintf(stderr, "  %-42s %llu\n", name.c_str(),
                             (unsigned long long)value);
        }
        if (!scalarCopy.empty()) {
            std::fprintf(stderr, "\nscalars (max seen)\n");
            for (const auto& [name, value] : scalarCopy)
                std::fprintf(stderr, "  %-42s %.3f\n", name.c_str(), value);
        }
        if (!snapshotCopy.empty()) {
            std::fprintf(stderr, "\nsnapshots\n%-40s %10s %10s %12s\n", "label",
                         "rss MiB", "peak MiB", "owner MiB");
            for (const auto& snapshot : snapshotCopy)
                std::fprintf(stderr, "%-40s %10.1f %10.1f %12.1f\n",
                             snapshot.label.c_str(),
                             double(snapshot.resident) / (1024.0 * 1024.0),
                             double(snapshot.peak) / (1024.0 * 1024.0),
                             double(snapshot.ownerBytes) / (1024.0 * 1024.0));
        }
        std::fflush(stderr);
    }
};

}  // namespace detail

inline bool enabled() { return detail::Recorder::instance().enabled; }

inline uint64_t currentRssBytes() { return detail::readMemory().resident; }

inline uint64_t peakRssBytes() { return detail::readMemory().peak; }

inline uint64_t nowNanos() { return detail::wallNanos(); }

// One timed section. `work` is an optional count (regions, samples, spans,
// probes) printed beside the aggregate time.
class ScopedPhase {
   public:
    explicit ScopedPhase(std::string_view name, uint64_t work = 0)
        : name(name), active(enabled()), work(work) {
        if (!active) return;
        wallStart = detail::wallNanos();
        cpuStart = detail::processCpuNanos();
    }

    ~ScopedPhase() {
        if (!active) return;
        const uint64_t wall = detail::wallNanos() - wallStart;
        const uint64_t cpu = detail::processCpuNanos() - cpuStart;
        detail::Recorder::instance().addPhase(name, wall, cpu, work);
    }

    ScopedPhase(const ScopedPhase&) = delete;
    ScopedPhase& operator=(const ScopedPhase&) = delete;

    void addWork(uint64_t units) { work += units; }

   private:
    std::string_view name;
    bool active = false;
    uint64_t wallStart = 0;
    uint64_t cpuStart = 0;
    uint64_t work = 0;
};

inline void count(std::string_view name, uint64_t amount = 1) {
    if (!enabled()) return;
    detail::Recorder::instance().addCount(name, amount);
}

inline void noteScalar(std::string_view name, double value) {
    if (!enabled()) return;
    detail::Recorder::instance().noteScalar(name, value);
}

inline void snapshot(std::string_view label, uint64_t ownerBytes = 0) {
    if (!enabled()) return;
    detail::Recorder::instance().addSnapshot(label, ownerBytes);
}

inline void dump() { detail::Recorder::instance().dump(); }

// Wall-clock marks relative to one player interaction. Used by the creation
// menu so "Generate pressed" can be compared with the first visible relief,
// finished atlas and first accepted drill-down.
class Trace {
   public:
    explicit Trace(std::string label) : label(std::move(label)) {
        start = detail::wallNanos();
    }

    ~Trace() { publish(); }

    void mark(std::string_view name) { note(name, elapsedMs()); }

    void note(std::string_view name, double valueMs) {
        if (!enabled()) return;
        std::lock_guard lock(mutex);
        marks.emplace_back(std::string(name), valueMs);
    }

    // Tracks generation-time main-thread frame gaps. Reported as max and over
    // half a second, plus the raw count.
    void noteFrame(double dtSeconds) {
        if (!enabled()) return;
        const double ms = dtSeconds * 1000.0;
        std::lock_guard lock(mutex);
        maxFrameMs = std::max(maxFrameMs, ms);
        if (ms >= 500.0) ++slowFrames;
        frameCount += 1;
    }

    void publish() {
        if (!enabled()) return;
        std::vector<std::pair<std::string, double>> copy;
        double maxFrame = 0.0;
        uint64_t slow = 0;
        uint64_t frames = 0;
        {
            std::lock_guard lock(mutex);
            if (published) return;
            published = true;
            copy = marks;
            maxFrame = maxFrameMs;
            slow = slowFrames;
            frames = frameCount;
        }
        const double total = elapsedMs();
        std::fprintf(stderr, "\n--- trace: %s (%.1f ms total) ---\n",
                     label.c_str(), total);
        for (const auto& [name, value] : copy)
            std::fprintf(stderr, "  %-40s %10.1f ms\n", name.c_str(), value);
        if (frames > 0)
            std::fprintf(stderr,
                         "  %-40s %10.1f ms (max), %llu over 500 ms, "
                         "%llu frames\n",
                         "generation frame gap", maxFrame,
                         (unsigned long long)slow, (unsigned long long)frames);
        std::fflush(stderr);
    }

   private:
    double elapsedMs() const {
        return double(detail::wallNanos() - start) / 1e6;
    }

    std::string label;
    uint64_t start = detail::wallNanos();
    std::mutex mutex;
    std::vector<std::pair<std::string, double>> marks;
    double maxFrameMs = 0.0;
    uint64_t slowFrames = 0;
    uint64_t frameCount = 0;
    bool published = false;
};

}  // namespace anym::measure
