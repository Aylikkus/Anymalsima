$input a_position, a_normal, a_tangent, a_texcoord0, a_texcoord1, a_color0
$output v_position, v_normal, v_layer, v_light, v_color0, v_cover, v_owner, v_tex_position

#include <bgfx_shader.sh>
#include "../river_wave.sh"

// XZ = chunk repeat phase, y = slab height minus the halo, w = volume mode.
uniform vec4 u_light_chunk;
// XZ phase, world eye height and fog distance.
uniform vec4 u_world_eye;

void main()
{
    vec3 relative = mul(u_model[0], vec4(a_position, 1.0)).xyz;
    vec3 phase = relative + u_world_eye.xyz;
    vec3 vertex = a_position;
    if (a_texcoord1 < -2.5 && a_texcoord1 > -3.5)
        vertex.y += riverOffset(relative, phase.xz, a_texcoord0);
    gl_Position = mul(u_modelViewProj, vec4(vertex, 1.0));
    v_position = relative;
    v_position.y += vertex.y - a_position.y;
    bool loose = a_tangent.z > 1.5 && a_tangent.x < 2.0;
    v_normal = loose ? mul(u_model[0], vec4(a_normal, 0.0)).xyz : a_normal;
    v_tex_position = loose ? a_position : phase;
    // Shade a liquid top as one surface across triangulated ramps.
    if (a_texcoord1 < -1.5 && a_normal.y > 0.01)
        v_normal = vec3(0.0, 1.0, 0.0);
    v_layer = a_texcoord1;
    // Slot-local light texel coordinates, half a block in front of the face
    // (the air cell that lights it). Affine, so interpolation is exact.
    v_light = a_position + 1.0 + 0.5 * v_normal;
    // Sample the receiving water at the foot of a fall, clear of the cliff.
    if (a_texcoord1 < -2.5 && a_texcoord1 > -3.5 && v_normal.y > 0.99)
        v_light.xz += a_texcoord0 * (0.5 * (1.0 - a_color0.r));
    // Solid faces stay in slab coordinates for the light and cover atlases.
    // A translated liquid mesh samples light at its destination height.
    if (a_texcoord1 < -1.5 && u_light_chunk.w > 0.5)
        v_light.y = phase.y - u_light_chunk.y + 0.5 * v_normal.y;
    v_owner = vec4(0.0, 0.0, 0.0, -1.0);
    // Explicit solid faces carry their owning cell. Clipped liquid polygons
    // reuse that geometry path but still sample light at their actual position.
    // Decode Chunk::cell in a 16-cubed slab and add the halo and half texel.
    if (a_texcoord1 >= -1.5 && a_tangent.x >= 2.0 && u_light_chunk.w > 0.5) {
        float index = a_tangent.x - 2.0; // BlockVertex::ExplicitCellTag
        float z = floor(index / 256.0);
        float y = floor(index / 16.0) - 16.0 * z;
        float x = index - 16.0 * y - 256.0 * z;
        vec3 owner = vec3(x, y, z) + 1.5;
        v_owner = vec4(owner, a_tangent.y);

        // Flat faces sample the air cell across the face, including the
        // upper or lower cell of a thin floor/slab. Inset sloped and vertical
        // faces see the open air of their own cell beside the exposed part,
        // never borrowing light through a solid cap above or below.
        vec3 axis = sign(a_normal);
        bool flat = abs(a_normal.y) > 0.9;
        v_light = a_tangent.z > 0.5 && !flat
            ? owner
            : owner + axis;
    }
    // Ground cover (ChunkMesher::build): x = overlay layer or -1, y = side
    // fringe range; a_color0 is then the cover tint.
    v_color0 = a_color0;
    // Vertical water reuses tangent XY for distances below the lip
    // and above the receiving pool, measured in tiles.
    if (a_texcoord1 < -1.5 && a_texcoord1 > -4.5 && abs(a_normal.y) < 0.01)
        v_color0.gb = a_tangent.xy;
    // Flowing water uses these two components for its horizontal direction.
    v_cover = a_texcoord0;
}
