#pragma once
#include <bgfx/bgfx.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <deque>
#include <memory>
#include <string_view>
#include <unordered_map>
#include <variant>
#include <vector>

#include "sky_state.hpp"
#include "text_layout_state.hpp"

namespace anym::render {
struct ModelAsset;
}

enum class RenderCategory : uint8_t {
    TERRAIN_ROCK = 0,     // culled at z > camera_z
    TERRAIN_SOIL = 1,     // culled at z > camera_z
    FLUID = 2,            // culled at z > camera_z
    STRUCTURE_WALL = 3,   // conditionally culled (player can toggle)
    STRUCTURE_FLOOR = 4,  // always visible below camera_z
    VEGETATION = 5,       // NEVER culled — always rendered fully
    FURNITURE = 6,        // never culled
    ENTITY = 7,           // never culled
    ITEM = 8,             // never culled
};

enum class CullingMode {
    FULL,          // show everything (editor/god mode)
    SURFACE_FULL,  // terrain doesn't get hidded by camera_z
    SURFACE,       // terrain hidden above camera_z, trees/entities always shown
    UNDERGROUND,   // like surface but also clips foliage at z
    XRAY_WALLS,    // walls of structures made transparent
};

struct Camera {
    // Double, so the eye and every eye-relative transform stay precise at the
    // far corner of a large world. Converting to float here would quantize
    // motion to ~1.5 cm at x = 250000 and make the whole scene stutter.
    Vec3d position{};
    float yaw = 0;
    float pitch = -.5f;
    float distance = 10;
    float viewDistance = 4096.f;
    bool terrainSky = false;
    bool underwater = false;
    // Two plus signed immersion in near-plane units, with a minimum of 0.
    float waterline = 0;
    SkyState sky{};
    float nearPlane = 1.f;
    struct WeatherMap {
        bgfx::TextureHandle texture = BGFX_INVALID_HANDLE;
        // Eye UV, inverse grid width in metres and eye elevation.
        std::array<float, 4> grid{};
        // Relative Z map bounds, range and debug fixture mode.
        std::array<float, 4> limits{};
        std::array<float, 4> anchor{};  // eye region X/Z and periods in regions
        std::array<float, 4> phase{};   // eye X/Z within that region
        // World-anchored cloud cover and density at two successive dates.
        bgfx::TextureHandle clouds = BGFX_INVALID_HANDLE;
        std::array<float, 4> cloudGrid{};  // eye UV and inverse X/Z spans
        float cloudFraction = 0;
    } weatherMap;
    Vec3 direction() const {
        const float flat = std::cos(pitch);
        return {flat * std::sin(yaw), std::sin(pitch), flat * std::cos(yaw)};
    }
    Vec3d eyeD() const {
        const double p = pitch, y = yaw;
        const double flat = std::cos(p);
        return position -
               Vec3d{flat * std::sin(y), std::sin(p), flat * std::cos(y)} *
                   distance;
    }
    Vec3 eye() const { return eyeD().toVec3(); }
};

// The world view (view 0) is camera-relative: its eye sits at the origin.
// Every world draw passes this model matrix, which places a mesh whose
// vertex (0,0,0) is at world `origin` relative to the eye. It is computed in
// double, so meshes near the camera stay precise at any world coordinate
// (float world positions near x = 60000 are only exact to ~0.004 tiles,
// which opens gaps between greedy-meshed quads).
inline std::array<float, 16> relativeTransform(Vec3d eye, double ox, double oy,
                                               double oz) {
    std::array<float, 16> m{};
    m[0] = m[5] = m[10] = m[15] = 1;
    m[12] = float(ox - eye.x);
    m[13] = float(oy - eye.y);
    m[14] = float(oz - eye.z);
    return m;
}

inline std::array<float, 16> relativeTransform(const Camera& camera, double ox,
                                               double oy, double oz) {
    return relativeTransform(camera.eyeD(), ox, oy, oz);
}

