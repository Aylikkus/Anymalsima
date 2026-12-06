#include "world/save/falling_codec.hpp"

#include <algorithm>
#include <cmath>
#include <unordered_set>

#include "world/trees/tree_skeleton.hpp"

namespace falling_codec {
namespace {

constexpr uint32_t MaxFalls = 1024;
constexpr uint32_t MaxCells = 1u << 22;
constexpr uint32_t MaxTreeParts = 1u << 20;
constexpr double MaxCoordinate = 1e9;

template <typename Vec>
void writeVec(BinaryWriter& out, Vec v) {
    out.write(v.x);
    out.write(v.y);
    out.write(v.z);
}

template <typename T>
T number(BinaryReader& in, double limit = MaxCoordinate) {
    const auto value = in.read<T>();
    if (!std::isfinite(double(value)) || std::abs(double(value)) > limit)
        throw SerializationError("FALL coordinate out of range");
    return value;
}

template <typename Vec, typename T = decltype(Vec::x)>
Vec readVec(BinaryReader& in, double limit = MaxCoordinate) {
    return {number<T>(in, limit), number<T>(in, limit), number<T>(in, limit)};
}

void writeCount(BinaryWriter& out, size_t size, uint32_t limit) {
    if (size > limit) throw SerializationError("too many FALL records");
    out.write(uint32_t(size));
}

uint32_t count(BinaryReader& in, uint32_t limit, size_t stride) {
    const auto size = in.read<uint32_t>();
    if (size > limit || size > in.remaining() / stride)
        throw SerializationError("invalid FALL record count");
    return size;
}

void writeCrown(BinaryWriter& out, const TreeSkeleton& crown) {
    out.write(crown.height);
    out.write(crown.crownRadius);
    out.write(crown.clumpSize);
    writeCount(out, crown.segments.size(), MaxTreeParts);
    for (const auto& branch : crown.segments) {
        writeVec(out, branch.a);
        writeVec(out, branch.b);
        out.write(branch.r0);
        out.write(branch.r1);
        out.write(branch.order);
    }
    writeCount(out, crown.foliage.size(), MaxTreeParts);
    for (const auto& site : crown.foliage) {
        writeVec(out, site.position);
        writeVec(out, site.direction);
        out.write(site.size);
    }
}

TreeSkeletonPtr readCrown(BinaryReader& in) {
    auto crown = std::make_shared<TreeSkeleton>();
    crown->height = number<float>(in, TreeMaxHeight);
    crown->crownRadius = number<float>(in, TreeMaxLandmarkReach);
    crown->clumpSize = number<float>(in, TreeMaxLandmarkReach);
    const auto branches = count(in, MaxTreeParts, 33);
    crown->segments.reserve(branches);
    for (uint32_t i = 0; i < branches; ++i) {
        TreeSegment branch;
        branch.a = readVec<TreeVec>(in, TreeMaxLandmarkReach * 2);
        branch.b = readVec<TreeVec>(in, TreeMaxLandmarkReach * 2);
        branch.r0 = number<float>(in, TreeMaxLandmarkReach);
        branch.r1 = number<float>(in, TreeMaxLandmarkReach);
        branch.order = in.read<uint8_t>();
        if (branch.r0 < 0 || branch.r1 < 0)
            throw SerializationError("invalid FALL branch radius");
        crown->segments.push_back(branch);
    }
    const auto leaves = count(in, MaxTreeParts, 28);
    crown->foliage.reserve(leaves);
    for (uint32_t i = 0; i < leaves; ++i) {
        TreeFoliageSite site;
        site.position = readVec<TreeVec>(in, TreeMaxLandmarkReach * 2);
        site.direction = readVec<TreeVec>(in, TreeMaxLandmarkReach * 2);
        site.size = number<float>(in, TreeMaxLandmarkReach);
        if (site.size < 0) throw SerializationError("invalid FALL leaf size");
        crown->foliage.push_back(site);
    }
    return crown;
}

}  // namespace

void write(SectionContainer& sections, const Checkpoint& checkpoint) {
    BinaryWriter out;
    out.write(uint32_t(checkpoint.playerHealth));
    writeCount(out, checkpoint.records.size(), MaxFalls);
    for (const auto& [payload, motion, hitActors, impacted, supportedSteps,
                      settling] : checkpoint.records) {
        out.write(payload.id);
        out.write(payload.source);
        out.write(payload.density);
        out.write(payload.depositsWood);
        out.writeString(payload.species);
        writeCount(out, payload.cells.size(), MaxCells);
        for (const auto& cell : payload.cells) {
            out.write(int32_t(cell.x));
            out.write(int32_t(cell.y));
            out.write(int32_t(cell.z));
            out.write(cell.block);
        }
        out.write(bool(payload.crown));
        if (payload.crown) writeCrown(out, *payload.crown);
        writeVec(out, motion.position);
        writeVec(out, motion.rotation);
        out.write(motion.rotation.w);
        writeVec(out, motion.linearVelocity);
        writeVec(out, motion.angularVelocity);
        writeCount(out, hitActors.size(), MaxTreeParts);
        for (auto id : hitActors) out.write(id);
        out.write(payload.cut);
        out.write(payload.trunk);
        out.write(impacted);
        out.write(supportedSteps);
        out.write(settling);
    }
    sections.put("FALL", 3, out.take());
}

Checkpoint read(const SectionContainer& sections) {
    Checkpoint checkpoint;
    const auto* section = sections.find("FALL");
    if (!section) return checkpoint;
    if (section->version != 1 && section->version != 2 && section->version != 3)
        throw SerializationError("unsupported FALL version");
    BinaryReader in(section->data);
    checkpoint.playerHealth = in.read<uint32_t>();
    if (checkpoint.playerHealth > 100)
        throw SerializationError("invalid FALL player health");
    const auto falls = count(in, MaxFalls, 1);
    std::unordered_set<uint64_t> ids;
    checkpoint.records.reserve(falls);
    for (uint32_t i = 0; i < falls; ++i) {
        auto& [payload, motion, hitActors, impacted, supportedSteps, settling] =
            checkpoint.records.emplace_back();
        payload.id = in.read<uint64_t>();
        payload.source = in.read<uint64_t>();
        payload.density = number<double>(in);
        payload.depositsWood = in.read<bool>();
        payload.species = in.readString(256);
        if (!payload.id || payload.id >> 48 || !ids.insert(payload.id).second ||
            payload.density <= 0)
            throw SerializationError("invalid FALL body");
        const auto cells = count(in, MaxCells, 13);
        payload.cells.reserve(cells);
        for (uint32_t j = 0; j < cells; ++j) {
            const auto xyz = readVec<TilePos>(in, TreeMaxLandmarkReach * 2);
            const auto block = in.read<uint8_t>();
            if (!block) throw SerializationError("invalid FALL cell");
            payload.cells.push_back({xyz.x, xyz.y, xyz.z, block});
        }
        if (in.read<bool>()) payload.crown = readCrown(in);
        if (payload.cells.empty() && !payload.crown)
            throw SerializationError("empty FALL body");
        motion.position = readVec<physics::Vec3>(in);
        const auto axis = readVec<physics::Vec3>(in, 1.01);
        motion.rotation =
            physics::Quat{axis.x, axis.y, axis.z, number<double>(in, 1.01)}
                .normalized();
        motion.linearVelocity = readVec<physics::Vec3>(in);
        motion.angularVelocity = readVec<physics::Vec3>(in);
        const auto hits = count(in, MaxTreeParts, 8);
        hitActors.reserve(hits);
        for (uint32_t j = 0; j < hits; ++j)
            hitActors.push_back(in.read<uint64_t>());
        if (section->version >= 2) {
            payload.cut = in.read<uint16_t>();
            payload.trunk = in.read<bool>();
            impacted = in.read<bool>();
            supportedSteps = in.read<uint16_t>();
            if (supportedSteps > 240)
                throw SerializationError("invalid FALL support timer");
            if (section->version >= 3) settling = in.read<bool>();
        } else if (payload.source && payload.crown) {
            // Older snapshots did not record whether the logs had already
            // landed. Resume their motion with their fracture spent.
            payload.trunk = std::ranges::any_of(
                payload.crown->segments,
                [](const auto& segment) { return segment.order == 0; });
            impacted = true;
        }
    }
    if (!in.atEnd()) throw SerializationError("trailing FALL data");
    return checkpoint;
}

}  // namespace falling_codec
