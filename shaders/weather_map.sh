// Sky/particles use cloud, rain, snow and validity. The surface copy
// carries accumulated film, current rain, puddle depth and validity.
uniform vec4 u_weather_grid;   // eye UV, inverse width in metres, eye altitude
uniform vec4 u_weather_limits; // relative Z bounds, horizontal range, fixture flag
uniform vec4 u_weather_anchor; // eye region X/Z and wrap periods in regions
uniform vec4 u_weather_phase;  // eye X/Z within its region
#ifdef SURFACE_WEATHER_MAP
SAMPLER2D(u_weather_map, 14);
#else
SAMPLER2D(u_weather_map, 2);
#endif

// Shared by the sky volume and distant precipitation.
#define WEATHER_CLOUD_CENTRE 1536.0
#define WEATHER_CLOUD_BASE (WEATHER_CLOUD_CENTRE - 160.0)

vec4 weatherAt(vec2 p, bool sharpFixture)
{
    if (p.y < u_weather_limits.x || p.y >= u_weather_limits.y
        || dot(p, p) >= u_weather_limits.z * u_weather_limits.z)
        return vec4_splat(0.0);
    vec2 uv = u_weather_grid.xy + p * u_weather_grid.z;
    float distance = length(p);
    float fade = 1.0 - smoothstep(u_weather_limits.z * 0.72,
                                  u_weather_limits.z, distance);
    vec4 weather = texture2D(u_weather_map, uv);
    if (sharpFixture && u_weather_limits.w > 0.5) {
        // The four-region test has sharply defined, feathered boundaries.
        float cells = 1.0 / (u_weather_grid.z * 128.0);
        vec2 tile = uv * cells;
        vec2 edge = min(fract(tile), 1.0 - fract(tile));
        vec2 centre = (floor(tile) + 0.5) / cells;
        weather.xyz = texture2D(u_weather_map, centre).xyz
                     * smoothstep(0.0, 8.0 / 128.0, min(edge.x, edge.y));
    }
    return weather * fade;
}


// Horizontal lattice cells may be negative in the unwrapped render image.
// Wrap corners before hashing so interpolation spans both world seams.
vec2 weatherCell(vec2 cell, vec2 period)
{
    return vec2(period.x > 0.0 ? mod(cell.x, period.x) : cell.x,
                period.y > 0.0 ? mod(cell.y, period.y) : cell.y);
}

float weatherHash(vec3 cell)
{
    uint h = uint(int(cell.x)) * 0x8da6b343u
           ^ uint(int(cell.y)) * 0xd8163841u
           ^ uint(int(cell.z)) * 0xcb1ab31fu;
    h ^= h >> 16u;
    h *= 0x7feb352du;
    h ^= h >> 15u;
    return float(h & 0x00ffffffu) * (1.0 / 16777216.0);
}
