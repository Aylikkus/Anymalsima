$input a_position, a_normal, a_texcoord0, a_texcoord1, a_color0, a_color1, i_data0, i_data1, i_data2, i_data3, i_data4
$output v_position, v_normal, v_uv, v_params, v_color0, v_color1, v_light, v_ground, v_fade, v_tint, v_sky_exposure

#include <bgfx_shader.sh>
#include "../sky_colors.sh"
#include "../sphere_sun.sh"
#include "../torus_sun.sh"

// Instanced plants (FloraRenderer, FloraMeshBuilder; FoliageVertex in
// engine/render/vertex.hpp). The world view is camera-relative, so each
// instance holds its base position relative to the eye.
//   i_data0: xyz = base relative to the eye, w = yaw (radians)
//   i_data1: xyz = scale, w = seed in [0, 1)
//   i_data2: rgb = ground colour under the plant, w = withering 0..1
//   i_data3: x = direct sky light, y = block light, an exact integer
//            (base * 16 + crown) * 65536 + Co * 256 + Cg (foliage_light::pack:
//            4-bit levels near the ground and in the crown, plants use the
//            same level twice; chroma bytes as in light volumes, 128 =
//            white), z = fade distance, w = fade-in distance (0: none; far
//            tree billboards)
//   i_data4: x = diffuse sky exposure (0..1, from SkyDiffuseMap)
// a_texcoord0: uv, texture layer (-1 untextured), height 0 root .. 1 top.
// a_texcoord1: translucency, hue jitter, value jitter, normal mode.
// Signed eye position (XZ is not reduced modulo the surface repeat): it
// reconstructs each instance's signed world point for wind and local sun.
uniform vec4 u_world_eye;
// x = time (s), y = wind strength, z = 1: tree crowns (TreeRenderer):
// a_texcoord0.w is then the wind weight (0 trunk .. 1 outer crown) and
// positions span the whole tree, so sway does not grow with height.
uniform vec4 u_foliage;
// x = world width in tiles, y = 1 sphere / 2 torus (LightRenderer).
uniform vec4 u_sphere_sun;

vec3 yawRotate(vec3 v, float c, float s)
{
    return vec3(c * v.x + s * v.z, v.y, -s * v.x + c * v.z);
}

void main()
{
    float c = cos(i_data0.w), s = sin(i_data0.w);
    vec3 local = yawRotate(a_position * i_data1.xyz, c, s);
    // Wind: tips sway most; each plant has its own phase, and a slow gust
    // wave travels across the world.
    float height = a_texcoord0.w;
    vec3 world = i_data0.xyz + u_world_eye.xyz;
    // The gust lattice must not use the signed chart position: a seam rebase
    // reflects that position, so every crown would jump to another sway phase
    // at the same instant. Use the canonical atlas point on a sphere. The
    // lattice repeats every 128 tiles, so reduce to that period to keep the
    // phase precise at large world coordinates.
    vec2 windPosition = world.xz;
    if (u_sphere_sun.y > 0.5 && u_sphere_sun.y < 1.5)
        windPosition = sphereCanonicalAtlas(world.xz, u_sphere_sun.x).xy;
    windPosition = mod(windPosition, vec2_splat(128.0));
    const float cycle = 6.2831853 / 128.0;
    float seed = i_data1.w * 6.2831853;
    float phase = seed + cycle * dot(windPosition, vec2(4.0, 3.0));
    float sidePhase = 1.3 * seed + cycle * dot(windPosition, vec2(5.0, 4.0));
    float gust = 0.6 + 0.4 * sin(u_foliage.x * 0.35 +
                                cycle * (windPosition.x + windPosition.y));
    vec2 sway = vec2(sin(u_foliage.x * 1.7 + phase),
                     cos(u_foliage.x * 1.3 + sidePhase));
    float amplitude = u_foliage.z > 0.5
        ? 0.3 * height
        : height * height * (0.04 + 0.05 * max(a_position.y, 0.0));
    local.xz += sway * (u_foliage.y * gust * amplitude);
    vec3 rel = i_data0.xyz + local;
    bool falling = i_data1.w < 0.0;
    if (falling) rel = mul(u_model[0], vec4(a_position, 1.0)).xyz;
    gl_Position = mul(u_viewProj, vec4(rel, 1.0));
    v_position = rel;
    v_normal = yawRotate(a_normal / max(i_data1.xyz, vec3_splat(0.01)), c, s);
    if (falling) v_normal = mul(u_model[0], vec4(a_normal, 0.0)).xyz;
    // Local sunlight at the instance. A sphere uses its canonical atlas
    // point; a torus shifts the reference sun by the instance's major angle.
    // The camera-centred value would lag or disagree with the ground.
    vec3 sun = skyGlobalSunDirection();
    if (u_sphere_sun.y > 1.5)
        sun = torusSunLocal(sun, (rel + u_world_eye.xyz).x, u_sphere_sun.x);
    else if (u_sphere_sun.y > 0.5)
        sun = sphereSunForSignedPoint(sun, (rel + u_world_eye.xyz).xz,
                                      u_sphere_sun.x);
    v_uv = a_texcoord0;
    v_params = a_texcoord1;
    v_color0 = a_color0;
    v_color1 = a_color1;
    // Decoded here, not per fragment: interpolation would not keep the
    // packed integer exact.
    float packed = floor(i_data3.y + 0.5);
    float levels = floor(packed / 65536.0);
    float chroma = packed - levels * 65536.0;
    float co = floor(chroma / 256.0);
    float base = floor(levels / 16.0);
    v_light = vec4(i_data3.x, base / 15.0, i_data2.w, max(0.0, i_data1.w));
    v_sky_exposure = vec2(i_data3.x, i_data4.x);
    // xy = block light chroma (0..1 bytes), z = crown block light, w = sun.y.
    v_tint = vec4(co / 255.0, (chroma - co * 256.0) / 255.0,
                  (levels - base * 16.0) / 15.0, sun.y);
    v_ground = vec4(i_data2.rgb, i_data3.z);
    // y: relative height of the plant's base (tree block light by height);
    // zw: local sun x and z (v_tint.w holds its y).
    v_fade = vec4(i_data3.w, (falling ? u_model[0][3].y : i_data0.y),
                  sun.x, sun.z);
}
