#include <algorithm>
#include <cmath>
#include <numbers>

#include "render/render_views.hpp"
#include "world/preview/preview_sphere.hpp"
#include "world/sky/day_night.hpp"
#include "world_preview.hpp"

bool WorldPreview::usesPlanet() const {
    if (overview != WorldOverview::Planet || !world) return false;
    if (world->isSphere()) return true;
    const WorldWrap wrap = mapWrap();
    return wrap.enabled() && wrap.wrapsZ();
}

void WorldPreview::releasePlanetMesh() {
    if (bgfx::isValid(planetMesh.vbh)) bgfx::destroy(planetMesh.vbh);
    if (bgfx::isValid(planetMesh.ibh)) bgfx::destroy(planetMesh.ibh);
    planetMesh = {BGFX_INVALID_HANDLE, BGFX_INVALID_HANDLE};
}

bool WorldPreview::ensurePlanetMesh() {
    const bool spherical = world && world->isSphere();
    const WorldWrap wrap = mapWrap();
    const int index = spherical ? -100 : preview_planet::shapeIndex(wrap);
    if (bgfx::isValid(planetMesh.vbh) && planetShapeIndex == index &&
        planetSpherical == spherical)
        return true;
    releasePlanetMesh();
    planetShapeIndex = index;
    planetSpherical = spherical;

    const auto& mesh =
        spherical ? preview_sphere::mesh() : preview_planet::mesh(wrap);
    bgfx::VertexLayout layout;
    layout.begin()
        .add(bgfx::Attrib::Position, 3, bgfx::AttribType::Float)
        .add(bgfx::Attrib::Normal, 3, bgfx::AttribType::Float)
        .add(bgfx::Attrib::TexCoord0, 2, bgfx::AttribType::Float)
        .end();
    static_assert(sizeof(preview_planet::Vertex) == 8 * sizeof(float));
    planetMesh.vbh = bgfx::createVertexBuffer(
        bgfx::copy(mesh.vertices.data(),
                   uint32_t(mesh.vertices.size() * sizeof(mesh.vertices[0]))),
        layout);
    planetMesh.ibh = bgfx::createIndexBuffer(
        bgfx::copy(mesh.indices.data(),
                   uint32_t(mesh.indices.size() * sizeof(mesh.indices[0]))));
    if (bgfx::isValid(planetMesh.vbh) && bgfx::isValid(planetMesh.ibh))
        return true;
    releasePlanetMesh();
    return false;
}

void WorldPreview::releasePlanetTarget() {
    if (bgfx::isValid(planetTarget)) {
        bgfx::resetView(RenderViews::AtlasPlanet);
        bgfx::destroy(planetTarget);
    }
    planetTarget = BGFX_INVALID_HANDLE;
    planetTargetSize = {};
}

bool WorldPreview::ensurePlanetTarget(Vec2u size) {
    if (size == planetTargetSize) return bgfx::isValid(planetTarget);
    releasePlanetTarget();
    const bgfx::TextureHandle color = bgfx::createTexture2D(
        uint16_t(size.x), uint16_t(size.y), false, 1,
        bgfx::TextureFormat::RGBA8,
        BGFX_TEXTURE_RT | BGFX_SAMPLER_U_CLAMP | BGFX_SAMPLER_V_CLAMP);
    const bgfx::TextureHandle depth = bgfx::createTexture2D(
        uint16_t(size.x), uint16_t(size.y), false, 1,
        bgfx::TextureFormat::D24S8, BGFX_TEXTURE_RT_WRITE_ONLY);
    if (bgfx::isValid(color) && bgfx::isValid(depth)) {
        const bgfx::TextureHandle attachments[] = {color, depth};
        planetTarget = bgfx::createFrameBuffer(2, attachments, true);
    }
    if (!bgfx::isValid(planetTarget)) {
        if (bgfx::isValid(color)) bgfx::destroy(color);
        if (bgfx::isValid(depth)) bgfx::destroy(depth);
        return false;
    }
    planetTargetSize = size;
    return true;
}

