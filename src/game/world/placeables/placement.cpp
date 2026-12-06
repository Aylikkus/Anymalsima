#include "world/placeables/placement.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <set>
#include <utility>

#include "items/item_registry.hpp"

namespace anym::placeables {
namespace {

constexpr double Pi = 3.14159265358979323846;
// Contact planes from authored float geometry can differ from an exactly
// computed pose by a fraction of a millimetre.
constexpr double SupportTolerance = 1e-3;
// Touching colliders are not overlapping colliders.
constexpr double CollisionEpsilon = 1e-4;
// Small nudge used to select the cell or boundary a face lies on.
constexpr double ContactEpsilon = 1e-7;

struct PoseTransform {
    Vec3d origin{};
    Rotation rotation{};
};

struct FlatPoint {
    double x = 0.0;
    double y = 0.0;
};

struct Face {
    std::array<Vec3d, 4> corners{};
    Vec3d center{};
    Vec3d normal{};
};

struct SupportProbe {
    PlacementFailure failure = PlacementFailure::None;
    PlacementSupport support;
};

std::string fail(std::string* error, std::string message) {
    if (error) *error = std::move(message);
    return message;
}

bool finite(const Vec3d& value) {
    return std::isfinite(value.x) && std::isfinite(value.y) &&
           std::isfinite(value.z);
}

double dot(const Vec3d& a, const Vec3d& b) {
    return a.x * b.x + a.y * b.y + a.z * b.z;
}

Vec3d cross(const Vec3d& a, const Vec3d& b) {
    return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z,
            a.x * b.y - a.y * b.x};
}

Vec3d normalizedOr(const Vec3d& value, const Vec3d& fallback) {
    const double length = std::sqrt(dot(value, value));
    if (!(length > 1e-12)) return fallback;
    return value * (1.0 / length);
}

std::string poseProblem(const Pose& pose) {
    if (pose.mode == items::PlacementMode::Snapped) {
        if (pose.snapped.yaw > 3) return "snapped yaw must be 0-3";
        if (pose.snapped.halfSteps > 3) return "invalid snapped offset";
        return {};
    }
    if (pose.mode == items::PlacementMode::Free) {
        if (!finite(pose.free.position))
            return "free pose position must be finite";
        if (!normalizedRotationValid(pose.free.rotation))
            return "free pose rotation must be a normalized quaternion";
        return {};
    }
    return "invalid placement mode";
}

Pose canonicalPose(Pose pose, const WorldWrap& wrap) {
    if (pose.mode == items::PlacementMode::Snapped) {
        pose.snapped.x = wrap.wrapTile(pose.snapped.x);
        pose.snapped.z = wrap.wrapTileZ(pose.snapped.z);
    } else {
        pose.free.position.x = wrap.wrapX(pose.free.position.x);
        pose.free.position.z = wrap.wrapZ(pose.free.position.z);
    }
    return pose;
}

PoseTransform poseTransform(const Pose& pose) {
    const auto transform = resolvedPose(pose);
    return {transform.position, transform.rotation};
}

WorldAabb transformedBounds(const items::LocalBounds& local,
                            const PoseTransform& transform) {
    const auto corners = items::item_json::boxCorners(local);
    WorldAabb result;
    result.min = {std::numeric_limits<double>::infinity(),
                  std::numeric_limits<double>::infinity(),
                  std::numeric_limits<double>::infinity()};
    result.max = {-std::numeric_limits<double>::infinity(),
                  -std::numeric_limits<double>::infinity(),
                  -std::numeric_limits<double>::infinity()};
    for (const Vec3d& corner : corners) {
        const Vec3d world =
            transform.origin + rotatePoint(transform.rotation, corner);
        result.min.x = std::min(result.min.x, world.x);
        result.min.y = std::min(result.min.y, world.y);
        result.min.z = std::min(result.min.z, world.z);
        result.max.x = std::max(result.max.x, world.x);
        result.max.y = std::max(result.max.y, world.y);
        result.max.z = std::max(result.max.z, world.z);
    }
    return result;
}

std::vector<Vec3d> partPoints(const items::CollisionPart& part) {
    if (part.shape == items::CollisionShapeKind::Hull && !part.hull.empty())
        return part.hull;
    const bool emptyBox =
        std::all_of(part.box.begin(), part.box.end(), [](const Vec3d& point) {
            return point.x == 0.0 && point.y == 0.0 && point.z == 0.0;
        });
    if (!emptyBox) return std::vector<Vec3d>(part.box.begin(), part.box.end());
    const auto corners = items::item_json::boxCorners(part.bounds);
    return std::vector<Vec3d>(corners.begin(), corners.end());
}

WorldAabb pointsBounds(const std::vector<Vec3d>& points) {
    WorldAabb result;
    result.min = {std::numeric_limits<double>::infinity(),
                  std::numeric_limits<double>::infinity(),
                  std::numeric_limits<double>::infinity()};
    result.max = {-std::numeric_limits<double>::infinity(),
                  -std::numeric_limits<double>::infinity(),
                  -std::numeric_limits<double>::infinity()};
    for (const Vec3d& point : points) {
        result.min.x = std::min(result.min.x, point.x);
        result.min.y = std::min(result.min.y, point.y);
        result.min.z = std::min(result.min.z, point.z);
        result.max.x = std::max(result.max.x, point.x);
        result.max.y = std::max(result.max.y, point.y);
        result.max.z = std::max(result.max.z, point.z);
    }
    return result;
}

std::vector<WorldAabb> collisionBounds(const items::PlaceableDefinition& def,
                                       const PoseTransform& transform,
                                       const WorldAabb& fallback,
                                       const Vec3d& shift = {}) {
    std::vector<WorldAabb> result;
    result.reserve(def.collision.size());
    for (const items::CollisionPart& part : def.collision) {
        std::vector<Vec3d> points = partPoints(part);
        for (Vec3d& point : points) {
            point = transform.origin + shift +
                    rotatePoint(transform.rotation, point);
        }
        if (points.size() >= 3) result.push_back(pointsBounds(points));
    }
    if (result.empty()) result.push_back(fallback);
    return result;
}

bool aabbOverlap(const WorldAabb& a, const WorldAabb& b) {
    return a.min.x + CollisionEpsilon < b.max.x &&
           a.max.x - CollisionEpsilon > b.min.x &&
           a.min.y + CollisionEpsilon < b.max.y &&
           a.max.y - CollisionEpsilon > b.min.y &&
           a.min.z + CollisionEpsilon < b.max.z &&
           a.max.z - CollisionEpsilon > b.min.z;
}

std::optional<bool> terrainCell(const PlacementTerrain& terrain,
                                const WorldWrap& wrap, int64_t x, int64_t y,
                                int64_t z) {
    return terrain.solidAt(wrap.wrapTile(x), y, wrap.wrapTileZ(z));
}

Vec3d recordShift(const PlacedItemRecord& record, const Vec3d& reference,
                  const WorldWrap& wrap) {
    const PoseTransform transform = poseTransform(record.pose);
    const double shiftX = reference.x +
                          wrap.deltaX(transform.origin.x, reference.x) -
                          transform.origin.x;
    const double shiftZ = reference.z +
                          wrap.deltaZ(transform.origin.z, reference.z) -
                          transform.origin.z;
    return {shiftX, 0.0, shiftZ};
}

// Convex polygon overlap by the separating-axis theorem. Both polygons are
// closed and may be given in either winding order.
bool convexOverlap2D(const std::vector<FlatPoint>& a,
                     const std::vector<FlatPoint>& b) {
    if (a.size() < 3 || b.size() < 3) return false;
    const auto separated = [](const std::vector<FlatPoint>& first,
                              const std::vector<FlatPoint>& second) {
        for (std::size_t i = 0; i < first.size(); ++i) {
            const FlatPoint& p = first[i];
            const FlatPoint& q = first[(i + 1) % first.size()];
            const double nx = -(q.y - p.y);
            const double ny = q.x - p.x;
            const double length = std::sqrt(nx * nx + ny * ny);
            if (!(length > 1e-12)) continue;
            const double ux = nx / length;
            const double uy = ny / length;
            double firstMin = std::numeric_limits<double>::infinity();
            double firstMax = -std::numeric_limits<double>::infinity();
            double secondMin = std::numeric_limits<double>::infinity();
            double secondMax = -std::numeric_limits<double>::infinity();
            for (const FlatPoint& point : first) {
                const double value = point.x * ux + point.y * uy;
                firstMin = std::min(firstMin, value);
                firstMax = std::max(firstMax, value);
            }
            for (const FlatPoint& point : second) {
                const double value = point.x * ux + point.y * uy;
                secondMin = std::min(secondMin, value);
                secondMax = std::max(secondMax, value);
            }
            if (firstMax + CollisionEpsilon < secondMin ||
                secondMax + CollisionEpsilon < firstMin)
                return true;
        }
        return false;
    };
    return !separated(a, b) && !separated(b, a);
}

struct PlaneBasis {
    Vec3d u;
    Vec3d v;
};

PlaneBasis planeBasis(const Vec3d& normal) {
    const Vec3d helper =
        std::abs(normal.y) < 0.9 ? Vec3d{0.0, 1.0, 0.0} : Vec3d{1.0, 0.0, 0.0};
    const Vec3d u = normalizedOr(cross(normal, helper), {1.0, 0.0, 0.0});
    const Vec3d v = normalizedOr(cross(normal, u), {0.0, 0.0, 1.0});
    return {u, v};
}

std::vector<FlatPoint> projectPolygon(const std::vector<Vec3d>& points,
                                      const PlaneBasis& basis) {
    std::vector<FlatPoint> result;
    result.reserve(points.size());
    for (const Vec3d& point : points)
        result.push_back({dot(point, basis.u), dot(point, basis.v)});
    return result;
}

bool coplanarOverlap(const std::vector<Vec3d>& a, const std::vector<Vec3d>& b,
                     const Vec3d& normal) {
    const PlaneBasis basis = planeBasis(normal);
    return convexOverlap2D(projectPolygon(a, basis), projectPolygon(b, basis));
}

std::vector<Face> sideFaces(const items::LocalBounds& bounds,
                            const PoseTransform& transform) {
    const Vec3d origin = transform.origin;
    const Rotation& rotation = transform.rotation;
    const auto transformPoint = [&](double x, double y, double z) {
        return origin + rotatePoint(rotation, {x, y, z});
    };
    const double minX = bounds.min.x;
    const double maxX = bounds.max.x;
    const double minY = bounds.min.y;
    const double maxY = bounds.max.y;
    const double minZ = bounds.min.z;
    const double maxZ = bounds.max.z;

    std::vector<Face> result;
    const auto add = [&](std::array<Vec3d, 4> corners, Vec3d localNormal) {
        Face face;
        face.corners = corners;
        face.normal = rotatePoint(rotation, localNormal);
        face.center =
            (corners[0] + corners[1] + corners[2] + corners[3]) * (1.0 / 4.0);
        result.push_back(std::move(face));
    };
    add({transformPoint(minX, minY, minZ), transformPoint(minX, minY, maxZ),
         transformPoint(minX, maxY, maxZ), transformPoint(minX, maxY, minZ)},
        {-1.0, 0.0, 0.0});
    add({transformPoint(maxX, minY, minZ), transformPoint(maxX, minY, maxZ),
         transformPoint(maxX, maxY, maxZ), transformPoint(maxX, maxY, minZ)},
        {1.0, 0.0, 0.0});
    add({transformPoint(minX, minY, minZ), transformPoint(maxX, minY, minZ),
         transformPoint(maxX, maxY, minZ), transformPoint(minX, maxY, minZ)},
        {0.0, 0.0, -1.0});
    add({transformPoint(minX, minY, maxZ), transformPoint(maxX, minY, maxZ),
         transformPoint(maxX, maxY, maxZ), transformPoint(minX, maxY, maxZ)},
        {0.0, 0.0, 1.0});
    return result;
}

std::vector<Vec3d> facePolygon(const Face& face) {
    return {face.corners.begin(), face.corners.end()};
}

SupportProbe terrainFloorSupport(const PlacementTerrain& terrain,
                                 const WorldWrap& wrap,
                                 const WorldAabb& bounds) {
    SupportProbe probe;
    probe.failure = PlacementFailure::UnsupportedFloor;

    const double bottomY = bounds.min.y;
    const int64_t cellY = int64_t(std::floor(bottomY - ContactEpsilon));
    if (std::abs(double(cellY + 1) - bottomY) > SupportTolerance) return probe;

    const Vec3d center = bounds.center();
    const std::optional<bool> solid =
        terrainCell(terrain, wrap, int64_t(std::floor(center.x)), cellY,
                    int64_t(std::floor(center.z)));
    if (!solid) {
        probe.failure = PlacementFailure::TerrainUnloaded;
        return probe;
    }
    if (!*solid) return probe;

    probe.failure = PlacementFailure::None;
    probe.support.kind = items::SupportKind::Floor;
    probe.support.point = {center.x, bottomY, center.z};
    probe.support.normal = {0.0, 1.0, 0.0};
    return probe;
}

SupportProbe terrainWallSupport(const PlacementTerrain& terrain,
                                const WorldWrap& wrap,
                                const items::LocalBounds& local,
                                const PoseTransform& transform) {
    SupportProbe probe;
    probe.failure = PlacementFailure::UnsupportedWall;

    for (const Face& face : sideFaces(local, transform)) {
        if (std::abs(face.normal.y) > 0.25) continue;

        int64_t cellX = 0;
        int64_t cellY = 0;
        int64_t cellZ = 0;
        double boundary = 0.0;
        double plane = 0.0;
        if (std::abs(face.normal.x) >= std::abs(face.normal.z)) {
            const double sign = face.normal.x >= 0.0 ? 1.0 : -1.0;
            cellX = int64_t(std::floor(face.center.x + sign * ContactEpsilon));
            cellY = int64_t(std::floor(face.center.y));
            cellZ = int64_t(std::floor(face.center.z));
            plane = face.center.x;
            boundary = sign > 0.0 ? double(cellX) : double(cellX + 1);
        } else {
            const double sign = face.normal.z >= 0.0 ? 1.0 : -1.0;
            cellX = int64_t(std::floor(face.center.x));
            cellY = int64_t(std::floor(face.center.y));
            cellZ = int64_t(std::floor(face.center.z + sign * ContactEpsilon));
            plane = face.center.z;
            boundary = sign > 0.0 ? double(cellZ) : double(cellZ + 1);
        }
        if (std::abs(plane - boundary) > SupportTolerance) continue;

        const std::optional<bool> solid =
            terrainCell(terrain, wrap, cellX, cellY, cellZ);
        if (!solid) {
            probe.failure = PlacementFailure::TerrainUnloaded;
            continue;
        }
        if (!*solid) continue;

        probe.failure = PlacementFailure::None;
        probe.support.kind = items::SupportKind::Wall;
        probe.support.point = face.center;
        probe.support.normal = face.normal;
        return probe;
    }
    return probe;
}

SupportProbe ceilingSupport(const PlacedItemStore& store,
                            const PlacementTerrain& terrain,
                            const WorldWrap& wrap, const WorldAabb& bounds,
                            const std::set<PlacedItemId>& ignore) {
    SupportProbe probe;
    probe.failure = PlacementFailure::UnsupportedCeiling;

    const double topY = bounds.max.y;
    const int64_t cellY = int64_t(std::floor(topY + ContactEpsilon));
    if (std::abs(double(cellY) - topY) > SupportTolerance) return probe;

    const Vec3d center = bounds.center();
    const int64_t cellX = wrap.wrapTile(int64_t(std::floor(center.x)));
    const int64_t cellZ = wrap.wrapTileZ(int64_t(std::floor(center.z)));

    const std::optional<bool> solid = terrain.solidAt(cellX, cellY, cellZ);
    if (!solid) {
        probe.failure = PlacementFailure::TerrainUnloaded;
    } else if (*solid) {
        probe.failure = PlacementFailure::None;
        probe.support.kind = items::SupportKind::Ceiling;
        probe.support.point = {center.x, topY, center.z};
        probe.support.normal = {0.0, -1.0, 0.0};
        return probe;
    }

    const FullCellSnapshot cells = store.fullCellSnapshot();
    const WorldCell cell{cellX, cellY, cellZ};
    const auto found =
        std::lower_bound(cells.cells.begin(), cells.cells.end(), cell,
                         [](const FullCell& entry, const WorldCell& value) {
                             return entry.cell < value;
                         });
    if (found != cells.cells.end() && found->cell == cell &&
        !ignore.contains(found->owner)) {
        probe.failure = PlacementFailure::None;
        probe.support.kind = items::SupportKind::Ceiling;
        probe.support.supporter = found->owner;
        probe.support.point = {center.x, topY, center.z};
        probe.support.normal = {0.0, -1.0, 0.0};
        return probe;
    }
    return probe;
}

SupportProbe placedFloorSupport(const PlacedItemStore& store,
                                const WorldWrap& wrap, const WorldAabb& bounds,
                                const Vec3d& reference,
                                const std::set<PlacedItemId>& ignore) {
    SupportProbe probe;
    probe.failure = PlacementFailure::UnsupportedFloor;

    WorldAabb query = bounds;
    const double pad = SupportTolerance + CollisionEpsilon;
    query.min.x -= pad;
    query.min.y -= pad;
    query.min.z -= pad;
    query.max.x += pad;
    query.max.y += pad;
    query.max.z += pad;

    const double bottomY = bounds.min.y;
    const Vec3d center = bounds.center();
    const std::vector<Vec3d> itemFootprint = {
        {bounds.min.x, bottomY, bounds.min.z},
        {bounds.max.x, bottomY, bounds.min.z},
        {bounds.max.x, bottomY, bounds.max.z},
        {bounds.min.x, bottomY, bounds.max.z},
    };

    for (PlacedItemId id : store.query(query)) {
        if (ignore.contains(id)) continue;
        const PlacedItemRecord* record = store.find(id);
        if (!record || !record->active()) continue;
        const items::PlaceableDefinition* def = store.placeable(*record);
        if (!def || def->collision.empty()) continue;

        const Vec3d shift = recordShift(*record, reference, wrap);
        const PoseTransform supporter = poseTransform(record->pose);
        PoseTransform shifted = supporter;
        shifted.origin = shifted.origin + shift;

        for (const items::CollisionPart& part : def->collision) {
            for (const items::SupportSurface& surface : part.support_surfaces) {
                if (surface.role != items::SupportRole::Floor) continue;
                if (surface.boundary.size() < 3) continue;

                const Vec3d normal =
                    normalizedOr(rotatePoint(shifted.rotation, surface.normal),
                                 {0.0, 1.0, 0.0});
                if (normal.y < 0.95) continue;

                std::vector<Vec3d> boundary;
                boundary.reserve(surface.boundary.size());
                for (const Vec3d& point : surface.boundary)
                    boundary.push_back(shifted.origin +
                                       rotatePoint(shifted.rotation, point));
                const Vec3d planePoint = boundary.front();

                const Vec3d itemPoint{center.x, bottomY, center.z};
                if (std::abs(dot(normal, itemPoint) - dot(normal, planePoint)) >
                    SupportTolerance)
                    continue;

                const PlaneBasis basis = planeBasis(normal);
                if (!convexOverlap2D(projectPolygon(boundary, basis),
                                     projectPolygon(itemFootprint, basis)))
                    continue;

                probe.failure = PlacementFailure::None;
                probe.support.kind = items::SupportKind::Floor;
                probe.support.supporter = id;
                probe.support.part = part.name;
                probe.support.point = {center.x, bottomY, center.z};
                probe.support.normal = {0.0, 1.0, 0.0};
                return probe;
            }
        }
    }
    return probe;
}

SupportProbe placedWallSupport(const PlacedItemStore& store,
                               const WorldWrap& wrap,
                               const items::LocalBounds& local,
                               const PoseTransform& transform,
                               const WorldAabb& bounds, const Vec3d& reference,
                               const std::set<PlacedItemId>& ignore) {
    SupportProbe probe;
    probe.failure = PlacementFailure::UnsupportedWall;

    WorldAabb query = bounds;
    const double pad = SupportTolerance + CollisionEpsilon;
    query.min.x -= pad;
    query.min.y -= pad;
    query.min.z -= pad;
    query.max.x += pad;
    query.max.y += pad;
    query.max.z += pad;

    const std::vector<Face> faces = sideFaces(local, transform);
    const Vec3d itemCenter = bounds.center();

    for (PlacedItemId id : store.query(query)) {
        if (ignore.contains(id)) continue;
        const PlacedItemRecord* record = store.find(id);
        if (!record || !record->active()) continue;
        const items::PlaceableDefinition* def = store.placeable(*record);
        if (!def || def->collision.empty()) continue;

        const Vec3d shift = recordShift(*record, reference, wrap);
        PoseTransform shifted = poseTransform(record->pose);
        shifted.origin = shifted.origin + shift;

        for (const items::CollisionPart& part : def->collision) {
            for (const items::SupportSurface& surface : part.support_surfaces) {
                if (surface.role != items::SupportRole::Wall) continue;
                if (surface.boundary.size() < 3) continue;

                const Vec3d normal =
                    normalizedOr(rotatePoint(shifted.rotation, surface.normal),
                                 {1.0, 0.0, 0.0});
                if (std::abs(normal.y) > 0.25) continue;

                std::vector<Vec3d> boundary;
                boundary.reserve(surface.boundary.size());
                for (const Vec3d& point : surface.boundary)
                    boundary.push_back(shifted.origin +
                                       rotatePoint(shifted.rotation, point));
                const Vec3d planePoint = boundary.front();

                const double planeOffset = dot(normal, planePoint);
                if (dot(normal, itemCenter - planePoint) <= 0.0) continue;

                for (const Face& face : faces) {
                    if (std::abs(face.normal.y) > 0.25) continue;
                    if (dot(face.normal, normal) > -0.95) continue;
                    if (std::abs(dot(normal, face.center) - planeOffset) >
                        SupportTolerance)
                        continue;

                    std::vector<Vec3d> polygon = facePolygon(face);
                    if (!coplanarOverlap(polygon, boundary, normal)) continue;

                    probe.failure = PlacementFailure::None;
                    probe.support.kind = items::SupportKind::Wall;
                    probe.support.supporter = id;
                    probe.support.part = part.name;
                    probe.support.point = face.center;
                    probe.support.normal = normal;
                    return probe;
                }
            }
        }
    }
    return probe;
}

items::SupportKind surfaceKind(const PlacementSurface& surface) {
    if (surface.role == items::SupportRole::Floor)
        return items::SupportKind::Floor;
    if (surface.role == items::SupportRole::Wall)
        return items::SupportKind::Wall;
    if (surface.normal.y > 0.5) return items::SupportKind::Floor;
    if (surface.normal.y < -0.5) return items::SupportKind::Ceiling;
    return items::SupportKind::Wall;
}

Rotation rotationFromBasis(const Vec3d& x, const Vec3d& y, const Vec3d& z) {
    const double m00 = x.x, m01 = y.x, m02 = z.x;
    const double m10 = x.y, m11 = y.y, m12 = z.y;
    const double m20 = x.z, m21 = y.z, m22 = z.z;
    Rotation result;
    const double trace = m00 + m11 + m22;
    if (trace > 0.0) {
        const double scale = std::sqrt(trace + 1.0) * 2.0;
        result.w = 0.25 * scale;
        result.x = (m21 - m12) / scale;
        result.y = (m02 - m20) / scale;
        result.z = (m10 - m01) / scale;
    } else if (m00 > m11 && m00 > m22) {
        const double scale = std::sqrt(1.0 + m00 - m11 - m22) * 2.0;
        result.w = (m21 - m12) / scale;
        result.x = 0.25 * scale;
        result.y = (m01 + m10) / scale;
        result.z = (m02 + m20) / scale;
    } else if (m11 > m22) {
        const double scale = std::sqrt(1.0 + m11 - m00 - m22) * 2.0;
        result.w = (m02 - m20) / scale;
        result.x = (m01 + m10) / scale;
        result.y = 0.25 * scale;
        result.z = (m12 + m21) / scale;
    } else {
        const double scale = std::sqrt(1.0 + m22 - m00 - m11) * 2.0;
        result.w = (m10 - m01) / scale;
        result.x = (m02 + m20) / scale;
        result.y = (m12 + m21) / scale;
        result.z = 0.25 * scale;
    }
    return normalizedRotation(result);
}

Rotation uprightRotation(double yaw) {
    const double cosine = std::cos(yaw);
    const double sine = std::sin(yaw);
    return rotationFromBasis({cosine, 0.0, -sine}, {0.0, 1.0, 0.0},
                             {sine, 0.0, cosine});
}

Rotation wallRotation(const Vec3d& normal, double yaw) {
    const Vec3d z = normalizedOr(normal, {0.0, 0.0, 1.0});
    const Vec3d up{0.0, 1.0, 0.0};
    Vec3d x = normalizedOr(cross(up, z), {1.0, 0.0, 0.0});
    Vec3d y = normalizedOr(cross(z, x), {0.0, 1.0, 0.0});
    if (yaw != 0.0) {
        const double cosine = std::cos(yaw);
        const double sine = std::sin(yaw);
        const Vec3d rotatedX = x * cosine + y * sine;
        const Vec3d rotatedY = y * cosine - x * sine;
        x = rotatedX;
        y = rotatedY;
    }
    return rotationFromBasis(x, y, z);
}

PlacementFailure terrainOverlap(const PlacementTerrain& terrain,
                                const WorldWrap& wrap,
                                const std::vector<WorldAabb>& parts) {
    bool unknown = false;
    for (const WorldAabb& bounds : parts) {
        const double minX = bounds.min.x + CollisionEpsilon;
        const double minY = bounds.min.y + CollisionEpsilon;
        const double minZ = bounds.min.z + CollisionEpsilon;
        const double maxX = bounds.max.x - CollisionEpsilon;
        const double maxY = bounds.max.y - CollisionEpsilon;
        const double maxZ = bounds.max.z - CollisionEpsilon;
        if (minX >= maxX || minY >= maxY || minZ >= maxZ) continue;

        const int64_t firstX = int64_t(std::floor(minX));
        const int64_t lastX = int64_t(std::floor(maxX));
        const int64_t firstY = int64_t(std::floor(minY));
        const int64_t lastY = int64_t(std::floor(maxY));
        const int64_t firstZ = int64_t(std::floor(minZ));
        const int64_t lastZ = int64_t(std::floor(maxZ));

        for (int64_t x = firstX; x <= lastX; ++x) {
            for (int64_t y = firstY; y <= lastY; ++y) {
                for (int64_t z = firstZ; z <= lastZ; ++z) {
                    const std::optional<bool> solid =
                        terrainCell(terrain, wrap, x, y, z);
                    if (!solid) {
                        unknown = true;
                        continue;
                    }
                    if (*solid) return PlacementFailure::TerrainOverlap;
                }
            }
        }
    }
    return unknown ? PlacementFailure::TerrainUnloaded : PlacementFailure::None;
}

PlacementFailure itemOverlap(const PlacedItemStore& store,
                             const std::vector<WorldAabb>& candidate,
                             const WorldAabb& bounds) {
    const Vec3d center = bounds.center();

    for (PlacedItemId id : store.query(bounds)) {
        const PlacedItemRecord* record = store.find(id);
        if (!record) continue;

        const WorldAabb* fallback = nullptr;
        const auto saved = store.worldBounds(id);
        if (saved) fallback = &*saved;
        if (!fallback) continue;

        const Vec3d shift = recordShift(*record, center, store.worldWrap());
        WorldAabb shifted = *fallback;
        shifted.min = shifted.min + shift;
        shifted.max = shifted.max + shift;

        std::vector<WorldAabb> other;
        const items::PlaceableDefinition* otherDef = store.placeable(*record);
        if (record->active() && otherDef) {
            const PoseTransform otherTransform = poseTransform(record->pose);
            other = collisionBounds(*otherDef, otherTransform, shifted, shift);
        }
        if (other.empty()) other.push_back(shifted);

        for (const WorldAabb& a : candidate)
            for (const WorldAabb& b : other)
                if (aabbOverlap(a, b)) return PlacementFailure::ItemOverlap;
    }
    return PlacementFailure::None;
}

}  // namespace

