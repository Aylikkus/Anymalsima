#include "world_preview.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>

#include "world/preview/preview_build.hpp"

using preview_build::AtlasInput;
using preview_build::buildAtlasFrame;
using preview_build::buildRegionalBackdrop;
using preview_build::buildRegionalTile;
using preview_build::buildSiteImage;
using preview_build::RegionalInput;

void WorldPreview::setRunTrace(std::shared_ptr<anym::measure::Trace> trace) {
    runTrace = std::move(trace);
    firstRegionalFrameMarked = false;
    firstSiteFrameMarked = false;
    firstSiteDetailMarked = false;
}

void WorldPreview::setWorld(const World* w) {
    resetRegional();
    resetSite();
    previewSurfaceInputs.reset();
    ++rasterSourceId;
    // Join the old atlas before its world pointer can be replaced.
    atlas.invalidate(rasterSourceId);
    drawnPlanet.reset();
    planetPress.reset();
    planetDragging = false;
    atlasSourceId = ~uint64_t(0);
    atlasUploadedSerial = 0;
    world = w;
    planetEpoch.reset();
    stage.reset();
    symbolData.reset();
    landmarkSites.reset();
    clearHover();
    if (!world) {
        navigation.reset(0, 0, WorldWrap{});
        onSelectionChanged.emit();
        return;
    }

    navigation.reset(world->width, world->height, mapWrap(), world->isSphere());
    onSelectionChanged.emit();
}

void WorldPreview::setStage(std::shared_ptr<const PreviewStage> next) {
    if (next && (!next->hasCells() && !next->isWaterFrame())) return;
    if (next)
        anym::measure::noteScalar("stage UI bytes", double(next->byteSize()));
    resetRegional();
    resetSite();
    previewSurfaceInputs.reset();
    ++rasterSourceId;
    // Join the old atlas before its stage/world inputs are released.
    atlas.invalidate(rasterSourceId);
    drawnPlanet.reset();
    planetPress.reset();
    planetDragging = false;
    atlasSourceId = ~uint64_t(0);
    atlasUploadedSerial = 0;
    world = nullptr;
    stage = std::move(next);
    symbolData.reset();
    landmarkSites.reset();
    clearHover();
    if (!stage) {
        navigation.reset(0, 0, WorldWrap{});
        onSelectionChanged.emit();
        return;
    }

    navigation.reset(stage->width, stage->height, mapWrap(), stage->isSphere());
    onSelectionChanged.emit();
}

void WorldPreview::beginGeneration(uint64_t generation) {
    endGeneration();
    previewGeneration = generation;
    setInteractive(false);
}

void WorldPreview::showHydrology() {
    if (previewGeneration) hydrology = true;
}

void WorldPreview::setRiverClips(
    std::shared_ptr<const preview_river_clip::Inputs> clips) {
    if (!clips || clips->generation != previewGeneration || clips->stopped())
        return;
    showHydrology();
    riverBaker.start(std::move(clips));
}

void WorldPreview::endGeneration() {
    previewGeneration = 0;
    hydrology = false;
    retireRiverClips();
}

void WorldPreview::retireRiverClips() {
    anym::measure::ScopedPhase phase("River clips/stop and join");
    riverBaker.stop();
    riverReady.reset();
    riverPlaying.reset();
    riverPlayback = {};
    riverPresentedAt.reset();
    overviewAt.reset();
    if (bgfx::isValid(riverTexture)) bgfx::destroy(riverTexture);
    riverTexture = BGFX_INVALID_HANDLE;
    riverTextureSize = {};
}

bool WorldPreview::drawRiverClip(RenderTarget& target) {
    if (!hydrology || computedRect.width <= 0.f || computedRect.height <= 0.f)
        return false;
    using namespace preview_river_clip;
    using namespace std::chrono_literals;
    const auto now = Clock::now();
    if (!riverReady && (riverReady = riverBaker.take())) {
        anym::measure::noteScalar(
            "river clip CPU frame bytes",
            double(riverReady->byteSize() +
                   (riverPlaying ? riverPlaying->byteSize() : 0)));
    }
    if (riverPlaying && !riverBaker.active()) {
        retireRiverClips();
        return false;
    }
    const bool next = riverPlayback.next(now, riverReady.has_value());
    if (next) {
        if (runTrace && riverPresentedAt) {
            runTrace->note(
                "river clip hold (ms)",
                std::max(0., std::chrono::duration<double, std::milli>(
                                 now - *riverPresentedAt - FrameDuration)
                                 .count()));
        } else if (runTrace && overviewAt) {
            runTrace->note(
                "river clip overview grace (ms)",
                std::chrono::duration<double, std::milli>(now - *overviewAt)
                    .count());
        }
        riverPlaying = std::move(riverReady);
        riverReady.reset();
    }
    if (!riverPlaying) return false;

    auto& clip = *riverPlaying;
    const Vec2u size{uint32_t(clip.width), uint32_t(clip.height)};
    if (riverTextureSize != size && bgfx::isValid(riverTexture)) {
        bgfx::destroy(riverTexture);
        riverTexture = BGFX_INVALID_HANDLE;
    }
    if (!bgfx::isValid(riverTexture)) {
        riverTexture =
            bgfx::createTexture2D(uint16_t(size.x), uint16_t(size.y), false, 1,
                                  bgfx::TextureFormat::RGBA8,
                                  BGFX_SAMPLER_U_CLAMP | BGFX_SAMPLER_V_CLAMP);
        if (!bgfx::isValid(riverTexture)) {
            retireRiverClips();
            return false;
        }
        riverTextureSize = size;
        anym::measure::noteScalar("river clip GPU texture bytes",
                                  double(size.x * size.y * 4));
    }
    const int frame = riverPlayback.frame(now);
    if (frame != riverPlayback.shown()) {
        anym::measure::ScopedPhase phase("River clips/reveal and upload");
        const bool changed = clip.advance(frame);
        if (next || changed) {
            bgfx::updateTexture2D(
                riverTexture, 0, 0, 0, 0, uint16_t(size.x), uint16_t(size.y),
                bgfx::copy(clip.rgba.data(), uint32_t(clip.rgba.size())));
            anym::measure::noteScalar("river clip upload copy bytes",
                                      double(clip.rgba.size()));
        }
        const auto shown = Clock::now();
        if (runTrace && riverPresentedAt && !next)
            runTrace->note("river clip frame interval (ms)",
                           std::chrono::duration<double, std::milli>(
                               shown - *riverPresentedAt)
                               .count());
        if (runTrace)
            runTrace->mark("river clip frame " + std::to_string(frame + 1));
        riverPresentedAt = shown;
        riverPlayback.presented(shown, frame);
        if (next) riverBaker.request();
    }

    const Rect panel = computedRect;
    const float scale = std::min(panel.width / riverTextureSize.x,
                                 panel.height / riverTextureSize.y);
    const float width = scale * riverTextureSize.x;
    const float height = scale * riverTextureSize.y;
    const Rect fitted{panel.x + (panel.width - width) * .5f,
                      panel.y + (panel.height - height) * .5f, width, height};
    target.pushClip(panel);
    target.drawTexture(fitted, {0, 0, float(size.x), float(size.y)},
                       riverTexture, size);
    target.popClip();
    return true;
}

