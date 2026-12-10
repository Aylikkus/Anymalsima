$input a_position, a_normal, a_texcoord0
$output v_atlas_uv, v_atlas_direction, v_atlas_position

#include <bgfx_shader.sh>

uniform vec4 u_atlas_projection;
uniform vec4 u_atlas_orbit;
uniform vec4 u_atlas_pass;
uniform vec4 u_atlas_sun;
uniform vec4 u_atlas_moon;
uniform vec4 u_atlas_shape;

SAMPLER2D(u_atlas_relief, 1);

vec3 orbit(vec3 p, vec3 q, float w)
{
    return p + 2.0 * cross(q, cross(q, p) + w * p);
}

void main()
{
    v_atlas_uv = a_texcoord0;
    float passIndex = u_atlas_pass.x;
    if (passIndex > 0.5 && passIndex < 1.5) {
        vec2 clip = a_position.xy * vec2(2.0, -2.0) + vec2(-1.0, 1.0);
        gl_Position = vec4(clip, 0.0, 1.0);
        vec3 ray = vec3(clip / u_atlas_projection.xy, -1.0);
        v_atlas_direction = orbit(ray, -u_atlas_orbit.xyz, u_atlas_orbit.w);
        v_atlas_position = vec3_splat(0.0);
    } else {
        vec3 position = a_position;
        vec3 normal = a_normal;
        if (passIndex > 1.5) {
            vec4 body = passIndex < 2.5 ? u_atlas_sun : u_atlas_moon;
            position = body.xyz + a_position * body.w;
            normal = a_position;
        } else if (passIndex < 0.5 && u_atlas_shape.w > 0.5) {
            // Preview-only radial relief. Gameplay collision and picking stay
            // on the smooth sphere; detailed terrain is never warped.
            vec4 relief = texture2DLod(u_atlas_relief, a_texcoord0, 0.0);
            position += normalize(a_position) * relief.b * relief.a * 0.025;
            normal = normalize(position);
        }
        vec3 p = orbit(position, u_atlas_orbit.xyz, u_atlas_orbit.w);
        float depth = u_atlas_projection.z - p.z;
        gl_Position = vec4(p.xy * u_atlas_projection.xy, depth - 1.0, depth);
        v_atlas_direction = normal;
        v_atlas_position = position;
    }
}