const char* placementFailureText(PlacementFailure failure) {
    switch (failure) {
        case PlacementFailure::None:
            return "placement is valid";
        case PlacementFailure::UnknownDefinition:
            return "cannot place an unknown or invalid item definition";
        case PlacementFailure::UnresolvedBounds:
            return "item bounds are not resolved; import its model first";
        case PlacementFailure::PlacementModeMismatch:
            return "the pose placement mode does not match the definition";
        case PlacementFailure::InvalidPose:
            return "the placement pose is invalid";
        case PlacementFailure::MissingItem:
            return "a completed placed item needs a unique item id";
        case PlacementFailure::TerrainOverlap:
            return "placement collides with terrain";
        case PlacementFailure::ItemOverlap:
            return "placement overlaps another placed item";
        case PlacementFailure::TerrainUnloaded:
            return "placement needs terrain that is not resident";
        case PlacementFailure::LiquidDisplacement:
            return "a full-cell item cannot displace existing liquid";
        case PlacementFailure::UnsupportedFloor:
            return "placement has no suitable floor support";
        case PlacementFailure::UnsupportedWall:
            return "placement is not attached to a suitable wall";
        case PlacementFailure::UnsupportedCeiling:
            return "placement has no suitable ceiling support";
        case PlacementFailure::SupportCycle:
            return "support attachment would create a cycle";
        case PlacementFailure::WorldChanged:
            return "the world changed while placement was previewed";
        case PlacementFailure::StoreRejected:
            return "the placed store rejected the record";
    }
    return "unknown placement failure";
}

