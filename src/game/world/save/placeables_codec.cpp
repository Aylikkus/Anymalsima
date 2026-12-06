#include "world/save/placeables_codec.hpp"

#include <algorithm>
#include <cmath>

namespace placeables_codec {
namespace {

constexpr uint32_t MaxPlaced = 1u << 22;
constexpr uint32_t MaxDelivered = 1u << 16;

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
        throw SerializationError("PLAC rotation is not finite");
    return rotation;
}

std::vector<anym::placeables::PlacedItemRecord> sortedRecords(
    std::vector<anym::placeables::PlacedItemRecord> records) {
    std::sort(records.begin(), records.end(),
              [](const auto& a, const auto& b) { return a.id < b.id; });
    return records;
}

}  // namespace

Bytes encode(const anym::placeables::PlacedItemSnapshot& snapshot) {
    const auto records = sortedRecords(snapshot.records);
    const std::string error = anym::placeables::validatePlacedItemSnapshot(
        {snapshot.next_placed_id, snapshot.revision, records});
    if (!error.empty()) throw SerializationError("PLAC: " + error);

    BinaryWriter out;
    out.write(snapshot.next_placed_id);
    out.write(snapshot.revision);
    writeCount(out, records.size(), MaxPlaced, "PLAC records");
    for (const anym::placeables::PlacedItemRecord& record : records) {
        out.write(record.id);
        out.write(record.item);
        out.writeString(record.definition);
        out.write(uint8_t(record.pose.mode));
        out.write(record.pose.snapped.x);
        out.write(record.pose.snapped.y);
        out.write(record.pose.snapped.z);
        out.write(uint8_t(record.pose.snapped.yaw |
                          (record.pose.snapped.halfSteps << 2)));
        out.write(record.pose.free.position.x);
        out.write(record.pose.free.position.y);
        out.write(record.pose.free.position.z);
        writeRotation(out, record.pose.free.rotation);
        out.write(record.owner);
        out.write(record.support);
        out.writeString(record.support_part);
        out.write(record.composite);
        out.writeString(record.composite_part);
        out.write(record.revision);
        out.write(uint8_t(record.phase));
        out.write(record.construction.work_completed);
        out.write(record.construction.completed_stages);
        writeCount(out, record.construction.delivered.size(), MaxDelivered,
                   "PLAC delivered materials");
        for (const anym::placeables::DeliveredMaterial& material :
             record.construction.delivered) {
            out.writeString(material.definition);
            out.write(material.count);
        }
    }
    return out.take();
}

anym::placeables::PlacedItemSnapshot decode(ByteView bytes, uint16_t version) {
    if (version != 1 && version != Version)
        throw SerializationError("unsupported PLAC version");
    BinaryReader in(bytes);
    anym::placeables::PlacedItemSnapshot snapshot;
    snapshot.next_placed_id = in.read<uint64_t>();
    snapshot.revision = in.read<uint64_t>();

    const uint32_t recordCount = readCount(in, MaxPlaced, 32, "PLAC record");
    snapshot.records.reserve(recordCount);
    for (uint32_t i = 0; i < recordCount; ++i) {
        anym::placeables::PlacedItemRecord record;
        record.id = in.read<uint64_t>();
        record.item = in.read<uint64_t>();
        record.definition = in.readString(anym::placeables::PlacedMaxKeyBytes);
        const auto mode = in.read<uint8_t>();
        if (mode > uint8_t(anym::items::PlacementMode::Free))
            throw SerializationError("PLAC placement mode");
        record.pose.mode = anym::items::PlacementMode(mode);
        record.pose.snapped.x = in.read<int64_t>();
        record.pose.snapped.y = in.read<int64_t>();
        record.pose.snapped.z = in.read<int64_t>();
        const auto orientation = in.read<uint8_t>();
        if (orientation > (version == 1 ? 3 : 15))
            throw SerializationError("invalid PLAC snapped orientation");
        record.pose.snapped.yaw = orientation & 3;
        record.pose.snapped.halfSteps = orientation >> 2;
        record.pose.free.position.x = in.read<double>();
        record.pose.free.position.y = in.read<double>();
        record.pose.free.position.z = in.read<double>();
        record.pose.free.rotation = readRotation(in);
        record.owner = in.read<uint64_t>();
        record.support = in.read<uint64_t>();
        record.support_part =
            in.readString(anym::placeables::PlacedMaxPartBytes);
        record.composite = in.read<uint64_t>();
        record.composite_part =
            in.readString(anym::placeables::PlacedMaxPartBytes);
        record.revision = in.read<uint64_t>();
        const auto phase = in.read<uint8_t>();
        if (phase > uint8_t(anym::placeables::ConstructionPhase::Building))
            throw SerializationError("PLAC construction phase");
        record.phase = anym::placeables::ConstructionPhase(phase);
        record.construction.work_completed = in.read<double>();
        record.construction.completed_stages = in.read<uint32_t>();
        const uint32_t delivered =
            readCount(in, MaxDelivered, 8, "PLAC delivered material");
        record.construction.delivered.reserve(delivered);
        for (uint32_t j = 0; j < delivered; ++j) {
            anym::placeables::DeliveredMaterial material;
            material.definition =
                in.readString(anym::placeables::PlacedMaxKeyBytes);
            material.count = in.read<uint32_t>();
            record.construction.delivered.push_back(std::move(material));
        }
        snapshot.records.push_back(std::move(record));
    }

    if (!in.atEnd()) throw SerializationError("trailing PLAC data");
    snapshot.records = sortedRecords(std::move(snapshot.records));

    const std::string error =
        anym::placeables::validatePlacedItemSnapshot(snapshot);
    if (!error.empty()) throw SerializationError("PLAC: " + error);

    anym::placeables::PlacedItemId maxId = 0;
    uint64_t maxRevision = 0;
    for (const auto& record : snapshot.records) {
        maxId = std::max(maxId, record.id);
        maxRevision = std::max(maxRevision, record.revision);
    }
    snapshot.next_placed_id = std::max(snapshot.next_placed_id, maxId + 1);
    snapshot.revision = std::max(snapshot.revision, maxRevision);
    if (snapshot.revision == 0) snapshot.revision = 1;
    return snapshot;
}

}  // namespace placeables_codec
