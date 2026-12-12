#include "create_world_state.hpp"

#include <fmt/xchar.h>

#include <cmath>
#include <cstdlib>
#include <iostream>
#include <random>
#include <string_view>

#include "gameplay_state.hpp"
#include "gettext_wrapper.hpp"
#include "utils/enum_parser.hpp"
#include "utils/region_enum_maps.hpp"
#include "widgets/world_preview.hpp"
#include "world/generation/world_seed.hpp"
#include "world/hydrology/generated_hydrology.hpp"
#include "world/preview/preview_stage.hpp"
#include "world/save/save_catalog.hpp"

namespace {
uint64_t randomSeed() {
    std::random_device rd;
    return (uint64_t(rd()) << 32) ^ uint64_t(rd());
}

// Disables the inner Button so it consumes no click, while leaving the
// TextButton itself drawn and dimming its label.
void setActionAvailable(TextButton *button, bool available) {
    if (!button) return;
    button->getButton()->setEnabled(available);
    button->setTextColor(available ? Color{255, 255, 255, 255}
                                   : Color{132, 132, 132, 255});
}

const char *previewStageLabel(PreviewStageKind kind) {
    switch (kind) {
        case PreviewStageKind::Water:
            return __("Preparing the sea");
        case PreviewStageKind::Relief:
            return __("Shaping relief");
        case PreviewStageKind::Climate:
            return __("Building climate");
        case PreviewStageKind::Waterways:
            return __("Tracing waterways");
        case PreviewStageKind::Biomes:
            return __("Classifying biomes");
        case PreviewStageKind::Hydrology:
            return __("Carving rivers and lakes");
        case PreviewStageKind::Final:
            return __("Finalizing shores");
    }
    return "";
}
}  // namespace

