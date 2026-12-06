// Headless item-system benchmark for the end-to-end hardening step
// (docs/handoff/items.md, step 20).
//
//   build/tests/items_benchmark [room_records] [save_items] [frames]
//
// Builds two scenarios with the shipped definitions and CPU models:
//
//   room  a dense, wrapped placed-object room. Reports encoded and estimated
//         spatial-index bytes, query/residency/full-cell cost, visible
//         instances and render LODs, and a synthetic per-frame CPU cost with
//         skeletal pose updates.
//   save  a synthetic large save with unique items, inventories, placed
//         records, pending drops and active actions. Reports snapshot sizes,
//         items.dat/actions.dat encode and atomic write/read time, per-record
//         bytes and peak process memory against the NPC plan's 6 GB ceiling.
//
// This is a manual tool. It never opens a window, GPU or audio device and is
// not registered in CTest. Frame numbers are CPU work for the same item-store,
// model-selection and animation routines gameplay calls; they are not measured
// GPU frames.

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <numeric>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "animation/skeletal.hpp"
#include "items/item_registry.hpp"
#include "items/item_store.hpp"
#include "render/model_cache.hpp"
#include "render/model_presentation.hpp"
#include "world/placeables/loose_drops.hpp"
#include "world/placeables/placed_item_store.hpp"
#include "world/save/actions_codec.hpp"
#include "world/save/items_codec.hpp"
#include "world/save/save_catalog.hpp"