// Places a square image of a mesh stored in coordinates [0,sizeX) x
// [0,sizeZ) at signed chart origin (ox, oy, oz). A Rotate180 topology image
// rotates the mesh 180 degrees about its vertical centre, so local
// (lx,ly,lz) maps to (ox + sizeX - lx, oy + ly, oz + sizeZ - lz). The
// transform is built in double, like relativeTransform, so rotated meshes
// stay precise at large atlas coordinates.
inline std::array<float, 16> imageRelativeTransform(Vec3d eye, double ox,
                                                    double oy, double oz,
                                                    bool rotate180,
                                                    double sizeX,
                                                    double sizeZ) {
    if (!rotate180) return relativeTransform(eye, ox, oy, oz);
    std::array<float, 16> m{};
    m[0] = -1;
    m[5] = 1;
    m[10] = -1;
    m[15] = 1;
    m[12] = float(ox + sizeX - eye.x);
    m[13] = float(oy - eye.y);
    m[14] = float(oz + sizeZ - eye.z);
    return m;
}

// Axis-aligned bounds of a rotated square image in eye-relative space. A
// 180-degree image occupies the same signed square, so only the origin is
// needed; this function documents the invariant and keeps callers from
// rotating just a corner.
inline std::array<float, 3> imageRelativeOrigin(Vec3d eye, double ox, double oy,
                                                double oz) {
    return {float(ox - eye.x), float(oy - eye.y), float(oz - eye.z)};
}

// Surface effects repeat on a 128-tile lattice. Y retains the world height
// datum for water levels and sky-occlusion thresholds.
inline std::array<float, 4> surfaceEye(Vec3d eye, float viewDistance) {
    return {float(eye.x - 128.0 * std::floor(eye.x / 128.0)), float(eye.y),
            float(eye.z - 128.0 * std::floor(eye.z / 128.0)), viewDistance};
}

struct StaticMesh {
    bgfx::VertexBufferHandle vbh;
    bgfx::IndexBufferHandle ibh;
};

struct DynamicMesh {
    bgfx::DynamicVertexBufferHandle vbh = BGFX_INVALID_HANDLE;
    bgfx::DynamicIndexBufferHandle ibh = BGFX_INVALID_HANDLE;
    uint32_t capacityVerts = 0;
    uint32_t capacityIndices = 0;
    uint32_t activeIndices = 0;
    uint32_t activeVertices = 0;
};

using MeshVariant = std::variant<StaticMesh, DynamicMesh>;

class IRenderer {
   public:
    virtual ~IRenderer() = default;

    virtual bgfx::TextureHandle itemIcon(
        std::string_view, std::string_view,
        std::shared_ptr<const anym::render::ModelAsset>) {
        return BGFX_INVALID_HANDLE;
    }

    template <typename VertexT>
    StaticMesh createStaticMesh(const VertexT* verts, size_t vertCount,
                                const uint16_t* indices, size_t indexCount,
                                bool copy = false) {
        bgfx::VertexLayout layout;
        VertexT::init(layout);

        const auto data = [copy](const void* ptr, uint32_t bytes) {
            return copy ? bgfx::copy(ptr, bytes) : bgfx::makeRef(ptr, bytes);
        };
        auto vbh = bgfx::createVertexBuffer(
            data(verts, sizeof(VertexT) * vertCount), layout);
        auto ibh = bgfx::createIndexBuffer(
            data(indices, sizeof(uint16_t) * indexCount));

        return {vbh, ibh};
    };

    template <typename VertexT>
    void updateVertexBuffer(DynamicMesh& mesh, const VertexT* verts,
                            size_t vertCount, const uint32_t* indices,
                            size_t indexCount, bool copy) {
        // Проверяем, нужно ли пересоздать буферы (рост)
        if (vertCount > mesh.capacityVerts ||
            indexCount > mesh.capacityIndices) {
            if (bgfx::isValid(mesh.vbh)) bgfx::destroy(mesh.vbh);
            if (bgfx::isValid(mesh.ibh)) bgfx::destroy(mesh.ibh);

            bgfx::VertexLayout layout;
            VertexT::init(layout);

            mesh.capacityVerts = uint32_t(vertCount);
            mesh.capacityIndices = uint32_t(indexCount);

            mesh.vbh =
                bgfx::createDynamicVertexBuffer(mesh.capacityVerts, layout);
            mesh.ibh = bgfx::createDynamicIndexBuffer(mesh.capacityIndices,
                                                      BGFX_BUFFER_INDEX32);
        }
        // Out of bgfx handles (BGFX_CONFIG_MAX_DYNAMIC_*): drop the mesh
        // instead of updating an invalid handle (a crash in release builds).
        if (!validDynamic(mesh)) {
            releaseDynamic(mesh);
            return;
        }

        const bgfx::Memory* vert_mem;
        const bgfx::Memory* index_mem;

        if (copy) {
            vert_mem = bgfx::copy(verts, sizeof(VertexT) * vertCount);
            index_mem = bgfx::copy(indices, sizeof(uint32_t) * indexCount);
        } else {
            vert_mem = bgfx::makeRef(verts, sizeof(VertexT) * vertCount);
            index_mem = bgfx::makeRef(indices, sizeof(uint32_t) * indexCount);
        }

        // Загружаем данные
        bgfx::update(mesh.vbh, 0, vert_mem);
        bgfx::update(mesh.ibh, 0, index_mem);

        // Запоминаем, сколько реально нужно отрисовать
        mesh.activeIndices = uint32_t(indexCount);
        mesh.activeVertices = uint32_t(vertCount);
    }