std::optional<Pose> alignToSurface(const items::ItemDefinition& item,
                                   const PlacementSurface& surface,
                                   double yaw_radians, std::string* error) {
    if (!item.placeable) {
        fail(error, "item has no placeable definition");
        return std::nullopt;
    }
    if (!item.placeable->bounds) {
        fail(error, "item bounds are not resolved; import its model first");
        return std::nullopt;
    }
    if (!std::isfinite(yaw_radians) || !finite(surface.point) ||
        !finite(surface.normal)) {
        fail(error, "placement surface values must be finite");
        return std::nullopt;
    }
    const double normalLength = std::sqrt(dot(surface.normal, surface.normal));
    if (!(normalLength > 1e-12)) {
        fail(error, "placement surface normal must be non-zero");
        return std::nullopt;
    }

    const items::LocalBounds& local = *item.placeable->bounds;
    const items::SupportKind kind = surfaceKind(surface);
    Rotation rotation;
    if (kind == items::SupportKind::Wall) {
        rotation = wallRotation(surface.normal, yaw_radians);
    } else {
        rotation = uprightRotation(yaw_radians);
    }

    Vec3d anchor{};
    if (kind == items::SupportKind::Wall) {
        anchor = {(local.min.x + local.max.x) * 0.5,
                  (local.min.y + local.max.y) * 0.5, local.min.z};
    } else if (kind == items::SupportKind::Ceiling) {
        anchor = {(local.min.x + local.max.x) * 0.5, local.max.y,
                  (local.min.z + local.max.z) * 0.5};
    } else {
        anchor = {(local.min.x + local.max.x) * 0.5, local.min.y,
                  (local.min.z + local.max.z) * 0.5};
    }

    if (item.placeable->mode == items::PlacementMode::Snapped) {
        const auto turns =
            std::llround(std::fmod(yaw_radians, 2 * Pi) / (Pi * .5));
        const auto yaw = uint8_t((turns % 4 + 4) % 4);
        Vec3d point = surface.point;
        const bool centerOnTile = item.placeable->full_cells.empty() &&
                                  kind != items::SupportKind::Wall;
        if (centerOnTile) {
            point.x = (surface.terrain_tile ? double(surface.terrain_tile->x)
                                            : std::floor(point.x)) +
                      .5;
            point.z = (surface.terrain_tile ? double(surface.terrain_tile->z)
                                            : std::floor(point.z)) +
                      .5;
        }
        const auto placementRotation =
            kind == items::SupportKind::Wall ? rotation : yawRotation(yaw);
        const auto position = point - rotatePoint(placementRotation, anchor);
        const auto snapHorizontal = [centerOnTile](double coordinate) {
            return centerOnTile ? std::round(coordinate * 2) * .5
                                : std::round(coordinate);
        };
        const double x = snapHorizontal(position.x);
        const double z = snapHorizontal(position.z);
        auto pose = Pose::anchored(int64_t(std::floor(x)),
                                   int64_t(std::llround(position.y)),
                                   int64_t(std::floor(z)), yaw);
        pose.snapped.halfSteps = uint8_t((x != std::floor(x) ? 1 : 0) |
                                         (z != std::floor(z) ? 2 : 0));
        if (error) error->clear();
        return pose;
    }

    if (error) error->clear();
    return Pose::freeAt(surface.point - rotatePoint(rotation, anchor),
                        rotation);
}