bool WorldPreview::drawPlanet(RenderTarget& target) {
    drawnPlanet.reset();
    const Rect viewport = computedRect;
    if (rasterTextureSource != rasterSourceId || !bgfx::isValid(planetAtlas) ||
        viewport.width < 1 || viewport.height < 1 || !ensurePlanetMesh())
        return false;

    const float limit = bgfx::getCaps()->limits.maxTextureSize;
    const Vec2u size{uint32_t(std::min(viewport.width, limit)),
                     uint32_t(std::min(viewport.height, limit))};
    if (!ensurePlanetTarget(size)) return false;

    const auto seed = skyAtTime(0, world->genSettings.seed).seed;
    const bool spherical = world->isSphere();
    const auto shape = preview_planet::shape(mapWrap());
    const auto now = std::chrono::steady_clock::now();
    if (!planetEpoch) planetEpoch = now;
    const double seconds =
        std::chrono::duration<double>(now - *planetEpoch).count();
    const double turns = .44 + seconds / 210.0;
    const auto sun = spherical ? preview_sphere::orbitBody(turns)
                               : preview_planet::orbitBody(shape, turns);
    const auto moon = spherical ? preview_sphere::orbitBody(turns + .5)
                                : preview_planet::orbitBody(shape, turns + .5);
    drawnPlanet =
        preview_planet::Camera{viewport,
                               orbit,
                               planetZoom,
                               {{{sun, preview_planet::SunRadius},
                                 {moon, preview_planet::MoonRadius}}}};

    const auto eye = bx::mul(bx::Vec3{0, 0, preview_planet::Camera::Distance},
                             bx::conjugate(orbit));
    DrawAtlasPlanetCmd draw{
        planetTarget,
        size,
        planetMesh,
        planetAtlas,
        planetRelief,
        rasterTextureSize,
        {orbit.x, orbit.y, orbit.z, orbit.w},
        drawnPlanet->projectionScale(),
        preview_planet::Camera::Distance,
        seed,
        {eye.x, eye.y, eye.z,
         float(2.0 * std::numbers::pi * std::fmod(seconds / 720.0, 1.0))},
        {sun.x, sun.y, sun.z, preview_planet::SunRadius},
        {moon.x, moon.y, moon.z, preview_planet::MoonRadius},
        {shape.majorRadius(), shape.tubeRadius(), shape.halfHeight,
         bgfx::isValid(planetRelief) ? 1.f : 0.f}};
    draw.spherical = spherical;
    if (spherical)
        draw.shape = {1.f, 1.f, 1.f, bgfx::isValid(planetRelief) ? 1.f : 0.f};
    target.commands.push_back({CommandType::DrawAtlasPlanet, draw});
    target.pushClip(viewport);
    target.drawTexture(viewport, {0, 0, float(size.x), float(size.y)},
                       bgfx::getTexture(planetTarget), size);
    target.popClip();
    return true;
}

std::optional<preview_planet::MapPoint> WorldPreview::pickPlanet(int x,
                                                                 int y) const {
    if (!drawnPlanet || drawnPlanet->viewport != computedRect || planetDragging)
        return std::nullopt;
    const Vec2 pixel{float(x) + .5f, float(y) + .5f};
    if (world && world->isSphere()) {
        const int atlasTiles = mapWidth() * WorldWrap::RegionSize;
        return preview_sphere::pick(*drawnPlanet, atlasTiles, pixel);
    }
    return drawnPlanet->pick(pixel, mapWrap());
}

bool WorldPreview::handlePlanetInput(const InputEvent& e,
                                     PreviewAction& action) {
    const Vec2 point{float(e.x), float(e.y)};
    const auto turnTo = [&] {
        if (!planetDragging &&
            !navigation.exceedsDragThreshold(*planetPress, point))
            return;
        orbit = preview_planet::turn(computedRect, planetLast, point, orbit);
        planetLast = point;
        planetDragging = true;
        clearHover();
    };

    if (e.type == InputEvent::MouseMove) {
        if (planetPress) turnTo();
        updateHover(e.x, e.y);
        return planetPress.has_value();
    }
    if (e.type == InputEvent::MouseWheel &&
        e.direction == InputEvent::ScrollDirection::Vertical &&
        computedRect.contains(e.x, e.y)) {
        planetZoom = preview_planet::zoomBy(planetZoom, e.delta);
        clearHover();
        return true;
    }
    if (e.type != InputEvent::MouseClick ||
        e.button != PreviewNavigation::LeftButton)
        return false;

    if (e.pressed) {
        if (!drawnPlanet || !computedRect.contains(e.x, e.y)) return false;
        planetPress = point;
        planetLast = point;
        planetDragging = false;
        return true;
    }

    if (!planetPress) return false;
    turnTo();
    if (!planetDragging) {
        if (const auto hit = pickPlanet(e.x, e.y))
            action = navigation.openRegional(hit->x, hit->z);
    }
    planetPress.reset();
    planetDragging = false;
    return true;
}
