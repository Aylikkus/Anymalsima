#pragma once
#include <optional>

#include "actions/interaction.hpp"
#include "actions/world_action.hpp"
#include "game.hpp"
#include "game_state.hpp"
#include "items/thermal_item.hpp"
#include "main_menu_state.hpp"
#include "render/renderer_api.hpp"
#include "world/chunk/chunk_manager.hpp"
#include "world/chunk/location_manager.hpp"
#include "world/climate/local_temperature.hpp"
#include "world/climate/room_air.hpp"
#include "world/climate/thermal_source_tracker.hpp"
#include "world/climate/thermal_sources.hpp"
#include "world/climate/world_clock.hpp"
#include "world/editing/terrain_edit_tracker.hpp"
#include "world/editing/world_editor.hpp"
#include "world/flora/flora_renderer.hpp"
#include "world/flora/flora_simulation.hpp"
#include "world/generation/location_generator.hpp"
#include "world/generation/world_generation_task.hpp"
#include "world/grounded_probe.hpp"
#include "world/hydrology/surface_ice.hpp"
#include "world/lighting/block_light_propagator.hpp"
#include "world/lighting/light_renderer.hpp"
#include "world/lighting/light_sources.hpp"
#include "world/lighting/light_volume_manager.hpp"
#include "world/lighting/sunlight_propagator.hpp"
#include "world/lod/terrain_lod_manager.hpp"
#include "world/physics/falling_payload.hpp"
#include "world/placeables/picking.hpp"
#include "world/save/region_store.hpp"
#include "world/save/save_catalog.hpp"
#include "world/sky/sky_height_map.hpp"
#include "world/sky/sky_sun_presentation.hpp"
#include "world/topology/surface_sun_uniforms.hpp"
#include "world/trees/tree_renderer.hpp"
#include "world/trees/tree_simulation.hpp"
#include "world/voxels/tile_raycast.hpp"
#include "world/weather/snow_cover.hpp"
#include "world/weather/weather_history.hpp"
#include "world/weather/weather_renderer.hpp"
#include "world/weather/world_weather.hpp"
#include "world_entry.hpp"

class BaseWidget;
class ChunkSnowTerrain;
class ChunkIceTerrain;
class UIManager;
namespace anym::placeables {
class ItemPresentation;
class WorldItems;
}  // namespace anym::placeables
#ifdef ANYM_DEV_BUILD
class DevPanel;
#endif

class GameplayState : public IGameState {
   public:
    // The camera starts from slot.meta.camera, or above the world's start
    // column (the selected tile, or a legacy region centre) for a world that
    // has never been played.
    GameplayState(Game& game, UIContext& context, std::shared_ptr<World> world,
                  SaveSlot slot,
                  std::optional<WorldEntry> entry = std::nullopt);
    // Saves every resident region and world.json before workers stop.
    ~GameplayState() override;

    virtual void handleInput(Game& game, const InputEvent& e,
                             UIContext& context, float dt) override;
    virtual void update(Game& game, float dt) override;
    virtual void render(RenderTarget& target, UIContext& context) override;
    IDevPanel* devPanel() override;
    void clearHeldInput() override;

    // DEV_BUILD: the panel pauses camera and edit input but not the world.
    void onDevPanelOpen();
    void onDevPanelClose();
    // Pinned panels stay visible while the world owns input again.
    void onDevPanelPin(bool pinned);

    void requestChunksAroundCamera();

    // Read by the fixed-camera device benchmark at phase boundaries.
    struct SnowWork {
        double replayMs = 0, projectionMs = 0;
        double waterMs = 0, floraMs = 0, treeMs = 0, seasonMs = 0;
        double lodMs = 0, chunkMs = 0, iceProjectionMs = 0;
        size_t batches = 0, weatherSamples = 0, projectedColumns = 0;
        size_t meshUploads = 0;
    };
    void startWeatherClockMeasurement(double speed);
    void setWeatherBenchmarkCamera(Vec3 position) {
        camera.position = position;
    }
    bool weatherBenchmarkDrawsDetail(Vec3 position) const;
    SnowWork measuredSnowWork() const { return snowWork; }

   private:
    friend class DevPanel;
#ifdef ANYM_DEV_BUILD
    std::unique_ptr<DevPanel> devTools;
#endif
    std::shared_ptr<World> world;
    SaveSlot slot;
    // Declared before chunk users so it outlives them during destruction.
    std::unique_ptr<RegionStore> regionStore;