RecordSupport checkRecordSupport(const PlacedItemStore& store,
                                 const PlacementTerrain& terrain,
                                 const PlacedItemRecord& record) {
    RecordSupport result;
    const items::ItemRegistry* registry = store.registry();
    const items::ItemDefinition* definition =
        registry ? registry->find(record.definition) : nullptr;
    if (!definition || !definition->valid || !definition->placeable) {
        result.failure = PlacementFailure::UnknownDefinition;
        return result;
    }
    if (!definition->placeable->bounds) {
        result.failure = PlacementFailure::UnresolvedBounds;
        return result;
    }
    if (definition->placeable->mode != record.pose.mode) {
        result.failure = PlacementFailure::PlacementModeMismatch;
        return result;
    }
    if (!poseProblem(record.pose).empty()) {
        result.failure = PlacementFailure::InvalidPose;
        return result;
    }

    const items::PlaceableDefinition& placeable = *definition->placeable;
    const PoseTransform transform = poseTransform(record.pose);
    const WorldAabb bounds = transformedBounds(*placeable.bounds, transform);
    if (!bounds.valid()) {
        result.failure = PlacementFailure::InvalidPose;
        return result;
    }

    // A record's own support surfaces and full cells cannot support it.
    const std::set<PlacedItemId> ignore{record.id};
    const Vec3d reference = bounds.center();
    PlacementSupport support;
    for (const items::SupportRequirement& requirement : placeable.support) {
        SupportProbe probe;
        switch (requirement.kind) {
            case items::SupportKind::None:
                continue;
            case items::SupportKind::Floor:
                probe = terrainFloorSupport(terrain, store.worldWrap(), bounds);
                if (probe.failure != PlacementFailure::None) {
                    const SupportProbe placed = placedFloorSupport(
                        store, store.worldWrap(), bounds, reference, ignore);
                    if (placed.failure == PlacementFailure::None)
                        probe = placed;
                }
                break;
            case items::SupportKind::Wall:
                probe = terrainWallSupport(terrain, store.worldWrap(),
                                           *placeable.bounds, transform);
                if (probe.failure != PlacementFailure::None) {
                    const SupportProbe placed = placedWallSupport(
                        store, store.worldWrap(), *placeable.bounds, transform,
                        bounds, reference, ignore);
                    if (placed.failure == PlacementFailure::None)
                        probe = placed;
                }
                break;
            case items::SupportKind::Ceiling:
                probe = ceilingSupport(store, terrain, store.worldWrap(),
                                       bounds, ignore);
                break;
        }
        if (probe.failure != PlacementFailure::None) {
            result.failure = probe.failure;
            result.support = support;
            return result;
        }
        if (probe.support.supporter != 0 && support.supporter == 0)
            support = probe.support;
        else if (support.kind == items::SupportKind::None)
            support = probe.support;
    }

    result.supported = true;
    result.failure = PlacementFailure::None;
    result.support = support;
    return result;
}

