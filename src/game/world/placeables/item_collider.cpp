#include "world/placeables/item_collider.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <optional>
#include <utility>
#include <vector>

namespace anym::placeables {
namespace {

struct Plane {
    Vec3d normal{};
    double offset = 0.0;
};

struct Face {
    int a = 0;
    int b = 0;
    int c = 0;
    Vec3d normal{};
    double offset = 0.0;
};

double dot(const Vec3d& a, const Vec3d& b) {
    return a.x * b.x + a.y * b.y + a.z * b.z;
}

Vec3d subtract(const Vec3d& a, const Vec3d& b) {
    return {a.x - b.x, a.y - b.y, a.z - b.z};
}

Vec3d cross(const Vec3d& a, const Vec3d& b) {
    return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z,
            a.x * b.y - a.y * b.x};
}

double length(const Vec3d& value) { return std::sqrt(dot(value, value)); }

Vec3d normalizedOr(const Vec3d& value, const Vec3d& fallback) {
    const double size = length(value);
    if (!(size > 1e-12)) return fallback;
    return value * (1.0 / size);
}

double extent(const std::vector<Vec3d>& points) {
    if (points.empty()) return 1.0;
    Vec3d minimum = points.front();
    Vec3d maximum = points.front();
    for (const Vec3d& point : points) {
        minimum.x = std::min(minimum.x, point.x);
        minimum.y = std::min(minimum.y, point.y);
        minimum.z = std::min(minimum.z, point.z);
        maximum.x = std::max(maximum.x, point.x);
        maximum.y = std::max(maximum.y, point.y);
        maximum.z = std::max(maximum.z, point.z);
    }
    return std::max({1.0, maximum.x - minimum.x, maximum.y - minimum.y,
                     maximum.z - minimum.z});
}

std::vector<Vec3d> uniquePoints(const std::vector<Vec3d>& input,
                                double tolerance) {
    std::vector<Vec3d> result;
    result.reserve(input.size());
    const double squared = tolerance * tolerance;
    for (const Vec3d& point : input) {
        bool duplicate = false;
        for (const Vec3d& existing : result) {
            const Vec3d difference = subtract(point, existing);
            if (dot(difference, difference) <= squared) {
                duplicate = true;
                break;
            }
        }
        if (!duplicate) result.push_back(point);
    }
    return result;
}

// Adds one triangular face, orienting it so `inside` lies behind the plane.
bool addFace(std::vector<Face>& faces, const std::vector<Vec3d>& points, int a,
             int b, int c, const Vec3d& inside, double tolerance) {
    Vec3d normal =
        cross(subtract(points[b], points[a]), subtract(points[c], points[a]));
    const double size = length(normal);
    if (!(size > tolerance)) return false;
    normal = normal * (1.0 / size);
    if (dot(normal, subtract(inside, points[a])) > 0.0) {
        std::swap(b, c);
        normal = normal * -1.0;
    }
    faces.push_back({a, b, c, normal, dot(normal, points[a])});
    return true;
}

// Incremental convex hull returning one supporting plane per hull facet. The
// point counts come from authored colliders, so the per-query cost is small
// and the result is exact for boxes, cylinders and other convex helpers.
std::vector<Plane> convexPlanes(const std::vector<Vec3d>& input) {
    const double scale = extent(input);
    const double tolerance = 1e-9 * scale;
    const std::vector<Vec3d> points = uniquePoints(input, tolerance * 4.0);
    if (points.size() < 4) return {};

    const auto squaredDistance = [](const Vec3d& a, const Vec3d& b) {
        const Vec3d difference = subtract(a, b);
        return dot(difference, difference);
    };

    int first = 0;
    for (std::size_t i = 1; i < points.size(); ++i) {
        if (points[i].x < points[first].x ||
            (points[i].x == points[first].x && points[i].y < points[first].y))
            first = int(i);
    }
    int second = -1;
    double best = -1.0;
    for (std::size_t i = 0; i < points.size(); ++i) {
        if (int(i) == first) continue;
        const double distance = squaredDistance(points[i], points[first]);
        if (distance > best) {
            best = distance;
            second = int(i);
        }
    }
    if (second < 0 || best <= tolerance * tolerance) return {};

    const Vec3d line = subtract(points[second], points[first]);
    int third = -1;
    best = -1.0;
    for (std::size_t i = 0; i < points.size(); ++i) {
        if (int(i) == first || int(i) == second) continue;
        const Vec3d offset = subtract(points[i], points[first]);
        const Vec3d perpendicular = cross(line, offset);
        const double distance = dot(perpendicular, perpendicular);
        if (distance > best) {
            best = distance;
            third = int(i);
        }
    }
    if (third < 0 || best <= tolerance * tolerance) return {};

    const Vec3d planeNormal = normalizedOr(
        cross(line, subtract(points[third], points[first])), {0.0, 1.0, 0.0});
    int fourth = -1;
    best = -1.0;
    for (std::size_t i = 0; i < points.size(); ++i) {
        if (int(i) == first || int(i) == second || int(i) == third) continue;
        const double distance =
            std::abs(dot(planeNormal, subtract(points[i], points[first])));
        if (distance > best) {
            best = distance;
            fourth = int(i);
        }
    }
    if (fourth < 0 || best <= tolerance) return {};

    const Vec3d inside =
        (points[first] + points[second] + points[third] + points[fourth]) *
        (1.0 / 4.0);
    std::vector<Face> faces;
    faces.reserve(16);
    addFace(faces, points, first, second, third, inside, tolerance);
    addFace(faces, points, first, fourth, second, inside, tolerance);
    addFace(faces, points, second, fourth, third, inside, tolerance);
    addFace(faces, points, third, fourth, first, inside, tolerance);
    if (faces.size() < 4) return {};

    std::vector<int> vertices = {first, second, third, fourth};
    std::vector<bool> used(points.size(), false);
    for (int index : vertices) used[std::size_t(index)] = true;

    for (std::size_t index = 0; index < points.size(); ++index) {
        if (used[index]) continue;
        const Vec3d& point = points[index];
        std::vector<bool> visible(faces.size(), false);
        bool any = false;
        for (std::size_t i = 0; i < faces.size(); ++i) {
            if (dot(faces[i].normal, subtract(point, points[faces[i].a])) >
                tolerance) {
                visible[i] = true;
                any = true;
            }
        }
        if (!any) continue;

        std::vector<std::pair<int, int>> horizon;
        const auto addEdge = [&](int a, int b) {
            for (auto it = horizon.begin(); it != horizon.end(); ++it) {
                if (it->first == b && it->second == a) {
                    horizon.erase(it);
                    return;
                }
            }
            horizon.emplace_back(a, b);
        };
        for (std::size_t i = 0; i < faces.size(); ++i) {
            if (!visible[i]) continue;
            addEdge(faces[i].a, faces[i].b);
            addEdge(faces[i].b, faces[i].c);
            addEdge(faces[i].c, faces[i].a);
        }

        std::vector<Face> kept;
        kept.reserve(faces.size() + horizon.size());
        for (std::size_t i = 0; i < faces.size(); ++i)
            if (!visible[i]) kept.push_back(faces[i]);
        faces = std::move(kept);
        for (const auto& [a, b] : horizon)
            addFace(faces, points, a, b, int(index), inside, tolerance);
    }

    std::vector<Plane> planes;
    planes.reserve(faces.size());
    for (const Face& face : faces) {
        bool duplicate = false;
        for (const Plane& plane : planes) {
            if (dot(plane.normal, face.normal) > 0.999999 &&
                std::abs(plane.offset - face.offset) <= tolerance * 8.0) {
                duplicate = true;
                break;
            }
        }
        if (!duplicate) planes.push_back({face.normal, face.offset});
    }
    return planes;
}

std::optional<ItemLocalRayHit> intersectPlanes(const std::vector<Plane>& planes,
                                               const Vec3d& origin,
                                               const Vec3d& direction,
                                               double maxDistance) {
    constexpr double parallel = 1e-12;
    double entry = -std::numeric_limits<double>::infinity();
    double exit = std::numeric_limits<double>::infinity();
    Vec3d entryNormal{};

    for (const Plane& plane : planes) {
        const double denominator = dot(plane.normal, direction);
        const double distance = dot(plane.normal, origin) - plane.offset;
        if (std::abs(denominator) <= parallel) {
            if (distance > 1e-7) return std::nullopt;
            continue;
        }
        const double t = -distance / denominator;
        if (denominator < 0.0) {
            if (t > entry) {
                entry = t;
                entryNormal = plane.normal;
            }
        } else if (t < exit) {
            exit = t;
        }
    }

    if (!(entry <= exit + 1e-7) || exit < 0.0) return std::nullopt;

    ItemLocalRayHit hit;
    if (entry <= 0.0) {
        hit.distance = 0.0;
        hit.point = origin;
        hit.normal = direction * -1.0;
        return hit;
    }
    if (entry > maxDistance) return std::nullopt;
    hit.distance = entry;
    hit.point = origin + direction * entry;
    hit.normal = entryNormal;
    return hit;
}

std::vector<Vec3d> polygonPoints(const items::SupportSurface& surface) {
    return surface.boundary;
}

bool pointInPolygon(const std::vector<Vec3d>& boundary, const Vec3d& normal,
                    const Vec3d& point) {
    if (boundary.size() < 3) return false;
    const Vec3d helper =
        std::abs(normal.y) < 0.9 ? Vec3d{0.0, 1.0, 0.0} : Vec3d{1.0, 0.0, 0.0};
    const Vec3d u = normalizedOr(cross(normal, helper), {1.0, 0.0, 0.0});
    const Vec3d v = normalizedOr(cross(normal, u), {0.0, 0.0, 1.0});
    const auto project = [&](const Vec3d& value) {
        return std::pair<double, double>{dot(value, u), dot(value, v)};
    };
    const auto [px, py] = project(point);
    bool positive = false;
    bool negative = false;
    for (std::size_t i = 0; i < boundary.size(); ++i) {
        const auto [ax, ay] = project(boundary[i]);
        const auto [bx, by] = project(boundary[(i + 1) % boundary.size()]);
        const double side = (bx - ax) * (py - ay) - (by - ay) * (px - ax);
        if (side > 1e-9) positive = true;
        if (side < -1e-9) negative = true;
        if (positive && negative) return false;
    }
    return true;
}

items::SupportRole supportRoleAt(const items::CollisionPart& part,
                                 const ItemLocalRayHit& hit) {
    for (const items::SupportSurface& surface : part.support_surfaces) {
        if (surface.boundary.size() < 3) continue;
        if (std::abs(dot(surface.normal, hit.point) - surface.offset) > 1e-3)
            continue;
        if (!pointInPolygon(polygonPoints(surface), surface.normal, hit.point))
            continue;
        return surface.role;
    }
    if (part.support == items::SupportRole::Floor && hit.normal.y > 0.95)
        return part.support;
    if (part.support == items::SupportRole::Wall &&
        std::abs(hit.normal.y) < 0.25)
        return part.support;
    return items::SupportRole::None;
}

}  // namespace

std::vector<Vec3d> collisionPartPoints(const items::CollisionPart& part) {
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

std::optional<ItemLocalRayHit> raycastCollisionPart(
    const items::CollisionPart& part, const Vec3d& origin,
    const Vec3d& direction, double maxDistance) {
    if (!(maxDistance > 0.0)) return std::nullopt;
    const std::vector<Vec3d> points = collisionPartPoints(part);
    if (points.size() < 4) return std::nullopt;
    const std::vector<Plane> planes = convexPlanes(points);
    if (planes.empty()) return std::nullopt;
    std::optional<ItemLocalRayHit> hit =
        intersectPlanes(planes, origin, direction, maxDistance);
    if (!hit) return std::nullopt;
    hit->role = supportRoleAt(part, *hit);
    return hit;
}

}  // namespace anym::placeables