int WorldPreview::mapWidth() const {
    if (stage) return stage->width;
    return world ? world->width : 0;
}

int WorldPreview::mapHeight() const {
    if (stage) return stage->height;
    return world ? world->height : 0;
}

WorldWrap WorldPreview::mapWrap() const {
    if (stage) return previewMapWrap(stage->isSphere(), stage->wrap());
    if (!world) return WorldWrap{};
    return previewMapWrap(world->isSphere(), world->wrap());
}

void WorldPreview::resetSelection() {
    orbit = bx::Quaternion{bx::InitIdentity};
    planetZoom = 1.f;
    drawnPlanet.reset();
    planetPress.reset();
    planetDragging = false;
    navigation.clearSelection();
    clearHover();
    onSelectionChanged.emit();
}

void WorldPreview::setInteractive(bool value) {
    navigation.setInteractive(value);
    if (!value) {
        planetPress.reset();
        planetDragging = false;
        clearHover();
    }
    onSelectionChanged.emit();
}

std::shared_ptr<const std::vector<TreeLandmark>>
WorldPreview::preparedLandmarks() const {
    return world ? landmarkSites : nullptr;
}

bool WorldPreview::canChoose() const {
    return world && navigation.hasPin() && navigation.interactive();
}

PreviewView WorldPreview::view() const { return navigation.view(); }

bool WorldPreview::back() {
    if (!navigation.back()) return false;
    clearHover();
    onSelectionChanged.emit();
    return true;
}

void WorldPreview::draw(RenderTarget& target, const UIContext& context) {
    if (!visible || !enabled) return;
    if (!world && !stage) return;
    anym::measure::ScopedPhase drawPhase("Preview/presentation");

    navigation.setViewport(computedRect, context.scale());
    target.drawRect(computedRect, background);

    if (navigation.view() == PreviewView::World) {
        const bool waterOnly = stage && stage->isWaterFrame();
        ensureRaster(context);
        if (!waterOnly && drawRiverClip(target)) return;
        // Publishing the world starts the globe build. Keep the last atlas
        // from this generation until we can submit the globe itself.
        if (usesPlanet() && drawPlanet(target)) {
            drawHoverPoint(target, context.scale());
            return;
        }
        const bool currentAtlas =
            bgfx::isValid(rasterTexture) &&
            (!previewGeneration ||
             rasterTextureGeneration == previewGeneration);
        if (!waterOnly && currentAtlas) {
            if (hydrology && rasterTextureGeneration == previewGeneration) {
                const auto now = preview_river_clip::Clock::now();
                if (!overviewAt) overviewAt = now;
                riverPlayback.overviewDrawn(now);
            }
            target.pushClip(navigation.mapRect());
            target.drawTexture(
                navigation.mapRect(),
                {0, 0, float(rasterTextureSize.x), float(rasterTextureSize.y)},
                rasterTexture, rasterTextureSize);
            drawHoverPoint(target, context.scale());
            target.popClip();
        } else {
            // The water stage disappears as soon as relief is published.
            // Keep drawing its color while the first atlas is rasterized.
            target.drawRect(navigation.mapRect(), {24, 57, 92, 255});
        }
        return;
    }

    if (navigation.view() == PreviewView::Regional) {
        drawRegional(target, context);
        return;
    }

    if (navigation.view() == PreviewView::Site) {
        drawSite(target, context);
        return;
    }
}

