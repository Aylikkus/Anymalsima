#include "world/save/actions_codec.hpp"

#include <algorithm>

namespace actions_codec {
namespace {

constexpr uint16_t Version = 1;
constexpr uint32_t MaxActions = 1u << 20;
constexpr uint32_t MaxConsumptions = 256;
constexpr uint32_t MaxOutputs = 64;

void writeString(BinaryWriter& out, const std::string& value) {
    if (value.size() > anym::actions::ActionMaxKeyBytes)
        throw SerializationError("ACTN string is too long");
    out.writeString(value);
}

std::string readString(BinaryReader& in) {
    return in.readString(anym::actions::ActionMaxKeyBytes);
}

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

void writeTags(BinaryWriter& out, const std::vector<std::string>& tags) {
    writeCount(out, tags.size(), uint32_t(anym::actions::ActionMaxTags),
               "ACTN tags");
    for (const std::string& tag : tags) writeString(out, tag);
}

std::vector<std::string> readTags(BinaryReader& in) {
    const uint32_t count =
        readCount(in, uint32_t(anym::actions::ActionMaxTags), 1, "ACTN tag");
    std::vector<std::string> tags;
    tags.reserve(count);
    for (uint32_t i = 0; i < count; ++i) tags.push_back(readString(in));
    return tags;
}

void writeConsumptions(
    BinaryWriter& out,
    const std::vector<anym::actions::ActionConsumption>& list) {
    writeCount(out, list.size(), MaxConsumptions, "ACTN inputs");
    for (const auto& value : list) {
        out.write(value.item);
        out.write(value.count);
    }
}

std::vector<anym::actions::ActionConsumption> readConsumptions(
    BinaryReader& in) {
    const uint32_t count = readCount(in, MaxConsumptions, 12, "ACTN input");
    std::vector<anym::actions::ActionConsumption> list;
    list.reserve(count);
    for (uint32_t i = 0; i < count; ++i)
        list.push_back({in.read<uint64_t>(), in.read<uint32_t>()});
    return list;
}

void writeOutputs(BinaryWriter& out,
                  const std::vector<anym::actions::ActionOutput>& list) {
    writeCount(out, list.size(), MaxOutputs, "ACTN outputs");
    for (const auto& value : list) {
        writeString(out, value.definition);
        out.write(value.count);
    }
}

std::vector<anym::actions::ActionOutput> readOutputs(BinaryReader& in) {
    const uint32_t count = readCount(in, MaxOutputs, 5, "ACTN output");
    std::vector<anym::actions::ActionOutput> list;
    list.reserve(count);
    for (uint32_t i = 0; i < count; ++i) {
        anym::actions::ActionOutput output;
        output.definition = readString(in);
        output.count = in.read<uint32_t>();
        list.push_back(std::move(output));
    }
    return list;
}

void writeRecord(BinaryWriter& out, const anym::actions::ActionRecord& record) {
    out.write(record.id);
    out.write(uint8_t(record.kind));
    out.write(uint8_t(record.status));
    out.write(record.actor);
    writeString(out, record.action);
    out.write(record.tool);
    writeString(out, record.tool_definition);
    writeString(out, record.target_key);
    writeString(out, record.target_block);
    writeString(out, record.target_species);
    writeTags(out, record.target_tags);
    out.write(record.tile.x);
    out.write(record.tile.y);
    out.write(record.tile.z);
    out.write(record.target_hardness);
    out.write(record.target_revision);
    out.write(uint8_t(record.tree_wood ? 1 : 0));
    out.write(record.station);
    out.write(record.station_revision);
    writeString(out, record.station_definition);
    writeString(out, record.recipe);
    out.write(record.inventory);
    out.write(record.owner);
    writeConsumptions(out, record.consumptions);
    writeOutputs(out, record.outputs);
    out.write(record.total_work);
    out.write(record.completed_work);
    out.write(record.work_rate);
    out.write(record.stamina_cost);
    out.write(record.next_deadline);
    out.write(record.tool_tier);
    writeString(out, record.skill);
    out.write(record.segments);
    out.write(record.revision);
}

anym::actions::ActionRecord readRecord(BinaryReader& in) {
    anym::actions::ActionRecord record;
    record.id = in.read<uint64_t>();
    const auto kind = in.read<uint8_t>();
    if (kind > uint8_t(anym::actions::ActionKind::Recipe))
        throw SerializationError("ACTN kind");
    record.kind = anym::actions::ActionKind(kind);
    const auto status = in.read<uint8_t>();
    if (status > uint8_t(anym::actions::ActionStatus::Failed))
        throw SerializationError("ACTN status");
    record.status = anym::actions::ActionStatus(status);
    record.actor = in.read<uint64_t>();
    record.action = readString(in);
    record.tool = in.read<uint64_t>();
    record.tool_definition = readString(in);
    record.target_key = readString(in);
    record.target_block = readString(in);
    record.target_species = readString(in);
    record.target_tags = readTags(in);
    record.tile.x = in.read<int32_t>();
    record.tile.y = in.read<int32_t>();
    record.tile.z = in.read<int32_t>();
    record.target_hardness = in.read<int32_t>();
    record.target_revision = in.read<uint64_t>();
    const auto treeWood = in.read<uint8_t>();
    if (treeWood > 1) throw SerializationError("ACTN tree wood flag");
    record.tree_wood = treeWood != 0;
    record.station = in.read<uint64_t>();
    record.station_revision = in.read<uint64_t>();
    record.station_definition = readString(in);
    record.recipe = readString(in);
    record.inventory = in.read<uint64_t>();
    record.owner = in.read<uint64_t>();
    record.consumptions = readConsumptions(in);
    record.outputs = readOutputs(in);
    record.total_work = in.read<double>();
    record.completed_work = in.read<double>();
    record.work_rate = in.read<double>();
    record.stamina_cost = in.read<double>();
    record.next_deadline = in.read<double>();
    record.tool_tier = in.read<int32_t>();
    record.skill = readString(in);
    record.segments = in.read<uint32_t>();
    record.revision = in.read<uint64_t>();
    return record;
}

std::vector<anym::actions::ActionRecord> sorted(
    std::vector<anym::actions::ActionRecord> records) {
    std::sort(records.begin(), records.end(),
              [](const auto& a, const auto& b) { return a.id < b.id; });
    return records;
}

}  // namespace

Bytes encode(const anym::actions::ActionSnapshot& snapshot,
             const SectionContainer& extra) {
    const anym::actions::ActionSnapshot normalized{
        snapshot.next_action_id, snapshot.revision, sorted(snapshot.actions)};
    const std::string problem =
        anym::actions::validateActionSnapshot(normalized);
    if (!problem.empty()) throw SerializationError("ACTN: " + problem);

    BinaryWriter out;
    out.write(normalized.next_action_id);
    out.write(normalized.revision);
    writeCount(out, normalized.actions.size(), MaxActions, "ACTN actions");
    for (const auto& record : normalized.actions) writeRecord(out, record);

    SectionContainer container = extra;
    container.put("ACTN", Version, out.take());
    return container.encode();
}

File decode(ByteView bytes) {
    File file;
    file.extra = SectionContainer::decode(bytes);
    if (const auto* section = file.extra.find("ACTN")) {
        if (section->version != Version)
            throw SerializationError("unsupported ACTN version");
        BinaryReader in(section->data);
        file.actions.next_action_id = in.read<uint64_t>();
        file.actions.revision = in.read<uint64_t>();
        const uint32_t count = readCount(in, MaxActions, 1, "ACTN action");
        file.actions.actions.reserve(count);
        for (uint32_t i = 0; i < count; ++i)
            file.actions.actions.push_back(readRecord(in));
        if (!in.atEnd()) throw SerializationError("trailing ACTN data");
        file.actions.actions = sorted(std::move(file.actions.actions));

        uint64_t maxId = 0;
        uint64_t maxRevision = 0;
        for (const auto& record : file.actions.actions) {
            maxId = std::max(maxId, record.id);
            maxRevision = std::max(maxRevision, record.revision);
        }
        file.actions.next_action_id =
            std::max(file.actions.next_action_id, maxId + 1);
        file.actions.revision = std::max(file.actions.revision, maxRevision);
        if (file.actions.revision == 0) file.actions.revision = 1;
        const std::string problem =
            anym::actions::validateActionSnapshot(file.actions);
        if (!problem.empty()) throw SerializationError("ACTN: " + problem);
    }
    file.extra.remove("ACTN");
    return file;
}

}  // namespace actions_codec