CreateWorldState::CreateWorldState(Game &game, UIContext &context)
    : context(context) {
    ui_manager = std::make_unique<UIManager>(context);

    auto root = std::make_unique<Panel>();
    root->setBackgroundColor({0, 0, 0, 255});
    root->setAnchor({0, 0, 1, 1});
    root->setGrid({24, 16});
    root->setGridHighlight(false);

    // The map is the first child so a drag that starts on it keeps receiving
    // moves even when the pointer crosses a side panel. Its rectangle does not
    // overlap those panels, so drawing order is unaffected.
    auto preview = ui_manager->createWidget(
        std::make_unique<WorldPreview>(context), root.get());
    worldPreview = preview;
    preview->setGridPlacement({6, 0, 13, 16});
    preview->setBackgroundColor({20, 20, 20, 255});

    auto settings_panel =
        ui_manager->createWidget(std::make_unique<Panel>(), root.get());
    settings_panel->setGridPlacement({0, 0, 6, 16});
    settings_panel->setBackgroundColor({64, 64, 64, 224});
    settings_panel->setGrid({9, 16});

    // World shape is the first setting because it owns the size rules.
    auto shape = ui_manager->createWidget(
        std::make_unique<Dropdown<WorldShape>>(
            context, "ui.black.9slice", "ui.black.9slice_thin", "mouse_click"),
        settings_panel);
    shapeDropdown = shape;
    shape->setGridPlacement({1, 0, 7, 1});
    shape->setHeaderFontSize(FontSizeRole::Large);
    shape->setFontStyle(FontRole::Bold);
    shape->addItem(context, _("Torus (wrapped)"), WorldShape::Torus);
    shape->addItem(context, _("Sphere (octahedral)"),
                   WorldShape::SphereOctahedral);
    shape->setSelectedIndex(worldShape == WorldShape::SphereOctahedral ? 1 : 0);
    shape->onChanged.connect(
        [this](const WorldShape &value) { onShapeChanged(value); });

    projectionLabel =
        ui_manager->createWidget(std::make_unique<Text>(), settings_panel);
    projectionLabel->setFontSizeRole(FontSizeRole::Small);
    projectionLabel->setColor({180, 180, 180, 255});
    projectionLabel->setVerticalAlign(VerticalAlign::Middle);
    projectionLabel->setGridPlacement({1, 1, 8, 1});
    updateProjectionLabel();

    // The size sliders describe the next run, not the world currently on the
    // map. Generate reads both values into WorldGenSettings at click time.
    widthLabel =
        ui_manager->createWidget(std::make_unique<Text>(), settings_panel);
    widthLabel->setFontSizeRole(FontSizeRole::Large);
    widthLabel->setFontRole(FontRole::Bold);
    widthLabel->setVerticalAlign(VerticalAlign::Middle);
    widthLabel->setGridPlacement({1, 2, 7, 1});

    auto width_slider = ui_manager->createWidget(
        std::make_unique<Slider>(context, "ui.white.track_horizontal",
                                 "ui.white.thumb_circle"),
        settings_panel);
    widthSlider = width_slider;
    widthSlider->setAxis(ScrollAxis::Horizontal);
    widthSlider->setRange(WorldGenSettings::MinRegions,
                          WorldGenSettings::MaxRegions);
    widthSlider->setStep(WorldGenSettings::RegionStep);
    widthSlider->setGridPlacement({1, 3, 7, 1});
    widthSlider->onValueChanged.connect(
        [this](float) { onDimensionEdited(true); });

    heightLabel =
        ui_manager->createWidget(std::make_unique<Text>(), settings_panel);
    heightLabel->setFontSizeRole(FontSizeRole::Large);
    heightLabel->setFontRole(FontRole::Bold);
    heightLabel->setVerticalAlign(VerticalAlign::Middle);
    heightLabel->setGridPlacement({1, 4, 7, 1});

    auto height_slider = ui_manager->createWidget(
        std::make_unique<Slider>(context, "ui.white.track_horizontal",
                                 "ui.white.thumb_circle"),
        settings_panel);
    heightSlider = height_slider;
    heightSlider->setAxis(ScrollAxis::Horizontal);
    heightSlider->setRange(WorldGenSettings::MinRegions,
                           WorldGenSettings::MaxRegions);
    heightSlider->setStep(WorldGenSettings::RegionStep);
    heightSlider->setGridPlacement({1, 5, 7, 1});
    heightSlider->onValueChanged.connect(
        [this](float) { onDimensionEdited(false); });

    setDimensionValues(WorldGenSettings::DefaultWidth,
                       WorldGenSettings::DefaultHeight);

    auto seed_label =
        ui_manager->createWidget(std::make_unique<Text>(), settings_panel);
    seed_label->setText(_("Seed"));
    seed_label->setFontSizeRole(FontSizeRole::Large);
    seed_label->setFontRole(FontRole::Bold);
    seed_label->setVerticalAlign(VerticalAlign::Middle);
    seed_label->setGridPlacement({1, 6, 7, 1});

    auto seed_box = ui_manager->createWidget(
        std::make_unique<TextBox>(context, "ui.black.9slice_thin"),
        settings_panel);
    seedBox = seed_box;
    seedBox->setGridPlacement({1, 7, 5, 1});
    seedBox->setFontSize(FontSizeRole::Large);
    currentSeed =
        ui_manager->createWidget(std::make_unique<Text>(), settings_panel);
    currentSeed->setGridPlacement({1, 8, 8, 1});
    currentSeed->setVerticalAlign(VerticalAlign::Middle);

    auto seed_btn = ui_manager->createWidget(
        std::make_unique<TextButton>(context, "ui.black.9slice", "mouse_click"),
        settings_panel);
    seed_btn->setTextAlignment(TextAlign::Center, VerticalAlign::Middle);
    seed_btn->setText(_("RANDOM"));
    seed_btn->setFontRole(FontRole::Bold);
    seed_btn->setGridPlacement({6, 7, 3, 1});
    seed_btn->onClick.connect([this]() {
        if (generating || entering.valid()) return;
        seedBox->setText("");
        status->setText("");
    });

    auto return_btn = ui_manager->createWidget(
        std::make_unique<TextButton>(context, "ui.black.9slice", "mouse_click"),
        settings_panel);
    return_btn->setTextAlignment(TextAlign::Center, VerticalAlign::Middle);
    return_btn->setText(_("RETURN"));
    return_btn->setFontRole(FontRole::Bold);
    return_btn->setGridPlacement({1, 14, 3, 1});
    return_btn->onClick.connect([&game, &context, this]() {
        if (entering.valid()) return;
        world_gen.cancelTask();
        generating = false;
        worldPreview->endGeneration();
        game.changeState<CreateOrLoadState>(game, context);
    });

    auto generate_btn = ui_manager->createWidget(
        std::make_unique<TextButton>(context, "ui.black.9slice", "mouse_click"),
        settings_panel);
    generateButton = generate_btn;
    generate_btn->setTextAlignment(TextAlign::Center, VerticalAlign::Middle);
    generate_btn->setText(_("GENERATE"));
    generate_btn->setFontRole(FontRole::Bold);
    generate_btn->setGridPlacement({5, 14, 3, 1});
    generate_btn->onClick.connect([&context, this]() {
        if (generating || entering.valid()) return;
        const auto enteredSeed = world_seed::fromText(seedBox->getText());
        const uint64_t seed = enteredSeed ? *enteredSeed : randomSeed();
        currentSeed->setText(world_seed::format(seed));
        status->setText("");
        generateButton->setText(_("Loading..."));
        generating = true;
        // A new generation replaces the whole selection even while the old
        // finished map stays visible until the new one arrives.
        worldPreview->resetSelection();
        worldPreview->setInteractive(false);
        refreshActions();
        auto settings = WorldGenSettings::fromSeed(seed);
        // Re-resolve the pair from the axis the player last touched, then
        // write it back so the generated world matches the visible labels.
        const auto [width, height] = WorldGenSettings::resolveRegions(
            int(std::lround(widthSlider->getValue())),
            int(std::lround(heightSlider->getValue())), dimensionsWidthActive);
        settings.width = width;
        settings.height = height;
        settings.shape = worldShape;
        // A sphere atlas is square; this also records its projection version.
        settings.applyShape();
        setDimensionValues(settings.width, settings.height);
        runTrace = std::make_shared<anym::measure::Trace>(
            fmt::format("create world {}x{} seed {}", settings.width,
                        settings.height, seed));
        runTrace->mark("generate pressed");
        worldPreview->setRunTrace(runTrace);
        firstReliefMarked = false;
        anym::measure::count("generation runs");
        anym::measure::count("generation UI requested regions",
                             size_t(settings.width) * size_t(settings.height));
        const uint64_t retained =
            world ? world->memoryUsage().total() +
                        (world->hydrology
                             ? world->hydrology->memoryUsage().total()
                             : 0)
                  : 0;
        if (retained) {
            anym::measure::count("regenerations with previous world");
            anym::measure::snapshot("generate pressed (old world retained)",
                                    retained);
        } else {
            anym::measure::snapshot("generate pressed");
        }
        const char *clipSetting = std::getenv("ANYM_RIVER_PREVIEW");
        const bool riverClips =
            !clipSetting || std::string_view(clipSetting) != "0";
        const uint64_t generation = world_gen.start(
            settings, context.assets,
            std::max(1,
                     int(std::lround(worldPreview->getComputedRect().width))),
            std::max(1,
                     int(std::lround(worldPreview->getComputedRect().height))),
            riverClips);
        worldPreview->beginGeneration(generation);
        // The first frame is immediate: generation only publishes further
        // milestones behind this one.
        worldPreview->setStage(
            std::make_shared<PreviewStage>(preview_stage::waterFrame(
                settings.width, settings.height, generation, settings.shape)));
        status->setText(_("Preparing the sea"));
    });

    auto choose_btn = ui_manager->createWidget(
        std::make_unique<TextButton>(context, "ui.black.9slice", "mouse_click"),
        settings_panel);
    chooseButton = choose_btn;
    choose_btn->setTextAlignment(TextAlign::Center, VerticalAlign::Middle);
    choose_btn->setText(_("CHOOSE"));
    choose_btn->setFontRole(FontRole::Bold);
    choose_btn->setGridPlacement({5, 12, 3, 1});

    auto back_btn = ui_manager->createWidget(
        std::make_unique<TextButton>(context, "ui.black.9slice", "mouse_click"),
        settings_panel);
    backButton = back_btn;
    back_btn->setTextAlignment(TextAlign::Center, VerticalAlign::Middle);
    back_btn->setText(_("BACK"));
    back_btn->setFontRole(FontRole::Bold);
    back_btn->setGridPlacement({1, 12, 3, 1});
    back_btn->onClick.connect([this]() {
        if (generating || entering.valid()) return;
        if (worldPreview->back()) status->setText("");
    });

    status = ui_manager->createWidget(std::make_unique<Text>(), settings_panel);
    status->setGridPlacement({1, 11, 7, 1});

    auto cell_info_container = ui_manager->createWidget(
        std::make_unique<ScrollContainer>(), root.get());
    cell_info_container->setGridPlacement({19, 0, 5, 16});
    cell_info_container->setBackgroundColor({64, 64, 64, 224});

    auto cell_info_text =
        ui_manager->createWidget(std::make_unique<Text>(), cell_info_container);
    cell_info_text->setAnchor({0, 0, 1, 1});

    preview->onRegionHoverCleared.connect(
        [cell_info_text]() { cell_info_text->setText(""); });
    preview->onRegionHovered.connect([cell_info_text](const Region &r) {
        std::stringstream ss;
        ss << _("Height") << " " << fmt::format("{}", r.land_height_sea_m)
           << "\n";
        ss << _("Temperature C") << " "
           << fmt::format("{:.2f}", r.temperature_c) << "\n";
        ss << _("Humidity") << " " << fmt::format("{:.2f}", r.humidity) << "\n";

        ss << _("Biome") << " "
           << EnumParser<BiomeType>::toStringLocal(
                  RegionEnumMaps::biomeReverseLocalized(), r.biome)
           << "\n";
        ss << _("Land") << " "
           << EnumParser<LandType>::toStringLocal(
                  RegionEnumMaps::landReverseLocalized(), r.land)
           << "\n";
        ss << _("Vegetation") << " "
           << EnumParser<VegetationType>::toStringLocal(
                  RegionEnumMaps::vegetationReverseLocalized(), r.vegetation)
           << "\n\n";

        if (r.river.flow != RiverFlowDirection::NO) {
            ss << _("River") << "\n"
               << _("Direction") << " "
               << EnumParser<RiverFlowDirection>::toStringLocal(
                      RegionEnumMaps::flowDirectionReverseLocalized(),
                      r.river.flow)
               << "\n"
               << _("Flow Strength") << " "
               << fmt::format("{:.2f}", r.river.strength) << "\n\n";
        }

        ss << _("Features") << "\n";

        bool anyFeature = false;
        for (int i = 0; i < 32; ++i) {
            FeatureMask f = static_cast<FeatureMask>(1 << i);
            if ((r.features & f) != FeatureMask::None) {
                ss << " - "
                   << EnumParser<FeatureMask>::toStringLocal(
                          RegionEnumMaps::featuresReverseLocalized(), f)
                   << "\n";
                anyFeature = true;
            }
        }

        if (!anyFeature) ss << " - " << _("None") << "\n";

        // for (int i = 0; i < std::min((size_t)10, r.layers.size()); i++) {
        //     const auto &l = r.layers[i];
        //     switch (l.type) {
        //         case RegionLayerType::Rock: {
        //             const auto &rock = std::get<RockLayer>(l.layer).rock;
        //             ss << fmt::format("{} {} {} {}", _(rock->id),
        //                               l.depth_from_surface_m, l.thickness_m,
        //                               l.aquifer_saturation)
        //                << "\n";
        //         }
        //     }
        // }

        cell_info_text->setText(ss.str());
    });

    world_gen.onStage.connect([preview, this](
                                  std::shared_ptr<const PreviewStage> stage) {
        if (!stage) return;
        status->setText(_(previewStageLabel(stage->kind)));
        anym::measure::count("preview stages delivered");
        if (runTrace) {
            if (stage->kind == PreviewStageKind::Relief && !firstReliefMarked) {
                firstReliefMarked = true;
                runTrace->mark("first visible relief");
            } else if (stage->kind == PreviewStageKind::Final) {
                runTrace->mark("final preview stage delivered");
            }
        }
        // The hydrology milestone only labels the long pass; keep the last
        // coherent map on screen.
        if (stage->kind == PreviewStageKind::Hydrology) {
            preview->showHydrology();
            return;
        }
        preview->setStage(std::move(stage));
    });

    world_gen.onRiverClips.connect(
        [preview](auto clips) { preview->setRiverClips(std::move(clips)); });

    world_gen.onFinished.connect([preview, this]() {
        generating = false;
        generateButton->setText(_("GENERATE"));
        status->setText("");
        auto next = world_gen.takeResult();
        if (runTrace) runTrace->mark("generator result delivered");
        // Stop the preview's regional worker before the old World is released.
        preview->setWorld(next.get());
        world = std::move(next);
        if (world) {
            if (runTrace) runTrace->mark("world published to preview");
            anym::measure::snapshot(
                "world delivered",
                world->memoryUsage().total() +
                    (world->hydrology ? world->hydrology->memoryUsage().total()
                                      : 0));
        } else {
            preview->endGeneration();
            currentSeed->setText("");
            status->setText(_("This world could not be loaded"));
            if (runTrace) runTrace->mark("generation failed: empty world");
        }
        refreshActions();
    });

    world_gen.onFailed.connect([preview, this]() {
        generating = false;
        generateButton->setText(_("GENERATE"));
        status->setText(_("This world could not be loaded"));
        std::cerr << "World generation failed: " << world_gen.failureMessage()
                  << '\n';
        if (runTrace) {
            runTrace->mark("generation failed");
            runTrace->publish();
        }
        preview->endGeneration();
        preview->setWorld(world.get());
        currentSeed->setText(world ? world_seed::format(world->genSettings.seed)
                                   : "");
        if (world) preview->setInteractive(true);
        refreshActions();
    });

    world_gen.onCancelled.connect([preview, this]() {
        generating = false;
        generateButton->setText(_("GENERATE"));
        status->setText("");
        if (runTrace) {
            runTrace->mark("generation cancelled");
            runTrace->publish();
        }
        preview->endGeneration();
        preview->setWorld(world.get());
        currentSeed->setText(world ? world_seed::format(world->genSettings.seed)
                                   : "");
        if (world) preview->setInteractive(true);
        refreshActions();
    });

    preview->onSelectionChanged.connect([this]() { refreshActions(); });

    choose_btn->onClick.connect([this, preview]() {
        if (generating || entering.valid()) return;
        if (!preview->canChoose()) return;
        const auto tile = preview->getSelectedTile();
        if (!tile || !world) return;
        status->setText("");
        if (runTrace) runTrace->mark("choose pressed");
        chooseStart = std::chrono::steady_clock::now();
        anym::measure::snapshot(
            "choose pressed",
            world->memoryUsage().total() +
                (world->hydrology ? world->hydrology->memoryUsage().total()
                                  : 0));
        try {
            // The slot, the prepared entry and the initial camera all read
            // this one metadata value, so the pin is the exact start.
            WorldMeta meta;
            meta.setStartTile(*tile);
            meta.worldDays = save_catalog::NewWorldStartDay;
            entering = std::async(
                std::launch::async,
                [source = world, assets = this->context.assets, meta,
                 landmarks = preview->preparedLandmarks()]() {
                    auto entry = prepareWorldEntry(*source, *assets, meta,
                                                   landmarks.get());
                    auto slot = save_catalog::create(*source, meta.startRegion,
                                                     meta.startTile);
                    return PreparedWorld{std::move(slot), std::move(entry)};
                });
            chooseButton->setText(_("Loading..."));
            preview->setInteractive(false);
            refreshActions();
        } catch (const std::exception &e) {
            status->setText(_("This world could not be loaded"));
            std::cerr << "Creating world failed: " << e.what() << '\n';
            preview->setInteractive(true);
            refreshActions();
        }
    });

    refreshActions();
    ui_manager->setRoot(std::move(root));
}