bool WorldPreview::handleInput(const InputEvent& e, const UIContext& context) {
    if (e.type == InputEvent::MouseMove || e.type == InputEvent::MouseClick ||
        e.type == InputEvent::MouseWheel)
        regionalPointer = Vec2i{e.x, e.y};
    if (!enabled || !visible || !world || !navigation.interactive())
        return false;

    navigation.setViewport(computedRect, context.scale());

    PreviewAction action = PreviewAction::None;
    bool consumed = false;
    if (usesPlanet() && navigation.view() == PreviewView::World) {
        consumed = handlePlanetInput(e, action);
    } else {
        switch (e.type) {
            case InputEvent::MouseClick:
                if (e.pressed) {
                    consumed = navigation.pointerDown(float(e.x), float(e.y),
                                                      e.button, &action);
                } else {
                    consumed = navigation.pointerUp(float(e.x), float(e.y),
                                                    e.button, &action);
                }
                break;
            case InputEvent::MouseMove:
                consumed =
                    navigation.pointerMove(float(e.x), float(e.y), &action);
                updateHover(e.x, e.y);
                break;
            case InputEvent::MouseWheel:
                consumed = navigation.wheel(float(e.x), float(e.y),
                                            double(e.delta), &action);
                break;
            default:
                break;
        }
    }

    if (action == PreviewAction::Panned)
        panInputNanos = anym::measure::nowNanos();
    if (action != PreviewAction::None) {
        if (action == PreviewAction::ReturnedToWorld ||
            action == PreviewAction::ReturnedToRegional) {
            clearHover();
        }
        if (runTrace) {
            if (action == PreviewAction::EnteredRegional) {
                firstRegionalFrameMarked = false;
                runTrace->mark("regional drill-down accepted");
            } else if (action == PreviewAction::EnteredSite) {
                firstSiteFrameMarked = false;
                firstSiteDetailMarked = false;
                runTrace->mark("site drill-down accepted");
            } else if (action == PreviewAction::Panned) {
                runTrace->mark("regional pan input");
            } else if (action == PreviewAction::Zoomed) {
                runTrace->mark("regional zoom");
            }
        }
        updateHover(e.x, e.y);
        onSelectionChanged.emit();
        if (action == PreviewAction::PlacedPin) {
            if (runTrace) runTrace->mark("start tile selected");
            if (const auto region = navigation.pinRegion()) {
                if (region->x >= 0 && region->x < world->width &&
                    region->y >= 0 && region->y < world->height) {
                    onRegionSelected.emit(
                        world->regions[size_t(region->y) * world->width +
                                       size_t(region->x)]);
                }
            }
        }
    }

    return consumed;
}

void WorldPreview::clearHover() {
    if (!hoveredRegion) return;
    hoveredRegion = nullptr;
    onRegionHoverCleared.emit();
}

void WorldPreview::updateHover(int mx, int my) {
    if (!world) {
        clearHover();
        return;
    }

    // Keeps the site-tile highlight in step with the same pointer position.
    navigation.updateHover(float(mx), float(my));

    std::optional<Vec2i> region;
    if (usesPlanet() && navigation.view() == PreviewView::World) {
        if (const auto hit = pickPlanet(mx, my))
            region = Vec2i{int(hit->x), int(hit->z)};
    } else {
        region = navigation.regionAt(float(mx), float(my));
    }
    if (!region || region->x < 0 || region->x >= world->width ||
        region->y < 0 || region->y >= world->height) {
        clearHover();
        return;
    }

    hoverPoint = {float(mx), float(my)};
    const Region& current =
        world->regions[size_t(region->y) * world->width + size_t(region->x)];
    if (&current != hoveredRegion) {
        hoveredRegion = &current;
        onRegionHovered.emit(current);
    }
}

void WorldPreview::drawHoverPoint(RenderTarget& target, float scale) {
    if (!debugHighlight || !hoveredRegion) return;
    const float radius = std::max(1.f, scale * 1.6f);
    target.drawRect({hoverPoint.x - radius - 1, hoverPoint.y - radius - 1,
                     radius * 2 + 2, radius * 2 + 2},
                    {26, 36, 42, 190});
    target.drawRect(
        {hoverPoint.x - radius, hoverPoint.y - radius, radius * 2, radius * 2},
        {238, 236, 221, 225});
}

void WorldPreview::drawSiteTile(RenderTarget& target, int tileX, int tileZ,
                                const Color& color, float minimumSize) {
    if ((!world && !stage) || navigation.view() != PreviewView::Site) return;
    const PreviewTransform region = navigation.regionTransform();
    if (!region.valid()) return;

    const WorldWrap wrap = mapWrap();
    const double centerX = navigation.siteCenterTileX();
    const double centerZ = navigation.siteCenterTileZ();
    const double imageX =
        wrap.enabled() ? centerX + wrap.deltaX(tileX, centerX) : tileX;
    const double imageZ =
        wrap.wrapsZ() ? centerZ + wrap.deltaZ(tileZ, centerZ) : tileZ;

    const double perTile =
        region.pixelsPerUnit() / double(WorldWrap::RegionSize);
    const Vec2 centre =
        region.toScreen((imageX + 0.5) / double(WorldWrap::RegionSize),
                        (imageZ + 0.5) / double(WorldWrap::RegionSize));
    const float size = std::max(minimumSize, float(perTile));
    target.drawRect(
        {centre.x - size * 0.5f, centre.y - size * 0.5f, size, size}, color);
}

void WorldPreview::resetRegional() {
    regional.clear();
    regionalBackdrop.clear();
    regionalRefineTile.reset();
    regionalBackdropSource = ~uint64_t(0);
    panInputNanos = 0;
    regionalBuilderSource = ~uint64_t(0);
    regionalBuilderSymbols = ~uint64_t(0);
    releaseRegionalTextures();
}

void WorldPreview::releaseRegionalTextures() {
    for (auto* textures : {&regionalTextures, &backdropTextures}) {
        for (const auto& [id, texture] : *textures)
            if (bgfx::isValid(texture.handle)) bgfx::destroy(texture.handle);
        textures->clear();
    }
}