    // Far block lights (light_sources.dat) and future entity lights.
    // Declared before every system that holds a reference to it.
    std::unique_ptr<LightSourceRegistry> lightSources;
    SectionContainer lightsExtra;
    std::future<void> lightsWrite;

    std::unique_ptr<LocationGenerator> generator;
    std::unique_ptr<ChunkManager> chunkManager;
    std::unique_ptr<anym::placeables::WorldItems> worldItems;
    // Mine/chop/cook progress and claims persist in actions.dat. The world
    // adapter commits block removals through the same WorldEditor the player
    // and future NPCs use.
    std::unique_ptr<anym::actions::ActionEnvironment> actionEnvironment;
    std::unique_ptr<anym::actions::ActionService> actionService;
    SectionContainer actionsExtra;
    void saveActions();
    std::unique_ptr<anym::placeables::ItemPresentation> itemPresentation;
    // Local interaction session and its native widget tree. The session
    // stores only stable IDs; widgets are rebuilt from its declarative panel
    // whenever the ui revision changes and destroyed on close.
    std::unique_ptr<anym::actions::InteractionEnvironment>
        interactionEnvironment;
    std::unique_ptr<anym::actions::InteractionSession> interaction;
    std::unique_ptr<UIManager> interactionUi;
    BaseWidget* interactionPanel = nullptr;
    uint64_t interactionUiRevision = 0;
    // Widget callbacks run inside the widget tree; defer destruction until
    // the manager has finished dispatching input.
    bool interactionClosePending = false;
    void openInteraction(UIContext& context);
    void closeInteraction();
    void rebuildInteractionUi(UIContext& context);
    void handleInteractionControl(std::string id, uint64_t revision);
    anym::actions::InteractionActor interactionActor() const;
    anym::items::InventoryId interactionStorage() const;
    Signal<const BlockChange&>::Connection itemTerrainEdit;
    std::vector<anym::placeables::WorldCell> itemTerrainChanges;
    std::string_view heldItemKey() const;
#ifdef ANYM_DEV_BUILD
    std::string buildItemKey;
    std::string debugHeldItem;
    bool placeBlueprint = false;
    int itemTurnDegrees = 0;
    std::optional<anym::placeables::PlacementResult> itemPreview;
    std::optional<anym::placeables::WorldRayHit> pickItemSurface(int x, int y);
    std::optional<anym::placeables::PlacementResult> itemPlacementAt(int x,
                                                                     int y);
    void useItemTool(int x, int y);
#endif
    // Snow simulation and its non-persistent environmental projection.
    // snowTerrain reads raw chunk solids, so settlement never sees its own
    // projection. Declared before the settlement that references it.
    std::unique_ptr<ChunkSnowTerrain> snowTerrain;
    std::unique_ptr<snow::SnowSettlement> snowSettlement;
    std::unique_ptr<snow::SnowCover> snowCover;
    snow::ChunkColumns snowResident;
    snow::ChunkColumns snowDirtyColumns;
    snow::ChunkColumns snowFullProjection;
    snow::ChunkColumns snowSeasonProjection;
    std::map<snow::ChunkColumn, snow::Footprints> snowDirtyFootprints;
    std::shared_ptr<const snow::polar::SurfaceSnapshot> snowSurface;
    snow::ChunkColumns snowPackChanges;
    void collectSnowChanges();
    void publishSnowSurface(bool all = false, bool advanceSeason = false);
    void updateSnowSeason();
    void trackSnowEdit(TilePos pos);
    void refreshSnowEnvironment();
    snow::ChunkColumn lastSnowProjection{};
    double snowProjectionSeconds = 0;
    double snowSurfaceSeconds = 0;
    Signal<uint64_t>::Connection snowColumnReleased;
    uint8_t snowId = 0;
    weather_history::Cache snowHistory;
    bool measureSnow = false;
    SnowWork snowWork;
    size_t snowNextFootprint = 0;
    bool snowCatchingUp = false;
    std::optional<TilePos> snowEditPending;
    double snowUpdateSeconds = 0;
    uint64_t savedSnowRevision = 0;
    Signal<const BlockChange&>::Connection snowEditConnection;
    bool depositionFixture = false;
    // Surface ice: the simulation names water columns, the cover projects
    // them onto the same environment map as snow.
    std::unique_ptr<ChunkIceTerrain> iceTerrain;
    std::unique_ptr<surface_ice::Simulation> iceSimulation;
    std::unique_ptr<surface_ice::IceCover> iceCover;
    std::unique_ptr<surface_ice::Regional> iceRegional;
    uint8_t iceId = 0;
    double seasonUpdateSeconds = 5;
    std::optional<IceStrength> iceStrength;
    float iceProbeLoadKg = 0.f;
    double iceUpdateSeconds = 0;
    double lastIceDay = 0;
    struct IceSweep {
        int x, z;
        double day, dt;
        size_t next = 0;
    };
    std::optional<IceSweep> iceSweep;
    std::set<snow::ChunkColumn> iceDirtyColumns;
    std::optional<TilePos> iceFixtureSite;
    bool iceFixtureFillPending = false;
    bool iceFixtureCold = false;
    void setupIceFixture();
    void applyIceFixtureWater();
    void clearIceFixture();
    void visitIceSite();
    void aimAtIcePatch(int dx, int dz);
    bool iceFixtureColumn(int x, int z) const;
    bool breakIcePatch(TilePos pos);
    void rebuildIceCover(const snow::ChunkColumns& columns);
    void checkIceLoad();
    void updateIce();
    void projectStreamingIce();
    void refreshEnvironment(const std::vector<ChunkCoord>& changed);
    std::shared_ptr<const EnvironmentMap> mergedEnvironment;
    std::optional<snow::SnowKey> meltwaterCursor;
    void rebuildSnow(size_t maxColumns = 1, bool streamingOnly = false);
    void publishSnow(const snow::ChunkColumns& selected);
    void advanceSnow(bool throughNow = false, double maxDays = 7);
    void routeSnowMeltwater();
    bool reconcileSnowAt(int x, int z, double target);
    bool prepareSnowEdit(TilePos pos);
    void clearSnow();
    void skipWeatherTime(double days);
    std::unique_ptr<LocationManager> locationMgr;
    std::unique_ptr<ChunkMesher> mesher;
    // Edits shown at distance (terrain_edits.dat). Declared before the LOD
    // manager, tracker and sky heightmap that hold references to it.
    std::unique_ptr<TerrainEdits> edits;
    SectionContainer editsExtra;
    std::future<void> editsWrite;
    // Sky heightmap (docs/handoff/sky-light.md): listens to chunkManager and
    // edits (declared after them); sunLight listens to it (declared after
    // it). The editor it watches is released in ~GameplayState (unwatch).
    // Its overrides are sky.dat.
    std::unique_ptr<SkyHeightMap> skyMap;
    // Sky-pass sun in the camera chart frame. A seam rebase turns it with the
    // camera and eases it toward the local spherical sun.
    SkySunPresentation skySun;
    SectionContainer skyExtra;
    std::future<void> skyWrite;
    Signal<const ChunkCoord&>::Connection skyReadyConnection;
    // Terrain edits exposing or sealing aquifer rock register and close
    // runtime spring outlets (see docs/handoff/water.md, step 5).
    void saveSky(bool wait);
    std::unique_ptr<SunLightPropagator> sunLight;
    std::unique_ptr<WorldEditor> editor;
    // Artificial light. Listens to chunkManager, editor and lightSources;
    // declared after them so it is destroyed first.
    std::unique_ptr<BlockLightPropagator> blockLight;
    // Listens to chunkManager signals and reads blockLight; declared after
    // both so it is destroyed first.
    std::unique_ptr<LightVolumeManager> lightVolumes;
    // Listens to chunkManager and editor; destroyed before both.
    std::unique_ptr<TerrainEditTracker> editTracker;

