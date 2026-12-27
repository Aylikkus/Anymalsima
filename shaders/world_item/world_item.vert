$input a_position, a_normal, a_tangent, a_texcoord0
$output v_uv, v_position, v_normal, v_tangent, v_probe, v_item_info, v_surface_sun

#include <bgfx_shader.sh>
#include "../sky_colors.sh"
#include "../sphere_sun.sh"
#include "../torus_sun.sh"

uniform vec4 u_item_probes[20];
// Signed eye position: XZ reconstructs the item's signed world point for the
// local sun (not reduced to the block-material repeat phase).
uniform vec4 u_world_eye;
// x = world width in tiles, y = 1 sphere / 2 torus (LightRenderer).
uniform vec4 u_sphere_sun;

float probeDiffuse(int index)
{
    vec4 v = index < 4 ? u_item_probes[18] : u_item_probes[19];
    int i = index - (index < 4 ? 0 : 4);
    if (i == 0) return v.x;
    if (i == 1) return v.y;
    if (i == 2) return v.z;
    return v.w;
}

void main()
{
    vec4 local = vec4(a_position, 1.0);
    gl_Position = mul(u_modelViewProj, local);
    v_position = mul(u_model[0], local).xyz;
    vec3 sx = mul(u_model[0], vec4(1.0, 0.0, 0.0, 0.0)).xyz;
    vec3 sy = mul(u_model[0], vec4(0.0, 1.0, 0.0, 0.0)).xyz;
    vec3 sz = mul(u_model[0], vec4(0.0, 0.0, 1.0, 0.0)).xyz;
    v_normal = sx * (a_normal.x / max(dot(sx, sx), 0.000001)) +
               sy * (a_normal.y / max(dot(sy, sy), 0.000001)) +
               sz * (a_normal.z / max(dot(sz, sz), 0.000001));
    v_tangent = mul(u_model[0], vec4(a_tangent, 0.0)).xyz;
    v_uv = a_texcoord0;
    // Local sunlight at the item. A sphere turns the sun with the drawn
    // image; a torus shifts the reference sun by the item's major angle.
    vec3 sun = skyGlobalSunDirection();
    if (u_sphere_sun.y > 1.5)
        sun = torusSunLocal(sun, (v_position + u_world_eye.xyz).x,
                            u_sphere_sun.x);
    else if (u_sphere_sun.y > 0.5)
        sun = sphereSunForSignedPoint(sun, (v_position + u_world_eye.xyz).xz,
                                      u_sphere_sun.x);
    v_surface_sun = sun;
    v_probe = u_item_probes[0];
    v_item_info = vec3(u_item_probes[8].w, u_item_probes[10].w,
                       probeDiffuse(0));
    float mode = u_item_probes[9].w;
    if (mode > 1.5) {
        vec4 light = vec4_splat(0.0);
        float total = 0.0;
        float coverage = 0.0;
        float diffuse = 0.0;
        for (int i = 0; i < 8; ++i) {
            if (float(i + 2) > mode) break;
            vec3 offset = a_position - u_item_probes[10 + i].xyz;
            float weight = 1.0 / max(dot(offset, offset), 0.0025);
            light += u_item_probes[i] * weight;
            coverage += u_item_probes[10 + i].w * weight;
            diffuse += probeDiffuse(i) * weight;
            total += weight;
        }
        v_probe = light / total;
        v_item_info.y = coverage / total;
        v_item_info.z = diffuse / total;
    } else if (mode > 0.5) {
        vec3 f = clamp((a_position - u_item_probes[8].xyz) *
                       u_item_probes[9].xyz, 0.0, 1.0);
        vec4 a = mix(mix(u_item_probes[0], u_item_probes[1], f.x),
                     mix(u_item_probes[2], u_item_probes[3], f.x), f.y);
        vec4 b = mix(mix(u_item_probes[4], u_item_probes[5], f.x),
                     mix(u_item_probes[6], u_item_probes[7], f.x), f.y);
        v_probe = mix(a, b, f.z);
        float ca = mix(mix(u_item_probes[10].w, u_item_probes[11].w, f.x),
                       mix(u_item_probes[12].w, u_item_probes[13].w, f.x), f.y);
        float cb = mix(mix(u_item_probes[14].w, u_item_probes[15].w, f.x),
                       mix(u_item_probes[16].w, u_item_probes[17].w, f.x), f.y);
        v_item_info.y = mix(ca, cb, f.z);
        float da = mix(mix(probeDiffuse(0), probeDiffuse(1), f.x),
                       mix(probeDiffuse(2), probeDiffuse(3), f.x), f.y);
        float db = mix(mix(probeDiffuse(4), probeDiffuse(5), f.x),
                       mix(probeDiffuse(6), probeDiffuse(7), f.x), f.y);
        v_item_info.z = mix(da, db, f.z);
    }
}