void WorldPreview::ensureRegional(const UIContext& context) {
    if (!world && !stage) return;
    const int regionsX = mapWidth();
    const int regionsZ = mapHeight();
    if (regionsX <= 0 || regionsZ <= 0) return;

    const Rect map = navigation.mapRect();
    if (!(map.width >= 1.0f) || !(map.height >= 1.0f)) return;

    // The final atlas also publishes the symbol geometry used by both closer
    // views. Keep its worker running even if the player drills down before the
    // first world frame arrives.
    if (world && !stage) ensureRaster(context);

    const preview_symbols::Data* symbols =
        world ? worldSymbols(context) : nullptr;
    const uint64_t symbolKey =
        symbols ? uint64_t(reinterpret_cast<uintptr_t>(symbols)) : 0;
    if (regionalBuilderSource != rasterSourceId ||
        regionalBuilderSymbols != symbolKey) {
        regional.clear();
        constexpr unsigned workers = 2;
        auto inputs = std::make_shared<std::array<RegionalInput, workers>>();
        if (world && context.assets && !previewSurfaceInputs)
            previewSurfaceInputs = std::make_shared<SurfaceInputCache>(256);
        for (auto& input : *inputs) {
            input.world = world;
            input.stage = stage;
            input.symbols = symbols ? symbolData : nullptr;
            input.assets = world ? context.assets : nullptr;
            input.landmarks = landmarkSites;
            input.surfaceInputs = previewSurfaceInputs;
            input.featureSeed =
                stage ? stage->featureSeed : world->genSettings.feature_seed;
        }

        preview_regional::Config config;
        config.workers = workers;
        config.regionsPerTile = 2;
        config.clockwiseVisible = true;
        config.logicalPixelsPerRegion =
            int(PreviewNavigation::RegionalPixelsPerRegion);
        config.samplesPerRegion = 8;
        // Three coarse-to-fine passes make a newly detailed rectangle unblur
        // instead of snapping from the backdrop to a razor-sharp tile.
        config.detailLevels = 3;
        config.maxCacheBytes = 24u << 20;
        regional.configure(config);
        regional.setSource(
            {regionsX, regionsZ, mapWrap(), rasterSourceId,
             world ? world->isSphere() : (stage && stage->isSphere())});
        regional.setBuilder(
            [inputs](const preview_regional::BuildRequest& build,
                     preview_raster::Image& image) {
                return buildRegionalTile((*inputs)[build.worker], build, image);
            });
        regionalBuilderSource = rasterSourceId;
        regionalBuilderSymbols = symbolKey;
    }

    preview_regional::View view{navigation.regionalCenterX(),
                                navigation.regionalCenterZ(),
                                int(std::lround(map.width)),
                                int(std::lround(map.height)), context.scale()};
    view.zoom = navigation.regionalZoom();
    if (regionalPointer) {
        const auto focus = navigation.regionTransform().unitAt(
            float(regionalPointer->x), float(regionalPointer->y));
        if (focus) {
            view.focusRegionX = focus->x + .5;
            view.focusRegionZ = focus->y + .5;
        }
    }
    regional.requestView(view);
}

void WorldPreview::ensureRegionalBase(const UIContext& context) {
    // Canonical tiles form an overscanned backdrop. Their texel grid and
    // coverage stay fixed in world space as the viewport moves.
    constexpr int pixelsPerRegion = 8;
    if (world ? world->isSphere() : (stage && stage->isSphere())) {
        // A sphere unfolds into reflected blocks, and the coarse region raster
        // would show its lattice fold. The symmetrized full-atlas underlay and
        // the detailed streamed tiles cover this view instead.
        return;
    }
    if (regionalBackdropSource != rasterSourceId) {
        auto input = std::make_shared<RegionalInput>();
        input->world = world;
        input->stage = stage;
        preview_regional::Config config;
        config.logicalPixelsPerRegion = pixelsPerRegion;
        config.maxCacheBytes = 4u << 20;
        regionalBackdrop.configure(config);
        regionalBackdrop.setSource(
            {mapWidth(), mapHeight(), mapWrap(), rasterSourceId,
             world ? world->isSphere() : (stage && stage->isSphere())});
        regionalBackdrop.setBuilder(
            [input](const preview_regional::BuildRequest& build,
                    preview_raster::Image& image) {
                return buildRegionalBackdrop(*input, build, image);
            });
        regionalBackdropSource = rasterSourceId;
    }

    // The streamer plans in physical pixels. Match the detailed viewport's
    // geographic coverage while keeping the backdrop at eight texels/region.
    // Zoom narrows that coverage but does not raise the backdrop resolution.
    const Rect map = navigation.mapRect();
    const double ratio =
        pixelsPerRegion / (PreviewNavigation::RegionalPixelsPerRegion *
                           navigation.regionalZoom() * double(context.scale()));
    regionalBackdrop.requestView({navigation.regionalCenterX(),
                                  navigation.regionalCenterZ(),
                                  int(std::ceil(map.width * ratio)),
                                  int(std::ceil(map.height * ratio)), 1.f});
}

