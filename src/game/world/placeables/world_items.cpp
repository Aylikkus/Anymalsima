#include "world/placeables/world_items.hpp"

#include <chrono>
#include <iostream>

#include "render/model_presentation.hpp"
#include "render/renderer_api.hpp"
#include "world/chunk/chunk_manager.hpp"
#include "world/lighting/light_shadows.hpp"
#include "world/placeables/full_cell_overlay.hpp"
#include "world/placeables/item_presentation.hpp"
#include "world/save/save_catalog.hpp"

namespace anym::placeables {
namespace {

void invalidate(LightShadows& shadows, const WorldAabb& bounds,
                WorldWrap wrap) {
    shadows.geometryChanged({bounds.min.x, bounds.min.y, bounds.min.z},
                            {bounds.max.x, bounds.max.y, bounds.max.z},
                            wrap.tiles, wrap.depth);
}

}  // namespace

WorldItems::WorldItems(const SaveSlot& slot, WorldWrap wrap)
    : WorldItems(slot, SurfaceTopology::forTorus(wrap)) {}

WorldItems::WorldItems(const SaveSlot& slot, SurfaceTopology topology) {
    placed.setTopology(topology);
    drops.setTopology(std::move(topology));
    const auto start = std::chrono::steady_clock::now();
    definitions.loadFromManifest("assets/definitions.json");
    items_codec::File file;
    try {
        file = save_catalog::readItems(slot);
        std::vector<std::string> keys;
        for (const auto& item : file.store.items)
            keys.push_back(item.definition);
        for (const auto& item : file.placed.records)
            keys.push_back(item.definition);
        for (const auto& drop : file.drops.drops)
            keys.push_back(drop.definition);
        if (!keys.empty()) {
            std::sort(keys.begin(), keys.end());
            keys.erase(std::unique(keys.begin(), keys.end()), keys.end());
            definitions.setSavedKeys(keys);
        }
    } catch (const std::exception& error) {
        saveEnabled = false;
        std::cerr << "Loading world items failed: " << error.what() << '\n';
    }
    definitions.resolveModels(models);
    importMs = std::chrono::duration<double, std::milli>(
                   std::chrono::steady_clock::now() - start)
                   .count();
    if (!saveEnabled) return;
    try {
        instances.restore(file.store);
        placed.restore(file.placed);
        drops.restore(file.drops);
        extra = std::move(file.extra);
    } catch (const std::exception& error) {
        instances.clear();
        placed.clear();
        drops.clear();
        saveEnabled = false;
        std::cerr << "Restoring world items failed: " << error.what() << '\n';
    }
}

void WorldItems::save(const SaveSlot& slot) {
    if (!saveEnabled) return;
    try {
        save_catalog::writeItems(slot, instances.snapshot(), placed.snapshot(),
                                 drops.snapshot(), extra);
    } catch (const std::exception& error) {
        std::cerr << "Saving world items failed: " << error.what() << '\n';
    }
}

void WorldItems::updateLight(LightSourceRegistry& lights,
                             LightSourceRegistry::Id& id, std::string_view key,
                             const FreePose& pose, Vec3 scale) {
    const auto* definition = definitions.find(key);
    if (!definition || !definition->valid || !definition->placeable ||
        !definition->placeable->light ||
        !definition->placeable->light->emits()) {
        if (id) lights.remove(id);
        id = 0;
        return;
    }
    const auto& placeable = *definition->placeable;
    const auto& emission = *placeable.light;
    const auto& bounds = *placeable.bounds;
    // Cast from the visible item's centre by default. An authored cone
    // supplies its own model-space direction; free poses rotate it too.
    const Vec3d center = (bounds.min + bounds.max) * .5;
    const auto location =
        pose.position +
        rotatePoint(pose.rotation, {center.x * scale.x, center.y * scale.y,
                                    center.z * scale.z});
    const auto& topology = placed.topology();
    double lightX = location.x;
    double lightZ = location.z;
    double directionX = 0;
    double directionZ = 0;
    const auto axis =
        emission.cone ? emission.cone->direction : std::array{0.f, -1.f, 0.f};
    Vec3d vector = rotatePoint(pose.rotation, {axis[0], axis[1], axis[2]});
    if (topology.isSphere()) {
        const auto canonical = topology.canonicalPoint(lightX, lightZ);
        lightX = canonical.x;
        lightZ = canonical.z;
        if (canonical.turn == SurfaceTurn::Rotate180) {
            vector.x = -vector.x;
            vector.z = -vector.z;
        }
        directionX = vector.x;
        directionZ = vector.z;
    } else {
        const auto wrap = topology.wrap();
        lightX = wrap.wrapX(location.x);
        lightZ = wrap.wrapZ(location.z);
        directionX = vector.x;
        directionZ = vector.z;
    }
    const std::array<double, 3> position{lightX, location.y, lightZ};
    const std::array<float, 3> direction{float(directionX), float(vector.y),
                                         float(directionZ)};
    if (id) {
        lights.place(id, position, direction);
    } else {
        LightSource source;
        source.owner = LightSource::Owner::Entity;
        source.emission = emission;
        source.position = position;
        source.direction = direction;
        id = lights.add(std::move(source));
    }
}

void WorldItems::publish(ChunkManager& chunks, LightSourceRegistry& lights,
                         LightShadows& shadows) {
    if (placed.revision() == publishedRevision) return;
    publishedRevision = placed.revision();
    chunks.setFullCells(
        std::make_shared<const FullCellOverlay>(buildFullCellOverlay(placed)));
    const auto wrap = placed.worldWrap();
    std::erase_if(published, [&](const auto& pair) {
        const auto* record = placed.find(pair.first);
        if (record && record->active() && placed.worldBounds(*record))
            return false;
        invalidate(shadows, pair.second.bounds, wrap);
        if (pair.second.light) lights.remove(pair.second.light);
        return true;
    });
    for (const auto* record : placed.records()) {
        if (!record->active()) continue;
        const auto found = published.find(record->id);
        if (found != published.end() &&
            found->second.revision == record->revision)
            continue;
        const auto bounds = placed.worldBounds(*record);
        if (!bounds) continue;
        const auto* model = definitions.model(record->definition);
        if (!model) continue;
        const auto pose = resolvedPose(record->pose);
        const auto extent = model->render_bounds.extent() * .5;
        const double radius =
            std::sqrt(extent.x * extent.x + extent.y * extent.y +
                      extent.z * extent.z) *
            (model->skinned() ? 2 : 1);
        const auto center =
            pose.position +
            rotatePoint(pose.rotation, model->render_bounds.center());
        const Vec3d padding{radius, radius, radius};
        const WorldAabb visible{center - padding, center + padding};
        auto& entry = published[record->id];
        if (entry.revision && entry.bounds != visible)
            invalidate(shadows, entry.bounds, wrap);
        entry.revision = record->revision;
        entry.bounds = visible;
        entry.animated = model->skinned() && !model->animations.empty();
        invalidate(shadows, visible, wrap);
        updateLight(lights, entry.light, record->definition, pose);
    }
}

void WorldItems::refreshAnimatedShadows(LightShadows& shadows, double now) {
    // Leave time for the face budget to finish a refresh between samples.
    if (now - lastAnimatedShadowRefresh < LightShadows::LodRefreshSeconds)
        return;
    lastAnimatedShadowRefresh = now;
    for (const auto& [id, object] : published)
        if (object.animated)
            invalidate(shadows, object.bounds, placed.worldWrap());
}

void WorldItems::trackHeldLight(LightSourceRegistry& lights,
                                std::string_view key, const FreePose& pose,
                                Vec3 scale) {
    if (heldDefinition != key) {
        if (heldLight) lights.remove(heldLight);
        heldLight = 0;
        heldDefinition = key;
    }
    updateLight(lights, heldLight, key, pose, scale);
}

LightSourceRegistry::Id WorldItems::emitter(PlacedItemId id) const {
    const auto found = published.find(id);
    return found == published.end() ? 0 : found->second.light;
}

HeldItemPose heldItemPose(const Camera& camera,
                          const items::ItemDefinition& definition,
                          const animation::Pose* pose) {
    const bool firstPerson = camera.distance == 0;
    const auto root =
        firstPerson ? camera.eyeD() : camera.position + Vec3d{0, .65, 0};
    animation::Transform actor;
    actor.rotation = {0, std::sin(camera.yaw * .5f), 0,
                      std::cos(camera.yaw * .5f)};
    if (firstPerson && !pose) {
        const float pitch = -camera.pitch * .5f;
        actor.rotation = actor.rotation * animation::Quat{std::sin(pitch), 0, 0,
                                                          std::cos(pitch)};
    }
    animation::Transform hand;
    hand.translation = {.38f, -.25f, .9f};
    animation::Transform local;
    if (definition.hand_transform) {
        const auto& t = *definition.hand_transform;
        local = {t.position.toVec3(),
                 {float(t.rotation[0]), float(t.rotation[1]),
                  float(t.rotation[2]), float(t.rotation[3])},
                 t.scale.toVec3()};
    }
    const auto socket =
        render::modelAttachment(pose, "hand_right", local, hand);
    const auto item = animation::compose(
        actor, socket.value_or(animation::compose(hand, local)));
    const auto& q = item.rotation;
    return {{root + item.translation, {q.x, q.y, q.z, q.w}}, item.scale};
}

}  // namespace anym::placeables
