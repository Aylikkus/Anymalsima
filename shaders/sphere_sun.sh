// Normalized square-domain octahedral projection and the spherical sun in the
// canonical atlas tangent frame. This mirrors sphere_octahedral.cpp so a
// distant terrain vertex can evaluate its own daylight instead of holding the
// value sampled at the centre of a large LOD patch. Include after
// <bgfx_shader.sh>.
#ifndef ANYM_SPHERE_SUN_SH
#define ANYM_SPHERE_SUN_SH

// Unit sphere direction (+Y north) of a canonical atlas point.
vec3 sphereDirectionFromAtlas(vec2 atlas, float size)
{
    if (size <= 0.0) return vec3(0.0, 1.0, 0.0);
    vec2 uv = 2.0 * atlas / size - vec2_splat(1.0);
    float s = abs(uv.x) + abs(uv.y);
    float h = 1.0 - s;
    if (h >= 0.0) return normalize(vec3(uv.x, h, uv.y));
    // Southern outer triangles fold both coordinates from the original uv.
    vec3 q = vec3((1.0 - abs(uv.y)) * (uv.x < 0.0 ? -1.0 : 1.0),
                  h,
                  (1.0 - abs(uv.x)) * (uv.y < 0.0 ? -1.0 : 1.0));
    return normalize(q);
}

// `sun` is the global sun in the sphere frame; the result is the same
// direction expressed in the chart tangent frame (x = atlas +X, y = radial
// up, z = atlas +Z). Gram-Schmidt matches sphere_octahedral::tangentFrame.
vec3 sphereSunInAtlasFrame(vec3 sun, vec2 atlas, float size)
{
    if (size <= 0.0) return sun;
    const float eps = 0.5;
    vec3 n = sphereDirectionFromAtlas(atlas, size);
    vec3 fx = sphereDirectionFromAtlas(atlas + vec2(eps, 0.0), size)
            - sphereDirectionFromAtlas(atlas - vec2(eps, 0.0), size);
    fx -= n * dot(fx, n);
    float lx = dot(fx, fx);
    fx = lx > 1e-12 ? fx * inversesqrt(lx) : vec3(1.0, 0.0, 0.0);
    vec3 fz = sphereDirectionFromAtlas(atlas + vec2(0.0, eps), size)
            - sphereDirectionFromAtlas(atlas - vec2(0.0, eps), size);
    fz -= n * dot(fz, n);
    fz -= fx * dot(fz, fx);
    float lz = dot(fz, fz);
    vec3 fallback = abs(n.x) < 0.9 ? vec3(1.0, 0.0, 0.0)
                                   : vec3(0.0, 1.0, 0.0);
    fz = lz > 1e-12 ? fz * inversesqrt(lz) : normalize(cross(n, fallback));
    return normalize(vec3(dot(sun, fx), dot(sun, n), dot(sun, fz)));
}

// Canonical atlas point and image turn of a signed unwrapped chart point.
// xy = canonical atlas position, z = 1 for a Rotate180 image. Mirrors
// SurfaceTopology::canonicalPoint: the closed square [0,size]^2 stays an
// identity image, and other blocks use the joint (blockX + blockZ) parity.
vec3 sphereCanonicalAtlas(vec2 signedPoint, float size)
{
    if (size <= 0.0) return vec3(signedPoint, 0.0);
    if (signedPoint.x >= 0.0 && signedPoint.x <= size &&
        signedPoint.y >= 0.0 && signedPoint.y <= size)
        return vec3(signedPoint, 0.0);
    vec2 block = floor(signedPoint / size);
    vec2 local = signedPoint - block * size;
    float turn = mod(block.x + block.y, 2.0) > 0.5 ? 1.0 : 0.0;
    vec2 canonical = turn > 0.5 ? vec2(size - local.x, size - local.y) : local;
    return vec3(canonical, turn);
}

// Local sun for an instanced/mesh draw whose normals are already in the
// image's drawn frame. A Rotate180 image turns the instance with the chart,
// so turn the canonical-frame sun by the same 180 degrees; the dot product
// then matches the canonical chunk sun on either side of a seam.
vec3 sphereSunForSignedPoint(vec3 sun, vec2 signedPoint, float size)
{
    vec3 canonical = sphereCanonicalAtlas(signedPoint, size);
    vec3 local = sphereSunInAtlasFrame(sun, canonical.xy, size);
    return canonical.z > 0.5 ? vec3(-local.x, local.y, -local.z) : local;
}

#endif