namespace {

using Clock = std::chrono::steady_clock;
using anym::placeables::PlacedChunk;
using anym::placeables::PlacedItemId;
using anym::placeables::PlacedItemInit;
using anym::placeables::PlacedItemRecord;
using anym::placeables::PlacedItemSnapshot;
using anym::placeables::PlacedItemStore;
using anym::placeables::Pose;

double msSince(Clock::time_point start) {
    return std::chrono::duration<double, std::milli>(Clock::now() - start)
        .count();
}

struct MemoryKb {
    std::size_t rss = 0;
    std::size_t peak = 0;
};

MemoryKb processMemory() {
    MemoryKb result;
#ifdef __linux__
    std::ifstream input("/proc/self/status");
    std::string line;
    while (std::getline(input, line)) {
        if (line.rfind("VmRSS:", 0) == 0) {
            result.rss = std::stoull(line.substr(6));
        } else if (line.rfind("VmHWM:", 0) == 0) {
            result.peak = std::stoull(line.substr(6));
        }
    }
#endif
    return result;
}

void section(std::string_view name) { std::cout << "\n[" << name << "]\n"; }

void printBytes(std::string_view name, std::size_t bytes) {
    std::cout << name << "=" << bytes << '\n';
    std::cout << name << "_mib=" << double(bytes) / (1024.0 * 1024.0) << '\n';
}

std::vector<const anym::items::ItemDefinition*> placeableDefinitions(
    const anym::items::ItemRegistry& registry) {
    std::vector<const anym::items::ItemDefinition*> result;
    for (const anym::items::ItemDefinition& definition : registry.items()) {
        if (!definition.valid || !definition.placeable ||
            !definition.placeable->bounds || !definition.model)
            continue;
        result.push_back(&definition);
    }
    std::sort(result.begin(), result.end(),
              [](const auto* a, const auto* b) { return a->key < b->key; });
    if (result.empty())
        throw std::runtime_error("no valid placeable definitions");
    return result;
}

std::size_t modelBytes(const anym::render::ModelAsset& asset) {
    std::size_t bytes = 0;
    bytes += asset.vertices.capacity() * sizeof(anym::render::ModelVertex);
    for (const anym::render::ModelLod& lod : asset.lods) {
        bytes += lod.indices.capacity() * sizeof(std::uint32_t);
        bytes +=
            lod.submeshes.capacity() * sizeof(anym::render::ModelSubmeshRange);
    }
    for (const anym::render::ModelImage& image : asset.images)
        bytes += image.pixels.capacity();
    for (const anym::render::ModelCollider& collider : asset.colliders) {
        bytes += collider.hull.capacity() * sizeof(Vec3d);
        bytes += collider.support_regions.capacity() *
                 sizeof(anym::render::ModelSupportRegion);
        for (const anym::render::ModelSupportRegion& region :
             collider.support_regions)
            bytes += region.boundary.capacity() * sizeof(Vec3d);
    }
    bytes += asset.materials.capacity() * sizeof(anym::render::ModelMaterial);
    bytes += asset.animations.capacity() * sizeof(anym::render::ModelAnimation);
    bytes +=
        asset.dependencies.capacity() * sizeof(anym::render::ModelDependency);
    bytes += asset.source_path.capacity() + asset.content_hash.capacity();
    return bytes;
}

std::size_t modelCacheBytes(
    const anym::items::ItemRegistry& registry,
    std::vector<const anym::render::ModelAsset*>* unique = nullptr) {
    std::set<const anym::render::ModelAsset*> seen;
    std::size_t bytes = 0;
    for (const anym::items::ItemDefinition& definition : registry.items()) {
        if (!definition.valid) continue;
        const anym::render::ModelAsset* asset = registry.model(definition.key);
        if (!asset || !seen.insert(asset).second) continue;
        bytes += modelBytes(*asset);
        if (unique) unique->push_back(asset);
    }
    return bytes;
}

struct IndexEstimate {
    std::size_t records = 0;
    std::size_t indexed_records = 0;
    std::size_t buckets = 0;
    std::size_t bucket_entries = 0;
    std::size_t bytes = 0;
};

// Approximate the store's resident index: standard-container payload plus a
// conservative per-node overhead. This is deliberately labelled an estimate;
// it tracks the same coverage the production buckets use, not allocator
// accounting.
IndexEstimate estimatePlacedIndex(const PlacedItemStore& store) {
    constexpr std::size_t NodeOverhead = 48;
    constexpr std::size_t SetNodeOverhead = 40;

    IndexEstimate result;
    result.records = store.records().size();
    std::set<PlacedChunk> unique;
    std::size_t stringBytes = 0;
    for (const PlacedItemRecord* record : store.records()) {
        const auto covered = store.coveredChunks(record->id);
        if (covered.empty()) continue;
        ++result.indexed_records;
        result.bucket_entries += covered.size();
        result.bytes += covered.size() * sizeof(PlacedChunk);
        unique.insert(covered.begin(), covered.end());
        stringBytes += record->definition.capacity() +
                       record->support_part.capacity() +
                       record->composite_part.capacity();
        stringBytes += record->construction.delivered.capacity() *
                       sizeof(anym::placeables::DeliveredMaterial);
        for (const auto& material : record->construction.delivered)
            stringBytes += material.definition.capacity();
    }
    result.buckets = unique.size();

    result.bytes += result.indexed_records *
                    (sizeof(PlacedItemId) + sizeof(std::vector<PlacedChunk>) +
                     NodeOverhead);
    result.bytes +=
        result.buckets *
        (sizeof(PlacedChunk) + sizeof(std::set<PlacedItemId>) + NodeOverhead);
    result.bytes +=
        result.bucket_entries * (sizeof(PlacedItemId) + 3 * sizeof(void*) +
                                 sizeof(char) + SetNodeOverhead);
    result.bytes += result.records * (sizeof(PlacedItemId) +
                                      sizeof(PlacedItemRecord) + NodeOverhead);
    result.bytes +=
        result.records * (sizeof(PlacedItemId) +
                          sizeof(anym::placeables::WorldAabb) + NodeOverhead);
    result.bytes += result.records * sizeof(const PlacedItemRecord*);
    result.bytes += stringBytes;
    return result;
}

std::size_t itemSnapshotBytes(const anym::items::ItemStoreSnapshot& snapshot) {
    std::size_t bytes =
        snapshot.items.capacity() * sizeof(anym::items::ItemRecord);
    bytes +=
        snapshot.inventories.capacity() * sizeof(anym::items::InventoryRecord);
    bytes += snapshot.cargo.capacity() * sizeof(anym::items::CargoRecord);
    bytes +=
        snapshot.equipment.capacity() * sizeof(anym::items::EquipmentRecord);
    for (const auto& item : snapshot.items) {
        bytes += item.definition.capacity();
        bytes += item.location.slot.capacity();
    }
    for (const auto& inventory : snapshot.inventories)
        bytes += inventory.entries.capacity() * sizeof(anym::items::ItemId);
    for (const auto& equipment : snapshot.equipment)
        bytes += equipment.slot.capacity();
    return bytes;
}

std::size_t placedSnapshotBytes(const PlacedItemSnapshot& snapshot) {
    std::size_t bytes = snapshot.records.capacity() * sizeof(PlacedItemRecord);
    for (const PlacedItemRecord& record : snapshot.records) {
        bytes += record.definition.capacity();
        bytes += record.support_part.capacity();
        bytes += record.composite_part.capacity();
        bytes += record.construction.delivered.capacity() *
                 sizeof(anym::placeables::DeliveredMaterial);
        for (const auto& material : record.construction.delivered)
            bytes += material.definition.capacity();
    }
    return bytes;
}

std::size_t dropSnapshotBytes(
    const anym::placeables::LooseDropSnapshot& snapshot) {
    std::size_t bytes =
        snapshot.drops.capacity() * sizeof(anym::placeables::LooseDrop);
    for (const auto& drop : snapshot.drops) bytes += drop.definition.capacity();
    return bytes;
}

std::size_t actionSnapshotBytes(const anym::actions::ActionSnapshot& snapshot) {
    std::size_t bytes =
        snapshot.actions.capacity() * sizeof(anym::actions::ActionRecord);
    for (const anym::actions::ActionRecord& record : snapshot.actions) {
        bytes += record.action.capacity() + record.tool_definition.capacity() +
                 record.target_key.capacity() + record.target_block.capacity() +
                 record.target_species.capacity() +
                 record.station_definition.capacity() +
                 record.recipe.capacity() + record.skill.capacity();
        for (const auto& tag : record.target_tags) bytes += tag.capacity();
        bytes += record.target_tags.capacity() * sizeof(std::string);
        bytes += record.consumptions.capacity() *
                 sizeof(anym::actions::ActionConsumption);
        bytes +=
            record.outputs.capacity() * sizeof(anym::actions::ActionOutput);
        for (const auto& output : record.outputs)
            bytes += output.definition.capacity();
    }
    return bytes;
}

struct Room {
    explicit Room(const anym::items::ItemRegistry* registry)
        : items(registry), placed(registry) {}

