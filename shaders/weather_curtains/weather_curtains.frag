$input v_position, v_depth

#include <bgfx_shader.sh>
#include "../weather_map.sh"

uniform vec4 u_curtain_fade; // near fade start/end, cloud overlap
uniform vec4 u_curtain_time;
uniform vec4 u_sky_sun;      // w: local daylight, 0 at night, 1 in full day

float rainHash(vec2 cell, vec2 period)
{
    return weatherHash(vec3(weatherCell(cell, period), 0.0));
}

float rainBands(vec2 p, vec2 origin, vec2 period)
{
    vec2 tile = floor(p) + origin;
    vec2 f = smoothstep(vec2_splat(0.0), vec2_splat(1.0), fract(p));
    return mix(mix(rainHash(tile, period),
                   rainHash(tile + vec2(1.0, 0.0), period), f.x),
               mix(rainHash(tile + vec2(0.0, 1.0), period),
                   rainHash(tile + vec2(1.0, 1.0), period), f.x), f.y);
}

void main()
{
    // Use full 3D distance so overhead slices are not treated as if they
    // were at the camera's horizontal position, which left a clean circular
    // gap in the rain haze when looking straight up.
    float distance = length(v_position);
    if (distance <= u_curtain_fade.x || distance >= u_weather_limits.z
        || v_position.y + u_weather_grid.w >= WEATHER_CLOUD_BASE
                                                + u_curtain_fade.z) discard;
    vec4 weather = weatherAt(v_position.xz, true);
    if (weather.y + weather.z < 0.002) discard;
    float height = v_position.y + u_weather_grid.w - WEATHER_CLOUD_BASE;

    float fade = smoothstep(u_curtain_fade.x, u_curtain_fade.y, distance)
                 * (1.0 - smoothstep(-35.0, u_curtain_fade.z, height));
    // Continuous extinction gives the far field a misty body. Irregular,
    // falling flecks add detail at the near end where they can be resolved.
    float time = u_curtain_time.x;
    vec2 local = u_weather_phase.xy + v_position.xz;
    const vec2 streakCells = vec2(68.0, 52.0);
    vec2 streakUv = local * (streakCells / 128.0);
    float stripe = streakUv.x + streakUv.y + height * 0.015;
    float fallPhase = (v_position.y + u_weather_grid.w) * 0.18 + time * 2.0;
    vec2 anchor = u_weather_anchor.xy * streakCells;
    // The diagonal stripe coordinate advances by both axes' integer cells.
    // Hash the wrapped ground cell and a separate vertical cell.
    vec2 cell = weatherCell(anchor + floor(streakUv), u_weather_anchor.zw * streakCells);
    vec2 q = fract(vec2(stripe, fallPhase));
    vec3 hashCell = vec3(cell, floor(fallPhase));
    float seed = weatherHash(hashCell);
    float centre = 0.28 + 0.44 * weatherHash(hashCell + vec3(0.0, 0.0, 29.0));
    float fall = abs(q.y - centre);
    // Limit projected width even when looking along the diagonal lattice.
    float pixel = abs(dFdx(stripe));
    float width = clamp(pixel * 1.75, 0.003, 0.055);
    float offset = abs(q.x - mix(0.14, 0.86, seed));
    float streak = (1.0 - smoothstep(0.0, width + pixel * 0.45, offset))
                   * (1.0 - smoothstep(0.01, 0.19, fall))
                   * smoothstep(0.001, 0.006, pixel);
    float detailFade = 1.0 - smoothstep(65.0, 210.0, distance);
    float shafts = rainBands(local * (2.0 / 128.0),
                            u_weather_anchor.xy * 2.0, u_weather_anchor.zw * 2.0);
    float rainAmount = weather.y * (0.0020 + 0.0042 * shafts);
    float snowAmount = weather.z * 0.00118;
    float day = clamp(u_sky_sun.w, 0.0, 1.0);
    vec3 rain = mix(vec3(0.18, 0.24, 0.33), vec3(0.43, 0.50, 0.60), day);
    vec3 snow = mix(vec3(0.43, 0.55, 0.74), vec3(0.88, 0.93, 0.98), day);
    vec3 colour = mix(rain, snow, snowAmount / (rainAmount + snowAmount));
    float thickness = min(1.6, length(v_position) / v_depth.x) * v_depth.y;
    float alpha = 1.0 - exp(-fade * thickness * (rainAmount + snowAmount));
    // Resolved drops have their own coverage, independent of the spacing
    // of the haze samples. Alternate light and dark against sky and land.
    float drop = fade * weather.y * streak * detailFade * 0.34;
    vec3 glint = mix(rain * 0.46, rain * 1.72, step(0.45, seed));
    float body = alpha * (1.0 - drop);
    gl_FragColor = vec4((colour * body + glint * drop) / max(body + drop, 0.0001),
                        body + drop);
}