    template <typename VertexT>
    DynamicMesh createDynamicMesh(size_t vertCount, size_t indexCount) {
        bgfx::VertexLayout layout;
        VertexT::init(layout);
        DynamicMesh mesh;

        // Создаем с запасом 50%
        mesh.capacityVerts = vertCount;
        mesh.capacityIndices = indexCount;

        mesh.vbh = bgfx::createDynamicVertexBuffer(mesh.capacityVerts, layout);
        mesh.ibh = bgfx::createDynamicIndexBuffer(mesh.capacityIndices,
                                                  BGFX_BUFFER_INDEX32);

        mesh.activeIndices = uint32_t(indexCount);
        mesh.activeVertices = uint32_t(vertCount);
        // Out of handles: an empty mesh; the next update tries again.
        if (!validDynamic(mesh)) releaseDynamic(mesh);

        return mesh;
    }

    // Both buffers exist (creation fails once bgfx runs out of handles).
    static bool validDynamic(const DynamicMesh& mesh) {
        return bgfx::isValid(mesh.vbh) && bgfx::isValid(mesh.ibh);
    }
    // Number of dynamic meshes whose buffers could not be created.
    static inline size_t failedDynamicMeshes = 0;

   private:
    static void releaseDynamic(DynamicMesh& mesh) {
        if (bgfx::isValid(mesh.vbh)) bgfx::destroy(mesh.vbh);
        if (bgfx::isValid(mesh.ibh)) bgfx::destroy(mesh.ibh);
        mesh = {};
        ++failedDynamicMeshes;
    }

   public:
    virtual void scheduleDelete(const MeshVariant& mesh) = 0;

    // Rebuilds rows + glyph positions if dirty.
    // Call once per frame before draw/hit-test.
    virtual void rebuild(TextLayoutState& state) const = 0;

    // Call when one char changes (active text typing)
    // Rebuilds only changed row + offsets other rows
    virtual void rebuildIncrementally(TextLayoutState& state) const = 0;

    // Fast lookups — only valid after rebuild()
    virtual Vec2 caretPosition(TextLayoutState& state, size_t index,
                               bool raw = false) const = 0;
    virtual size_t caretAtPoint(const TextLayoutState& state,
                                Vec2 point) const = 0;
    virtual void buildSelectionRects(TextLayoutState& state, size_t selStart,
                                     size_t selEnd) const = 0;

    // Advance width of one unwrapped UTF-8 line. Used by simple controls that
    // place a caret without building a full TextLayoutState.
    virtual float measureText(const std::string& text, FontRole font,
                              uint32_t size) = 0;

    void setCamera(const Camera& newCamera) { camera = newCamera; }

    virtual const float* getViewMatrix() = 0;
    virtual const float* getProjMatrix() = 0;

   protected:
    Camera camera{};
};

class MeshHandle {
   public:
    MeshHandle() = default;

    MeshHandle(MeshHandle&& other) noexcept { *this = std::move(other); }

    MeshHandle& operator=(MeshHandle&& other) noexcept {
        if (this != &other) {
            release();

            renderer = other.renderer;
            mesh = std::move(other.mesh);
            valid = other.valid;
            isDynamic = other.isDynamic;

            other.valid = false;
        }
        return *this;
    }

    ~MeshHandle() { release(); }

    const MeshVariant& get() const { return mesh; }
    // Initialised with GPU buffers (creation fails once bgfx runs out of
    // handles).
    bool drawable() const {
        if (!valid) return false;
        if (const auto* d = std::get_if<DynamicMesh>(&mesh))
            return IRenderer::validDynamic(*d);
        const auto& m = std::get<StaticMesh>(mesh);
        return bgfx::isValid(m.vbh) && bgfx::isValid(m.ibh);
    }