    // Signed local heat and cold (docs/handoff/weather.md, step 15). Block
    // sources follow loaded tiles through thermalTracker; item sources are
    // persistent and movable. Declared after chunkManager/editor so these
    // listeners are destroyed first.
    std::unique_ptr<ThermalSourceRegistry> thermalSources;
    std::unique_ptr<ThermalSourceTracker> thermalTracker;
    // Connected room air and wall heat storage (step 16). It owns the thermal
    // query's room provider and listens to geometry changes; declared after
    // the tracker and editor so it disconnects first.
    std::unique_ptr<room::RoomAir> roomAir;
    std::unique_ptr<thermal::Query> thermalQuery;
    SectionContainer thermalExtra;
    std::vector<thermal_sources_codec::RoomRecord> pendingRoomRecords;
    std::future<void> thermalWrite;
    uint8_t heaterBlockId = 0, coolerBlockId = 0, thermostatBlockId = 0;
    uint8_t heaterItemId = 0, coolerItemId = 0;
    std::optional<ThermalSourceRegistry::Id> carriedThermalItem;
    bool thermalItemCarried = false;
    std::optional<TilePos> thermalFixtureSite;
    std::optional<TilePos> thermalDoorSite;
    std::optional<TilePos> thermalRoofSite;
    std::optional<TilePos> thermalHeaterSite;
    bool thermalDoorOpen = false;
    bool thermalRoofOpen = false;
    bool thermalHeaterOn = true;
    bool thermalThermostatOn = false;
    bool thermalCoolerOn = false;
    double roomUpdateSeconds = 0;
    void setupThermalFixture();
    void spawnThermalItem(uint8_t itemId);
    void updateThermalItem();
    void dropThermalItem();
    void clearThermalItems();
    void loadThermalSources(const DataStorage<ThermalItem>& items);
    void saveThermalSources(bool wait);