void WorldPreview::buildRegionalTextures() {
    // Backdrop tiles are small and get first use of the frame upload budget.
    // Allow one detail tile at any supported scale even if it exceeds the cap.
    constexpr size_t maxBytes = 512u << 10;
    constexpr unsigned maxUploads = 8;
    constexpr int64_t levelHoldNanos = 70'000'000;
    const int64_t nowNanos =
        std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now().time_since_epoch())
            .count();
    size_t bytes = 0;
    unsigned uploads = 0;

    // Refine one tile through all its passes before moving to the next. The
    // other visible tiles keep their coarse pass until their turn; the worker
    // may have already finished several tiles, so selection happens here too.
    if (regional.detailLevels() > 1) {
        const int finalLevel = regional.detailLevels() - 1;
        const auto& visible = regional.plan().visible;
        const auto findSlot =
            [&](const preview_regional::TileId& id) -> RegionalTexture* {
            const auto it = regionalTextures.find(id);
            return it == regionalTextures.end() ? nullptr : &it->second;
        };
        if (regionalRefineTile) {
            bool stillVisible = false;
            for (const auto& placement : visible)
                if (placement.id == *regionalRefineTile) {
                    stillVisible = true;
                    break;
                }
            RegionalTexture* slot = findSlot(*regionalRefineTile);
            if (!stillVisible || !slot || !bgfx::isValid(slot->handle) ||
                slot->level >= finalLevel) {
                regionalRefineTile.reset();
            }
        }
        if (!regionalRefineTile) {
            for (const auto& placement : visible) {
                RegionalTexture* slot = findSlot(placement.id);
                if (!slot || !bgfx::isValid(slot->handle)) continue;
                if (slot->level >= 0 && slot->level < finalLevel) {
                    regionalRefineTile = placement.id;
                    break;
                }
            }
        }
    }

    const auto upload = [&](auto& streamer, RegionalTextures& textures,
                            const auto& placement) {
        if (uploads >= maxUploads) return false;
        auto& slot = textures[placement.id];
        uint64_t serial = 0;
        std::shared_ptr<const preview_raster::Image> image;
        int level = 0;
        if (bgfx::isValid(slot.handle) && slot.level >= 0) {
            // Present the active tile's passes in order even when the worker
            // has already finished several of them. Other tiles wait.
            if (streamer.detailLevels() > 1 &&
                (!regionalRefineTile || !(*regionalRefineTile == placement.id)))
                return true;
            if (slot.level + 1 >= streamer.detailLevels()) return true;
            image = streamer.tileAtLevel(placement.id, slot.level + 1, &serial);
            if (!image) return true;
            if (nowNanos - slot.shownAtNanos < levelHoldNanos) return true;
            level = slot.level + 1;
        } else {
            image = streamer.tileAtLevel(placement.id, 0, &serial);
            if (!image) return streamer.unavailable(placement.id);
            level = 0;
        }
        if (!image || image->empty()) return streamer.unavailable(placement.id);
        const Vec2u size{uint32_t(image->width), uint32_t(image->height)};
        if (uploads && bytes + image->rgba.size() > maxBytes) return false;

        if (slot.size != size && bgfx::isValid(slot.handle)) {
            bgfx::destroy(slot.handle);
            slot.handle = BGFX_INVALID_HANDLE;
        }
        if (!bgfx::isValid(slot.handle))
            slot.handle = bgfx::createTexture2D(
                uint16_t(size.x), uint16_t(size.y), false, 1,
                bgfx::TextureFormat::RGBA8,
                BGFX_SAMPLER_U_CLAMP | BGFX_SAMPLER_V_CLAMP);
        if (!bgfx::isValid(slot.handle)) return true;
        slot.size = size;
        slot.serial = serial;
        slot.level = level;
        slot.shownAtNanos = nowNanos;
        bgfx::updateTexture2D(
            slot.handle, 0, 0, 0, 0, uint16_t(size.x), uint16_t(size.y),
            bgfx::copy(image->rgba.data(), uint32_t(image->rgba.size())));
        bytes += image->rgba.size();
        ++uploads;
        return true;
    };
    const auto update = [&](auto& streamer, auto& textures, bool prefetch,
                            bool ordered = false) {
        const auto& plan = streamer.plan();
        for (const auto& placement : prefetch ? plan.prefetch : plan.visible) {
            if (uploads >= maxUploads) break;
            if (!upload(streamer, textures, placement) && ordered) break;
        }
    };
    update(regionalBackdrop, backdropTextures, false);
    // A faster worker may finish ahead. Reveal new detail in plan order.
    update(regional, regionalTextures, false, true);
    update(regionalBackdrop, backdropTextures, true);
    update(regional, regionalTextures, true);

    const auto evict = [](auto& streamer, auto& textures) {
        for (auto it = textures.begin(); it != textures.end();) {
            if (streamer.hasTile(it->first)) {
                ++it;
                continue;
            }
            if (bgfx::isValid(it->second.handle))
                bgfx::destroy(it->second.handle);
            it = textures.erase(it);
        }
    };
    evict(regionalBackdrop, backdropTextures);
    evict(regional, regionalTextures);
    if (uploads) {
        anym::measure::count("regional uploads", uploads);
        anym::measure::noteScalar("regional upload bytes per frame", bytes);
    }
}

void WorldPreview::drawAtlasBackdrop(RenderTarget& target,
                                     const PreviewTransform& transform) {
    if (!bgfx::isValid(rasterTerrainTexture) ||
        rasterTextureSource != rasterSourceId)
        return;
    const auto wrap = mapWrap();
    const bool sphere =
        world ? world->isSphere() : (stage && stage->isSphere());
    const int width = mapWidth(), height = mapHeight();
    if (width <= 0 || height <= 0) return;
    const auto periodRange = [&](double a, double b, double origin, int period,
                                 bool wrapped) {
        if (!wrapped) return std::pair{0, 0};
        const double span = transform.pixelsPerUnit() * period;
        return std::pair{int(std::floor((a - origin) / span)),
                         int(std::ceil((b - origin) / span)) - 1};
    };
    const Rect map = transform.drawRect();
    std::pair<int, int> xRange{0, 0};
    std::pair<int, int> zRange{0, 0};
    if (sphere) {
        // Scroll forever: the octahedral square unfolds into reflected blocks.
        // Each copy is the whole atlas rotated 180 degrees in an odd block.
        xRange = periodRange(map.x, map.x + map.width, transform.originX(),
                             width, true);
        zRange = periodRange(map.y, map.y + map.height, transform.originZ(),
                             height, true);
    } else {
        xRange = periodRange(map.x, map.x + map.width, transform.originX(),
                             width, wrap.enabled());
        zRange = periodRange(map.y, map.y + map.height, transform.originZ(),
                             height, wrap.wrapsZ());
    }
    const float textureWidth = float(rasterTextureSize.x);
    const float textureHeight = float(rasterTextureSize.y);
    for (int z = zRange.first; z <= zRange.second; ++z) {
        for (int x = xRange.first; x <= xRange.second; ++x) {
            const bool rotated = sphere && (((x + z) & 1) != 0);
            const Rect uv = rotated ? Rect{textureWidth, textureHeight,
                                           -textureWidth, -textureHeight}
                                    : Rect{0, 0, textureWidth, textureHeight};
            target.drawTexture(
                transform.toScreenRect(double(x) * width, double(z) * height,
                                       width, height),
                uv, rasterTerrainTexture, rasterTextureSize);
        }
    }
}