void CreateWorldState::updateDimensionLabels() {
    if (widthLabel && widthSlider) {
        widthLabel->setText(_F("Width: {0} regions",
                               int(std::lround(widthSlider->getValue()))));
    }
    if (heightLabel && heightSlider) {
        const int height = int(std::lround(heightSlider->getValue()));
        // A sphere atlas is square: both sliders stay on one side length.
        heightLabel->setText(worldShape == WorldShape::SphereOctahedral
                                 ? _F("Height: {0} regions (square)", height)
                                 : _F("Height: {0} regions", height));
    }
}

void CreateWorldState::updateProjectionLabel() {
    if (!projectionLabel) return;
    if (worldShape == WorldShape::SphereOctahedral) {
        projectionLabel->setText(
            _F("Projection: normalized octahedral v{0} (square atlas)",
               defaultProjectionVersion(worldShape)));
    } else {
        projectionLabel->setText(_("Projection: wrapped rectangular atlas"));
    }
}

void CreateWorldState::onShapeChanged(WorldShape shape) {
    if (worldShape == shape) return;
    worldShape = shape;
    // Keep the visible dimensions on the next run's lattice immediately: a
    // sphere forces one square side, and both sliders continue to drive it.
    if (widthSlider && heightSlider) {
        const int width = int(std::lround(widthSlider->getValue()));
        const int height = shape == WorldShape::SphereOctahedral
                               ? width
                               : int(std::lround(heightSlider->getValue()));
        setDimensionValues(width, height);
    }
    updateDimensionLabels();
    updateProjectionLabel();
    refreshActions();
}

