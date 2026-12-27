// Torus local sun in the surface frame. The global sun follows the tilted
// great-circle path at X = 0; a point at major coordinate x sees the same
// path shifted by -2*pi*x/width (world_time::offsetHours, independent of Z).
// Include after <bgfx_shader.sh>.
#ifndef ANYM_TORUS_SUN_SH
#define ANYM_TORUS_SUN_SH

vec3 torusSunLocal(vec3 sun, float x, float width)
{
    if (width <= 0.0) return sun;
    // Keep shader sin/cos arguments small on large unwrapped coordinates.
    float u = mod(x, width) / width;
    float shift = -6.28318530717958647692 * u;
    // Match world_solar::AxialTiltRadians (20 degrees).
    const float cosTilt = 0.9396926207859084;
    const float sinTilt = 0.3420201433256687;
    float cosGlobal = sun.x;
    float sinGlobal = sun.y * cosTilt + sun.z * sinTilt;
    float c = cos(shift);
    float s = sin(shift);
    float cosLocal = cosGlobal * c - sinGlobal * s;
    float sinLocal = sinGlobal * c + cosGlobal * s;
    return vec3(cosLocal, sinLocal * cosTilt, sinLocal * sinTilt);
}

#endif