    anym::items::ItemStore items;
    PlacedItemStore placed;
};

Room buildRoom(const anym::items::ItemRegistry& registry, std::size_t count) {
    Room room(&registry);
    room.placed.setWorldWrap(::WorldWrap::fromRegions(8, 8));
    const auto definitions = placeableDefinitions(registry);
    const std::size_t side =
        std::max<std::size_t>(1, std::size_t(std::ceil(std::sqrt(count))));

    for (std::size_t index = 0; index < count; ++index) {
        const anym::items::ItemDefinition& definition =
            *definitions[index % definitions.size()];
        std::string error;
        const anym::items::ItemId item =
            room.items.createItem(definition.key, 1, {}, 1, &error);
        if (!item)
            throw std::runtime_error("cannot create room item: " + error);

        const double x = double(index % side) * 2.0 + 1.0;
        const double z = double(index / side) * 2.0 + 1.0;
        const bool snapped =
            definition.placeable->mode == anym::items::PlacementMode::Snapped;
        const Pose pose =
            snapped
                ? Pose::anchored(int64_t(x), 0, int64_t(z), uint8_t(index % 4))
                : Pose::freeAt(
                      {x + 0.25, 0.02, z + 0.75},
                      anym::placeables::yawRotation(uint8_t(index % 4)));

        PlacedItemInit init;
        init.definition = definition.key;
        init.item = item;
        init.pose = pose;
        init.owner = 1;
        if (room.placed.create(std::move(init), &error) == 0)
            throw std::runtime_error("cannot place room item: " + error);
    }
    return room;
}

struct Visibility {
    std::size_t instances = 0;
    std::size_t colliders = 0;
    std::size_t culled = 0;
    std::array<std::size_t, 8> lods{};
};

Visibility measureVisibility(const Room& room,
                             const anym::items::ItemRegistry& registry,
                             const Vec3d& eye, double fovY,
                             double viewportHeight, double radius) {
    Visibility result;
    const Vec3d extent{radius, radius, radius};
    const auto ids = room.placed.query({eye - extent, eye + extent});
    const double focal = viewportHeight / (2.0 * std::tan(fovY * 0.5));
    for (PlacedItemId id : ids) {
        const PlacedItemRecord* record = room.placed.find(id);
        if (!record) continue;
        const anym::items::PlaceableDefinition* placeable =
            room.placed.placeable(*record);
        if (placeable && !placeable->collision.empty()) ++result.colliders;
        const anym::render::ModelAsset* model =
            registry.model(record->definition);
        if (!model) continue;
        const Vec3d origin =
            anym::placeables::resolvedPose(record->pose).position;
        const double dx = origin.x - eye.x;
        const double dy = origin.y - eye.y;
        const double dz = origin.z - eye.z;
        const double distance =
            std::max(1e-3, std::sqrt(dx * dx + dy * dy + dz * dz));
        const double extentY = model->render_bounds.extentY();
        const double projected = extentY * focal / distance;
        const auto lod = anym::render::selectModelLod(*model, projected);
        if (!lod) {
            ++result.culled;
            continue;
        }
        ++result.instances;
        if (*lod < result.lods.size()) ++result.lods[*lod];
    }
    return result;
}

struct AnimationBench {
    std::shared_ptr<const anym::animation::SkeletonAsset> skeleton;
    std::shared_ptr<const anym::animation::AnimationClipAsset> idle;
    std::shared_ptr<const anym::animation::AnimationClipAsset> walk;
    std::shared_ptr<const anym::animation::AnimationClipAsset> run;
    // The output pose plus one sampled layer per clip, mirroring an actor that
    // cross-fades idle, walk and run.
    std::vector<anym::animation::Pose> poses;
    std::vector<anym::animation::Pose> idlePoses;
    std::vector<anym::animation::Pose> walkPoses;
    std::vector<anym::animation::Pose> runPoses;
    // Conservative estimate of the immutable skeleton and clip payload.
    std::size_t assetBytes = 0;
};

anym::animation::Quat yawQuat(float radians) {
    return {0.0f, std::sin(radians * 0.5f), 0.0f, std::cos(radians * 0.5f)};
}

AnimationBench makeAnimationBench(std::size_t actors, std::size_t joints = 64) {
    anym::animation::SkeletonDefinition definition;
    definition.name = "items_benchmark";
    definition.joints.reserve(joints);
    for (std::size_t joint = 0; joint < joints; ++joint) {
        anym::animation::JointDefinition entry;
        entry.name = "joint_" + std::to_string(joint);
        entry.parent = joint == 0 ? -1 : int(joint - 1);
        entry.rest_pose.translation =
            joint == 0 ? Vec3{0.0f, 0.0f, 0.0f} : Vec3{0.0f, 0.1f, 0.0f};
        definition.joints.push_back(std::move(entry));
    }

    AnimationBench bench;
    std::string error;
    bench.skeleton = anym::animation::SkeletonAsset::build(definition, &error);
    if (!bench.skeleton)
        throw std::runtime_error("animation skeleton: " + error);
    bench.assetBytes += joints * (sizeof(anym::animation::JointDefinition) +
                                  sizeof(anym::animation::Transform) + 16);

    const auto clip = [&](std::string name, float amplitude, float phase) {
        anym::animation::AnimationClipDefinition animation;
        animation.name = std::move(name);
        animation.duration = 1.0f;
        animation.tracks.resize(joints);
        for (std::size_t joint = 1; joint < joints; ++joint) {
            for (int key = 0; key <= 8; ++key) {
                const float time = float(key) / 8.0f;
                const float angle =
                    amplitude * std::sin((time + phase + float(joint) * 0.01f) *
                                         6.2831853f);
                animation.tracks[joint].rotations.push_back(
                    {time, yawQuat(angle)});
            }
        }
        bench.assetBytes +=
            joints * sizeof(anym::animation::JointTrackDefinition) +
            joints * 9 * sizeof(anym::animation::QuaternionKey) + 16;
        auto asset = anym::animation::AnimationClipAsset::build(
            bench.skeleton, animation, &error);
        if (!asset) throw std::runtime_error("animation clip: " + error);
        return asset;
    };
    bench.idle = clip("idle", 0.05f, 0.0f);
    bench.walk = clip("walk", 0.35f, 0.2f);
    bench.run = clip("run", 0.7f, 0.4f);

    bench.poses.reserve(actors);
    bench.idlePoses.reserve(actors);
    bench.walkPoses.reserve(actors);
    bench.runPoses.reserve(actors);
    for (std::size_t actor = 0; actor < actors; ++actor) {
        bench.poses.emplace_back(bench.skeleton);
        bench.idlePoses.emplace_back(bench.skeleton);
        bench.walkPoses.emplace_back(bench.skeleton);
        bench.runPoses.emplace_back(bench.skeleton);
    }
    return bench;
}

void updateAnimations(AnimationBench& bench, float ratio) {
    for (std::size_t actor = 0; actor < bench.poses.size(); ++actor) {
        const float phase = std::fmod(ratio + float(actor) * 0.07f, 1.0f);
        bench.idlePoses[actor].sample(*bench.idle, phase);
        bench.walkPoses[actor].sample(*bench.walk, phase);
        bench.runPoses[actor].sample(*bench.run, phase);
        const anym::animation::BlendLayer layers[3] = {
            {&bench.idlePoses[actor], 0.2f, {}},
            {&bench.walkPoses[actor], 0.5f, {}},
            {&bench.runPoses[actor], 0.3f, {}},
        };
        bench.poses[actor].blend(layers);
    }
}

struct LargeSave {
    anym::items::ItemStoreSnapshot items;
    PlacedItemSnapshot placed;
    anym::placeables::LooseDropSnapshot drops;
    anym::actions::ActionSnapshot actions;
};

LargeSave buildLargeSave(const anym::items::ItemRegistry& registry,
                         std::size_t itemCount, std::size_t placedCount,
                         std::size_t dropCount, std::size_t actionCount) {
    const auto definitions = placeableDefinitions(registry);
    const std::size_t worldCount = placedCount + dropCount;
    if (itemCount <= worldCount)
        throw std::runtime_error(
            "save_items must exceed save_placed + save_drops");

    LargeSave save;
    auto& items = save.items;
    const std::size_t inventoryItems = itemCount - worldCount;
    const std::size_t inventoryCount =
        std::max<std::size_t>(1, inventoryItems / 8);

    std::vector<anym::items::ItemId> worldIds(worldCount);
    anym::items::ItemId nextId = 1;
    for (std::size_t index = 0; index < inventoryCount; ++index) {
        anym::items::InventoryRecord inventory;
        inventory.id = anym::items::InventoryId(index + 1);
        inventory.owner = 1;
        inventory.capacity_kg = 1'000'000.0;
        items.inventories.push_back(std::move(inventory));
    }
    for (std::size_t index = 0; index < inventoryItems; ++index) {
        const auto& definition = *definitions[index % definitions.size()];
        anym::items::ItemRecord record;
        record.id = nextId++;
        record.definition = definition.key;
        record.count = 1 + uint32_t(index % std::min(8, definition.stack_size));
        record.owner = 1;
        record.location.kind = anym::items::ItemLocationKind::Inventory;
        record.location.inventory =
            anym::items::InventoryId(index % inventoryCount + 1);
        items.items.push_back(record);
        items.inventories[record.location.inventory - 1].entries.push_back(
            record.id);
    }
    for (std::size_t index = 0; index < worldCount; ++index) {
        const auto& definition = *definitions[index % definitions.size()];
        anym::items::ItemRecord record;
        record.id = nextId++;
        record.definition = definition.key;
        record.count = 1;
        record.owner = 1;
        record.location.kind = anym::items::ItemLocationKind::World;
        worldIds[index] = record.id;
        items.items.push_back(std::move(record));
    }
    items.next_item_id = nextId;
    items.next_inventory_id = inventoryCount + 1;
    items.next_action_id = actionCount + 1;

    save.placed.next_placed_id = placedCount + 1;
    save.placed.revision = placedCount + 1;
    save.placed.records.reserve(placedCount);
    for (std::size_t index = 0; index < placedCount; ++index) {
        const auto& definition = *definitions[index % definitions.size()];
        PlacedItemRecord record;
        record.id = PlacedItemId(index + 1);
        record.item = worldIds[index];
        record.definition = definition.key;
        record.owner = 1;
        record.revision = index + 1;
        const bool snapped =
            definition.placeable->mode == anym::items::PlacementMode::Snapped;
        record.pose =
            snapped ? Pose::anchored(int64_t((index % 120) * 2 + 1), 0,
                                     int64_t((index / 120) * 2 + 1),
                                     uint8_t(index % 4))
                    : Pose::freeAt(
                          {double((index % 120) * 2 + 1) + 0.25, 0.02,
                           double((index / 120) * 2 + 1) + 0.75},
                          anym::placeables::yawRotation(uint8_t(index % 4)));
        save.placed.records.push_back(std::move(record));
    }

    save.drops.next_drop_id = dropCount + 1;
    save.drops.next_operation_id = dropCount + 1;
    save.drops.revision = dropCount + 1;
    save.drops.drops.reserve(dropCount);
    for (std::size_t index = 0; index < dropCount; ++index) {
        const auto& definition = *definitions[index % definitions.size()];
        anym::placeables::LooseDrop drop;
        drop.id = anym::placeables::LooseDropId(index + 1);
        drop.item = worldIds[placedCount + index];
        drop.definition = definition.key;
        drop.pose.position = {double((index % 120) * 2 + 1) + 0.1,
                              double((index % 7) + 1),
                              double((index / 120) * 2 + 1) + 0.1};
        drop.phase = index % 3 == 0 ? anym::placeables::LooseDropPhase::Settled
                                    : anym::placeables::LooseDropPhase::Falling;
        drop.operation = index + 1;
        drop.revision = index + 1;
        save.drops.drops.push_back(std::move(drop));
    }

    save.actions.next_action_id = actionCount + 1;
    save.actions.revision = actionCount + 1;
    save.actions.actions.reserve(actionCount);
    for (std::size_t index = 0; index < actionCount; ++index) {
        const auto& definition = *definitions[index % definitions.size()];
        anym::actions::ActionRecord record;
        record.id = anym::items::ActionId(index + 1);
        record.kind = anym::actions::ActionKind::Break;
        record.status = index % 2 == 0 ? anym::actions::ActionStatus::Active
                                       : anym::actions::ActionStatus::Reserved;
        record.actor = anym::items::ActorId(index % 64 + 1);
        record.action = "core:mine";
        record.tool = worldIds[index % worldCount];
        record.tool_definition = definition.key;
        record.target_key = "blocks.stone";
        record.target_block = "blocks.stone";
        record.target_tags = {"rock"};
        record.tile = {int(std::int32_t(index % 1024)),
                       int(std::int32_t(index / 1024)), 0};
        record.target_hardness = 5;
        record.target_revision = 1;
        record.total_work = 6.0;
        record.completed_work = double(index % 6);
        record.work_rate = 1.25;
        record.tool_tier = 1;
        record.skill = "mining";
        record.stamina_cost = 0.25;
        record.next_deadline = double(index) * 0.5;
        record.revision = index + 1;
        save.actions.actions.push_back(std::move(record));
    }

    const std::string error = anym::items::validateItemStoreSnapshot(items);
    if (!error.empty()) throw std::runtime_error("ITEM snapshot: " + error);
    const std::string placedError =
        anym::placeables::validatePlacedItemSnapshot(save.placed);
    if (!placedError.empty())
        throw std::runtime_error("PLAC snapshot: " + placedError);
    const std::string dropError =
        anym::placeables::validateLooseDropSnapshot(save.drops);
    if (!dropError.empty())
        throw std::runtime_error("DROP snapshot: " + dropError);
    const std::string actionError =
        anym::actions::validateActionSnapshot(save.actions);
    if (!actionError.empty())
        throw std::runtime_error("ACTN snapshot: " + actionError);
    return save;
}

void reportPercentiles(std::vector<double> samples, std::string_view prefix) {
    if (samples.empty()) return;
    std::sort(samples.begin(), samples.end());
    const auto at = [&](double fraction) {
        const std::size_t index =
            std::min(samples.size() - 1,
                     std::size_t(fraction * double(samples.size() - 1)));
        return samples[index];
    };
    std::cout << prefix << "_p50_ms=" << at(0.50) << '\n';
    std::cout << prefix << "_p95_ms=" << at(0.95) << '\n';
    std::cout << prefix << "_p99_ms=" << at(0.99) << '\n';
    std::cout << prefix << "_worst_ms=" << samples.back() << '\n';
    std::cout << prefix << "_mean_ms="
              << std::accumulate(samples.begin(), samples.end(), 0.0) /
                     double(samples.size())
              << '\n';
}

}  // namespace

