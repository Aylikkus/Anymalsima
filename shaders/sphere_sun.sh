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

#endif