static PlacementResult validatePlacement(const PlacedItemStore& store,
                                         const PlacementTerrain& terrain,
                                         const PlacementRequest& request,
                                         bool requireItem) {
    PlacementResult result;
    result.store_revision = store.revision();
    result.terrain_revision = terrain.revision();
    result.pose = request.pose;

    const items::ItemRegistry* registry = store.registry();
    const items::ItemDefinition* definition =
        registry ? registry->find(request.definition) : nullptr;
    if (!definition || !definition->valid || !definition->placeable) {
        result.failure = PlacementFailure::UnknownDefinition;
        result.reason = placementFailureText(result.failure);
        return result;
    }
    if (!definition->placeable->bounds) {
        result.failure = PlacementFailure::UnresolvedBounds;
        result.reason = placementFailureText(result.failure);
        return result;
    }
    if (definition->placeable->mode != request.pose.mode) {
        result.failure = PlacementFailure::PlacementModeMismatch;
        result.reason = placementFailureText(result.failure);
        return result;
    }
    const std::string poseError = poseProblem(request.pose);
    if (!poseError.empty()) {
        result.failure = PlacementFailure::InvalidPose;
        result.reason = poseError;
        return result;
    }
    if (requireItem && request.phase == ConstructionPhase::Complete &&
        request.item == 0) {
        result.failure = PlacementFailure::MissingItem;
        result.reason = placementFailureText(result.failure);
        return result;
    }

    result.pose = canonicalPose(request.pose, store.worldWrap());
    const PoseTransform transform = poseTransform(result.pose);
    result.world_bounds =
        transformedBounds(*definition->placeable->bounds, transform);
    if (!result.world_bounds.valid()) {
        result.failure = PlacementFailure::InvalidPose;
        result.reason = "placement bounds are empty or invalid";
        return result;
    }

    if (request.phase == ConstructionPhase::Complete) {
        for (const WorldCell& cell : fullCellWorldCells(
                 *definition->placeable, result.pose, store.worldWrap())) {
            const std::optional<bool> liquid =
                terrain.liquidAt(cell.x, cell.y, cell.z);
            if (!liquid) {
                result.failure = PlacementFailure::TerrainUnloaded;
                result.reason = placementFailureText(result.failure);
                return result;
            }
            if (*liquid) {
                result.failure = PlacementFailure::LiquidDisplacement;
                result.reason = placementFailureText(result.failure);
                return result;
            }
        }
    }

    const std::vector<WorldAabb> collisionParts =
        collisionBounds(*definition->placeable, transform, result.world_bounds);
    const PlacementFailure collision =
        terrainOverlap(terrain, store.worldWrap(), collisionParts);
    if (collision != PlacementFailure::None) {
        result.failure = collision;
        result.reason = placementFailureText(collision);
        return result;
    }
    const PlacementFailure overlap =
        itemOverlap(store, collisionParts, result.world_bounds);
    if (overlap != PlacementFailure::None) {
        result.failure = overlap;
        result.reason = placementFailureText(overlap);
        return result;
    }

    const items::PlaceableDefinition& placeable = *definition->placeable;
    const Vec3d reference = result.world_bounds.center();
    const std::set<PlacedItemId> noIgnore;
    PlacementSupport support;
    for (const items::SupportRequirement& requirement : placeable.support) {
        SupportProbe probe;
        switch (requirement.kind) {
            case items::SupportKind::None:
                continue;
            case items::SupportKind::Floor:
                probe = terrainFloorSupport(terrain, store.worldWrap(),
                                            result.world_bounds);
                if (probe.failure != PlacementFailure::None) {
                    const SupportProbe placed = placedFloorSupport(
                        store, store.worldWrap(), result.world_bounds,
                        reference, noIgnore);
                    if (placed.failure == PlacementFailure::None)
                        probe = placed;
                }
                break;
            case items::SupportKind::Wall:
                probe = terrainWallSupport(terrain, store.worldWrap(),
                                           *placeable.bounds, transform);
                if (probe.failure != PlacementFailure::None) {
                    const SupportProbe placed = placedWallSupport(
                        store, store.worldWrap(), *placeable.bounds, transform,
                        result.world_bounds, reference, noIgnore);
                    if (placed.failure == PlacementFailure::None)
                        probe = placed;
                }
                break;
            case items::SupportKind::Ceiling:
                probe = ceilingSupport(store, terrain, store.worldWrap(),
                                       result.world_bounds, noIgnore);
                break;
        }
        if (probe.failure != PlacementFailure::None) {
            result.failure = probe.failure;
            result.reason = placementFailureText(probe.failure);
            return result;
        }
        if (probe.support.supporter != 0 && support.supporter == 0)
            support = probe.support;
        else if (support.kind == items::SupportKind::None)
            support = probe.support;
    }

    result.support = support;
    result.valid = true;
    result.failure = PlacementFailure::None;
    result.reason = placementFailureText(PlacementFailure::None);
    return result;
}