void WorldPreview::drawRegionalTiles(RenderTarget& target,
                                     const PreviewTransform& transform) {
    const auto draw = [&](const auto& streamer, const auto& textures,
                          int inset) {
        bool drew = false;
        const Rect clip = transform.drawRect();
        const auto place = [&](const auto& placement) {
            const auto it = textures.find(placement.id);
            if (it == textures.end() || !bgfx::isValid(it->second.handle))
                return;
            const Rect rect =
                transform.toScreenRect(placement.regionX, placement.regionZ,
                                       placement.regionsW, placement.regionsH);
            if (rect.x >= clip.x + clip.width ||
                rect.x + rect.width <= clip.x ||
                rect.y >= clip.y + clip.height ||
                rect.y + rect.height <= clip.y)
                return;
            const Vec2u size = it->second.size;
            const float insetF = float(inset);
            const Rect uv =
                placement.rotated
                    ? Rect{float(size.x) - insetF, float(size.y) - insetF,
                           -(float(size.x) - 2 * insetF),
                           -(float(size.y) - 2 * insetF)}
                    : Rect{insetF, insetF, float(size.x) - 2 * insetF,
                           float(size.y) - 2 * insetF};
            target.drawTexture(rect, uv, it->second.handle, size);
            drew = true;
        };
        for (const auto& placement : streamer.plan().visible) place(placement);
        for (const auto& placement : streamer.plan().prefetch) place(placement);
        return drew;
    };
    draw(regionalBackdrop, backdropTextures, 1);
    drewRegionalTile = draw(regional, regionalTextures, 0);
}

void WorldPreview::drawRegional(RenderTarget& target,
                                const UIContext& context) {
    anym::measure::ScopedPhase phase("Regional/draw");
    ensureRegional(context);
    ensureRegionalBase(context);
    buildRegionalTextures();

    const PreviewTransform region = navigation.regionTransform();
    if (!region.valid()) return;

    target.pushClip(region.drawRect());
    drawAtlasBackdrop(target, region);
    drawRegionalTiles(target, region);
    if (panInputNanos) {
        anym::measure::noteScalar(
            "regional input to draw ms",
            double(anym::measure::nowNanos() - panInputNanos) / 1e6);
        panInputNanos = 0;
    }
    if (runTrace && drewRegionalTile && !firstRegionalFrameMarked) {
        firstRegionalFrameMarked = true;
        runTrace->mark("first regional frame");
        anym::measure::snapshot("first regional frame");
    }

    drawHoverPoint(target, context.scale());
    target.popClip();
}

void WorldPreview::resetSite() {
    site.clear();
    siteBuilderSource = ~uint64_t(0);
    siteBuilderSymbols = ~uint64_t(0);
    releaseSiteTexture();
}

void WorldPreview::releaseSiteTexture() {
    if (bgfx::isValid(siteTexture)) bgfx::destroy(siteTexture);
    siteTexture = BGFX_INVALID_HANDLE;
    siteTextureSize = {};
    siteTextureSerial = 0;
}

void WorldPreview::ensureSite(const UIContext& context) {
    if (!world && !stage) return;
    const int regionsX = mapWidth();
    const int regionsZ = mapHeight();
    if (regionsX <= 0 || regionsZ <= 0) return;
    if (navigation.siteFootprintTiles() <= 0) return;

    if (world) ensureRaster(context);
    const auto* symbols = worldSymbols(context);
    const auto symbolKey = uint64_t(reinterpret_cast<uintptr_t>(symbols));

    if (siteBuilderSource != rasterSourceId ||
        siteBuilderSymbols != symbolKey) {
        site.clear();
        siteTextureSerial = 0;
        auto input = std::make_shared<RegionalInput>();
        input->world = world;
        input->stage = stage;
        if (stage) {
            input->featureSeed = stage->featureSeed;
        } else if (world) {
            input->featureSeed = world->genSettings.feature_seed;
            if (context.assets && !previewSurfaceInputs)
                previewSurfaceInputs = std::make_shared<SurfaceInputCache>(256);
            input->assets = context.assets;
            input->landmarks = landmarkSites;
            input->surfaceInputs = previewSurfaceInputs;
            input->symbols = symbols ? symbolData : nullptr;
        }

        preview_site::Config config;
        config.async = true;
        config.initialSamplesPerRegion = 16;
        config.maxSamplesPerRegion = WorldWrap::RegionSize;
        config.maxImageSide = 2048;
        site.configure(config);
        site.setSource({regionsX, regionsZ, mapWrap(), rasterSourceId});
        site.setBuilder([input](const preview_site::BuildRequest& build,
                                preview_raster::Image& image) {
            return buildSiteImage(*input, build, image);
        });
        siteBuilderSource = rasterSourceId;
        siteBuilderSymbols = symbolKey;
    }

    if (siteTextureCenterX != navigation.siteCenterTileX() ||
        siteTextureCenterZ != navigation.siteCenterTileZ() ||
        siteTextureFootprint != navigation.siteFootprintTiles()) {
        releaseSiteTexture();
        siteTextureCenterX = navigation.siteCenterTileX();
        siteTextureCenterZ = navigation.siteCenterTileZ();
        siteTextureFootprint = navigation.siteFootprintTiles();
    }
    const Rect area = navigation.viewport();
    site.requestView(
        {navigation.siteCenterTileX(), navigation.siteCenterTileZ(),
         navigation.siteFootprintTiles(), int(std::lround(area.width)),
         int(std::lround(area.height)), context.scale()});
}

void WorldPreview::buildSiteTexture(const UIContext& context) {
    (void)context;
    uint64_t serial = 0;
    const auto image = site.image(&serial);
    if (!image || image->empty()) return;
    const Vec2u size{uint32_t(image->width), uint32_t(image->height)};
    if (bgfx::isValid(siteTexture) && siteTextureSerial == serial &&
        siteTextureSize == size)
        return;

    if (bgfx::isValid(siteTexture) && siteTextureSize != size) {
        bgfx::destroy(siteTexture);
        siteTexture = BGFX_INVALID_HANDLE;
    }
    if (!bgfx::isValid(siteTexture)) {
        siteTexture =
            bgfx::createTexture2D(uint16_t(size.x), uint16_t(size.y), false, 1,
                                  bgfx::TextureFormat::RGBA8,
                                  BGFX_SAMPLER_U_CLAMP | BGFX_SAMPLER_V_CLAMP);
        siteTextureSize = size;
    }
    if (!bgfx::isValid(siteTexture)) return;
    bgfx::updateTexture2D(
        siteTexture, 0, 0, 0, 0, uint16_t(size.x), uint16_t(size.y),
        bgfx::copy(image->rgba.data(), uint32_t(image->rgba.size())));
    if (!siteTextureSerial && runTrace)
        runTrace->mark("first sampled site uploaded");
    siteTextureSerial = serial;
}

