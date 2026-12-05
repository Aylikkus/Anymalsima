#pragma once

#include <memory>
#include <optional>

#include "core/geometry.hpp"

class ChunkManager;

// Upright, kinematic debug walker. Coordinates refer to the center of its feet.
//
// The collision body is a JPH::CharacterVirtual driven through the headless
// physics target; the world cells become disposable static colliders built
// from immutable ChunkManager snapshots.
class GroundedProbe {
   public:
    static constexpr float Radius = .25f;
    static constexpr float Height = 1.7f;
    static constexpr float EyeHeight = 1.55f;
    static constexpr float Gravity = 20.f;
    static constexpr float TerminalSpeed = 25.f;

    static std::optional<GroundedProbe> spawn(ChunkManager& chunks, Vec3d from);
    ~GroundedProbe();
    GroundedProbe(const GroundedProbe&);
    GroundedProbe& operator=(const GroundedProbe&);
    GroundedProbe(GroundedProbe&&) noexcept;
    GroundedProbe& operator=(GroundedProbe&&) noexcept;

    void update(ChunkManager& chunks, Vec2 velocity, float dt);
    // Double-precision feet position for the camera: a float at x = 250000
    // is quantized to 1.5 cm, which becomes visible camera stutter.
    Vec3d feetD() const;
    Vec3 feet() const;
    bool grounded() const;

   private:
    GroundedProbe();
    struct Impl;
    std::unique_ptr<Impl> impl;
};