void CreateWorldState::setDimensionValues(int width, int height) {
    if (!widthSlider || !heightSlider) return;
    const bool wasSyncing = syncingDimensions;
    syncingDimensions = true;
    widthSlider->setValue(float(width));
    heightSlider->setValue(float(height));
    updateDimensionLabels();
    syncingDimensions = wasSyncing;
}

void CreateWorldState::onDimensionEdited(bool widthActive) {
    if (syncingDimensions || !widthSlider || !heightSlider) return;
    dimensionsWidthActive = widthActive;

    // Both sliders stay on the same global 128-2048 track so their thumbs
    // never rescale while the other axis moves. The pair rule only changes the
    // companion's value, which lands exactly on that track.
    auto [width, height] = WorldGenSettings::resolveRegions(
        int(std::lround(widthSlider->getValue())),
        int(std::lround(heightSlider->getValue())), widthActive);
    // A sphere atlas has one square size, so the height follows the width.
    // The shape selector keeps both visible sliders on that same side.
    if (worldShape == WorldShape::SphereOctahedral) height = width;
    setDimensionValues(width, height);
}

void CreateWorldState::handleInput(Game &game, const InputEvent &e,
                                   UIContext &context, float dt) {
    ui_manager->handleInput(e, context);
}

void CreateWorldState::update(Game &game, float dt) {
    if (generating || worldPreview->awaitingAtlas()) {
        if (runTrace) runTrace->noteFrame(dt);
        if (generating) world_gen.update();
    }
    using namespace std::chrono_literals;
    if (!entering.valid() || entering.wait_for(0s) != std::future_status::ready)
        return;
    try {
        auto ready = entering.get();
        if (runTrace) {
            const double elapsed =
                std::chrono::duration<double, std::milli>(
                    std::chrono::steady_clock::now() - chooseStart)
                    .count();
            runTrace->note("world entry prepared", elapsed);
            runTrace->mark("enter gameplay");
            runTrace->publish();
        }
        anym::measure::snapshot(
            "entry ready",
            uint64_t(ready.entry.landmarks.capacity()) * sizeof(TreeLandmark));
        const auto slot = ready.slot;
        game.changeState<GameplayState>(game, context, world,
                                        std::move(ready.slot),
                                        std::move(ready.entry));
        worldPreview->setWorld(nullptr);
        world->previewWater.clear();
        if (world->hydrology) {
            try {
                context.threadPool.detach_task(
                    [slot, hydro = world->hydrology] {
                        save_catalog::writeRiverProfiles(slot, *hydro);
                    });
            } catch (const std::exception &e) {
                std::cerr << "Could not queue river profile cache: " << e.what()
                          << '\n';
            }
        }
    } catch (const std::exception &e) {
        chooseButton->setText(_("CHOOSE"));
        status->setText(_("This world could not be loaded"));
        worldPreview->setInteractive(true);
        refreshActions();
        std::cerr << "Creating world failed: " << e.what() << '\n';
    }
}

void CreateWorldState::refreshActions() {
    const bool busy = generating || entering.valid();
    const bool canChoose = !busy && worldPreview && worldPreview->canChoose();
    const bool canGoBack =
        !busy && worldPreview && worldPreview->view() != PreviewView::World;
    setActionAvailable(chooseButton, canChoose);
    setActionAvailable(backButton, canGoBack);
    setActionAvailable(generateButton, !busy);
}

void CreateWorldState::render(RenderTarget &target, UIContext &context) {
    ui_manager->render(target, context);
}
