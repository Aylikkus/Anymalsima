#include "world/save/loose_drops_codec.hpp"

#include <algorithm>
#include <cmath>

namespace loose_drops_codec {
namespace {

constexpr uint32_t MaxDrops = 1u << 22;

void writeCount(BinaryWriter& out, std::size_t size, uint32_t limit,
                const char* what) {
    if (size > limit) throw SerializationError(std::string("too many ") + what);
    out.write(uint32_t(size));
}

uint32_t readCount(BinaryReader& in, uint32_t limit, std::size_t stride,
                   const char* what) {
    const auto count = in.read<uint32_t>();
    if (count > limit || count > in.remaining() / stride)
        throw SerializationError(std::string("invalid ") + what + " count");
    return count;
}

void writeRotation(BinaryWriter& out,
                   const anym::placeables::Rotation& rotation) {
    out.write(rotation.x);
    out.write(rotation.y);
    out.write(rotation.z);
    out.write(rotation.w);
}

anym::placeables::Rotation readRotation(BinaryReader& in) {
    anym::placeables::Rotation rotation;
    rotation.x = in.read<double>();
    rotation.y = in.read<double>();
    rotation.z = in.read<double>();
    rotation.w = in.read<double>();
    if (!anym::placeables::finiteRotation(rotation))
        throw SerializationError("DROP rotation is not finite");
    return rotation;
}

std::vector<anym::placeables::LooseDrop> sortedDrops(
    std::vector<anym::placeables::LooseDrop> drops) {
    std::sort(drops.begin(), drops.end(),
              [](const auto& a, const auto& b) { return a.id < b.id; });
    return drops;
}

}  // namespace

Bytes encode(const anym::placeables::LooseDropSnapshot& snapshot) {
    const auto drops = sortedDrops(snapshot.drops);
    const std::string error = anym::placeables::validateLooseDropSnapshot(
        {snapshot.next_drop_id, snapshot.next_operation_id, snapshot.revision,
         drops});
    if (!error.empty()) throw SerializationError("DROP: " + error);

    BinaryWriter out;
    out.write(snapshot.next_drop_id);
    out.write(snapshot.next_operation_id);
    out.write(snapshot.revision);
    writeCount(out, drops.size(), MaxDrops, "DROP records");
    for (const anym::placeables::LooseDrop& drop : drops) {
        out.write(drop.id);
        out.write(drop.item);
        out.writeString(drop.definition);
        out.write(drop.pose.position.x);
        out.write(drop.pose.position.y);
        out.write(drop.pose.position.z);
        writeRotation(out, drop.pose.rotation);
        out.write(drop.linear_velocity.x);
        out.write(drop.linear_velocity.y);
        out.write(drop.linear_velocity.z);
        out.write(drop.angular_velocity.x);
        out.write(drop.angular_velocity.y);
        out.write(drop.angular_velocity.z);
        out.write(uint8_t(drop.phase));
        out.write(drop.operation);
        out.write(drop.source);
        out.write(drop.revision);
    }
    return out.take();
}

anym::placeables::LooseDropSnapshot decode(ByteView bytes) {
    BinaryReader in(bytes);
    anym::placeables::LooseDropSnapshot snapshot;
    snapshot.next_drop_id = in.read<uint64_t>();
    snapshot.next_operation_id = in.read<uint64_t>();
    snapshot.revision = in.read<uint64_t>();

    const uint32_t dropCount = readCount(in, MaxDrops, 96, "DROP record");
    snapshot.drops.reserve(dropCount);
    for (uint32_t i = 0; i < dropCount; ++i) {
        anym::placeables::LooseDrop drop;
        drop.id = in.read<uint64_t>();
        drop.item = in.read<uint64_t>();
        drop.definition = in.readString(anym::placeables::LooseDropMaxKeyBytes);
        drop.pose.position.x = in.read<double>();
        drop.pose.position.y = in.read<double>();
        drop.pose.position.z = in.read<double>();
        drop.pose.rotation = readRotation(in);
        drop.linear_velocity.x = in.read<double>();
        drop.linear_velocity.y = in.read<double>();
        drop.linear_velocity.z = in.read<double>();
        drop.angular_velocity.x = in.read<double>();
        drop.angular_velocity.y = in.read<double>();
        drop.angular_velocity.z = in.read<double>();
        const auto phase = in.read<uint8_t>();
        if (phase > uint8_t(anym::placeables::LooseDropPhase::Settled))
            throw SerializationError("DROP phase");
        drop.phase = anym::placeables::LooseDropPhase(phase);
        drop.operation = in.read<uint64_t>();
        drop.source = in.read<uint64_t>();
        drop.revision = in.read<uint64_t>();
        snapshot.drops.push_back(std::move(drop));
    }

    if (!in.atEnd()) throw SerializationError("trailing DROP data");
    snapshot.drops = sortedDrops(std::move(snapshot.drops));

    const std::string error =
        anym::placeables::validateLooseDropSnapshot(snapshot);
    if (!error.empty()) throw SerializationError("DROP: " + error);

    anym::placeables::LooseDropId maxId = 0;
    uint64_t maxRevision = 0;
    uint64_t maxOperation = 0;
    for (const auto& drop : snapshot.drops) {
        maxId = std::max(maxId, drop.id);
        maxRevision = std::max(maxRevision, drop.revision);
        maxOperation = std::max(maxOperation, drop.operation);
    }
    snapshot.next_drop_id = std::max(snapshot.next_drop_id, maxId + 1);
    snapshot.next_operation_id =
        std::max(snapshot.next_operation_id, maxOperation + 1);
    snapshot.revision = std::max(snapshot.revision, maxRevision);
    if (snapshot.revision == 0) snapshot.revision = 1;
    return snapshot;
}

}  // namespace loose_drops_codec