void WorldPreview::drawSite(RenderTarget& target, const UIContext& context) {
    anym::measure::ScopedPhase phase("Site/draw");
    ensureSite(context);
    buildSiteTexture(context);

    const Rect map = navigation.mapRect();
    if (!(map.width >= 1.0f) || !(map.height >= 1.0f)) return;

    target.pushClip(map);
    const bool hasImage = bgfx::isValid(siteTexture) ||
                          (bgfx::isValid(rasterTerrainTexture) &&
                           rasterTextureSource == rasterSourceId) ||
                          !regionalTextures.empty() ||
                          !backdropTextures.empty();
    if (runTrace && hasImage && !firstSiteFrameMarked) {
        firstSiteFrameMarked = true;
        runTrace->mark("first site frame");
    }
    if (bgfx::isValid(siteTexture)) {
        if (runTrace && !firstSiteDetailMarked) {
            firstSiteDetailMarked = true;
            runTrace->mark("first site detail frame");
            anym::measure::snapshot("first site detail frame");
        }
        target.drawTexture(
            map, {0, 0, float(siteTextureSize.x), float(siteTextureSize.y)},
            siteTexture, siteTextureSize);
    } else {
        const auto transform = navigation.regionTransform();
        drawAtlasBackdrop(target, transform);
        drawRegionalTiles(target, transform);
    }

    if (debugHighlight) {
        drawHoverPoint(target, context.scale());
        if (navigation.hasPin()) {
            const Vec2i pin = navigation.pinTile();
            drawSiteTile(target, pin.x, pin.y, {0, 255, 0, 230},
                         float(3.0f * context.scale()));
        }
    }
    target.popClip();
}

void WorldPreview::releaseRasterTexture() {
    if (bgfx::isValid(rasterTexture)) bgfx::destroy(rasterTexture);
    rasterTexture = BGFX_INVALID_HANDLE;
    if (bgfx::isValid(rasterTerrainTexture))
        bgfx::destroy(rasterTerrainTexture);
    rasterTerrainTexture = BGFX_INVALID_HANDLE;
    if (bgfx::isValid(planetAtlas)) bgfx::destroy(planetAtlas);
    planetAtlas = BGFX_INVALID_HANDLE;
    if (bgfx::isValid(planetRelief)) bgfx::destroy(planetRelief);
    planetRelief = BGFX_INVALID_HANDLE;
    rasterTextureSize = {};
}

void WorldPreview::ensureRaster(const UIContext& context) {
    if (!world && !stage) return;
    if (stage && stage->isWaterFrame()) return;

    const Rect rect = navigation.worldTransform().drawRect();
    if (!(rect.width >= 1.0f) || !(rect.height >= 1.0f)) return;

    // Keep the cached image stable across small resizes. The long side is
    // quantized to 32 pixels so dragging a window does not resample terrain
    // on every frame.
    const float uiScale = std::max(1.0f, context.scale());
    const float longest = std::max(rect.width, rect.height) * uiScale;
    const int regions = std::max(mapWidth(), mapHeight());
    const bool planet = usesPlanet();
    const int minimum = planet           ? 1536
                        : regions <= 512 ? std::max(64, regions)
                                         : 64;
    const int maximum = planet ? 2048 : 1024;
    int target = std::clamp(int(std::lround(longest * (planet ? 2.f : 1.f))),
                            minimum, maximum);
    target = ((target + 31) / 32) * 32;
    const float aspect = rect.width / std::max(rect.width, rect.height);
    const float inverseAspect = rect.height / std::max(rect.width, rect.height);
    const int shortSide = planet ? 1024 : 1;
    const int width = std::max(shortSide, int(std::lround(target * aspect)));
    const int height =
        std::max(shortSide, int(std::lround(target * inverseAspect)));

    ensureAtlas(context, width, height);
    uploadRaster(width, height);
}

void WorldPreview::ensureAtlas(const UIContext& context, int width,
                               int height) {
    if (!world && !stage) return;
    if (!atlasConfigured) {
        preview_atlas::Config config;
        config.async = true;
        config.maxPendingBytes = 128u << 20;
        atlas.configure(config);
        atlasConfigured = true;
    }
    if (atlasSourceId != rasterSourceId) {
        auto input = std::make_shared<AtlasInput>();
        input->world = world;
        input->stage = stage;
        input->assets = context.assets;
        input->trace = runTrace;
        input->planet = usesPlanet();
        if (stage) {
            input->featureSeed = stage->featureSeed;
        } else if (world) {
            input->featureSeed = world->genSettings.feature_seed;
        }
        atlas.setBuilder([input](const preview_atlas::Input& build,
                                 const std::function<bool()>& cancelled) {
            return buildAtlasFrame(*input, build, cancelled);
        });
        atlasSourceId = rasterSourceId;
    }
    atlas.request(rasterSourceId, width, height);
}