PlacementResult previewPlacement(const PlacedItemStore& store,
                                 const PlacementTerrain& terrain,
                                 const PlacementRequest& request) {
    return validatePlacement(store, terrain, request, true);
}

PlacementResult previewNewPlacement(const PlacedItemStore& store,
                                    const PlacementTerrain& terrain,
                                    const PlacementRequest& request) {
    return validatePlacement(store, terrain, request, false);
}

PlacementResult commitPlacement(PlacedItemStore& store,
                                const PlacementTerrain& terrain,
                                const PlacementRequest& request,
                                std::string* error) {
    if (error) error->clear();
    PlacementResult result = previewPlacement(store, terrain, request);
    if (!result.valid) {
        if (error) *error = result.reason;
        return result;
    }
    if (result.store_revision != store.revision() ||
        result.terrain_revision != terrain.revision()) {
        result.valid = false;
        result.failure = PlacementFailure::WorldChanged;
        result.reason = placementFailureText(result.failure);
        if (error) *error = result.reason;
        return result;
    }

    PlacedItemInit init;
    init.definition = request.definition;
    init.item = request.item;
    init.pose = result.pose;
    init.owner = request.owner;
    init.phase = request.phase;
    init.construction = request.construction;
    init.support = result.support.supporter;
    init.support_part = result.support.part;
    init.composite = request.composite;
    init.composite_part = request.composite_part;

    std::string createError;
    const PlacedItemId id = store.create(std::move(init), &createError);
    if (id == 0) {
        result.valid = false;
        result.failure = PlacementFailure::StoreRejected;
        result.reason = createError.empty()
                            ? placementFailureText(result.failure)
                            : createError;
        if (error) *error = result.reason;
        return result;
    }

    result.id = id;
    if (error) error->clear();
    return result;
}

}  // namespace anym::placeables