    std::unique_ptr<TerrainLodManager> terrainLod;
    std::unique_ptr<LightRenderer> lightRenderer;
    // Near rain/snow billboards; shares the world camera and depth buffer.
    std::unique_ptr<WeatherRenderer> weatherRenderer;
    // Declared after chunkManager and editor: they disconnect from their
    // signals.
    std::unique_ptr<FloraRenderer> floraRenderer;
    std::unique_ptr<TreeRenderer> treeRenderer;
    std::unique_ptr<FloraSimulation> floraSim;
    // Tree growth, cuts and planting; listens to editor (declared after it).
    std::unique_ptr<TreeSimulation> treeSim;
    // Severed wood under gravity, impact damage and final settlement.
    std::unique_ptr<falling::Simulation> falling;
    std::vector<TreeSimulation::FallenTree> pendingFalls;
    void startPendingFalls();
    void spawnFallenTree(const TreeSimulation::FallenTree& fallen);
    SectionContainer structuresExtra;
    bool fallingDirty = false;
    unsigned playerHealth = 100;
    Signal<std::span<const TilePos>>::Connection lavaInundationConnection;
    uint64_t savedStructureOverrideRevision = 0;
    std::chrono::steady_clock::time_point nextStructureSave{};
    void saveReservoirs();
    uint64_t savedWaterRevision = 0;
    uint64_t savedLavaRevision = 0;
    float lavaDamageCooldown = 0;
    void damageFromLava(float dt);
    void saveStructures(bool force = false);
    size_t plantSpecies = 0;  // index into treeSpecies().species()
    std::string lastTreeAction;
    // Panel selection and the last world target, retained while the pointer
    // is over the panel.
    uint8_t buildBlockId = 0;
    std::optional<TileRaycastHit> inspectTarget;
#ifdef ANYM_DEV_BUILD
    bool nightVision = false;
#endif
    bool devPanelOpen = false;
    // Visible while the world stays playable. Pointer events over the panel,
    // and typing in its text fields, still go to the panel.
    bool devPanelPinned = false;
    // Game time (saved in world.json); the panel edits speed and jumps it.
    WorldClock clock;
    // Presentation time for clouds and particles: follows the clock but caps
    // accelerated speeds so weather does not spin during debug time jumps.
    double weatherVisualDays = 0;
    // Integrated ground-parallel wind. Presentation consumes these totals so
    // a fresh wind direction is never multiplied by all elapsed time.
    weather_presentation::CloudDrift cloudDrift;
    double windTravelX = 0, windTravelZ = 0;
    std::string lastHarvest;
    uint64_t grassInventory = 0;
    Signal<const ChunkCoord&>::Connection meshConnection;
    Signal<const ChunkCoord&>::Connection removedConnection;
    uint64_t shadowLodVersion = 0;
    // Camera chunk of the last request pass (withdraws stale requests when
    // it changes).
    std::optional<ChunkCoord> requestCentre;
    uint64_t requestedRegistrationVersion = 0;
    std::chrono::steady_clock::time_point started =
        std::chrono::steady_clock::now();
    // Shadow caster passes of the far lights due this frame.
    void renderShadowCasters(RenderTarget& target, double now);
    // x = snow albedo layer (-1 disables), y = side-face sky softening.
    // Declared before terrainLod because the manager holds this pointer.
    ShaderProperty snowSoft;
    // Whether render() draws this chunk's blocks: inside the detail chunk
    // box around the camera target and in a detailed column (frustum and
    // mesh aside). Shared by the chunk pass, shadow casters and trees.
    UIContext* uiContext = nullptr;
    std::optional<Vec2u> focusRegion;
    ShaderProperty u_texture_array;
    ShaderProperty u_normal_array;
    ShaderProperty worldEye;
    // world_item.vert reconstructs the signed world point from this to place
    // the local sun; worldEye's repeat phase is only for block materials.
    ShaderProperty itemEye;
    // Oriented sphere image frames for the near chunk pass (stable per-draw
    // uniforms; reset once per frame).
    ImageFrameUniforms imageFrames;
    SurfaceSunUniforms surfaceSuns;

