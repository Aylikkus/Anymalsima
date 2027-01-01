$input a_position, a_normal, a_texcoord0, a_texcoord1, a_color0, a_color1, i_data0, i_data1, i_data2, i_data3
$output v_position, v_normal, v_uv, v_params, v_color0, v_color1, v_light, v_ground, v_fade, v_tint, v_sky_exposure

#include <bgfx_shader.sh>
#include "../sky_colors.sh"
#include "../sphere_sun.sh"
#include "../torus_sun.sh"

// Per patch: base/sign, height/density/seed/diffuse, ground, light/fades.
uniform vec4 u_grass_contact; // signed feet relative to the eye, active
uniform vec4 u_grass_body; // radius, height
uniform vec4 u_world_eye;
uniform vec4 u_foliage;
uniform vec4 u_sphere_sun;

void main()
{
    vec3 root = i_data0.xyz + a_position * vec3(i_data0.w, 1.0, i_data0.w);
    vec2 axis = i_data0.w * a_normal.xz;
    float h = i_data1.x * a_normal.y * step(a_texcoord1.w, i_data1.y);
    float t = a_texcoord0.w;
    vec2 world = (i_data0.xyz + u_world_eye.xyz).xz;
    if (u_sphere_sun.y > 0.5 && u_sphere_sun.y < 1.5)
        world = sphereCanonicalAtlas(world, u_sphere_sun.x).xy;
    // Local offsets keep neighbouring roots in one flowing gust without
    // quantizing wind to tile boundaries.
    world += a_position.xz;
    float phase = dot(mod(world, vec2_splat(128.0)), vec2(4.0, 3.0)) * 0.049087385;
    float gust = 0.5 + 0.5 * sin(phase + u_foliage.x * 1.7);
    float flutter = sin(a_normal.y * 80.0 + u_foliage.x * 7.0);
    vec2 lean = vec2(-axis.y, axis.x);
    vec2 bend = lean * (a_texcoord1.y + a_texcoord1.z * t)
        + i_data0.w * vec2(1.0, 0.28) * a_color1.y
        * (0.16 + (0.24 + gust * 0.45 + flutter * 0.055) * t);
    // Both ribbon edges share this root and pressure. A bridge between
    // the grass and the walker excludes the blade by vertical separation.
    vec3 delta = root - u_grass_contact.xyz;
    float d = length(delta.xz);
    float pressure = u_grass_contact.w * a_color1.z
        * step(-h, delta.y) * step(delta.y, u_grass_body.y)
        * (1.0 - smoothstep(0.04, u_grass_body.x + 0.18, d))
        * (1.0 - smoothstep(10.0, 15.0, length(root)));
    vec2 away = d > 0.0001 ? delta.xz / d : lean;
    bend = mix(bend, away * 0.96, pressure * t);
    bend *= min(1.0, 0.97 / max(length(bend), 0.001));
    vec3 rel = root;
    // Broaden edge-on ribbons toward the eye while retaining their twist.
    vec2 across = vec2(root.z, -root.x) / max(length(root.xz), 0.001);
    float facing = dot(across, axis);
    vec2 ribbon = axis * 0.58 + across * (facing < 0.0 ? -0.54 : 0.54);
    rel.xz += h * t * bend
        + ribbon * (2.0 * a_texcoord0.x - 1.0) * a_texcoord1.x * i_data0.w;
    rel.y += h * t * sqrt(max(0.05, 1.0 - dot(bend, bend)));
    gl_Position = mul(u_viewProj, vec4(rel, 1.0));
    v_position = rel;
    v_normal = normalize(vec3(lean.x * 0.36 - bend.x, 0.9, lean.y * 0.36 - bend.y));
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
    // x = translucency/width? (grass shading), w = 1 near, 0 for the far
    // standing canopy (scaled clump cell), which keeps more blade colour.
    v_params = vec4(a_color1.x, 0.015, 0.07, i_data0.w > 1.5 ? 0.0 : 1.0);
    float wave = 0.5 + 0.5 * sin(phase * 2.0 + u_foliage.x * 1.7);
    float sweep = 0.5 + 0.5 * sin(phase + 1.2 * sin(phase * 2.0) + u_foliage.x * 0.8);
    v_color0 = vec4(a_color0.rgb * (0.96 + 0.17 * t + 0.09 * wave + 0.13 * sweep), 1.0);
    v_color1 = a_color1;
    // Decoded here, not per fragment: interpolation would not keep the
    // packed integer exact.
    float packed = floor(i_data3.y + 0.5);
    float levels = floor(packed / 65536.0);
    float chroma = packed - levels * 65536.0;
    float co = floor(chroma / 256.0);
    float base = floor(levels / 16.0);
    v_light = vec4(i_data3.x, base / 15.0, i_data2.w, i_data1.z);
    v_sky_exposure = vec2(i_data3.x, i_data1.w);
    // xy = block light chroma (0..1 bytes), z = crown block light, w = sun.y.
    v_tint = vec4(co / 255.0, (chroma - co * 256.0) / 255.0,
                  (levels - base * 16.0) / 15.0, sun.y);
    v_ground = vec4(i_data2.rgb, i_data3.z);
    // y: relative height of the plant's base (tree block light by height);
    // zw: local sun x and z (v_tint.w holds its y).
    v_fade = vec4(i_data3.w, i_data0.y,
                  sun.x, sun.z);
}
