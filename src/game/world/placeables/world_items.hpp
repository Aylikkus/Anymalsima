#pragma once

#include <map>

#include "items/item_registry.hpp"
#include "render/model_cache.hpp"
#include "world/lighting/light_sources.hpp"
#include "world/placeables/loose_drops.hpp"
#include "world/placeables/support_loss.hpp"
#include "world/save/items_codec.hpp"

class ChunkManager;
class LightShadows;
struct SaveSlot;
struct Camera;

namespace anym::placeables {

// Owns the persistent item stores and publishes their world-facing light and
// whole-cell state. All methods run on the world's owning thread.
class WorldItems {
   public:
    explicit WorldItems(const SaveSlot& slot, WorldWrap wrap);
    WorldItems(const SaveSlot& slot, SurfaceTopology topology);

    void save(const SaveSlot& slot);
    void publish(ChunkManager& chunks, LightSourceRegistry& lights,
                 LightShadows& shadows);
    void refreshAnimatedShadows(LightShadows& shadows, double now);
    void trackHeldLight(LightSourceRegistry& lights, std::string_view key,
                        const FreePose& pose, Vec3 scale);
    LightSourceRegistry::Id emitter(PlacedItemId id) const;

    items::ItemRegistry definitions;
    items::ItemStore instances{&definitions};
    PlacedItemStore placed{&definitions};
    LooseDropStore drops{&definitions};
    SupportLoss support{placed, instances, drops};
    double importMs = 0;

   private:
    struct Published {
        uint64_t revision;
        WorldAabb bounds;
        LightSourceRegistry::Id light;
        bool animated;
    };
    void updateLight(LightSourceRegistry& lights, LightSourceRegistry::Id& id,
                     std::string_view key, const FreePose& pose,
                     Vec3 scale = {1, 1, 1});

    render::ModelCache models;
    std::map<PlacedItemId, Published> published;
    SectionContainer extra;
    LightSourceRegistry::Id heldLight = 0;
    std::string heldDefinition;
    uint64_t publishedRevision = 0;
    double lastAnimatedShadowRefresh = 0;
    bool saveEnabled = true;
};

struct HeldItemPose {
    FreePose pose;
    Vec3 scale;
};

HeldItemPose heldItemPose(const Camera& camera,
                          const items::ItemDefinition& definition,
                          const animation::Pose* pose = nullptr);

}  // namespace anym::placeables
