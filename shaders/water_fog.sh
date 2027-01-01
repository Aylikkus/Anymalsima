// Height at the near plane, measured in near-plane units. Sky rays have
// forward component one. Geometry divides by view depth to match them.
float immersed(float waterline, float rayHeight)
{
    // Tiny horizon triangles can have undefined derivatives outside the
    // primitive. Fully wet/dry views do not need edge filtering.
    if (waterline >= 4.0) return 1.0;
    if (waterline <= 0.0) return 0.0;
    float delta = waterline - 2.0 - rayHeight;
    float width = clamp(0.65 * fwidth(delta), 0.001, 0.012);
    return smoothstep(-width, width, delta);
}

vec3 waterHaze(float elevation, float day)
{
    vec3 deep = vec3(0.022, 0.114, 0.243);
    vec3 light = vec3(0.094, 0.47, 0.75);
    return mix(deep, light, smoothstep(-0.6, 0.9, elevation))
         * mix(0.09, 1.0, day);
}

// The above-water part of an upward ray travels in air. Close the
// transmission window gradually at grazing incidence so distant sky and
// terrain both converge to the same haze at the submerged horizon.
vec3 waterTransmission(float depth, float elevation, float range)
{
    float exitDistance = max(depth, 0.0) / max(0.001, elevation);
    float path = mix(range, min(range, exitDistance),
                     smoothstep(0.03, 0.36, elevation));
    return exp(-path * vec3(0.128, 0.074, 0.050))
         * (1.0 - smoothstep(32.0, 48.0, path));
}