void WorldPreview::uploadRaster(int requestedWidth, int requestedHeight) {
    uint64_t serial = 0;
    const auto result = atlas.result(&serial);
    if (!result ||
        !result->matches(rasterSourceId, requestedWidth, requestedHeight))
        return;
    if (result->symbols) {
        symbolData = result->symbols;
        landmarkSites = result->landmarks;
    }

    const int width = result->width;
    const int height = result->height;
    if (serial == atlasUploadedSerial && bgfx::isValid(rasterTexture) &&
        rasterTextureSize.x == uint32_t(width) &&
        rasterTextureSize.y == uint32_t(height))
        return;
    if (!bgfx::isValid(rasterTexture) ||
        rasterTextureSize.x != uint32_t(width) ||
        rasterTextureSize.y != uint32_t(height)) {
        releaseRasterTexture();
        rasterTexture =
            bgfx::createTexture2D(uint16_t(width), uint16_t(height), false, 1,
                                  bgfx::TextureFormat::RGBA8,
                                  BGFX_SAMPLER_U_CLAMP | BGFX_SAMPLER_V_CLAMP);
        rasterTextureSize = {uint32_t(width), uint32_t(height)};
    }
    if (!bgfx::isValid(rasterTexture)) return;

    const auto& image = *result->image;
    const uint32_t byteCount = uint32_t(image.rgba.size());
    bgfx::updateTexture2D(rasterTexture, 0, 0, 0, 0, uint16_t(width),
                          uint16_t(height),
                          bgfx::copy(image.rgba.data(), byteCount));
    uint32_t terrainBytes = 0;
    if (!result->terrainRgba.empty()) {
        if (!bgfx::isValid(rasterTerrainTexture))
            rasterTerrainTexture = bgfx::createTexture2D(
                uint16_t(width), uint16_t(height), false, 1,
                bgfx::TextureFormat::RGBA8,
                BGFX_SAMPLER_U_CLAMP | BGFX_SAMPLER_V_CLAMP);
        if (bgfx::isValid(rasterTerrainTexture)) {
            terrainBytes = uint32_t(result->terrainRgba.size());
            bgfx::updateTexture2D(
                rasterTerrainTexture, 0, 0, 0, 0, uint16_t(width),
                uint16_t(height),
                bgfx::copy(result->terrainRgba.data(), terrainBytes));
        }
    } else if (bgfx::isValid(rasterTerrainTexture)) {
        bgfx::destroy(rasterTerrainTexture);
        rasterTerrainTexture = BGFX_INVALID_HANDLE;
    }
    const bool spherical = world && world->isSphere();
    const auto uploadPlanet = [&](bgfx::TextureHandle& handle,
                                  const std::vector<uint8_t>& pixels) {
        if (pixels.empty()) return uint32_t(0);
        if (bgfx::isValid(handle)) bgfx::destroy(handle);
        const uint32_t bytes = uint32_t(pixels.size());
        // A torus planet repeats on both UV axes. A sphere atlas square is a
        // bounded octahedral chart, so it clamps at every edge.
        const uint64_t flags =
            spherical ? (BGFX_SAMPLER_U_CLAMP | BGFX_SAMPLER_V_CLAMP)
                      : BGFX_TEXTURE_NONE;
        // The full mip chain comes from the worker.
        handle = bgfx::createTexture2D(uint16_t(width), uint16_t(height), true,
                                       1, bgfx::TextureFormat::RGBA8, flags,
                                       bgfx::copy(pixels.data(), bytes));
        return bgfx::isValid(handle) ? bytes : 0;
    };
    const uint32_t planetBytes =
        uploadPlanet(planetAtlas, result->planetRgba) +
        uploadPlanet(planetRelief, result->planetReliefRgba);
    atlasUploadedSerial = serial;
    rasterTextureSource = rasterSourceId;
    rasterTextureGeneration = stage ? stage->generationId : previewGeneration;
    if (runTrace)
        runTrace->mark(world ? "final atlas uploaded" : "stage atlas uploaded");
    if (world && awaitingAtlas()) {
        endGeneration();
        setInteractive(true);
        if (runTrace) runTrace->mark("atlas interaction enabled");
        anym::measure::snapshot("atlas interaction enabled");
    }
    anym::measure::count("atlas uploads");
    anym::measure::noteScalar("atlas upload bytes",
                              byteCount + terrainBytes + planetBytes);
    anym::measure::noteScalar(
        "atlas raster bytes",
        double(image.rgba.capacity() + image.wet.capacity() +
               image.families.capacity() + result->terrainRgba.capacity() +
               result->planetRgba.capacity() +
               result->planetReliefRgba.capacity()));
}

const preview_symbols::Data* WorldPreview::worldSymbols(
    const UIContext& context) {
    (void)context;
    if (!world) return nullptr;
    const auto result = atlas.result();
    if (!result || result->generation != rasterSourceId || !result->symbols)
        return nullptr;
    if (symbolData != result->symbols) {
        symbolData = result->symbols;
        landmarkSites = result->landmarks;
    }
    return symbolData.get();
}

WorldPreview::~WorldPreview() {
    endGeneration();
    atlas.clear();
    resetRegional();
    resetSite();
    previewSurfaceInputs.reset();
    releaseRasterTexture();
    releasePlanetTarget();
    releasePlanetMesh();
}

WorldPreview::WorldPreview(const UIContext& context)
    : overview(context.playerSettings ? context.playerSettings->worldOverview()
                                      : WorldOverview::Planet) {}

std::optional<const Region*> WorldPreview::getSelectedRegion() {
    if (!world) return std::nullopt;
    const auto region = navigation.pinRegion();
    if (!region) return std::nullopt;
    if (region->x < 0 || region->x >= world->width || region->y < 0 ||
        region->y >= world->height)
        return std::nullopt;
    return &world
                ->regions[size_t(region->y) * world->width + size_t(region->x)];
}

std::optional<Vec2u> WorldPreview::getSelectedTile() const {
    if (!world || !navigation.hasPin()) return std::nullopt;
    Vec2i tile = navigation.pinTile();
    const WorldWrap wrap = mapWrap();
    if (wrap.enabled()) tile.x = int(wrap.wrapTile(tile.x));
    if (wrap.wrapsZ()) tile.y = int(wrap.wrapTileZ(tile.y));
    if (tile.x < 0 || tile.y < 0) return std::nullopt;
    return Vec2u{uint32_t(tile.x), uint32_t(tile.y)};
}
