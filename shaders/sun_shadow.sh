// SunShadows supplies eye-relative UV and depth rows. Use distance to the
// eye so the cascade boundaries stay fixed as the camera turns.
SAMPLER2DSHADOW(u_sun_near, 11);
SAMPLER2DSHADOW(u_sun_middle, 12);
SAMPLER2DSHADOW(u_sun_far, 13);
uniform vec4 u_sun_rows[9];
// Inverse resolution, local elevation sine, cloud cover, disc radius.
uniform vec4 u_sun_info;

vec3 sunCoordinates(vec3 position, vec3 normal, vec4 x, vec4 y, vec4 z)
{
    // Offset along the geometric normal by a fraction of a texel. At
    // grazing angles the comparison footprint spans more of the surface.
    float texel = u_sun_info.x / length(x.xyz);
    float slope = 1.0 - abs(dot(normal, normalize(z.xyz)));
    vec4 p = vec4(position + normal * (texel * (0.52 + slope)), 1.0);
    return vec3(dot(x, p), dot(y, p), dot(z, p) - 0.28 * texel * length(z.xyz));
}

float sunVisibility(vec3 position, vec3 normal)
{
    float d = length(position);
    if (u_sun_info.y <= -u_sun_info.w || d >= 504.0) return 1.0;
    float visibility = 1.0;
    if (d > 102.0) {
        vec3 uv = sunCoordinates(position, normal, u_sun_rows[6],
                                 u_sun_rows[7], u_sun_rows[8]);
        visibility = mix(shadow2D(u_sun_far, uv), 1.0, smoothstep(410.0, 504.0, d));
    }
    if (d > 25.0 && d < 126.0) {
        vec3 uv = sunCoordinates(position, normal, u_sun_rows[3],
                                 u_sun_rows[4], u_sun_rows[5]);
        visibility = mix(shadow2D(u_sun_middle, uv), visibility,
                         smoothstep(102.0, 126.0, d));
    }
    if (d < 31.0) {
        vec3 uv = sunCoordinates(position, normal, u_sun_rows[0],
                                 u_sun_rows[1], u_sun_rows[2]);
        visibility = mix(shadow2D(u_sun_near, uv), visibility,
                         smoothstep(25.0, 31.0, d));
    }
    // Direct light already fades with the visible disc. Only ease out
    // the final sliver before the camera-local maps switch off, since
    // another time zone can still see daylight.
    return mix(1.0, visibility,
               smoothstep(-u_sun_info.w, -0.5 * u_sun_info.w, u_sun_info.y));
}