int main(int argc, char** argv) {
    try {
        const std::size_t roomRecords = argc > 1 ? std::stoull(argv[1]) : 1024;
        const std::size_t saveItems = argc > 2 ? std::stoull(argv[2]) : 100000;
        const std::size_t frames = argc > 3 ? std::stoull(argv[3]) : 600;
        const std::size_t savePlaced = saveItems / 4;
        const std::size_t saveDrops = saveItems / 10;
        const std::size_t saveActions = saveItems / 5;
        if (roomRecords == 0 || frames == 0)
            throw std::runtime_error(
                "room_records and frames must be positive");

        const MemoryKb startMemory = processMemory();
        section("models");
        anym::items::ItemRegistry registry;
        registry.loadFromManifest(ITEM_MANIFEST_PATH, ASSET_ROOT);
        anym::render::ModelCache cache;
        const Clock::time_point importStart = Clock::now();
        registry.resolveModels(cache, ASSET_ROOT);
        const double importMs = msSince(importStart);
        std::size_t errors = 0;
        for (const auto& diagnostic : registry.diagnostics())
            if (diagnostic.severity ==
                anym::items::RegistryDiagnosticSeverity::Error)
                ++errors;
        if (errors != 0) {
            for (const auto& diagnostic : registry.diagnostics())
                std::cerr << diagnostic.path << " " << diagnostic.item << ": "
                          << diagnostic.message << '\n';
            throw std::runtime_error("shipped content has item errors");
        }
        std::vector<const anym::render::ModelAsset*> uniqueModels;
        const std::size_t cacheBytes = modelCacheBytes(registry, &uniqueModels);
        std::size_t vertexCount = 0;
        std::size_t triangleCount = 0;
        std::size_t lodCount = 0;
        for (const anym::render::ModelAsset* model : uniqueModels) {
            vertexCount += model->vertices.size();
            lodCount += model->lods.size();
            if (!model->lods.empty())
                triangleCount += model->lods.front().indices.size() / 3;
        }
        std::cout << "definitions=" << registry.items().size() << '\n';
        std::cout << "valid_models=" << uniqueModels.size() << '\n';
        std::cout << "model_import_ms=" << importMs << '\n';
        std::cout << "model_lods=" << lodCount << '\n';
        std::cout << "model_vertices=" << vertexCount << '\n';
        std::cout << "model_triangles_lod0=" << triangleCount << '\n';
        printBytes("model_cpu_bytes", cacheBytes);
        std::cout << "model_cpu_bytes_per_model="
                  << cacheBytes / std::max<std::size_t>(1, uniqueModels.size())
                  << '\n';
        std::cout << "model_cache_entries=" << cache.size() << '\n';

        section("animation");
        AnimationBench animations = makeAnimationBench(16);
        const Clock::time_point poseStart = Clock::now();
        for (int repeat = 0; repeat < 200; ++repeat)
            updateAnimations(animations, float(repeat) / 200.0f);
        const double poseMs = msSince(poseStart);
        const double poseCount = 200.0 * double(animations.poses.size());
        std::cout << "animation_actors=" << animations.poses.size() << '\n';
        std::cout << "animation_joints=" << animations.skeleton->jointCount()
                  << '\n';
        std::cout << "animation_clips=3\n";
        std::cout << "animation_pose_updates=" << poseCount << '\n';
        std::cout << "animation_pose_us=" << poseMs * 1000.0 / poseCount
                  << '\n';
        const std::size_t poseBytes =
            4 * animations.poses.size() *
            std::size_t(animations.skeleton->jointCount()) *
            (2 * sizeof(anym::animation::Transform) + sizeof(float));
        printBytes("animation_pose_bytes", poseBytes);
        printBytes("animation_asset_bytes_estimate", animations.assetBytes);

        section("room");
        const Clock::time_point roomStart = Clock::now();
        Room room = buildRoom(registry, roomRecords);
        const double roomBuildMs = msSince(roomStart);
        const auto roomSnapshot = room.placed.snapshot();
        const auto roomItemsSnapshot = room.items.snapshot();
        Vec3d roomMin{1e300, 1e300, 1e300};
        Vec3d roomMax{-1e300, -1e300, -1e300};
        for (const PlacedItemRecord& record : roomSnapshot.records) {
            const Vec3d origin =
                anym::placeables::resolvedPose(record.pose).position;
            roomMin = {std::min(roomMin.x, origin.x),
                       std::min(roomMin.y, origin.y),
                       std::min(roomMin.z, origin.z)};
            roomMax = {std::max(roomMax.x, origin.x),
                       std::max(roomMax.y, origin.y),
                       std::max(roomMax.z, origin.z)};
        }
        const Vec3d roomCenter{(roomMin.x + roomMax.x) * 0.5,
                               (roomMin.y + roomMax.y) * 0.5,
                               (roomMin.z + roomMax.z) * 0.5};
        const Clock::time_point roomEncodeStart = Clock::now();
        const Bytes roomEncoded =
            items_codec::encode(roomItemsSnapshot, roomSnapshot);
        const double roomEncodeMs = msSince(roomEncodeStart);
        const IndexEstimate roomIndex = estimatePlacedIndex(room.placed);
        std::cout << "room_build_ms=" << roomBuildMs << '\n';
        std::cout << "room_placed=" << room.placed.records().size() << '\n';
        std::cout << "room_unique_items=" << room.items.snapshot().items.size()
                  << '\n';
        std::cout << "room_indexed_records=" << roomIndex.indexed_records
                  << '\n';
        std::cout << "room_buckets=" << roomIndex.buckets << '\n';
        std::cout << "room_bucket_entries=" << roomIndex.bucket_entries << '\n';
        printBytes("room_index_bytes_estimate", roomIndex.bytes);
        std::cout << "room_index_bytes_per_record="
                  << roomIndex.bytes /
                         std::max<std::size_t>(1, room.placed.records().size())
                  << '\n';
        printBytes("room_items_dat_bytes", roomEncoded.size());
        std::cout << "room_items_dat_bytes_per_record="
                  << roomEncoded.size() /
                         std::max<std::size_t>(1, room.placed.records().size())
                  << '\n';
        std::cout << "room_encode_ms=" << roomEncodeMs << '\n';

        const Clock::time_point queryStart = Clock::now();
        std::size_t queryHits = 0;
        for (int query = 0; query < 2000; ++query) {
            const Vec3d eye{roomCenter.x + double(query % 32) - 16.0, 3.0,
                            roomCenter.z + double(query % 23) - 11.0};
            queryHits +=
                room.placed.query({eye - Vec3d{8, 8, 8}, eye + Vec3d{8, 8, 8}})
                    .size();
        }
        std::cout << "room_queries=2000\n";
        std::cout << "room_query_hits=" << queryHits << '\n';
        std::cout << "room_query_us=" << msSince(queryStart) * 1000.0 / 2000.0
                  << '\n';

        std::vector<PlacedChunk> residentChunks;
        for (int z = -2; z < 6; ++z)
            for (int x = -2; x < 6; ++x)
                for (int y = 0; y < 2; ++y) residentChunks.push_back({x, y, z});
        const Clock::time_point residencyStart = Clock::now();
        std::size_t residentCount = 0;
        anym::placeables::Residency roomResidency;
        for (int repeat = 0; repeat < 200; ++repeat) {
            roomResidency = room.placed.residencyFor(residentChunks);
            residentCount += roomResidency.presentation.size();
        }
        std::cout << "room_residency_us="
                  << msSince(residencyStart) * 1000.0 / 200.0 << '\n';
        std::cout << "room_residency_presentation_avg=" << residentCount / 200
                  << '\n';
        std::size_t activeColliders = 0;
        for (PlacedItemId id : roomResidency.collision) {
            const PlacedItemRecord* record = room.placed.find(id);
            if (!record) continue;
            const anym::items::PlaceableDefinition* placeable =
                room.placed.placeable(*record);
            if (placeable && !placeable->collision.empty()) ++activeColliders;
        }
        std::cout << "room_active_colliders=" << activeColliders << '\n';

        const Clock::time_point fullCellStart = Clock::now();
        std::size_t fullCells = 0;
        for (int repeat = 0; repeat < 200; ++repeat)
            fullCells += room.placed.fullCellSnapshot().cells.size();
        std::cout << "room_full_cell_us="
                  << msSince(fullCellStart) * 1000.0 / 200.0 << '\n';
        std::cout << "room_full_cells=" << fullCells / 200 << '\n';

        const Visibility visibility = measureVisibility(
            room, registry, {roomCenter.x, roomCenter.y + 3.0, roomCenter.z},
            60.0 * 3.14159265 / 180.0, 540.0, 24.0);
        std::cout << "room_visible_instances=" << visibility.instances << '\n';
        std::cout << "room_visible_colliders=" << visibility.colliders << '\n';
        std::cout << "room_culled=" << visibility.culled << '\n';
        for (std::size_t lod = 0; lod < visibility.lods.size(); ++lod)
            if (visibility.lods[lod] != 0)
                std::cout << "room_lod_" << lod << "=" << visibility.lods[lod]
                          << '\n';

        std::vector<double> frameTimes;
        frameTimes.reserve(frames);
        const double viewportHeight = 540.0;
        const double fov = 60.0 * 3.14159265 / 180.0;
        const double focal = viewportHeight / (2.0 * std::tan(fov * 0.5));
        std::size_t frameHits = 0;
        for (std::size_t frame = 0; frame < frames; ++frame) {
            const Clock::time_point frameStart = Clock::now();
            const double angle = 6.2831853 * double(frame) / double(frames);
            const Vec3d eye{roomCenter.x + std::cos(angle) * 20.0, 4.0,
                            roomCenter.z + std::sin(angle) * 20.0};
            const auto ids = room.placed.query(
                {eye - Vec3d{24, 8, 24}, eye + Vec3d{24, 8, 24}});
            frameHits += ids.size();
            std::size_t lodInstances = 0;
            for (PlacedItemId id : ids) {
                const PlacedItemRecord* record = room.placed.find(id);
                if (!record) continue;
                const anym::render::ModelAsset* model =
                    registry.model(record->definition);
                if (!model) continue;
                const Vec3d origin =
                    anym::placeables::resolvedPose(record->pose).position;
                const double distance = std::max(
                    1e-3, std::sqrt((origin.x - eye.x) * (origin.x - eye.x) +
                                    (origin.z - eye.z) * (origin.z - eye.z)));
                if (anym::render::selectModelLod(
                        *model,
                        model->render_bounds.extentY() * focal / distance))
                    ++lodInstances;
            }
            updateAnimations(animations, float(frame) / float(frames));
            (void)lodInstances;
            frameTimes.push_back(msSince(frameStart));
        }
        std::cout << "room_frame_instances=" << frameHits / frames << '\n';
        reportPercentiles(std::move(frameTimes), "room_frame");

        room.placed.clear();
        room.items.clear();
        const MemoryKb afterRoom = processMemory();
        std::cout << "room_rss_mib=" << double(afterRoom.rss) / 1024.0 << '\n';

        section("save");
        const MemoryKb beforeSave = processMemory();
        const Clock::time_point saveBuildStart = Clock::now();
        LargeSave save = buildLargeSave(registry, saveItems, savePlaced,
                                        saveDrops, saveActions);
        const double saveBuildMs = msSince(saveBuildStart);
        std::cout << "save_build_ms=" << saveBuildMs << '\n';
        std::cout << "save_unique_items=" << save.items.items.size() << '\n';
        std::cout << "save_inventories=" << save.items.inventories.size()
                  << '\n';
        std::cout << "save_placed=" << save.placed.records.size() << '\n';
        std::cout << "save_drops=" << save.drops.drops.size() << '\n';
        std::cout << "save_actions=" << save.actions.actions.size() << '\n';
        const std::size_t snapshotBytes =
            itemSnapshotBytes(save.items) + placedSnapshotBytes(save.placed) +
            dropSnapshotBytes(save.drops) + actionSnapshotBytes(save.actions);
        printBytes("save_snapshot_bytes_estimate", snapshotBytes);

        PlacedItemStore restoredPlaced(&registry);
        restoredPlaced.setWorldWrap(::WorldWrap::fromRegions(8, 8));
        const Clock::time_point restoreStart = Clock::now();
        restoredPlaced.restore(save.placed);
        std::cout << "save_placed_restore_ms=" << msSince(restoreStart) << '\n';
        const IndexEstimate saveIndex = estimatePlacedIndex(restoredPlaced);
        std::cout << "save_buckets=" << saveIndex.buckets << '\n';
        std::cout << "save_bucket_entries=" << saveIndex.bucket_entries << '\n';
        printBytes("save_index_bytes_estimate", saveIndex.bytes);
        std::cout << "save_index_bytes_per_record="
                  << saveIndex.bytes /
                         std::max<std::size_t>(1, save.placed.records.size())
                  << '\n';

        const Clock::time_point encodeStart = Clock::now();
        const Bytes encodedItems =
            items_codec::encode(save.items, save.placed, save.drops);
        const Bytes encodedActions = actions_codec::encode(save.actions);
        std::cout << "save_encode_ms=" << msSince(encodeStart) << '\n';
        printBytes("save_items_dataset_bytes", encodedItems.size());
        printBytes("save_actions_dataset_bytes", encodedActions.size());
        std::cout << "save_items_bytes_per_item="
                  << encodedItems.size() /
                         std::max<std::size_t>(1, save.items.items.size())
                  << '\n';
        std::cout << "save_actions_bytes_per_action="
                  << encodedActions.size() /
                         std::max<std::size_t>(1, save.actions.actions.size())
                  << '\n';

        const std::filesystem::path root =
            std::filesystem::path(TEST_SCRATCH_DIR) / "items_benchmark";
        std::filesystem::remove_all(root);
        std::filesystem::create_directories(root);
        SaveSlot slot;
        slot.directory = root;

        const Clock::time_point writeItemsStart = Clock::now();
        save_catalog::writeItems(slot, save.items, save.placed, save.drops);
        const double writeItemsMs = msSince(writeItemsStart);
        const Clock::time_point writeActionsStart = Clock::now();
        save_catalog::writeActions(slot, save.actions);
        const double writeActionsMs = msSince(writeActionsStart);
        const auto itemsFileSize =
            std::filesystem::file_size(root / "items.dat");
        const auto actionsFileSize =
            std::filesystem::file_size(root / "actions.dat");
        std::cout << "save_write_items_ms=" << writeItemsMs << '\n';
        std::cout << "save_write_actions_ms=" << writeActionsMs << '\n';
        printBytes("items_dat_bytes", itemsFileSize);
        printBytes("actions_dat_bytes", actionsFileSize);

        const Clock::time_point readItemsStart = Clock::now();
        const items_codec::File loadedItems = save_catalog::readItems(slot);
        const double readItemsMs = msSince(readItemsStart);
        const Clock::time_point readActionsStart = Clock::now();
        const actions_codec::File loadedActions =
            save_catalog::readActions(slot);
        const double readActionsMs = msSince(readActionsStart);
        std::cout << "save_read_items_ms=" << readItemsMs << '\n';
        std::cout << "save_read_actions_ms=" << readActionsMs << '\n';
        std::cout << "save_read_items_records="
                  << loadedItems.store.items.size() << '\n';
        std::cout << "save_read_placed_records="
                  << loadedItems.placed.records.size() << '\n';
        std::cout << "save_read_drop_records=" << loadedItems.drops.drops.size()
                  << '\n';
        std::cout << "save_read_action_records="
                  << loadedActions.actions.actions.size() << '\n';
        if (loadedItems.store.items.size() != save.items.items.size() ||
            loadedItems.placed.records.size() != save.placed.records.size() ||
            loadedItems.drops.drops.size() != save.drops.drops.size() ||
            loadedActions.actions.actions.size() != save.actions.actions.size())
            throw std::runtime_error("save round-trip lost records");

        const MemoryKb endMemory = processMemory();
        const double ceilingBytes = 6.0 * 1024.0 * 1024.0 * 1024.0;
        std::cout << "\n[memory]\n";
        std::cout << "start_rss_mib=" << double(startMemory.rss) / 1024.0
                  << '\n';
        std::cout << "before_save_rss_mib=" << double(beforeSave.rss) / 1024.0
                  << '\n';
        std::cout << "end_rss_mib=" << double(endMemory.rss) / 1024.0 << '\n';
        std::cout << "peak_rss_mib=" << double(endMemory.peak) / 1024.0 << '\n';
        std::cout << "npc_ceiling_gib=6\n";
        std::cout << "npc_ceiling_used_percent="
                  << double(endMemory.peak) * 1024.0 / ceilingBytes * 100.0
                  << '\n';
        std::cout << "npc_ceiling_headroom_mib="
                  << (ceilingBytes - double(endMemory.peak) * 1024.0) /
                         (1024.0 * 1024.0)
                  << '\n';

        std::filesystem::remove_all(root);
    } catch (const std::exception& error) {
        std::cerr << "items_benchmark: " << error.what() << '\n';
        return 1;
    }
    return 0;
}
