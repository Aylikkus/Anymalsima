// xyz is the global sun direction, w is the strength of sky light on surfaces.
uniform vec4 u_sky_sun;
// xyz is the local sun direction at the camera; w = 1 when bound. A sphere
// binds it so time zones and polar day/night follow the local surface.
uniform vec4 u_sky_local_sun;

vec3 skyGlobalSunDirection()
{
    // Standalone terrain draws can leave world lighting unbound.
    if (u_sky_sun.w <= 0.0) return normalize(vec3(-0.35, 0.85, 0.4));
    return u_sky_sun.xyz;
}

vec3 skySunDirection()
{
    return u_sky_local_sun.w > 0.5 ? u_sky_local_sun.xyz
                                   : skyGlobalSunDirection();
}

float skyDaylight()
{
    return u_sky_sun.w > 0.0 ? u_sky_sun.w : 1.0;
}

float skyDirectSun()
{
    return smoothstep(-0.03, 0.16, skySunDirection().y);
}

float skyDayBlend(float sunHeight)
{
    return smoothstep(-0.15, 0.30, sunHeight);
}

vec3 skyHorizon(float sunHeight)
{
    float day = skyDayBlend(sunHeight);
    float twilight = smoothstep(-0.24, -0.04, sunHeight)
                   * (1.0 - smoothstep(0.0, 0.32, sunHeight));
    vec3 horizon = mix(vec3(0.035, 0.052, 0.100),
                       vec3(0.68, 0.77, 0.84), day);
    return mix(horizon, vec3(0.76, 0.37, 0.24), twilight * 0.68);
}