    std::string blockShader = "block";

    // HUD block editing: a tool is armed from the developer panel and applied
    // with LMB through the existing validated editor.
    enum class EditTool {
        None,
        Place,
        Remove,
        PlaceLight,
        Harvest,
        PlantTree,
        CutGrass,
        UprootGrass,
        SowGrass,
#ifdef ANYM_DEV_BUILD
        PlaceItem,
        RemoveItem,
#endif
    };
    EditTool tool = EditTool::None;
    // Debug light source (assets/data/blocks/test_light.json).
    static constexpr const char* TestLightBlock = "blocks.test_light";
    std::optional<uint8_t> testLightId;
    void setTool(EditTool value);
    void useTool(int mouseX, int mouseY);
    std::optional<Vec3d> pointerRay(int mouseX, int mouseY) const;
    std::optional<TileRaycastHit> pickTile(int mouseX, int mouseY,
                                           bool liquids = false);

    enum class ShapeKind { Cube, Slab, Ramp, Wall, Layer, RampInfill };
    ShapeKind shapeKind = ShapeKind::Cube;
    unsigned facing = 0, thickness = 0, rampForm = 0;
    unsigned rampRun = 1, rampSegment = 1;
    unsigned layerThickness = 0, elevation = 0, infillHeight = 20;
    bool sameTile = false;
    uint8_t stoneId = 0, timberId = 0;
    TileShape placementShape() const;
    struct PiecePlacement {
        TilePos pos;
        tile_geometry::TilePiece piece;
        SolidCellRevision revision;
        CellPieceEdit status;
    };
    std::optional<PiecePlacement> placementPreview;
    std::optional<PiecePlacement> placementAt(const TileRaycastHit& hit);
    std::string lastBuildAction;
    MeshHandle previewMesh;
    ShaderProperty previewColor;
    std::optional<tile_geometry::TilePiece> previewShape;
    void renderPlacementPreview(RenderTarget& target, IRenderer& renderer);
    std::optional<TilePos> constructionSite;
    void setupConstructionFixture();
    std::optional<TilePos> snowFixtureSite;
    std::optional<TilePos> snowDropSite;
    void setupSnowFixture();
    std::optional<TilePos> polarPackSite;
    void setupPolarPackFixture();
    std::optional<std::array<TilePos, 2>> weatherTravelSites;
    bool weatherTravelHold = false;
    void setupWeatherTravelFixture();
    void visitWeatherTravelSite(size_t site);

    std::optional<weather_presentation::Fixture> distantWeatherFixture;
    double weatherFrameMs = 0;
    void visitDistantWeatherSite(bool seam, bool boundary);
    // Weather presentation and the session-scoped test controls (step 09).
    // weatherForce is 0 for the sampled field, then Clear/Cloudy/Rain/Snow.
    int weatherForce = 0;
    size_t weatherSiteIndex = 0;
    world_weather::Sample weatherAt(const Vec3d& position) const;
    void applyWeatherOverride(world_weather::Sample& weather) const;
    void cycleWeatherSite();

    std::optional<GroundedProbe> probe;
    Vec2 walkInput{};
    bool walkFast = false;
    float orbitDistance = 10;
    void toggleWalk();
    void updateWalk(float dt);
    // Sphere runtime camera/player coordinates are signed and unwrapped. These
    // helpers canonicalize only for region/streaming lookups.
    TilePos canonicalCameraTile() const;
    ChunkCoord canonicalCameraChunk() const;
    Vec2u cameraRegion() const;
    // Deliberate chart rebase: keeps the visible direction while moving the
    // camera, player, yaw and collision residency into the canonical image.
    // Returns whether the chart turn rotated the camera yaw, so callers can
    // turn the sky sun with it.
    bool rebaseCameraToCanonical();
    void updateSkySun(float dt);
    std::optional<Vec2i> cursor;

    Camera camera;
    bool rotating = false;
    int viewZ = 0;
    int lastMouseX = 0;
    int lastMouseY = 0;

    static constexpr float AutosaveInterval = 300.f;
    float autosaveTimer = 0;
    std::vector<Vec2u> autosaveQueue;
    void updateAutosave(float dt);
    // Writes terrain_edits.dat when it changed; wait=false runs on the pool.
    void saveTerrainEdits(bool wait);
    // Writes light_sources.dat when far block lights changed.
    void saveLightSources(bool wait);
    void loadLightSources(const DataStorage<Block>& blocks);
    void writeMeta();
};