    template <typename VertexT>
    void initStatic(IRenderer* r, const VertexT* verts, size_t vertCount,
                    const uint16_t* indices, size_t indexCount,
                    bool copy = false) {
        if (valid) release();
        renderer = r;
        isDynamic = false;
        mesh = r->createStaticMesh(verts, vertCount, indices, indexCount, copy);
        valid = true;
    }

    template <typename VertexT>
    void initDynamic(IRenderer* r, size_t vertCount, size_t indexCount) {
        if (valid) release();
        renderer = r;
        isDynamic = true;
        mesh = r->createDynamicMesh<VertexT>(vertCount, indexCount);
        valid = true;
    }

    template <typename VertexT>
    void update(const VertexT* verts, size_t vertCount, const uint32_t* indices,
                size_t indexCount, bool copy = false) {
        if (!isDynamic) return;

        renderer->updateVertexBuffer(std::get<DynamicMesh>(mesh), verts,
                                     vertCount, indices, indexCount, copy);
    }

    void release() {
        if (renderer && valid) {
            renderer->scheduleDelete(mesh);
            valid = false;
        }
    }

   private:
    IRenderer* renderer = nullptr;
    MeshVariant mesh;
    bool valid = false;
    bool isDynamic = false;
};

enum class PropertyType { Invalid, Sampler, Vec4, Vec4Array, Mat4 };

struct ShaderProperty {
    ~ShaderProperty() {
        if (bgfx::isValid(m_handle)) {
            bgfx::destroy(m_handle);
        }
    }

    ShaderProperty() {}
    ShaderProperty(const ShaderProperty&) = delete;
    ShaderProperty& operator=(const ShaderProperty&) = delete;

    // Allow moving (transferring ownership)
    ShaderProperty(ShaderProperty&& other) noexcept : m_handle(other.m_handle) {
        other.m_handle = BGFX_INVALID_HANDLE;
        other.type = PropertyType::Invalid;
        other.stage = 0;
    }

    ShaderProperty& operator=(ShaderProperty&& other) noexcept {
        if (this != &other) {
            if (bgfx::isValid(m_handle)) bgfx::destroy(m_handle);
            m_handle = other.m_handle;
            other.m_handle = BGFX_INVALID_HANDLE;
            other.type = PropertyType::Invalid;
            other.stage = 0;
        }
        return *this;
    }

    void initTexture(const char* name, uint8_t stage_,
                     bgfx::TextureHandle tex) {
        if (bgfx::isValid(m_handle)) bgfx::destroy(m_handle);

        m_handle = bgfx::createUniform(name, bgfx::UniformType::Sampler);
        type = PropertyType::Sampler;
        stage = stage_;
        data = tex;
    }

    void initFloat(const char* name, float value) {
        if (bgfx::isValid(m_handle)) bgfx::destroy(m_handle);

        m_handle = bgfx::createUniform(name, bgfx::UniformType::Vec4, 1);
        type = PropertyType::Vec4;
        data = std::array<float, 4>{value, 0.0f, 0.0f, 0.0f};
    }

    void setFloat(float value) {
        std::get<std::array<float, 4>>(data)[0] = value;
    }

    void initVec4(const char* name, const std::array<float, 4>& values) {
        if (bgfx::isValid(m_handle)) bgfx::destroy(m_handle);

        m_handle = bgfx::createUniform(name, bgfx::UniformType::Vec4, 1);
        type = PropertyType::Vec4;
        data = values;
    }

    void setVec4(const std::array<float, 4>& values) { data = values; }

    // A uniform array of `count` vec4 values, all zero initially.
    void initVec4Array(const char* name, uint16_t count) {
        if (bgfx::isValid(m_handle)) bgfx::destroy(m_handle);

        m_handle = bgfx::createUniform(name, bgfx::UniformType::Vec4, count);
        type = PropertyType::Vec4Array;
        data = std::vector<float>(size_t(count) * 4, 0.0f);
    }

    // Copies up to the declared count of vec4 values (4 floats each); the
    // rest keep their previous contents.
    void setVec4Array(const float* values, size_t vec4Count) {
        auto& array = std::get<std::vector<float>>(data);
        const size_t n = std::min(array.size(), vec4Count * 4);
        std::copy(values, values + n, array.begin());
    }

