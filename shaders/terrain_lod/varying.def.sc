vec3 a_position : POSITION;
vec3 a_normal : NORMAL;
vec3 a_tangent : TANGENT;
vec2 a_texcoord0 : TEXCOORD0;
float a_texcoord1 : TEXCOORD1;
vec4 a_color0 : COLOR0;

vec3 v_position : TEXCOORD0;
vec2 v_patch : TEXCOORD4;
vec3 v_normal : TEXCOORD2;
float v_layer : TEXCOORD1;
vec4 v_color0 : COLOR0;
vec2 v_cover : TEXCOORD3;
vec3 v_surface_sun : TEXCOORD5;
vec3 v_canopy : TEXCOORD6;