    void initMat4(const char* name, const std::array<float, 16>& values) {
        if (bgfx::isValid(m_handle)) bgfx::destroy(m_handle);

        m_handle = bgfx::createUniform(name, bgfx::UniformType::Mat4, 1);
        type = PropertyType::Mat4;
        data = values;
    }

    void bind() const {
        switch (type) {
            case PropertyType::Sampler:
                bgfx::setTexture(stage, m_handle,
                                 std::get<bgfx::TextureHandle>(data));
                break;
            case PropertyType::Vec4:
                bgfx::setUniform(
                    m_handle, std::get<std::array<float, 4>>(data).data(), 1);
                break;
            case PropertyType::Vec4Array: {
                const auto& array = std::get<std::vector<float>>(data);
                bgfx::setUniform(m_handle, array.data(),
                                 uint16_t(array.size() / 4));
                break;
            }
            case PropertyType::Mat4:
                bgfx::setUniform(
                    m_handle, std::get<std::array<float, 16>>(data).data(), 1);
                break;
            case PropertyType::Invalid:
                break;
        }
    }

   private:
    PropertyType type = PropertyType::Invalid;

    bgfx::UniformHandle m_handle = BGFX_INVALID_HANDLE;
    uint8_t stage;  // Only for Samplers
    std::variant<bgfx::TextureHandle, float, std::array<float, 4>,
                 std::array<float, 16>, std::vector<float>>
        data;
};

// K for the material image frame: canonical = K - unwrapped (XZ) for a
// Rotate180 image. Exposed separately so the mapping can be tested without
// creating a GPU uniform.
inline std::array<float, 2> imageFrameK(double canonicalX, double canonicalZ,
                                        double unwrappedX, double unwrappedZ,
                                        double sizeX, double sizeZ) {
    return {float(canonicalX + unwrappedX + sizeX),
            float(canonicalZ + unwrappedZ + sizeZ)};
}

// Stable per-draw `u_image_frame` uniforms for oriented sphere images.
//
// A world mesh is stored in canonical local coordinates. A Rotate180 image
// draws it rotated about the square's vertical centre. The material shaders
// (triplanar texture, noise phases, normal maps) must keep sampling the
// canonical atlas field: for a rotated image the fragment shader maps the
// unwrapped world position back with `canonical = K - unwrapped`, where
// `K = canonicalOrigin + unwrappedOrigin + size` in XZ. `get()` returns a
// property whose value is that frame; for an identity image it returns a
// shared disabled property (the shader then uses the unwrapped position).
//
// Queued draw commands keep pointers, so properties live in a deque with
// stable addresses until the next beginFrame().
class ImageFrameUniforms {
   public:
    void beginFrame() {
        // The previous frame's queued commands have been submitted by now;
        // their property pointers are no longer needed. Recreate the pool so
        // unique image origins over a long session cannot grow it forever.
        map.clear();
        pool.clear();
        disabled = nullptr;
    }

    ShaderProperty* identity() {
        if (!disabled) {
            disabled = &pool.emplace_back();
            disabled->initVec4("u_image_frame", {0, 0, 0, 0});
        }
        return disabled;
    }

    // canonicalOrigin/unwrappedOrigin: the minimum corner of the local
    // [0,size) square in the canonical atlas and in the signed chart.
    ShaderProperty* get(double canonicalX, double canonicalZ, double unwrappedX,
                        double unwrappedZ, double sizeX, double sizeZ,
                        bool rotate180) {
        if (!rotate180) return identity();
        const double kx = canonicalX + unwrappedX + sizeX;
        const double kz = canonicalZ + unwrappedZ + sizeZ;
        const uint64_t key = uint64_t(uint32_t(std::llround(kx))) << 32 |
                             uint64_t(uint32_t(std::llround(kz)));
        if (const auto found = map.find(key); found != map.end())
            return found->second;
        auto* property = &pool.emplace_back();
        property->initVec4("u_image_frame", {float(kx), float(kz), 0, 1});
        map.emplace(key, property);
        return property;
    }

   private:
    std::deque<ShaderProperty> pool;
    std::unordered_map<uint64_t, ShaderProperty*> map;
    ShaderProperty* disabled = nullptr;
};
