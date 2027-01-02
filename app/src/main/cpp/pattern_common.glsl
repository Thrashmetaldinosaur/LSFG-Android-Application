// See pattern_pass.hpp. Compile with compile_pattern.sh.
#extension GL_EXT_samplerless_texture_functions : require
// Measured on an Adreno 740: sharing memory between pixels costs more than reading the
// neighbours again, and groups of 16x4 are a little faster than 8x8.
layout(local_size_x = GROUP_X, local_size_y = GROUP_Y) in;
const int PHASES_Y = 16, LEVELS = 33, VALUES = 256;
layout(push_constant) uniform Push {
    float periodX, periodY;
    int phasesX;
    int newest;        // of the two real frames
} push;
// The curves of screen_pattern.hpp. Each phaseX and channel has a block of rows, one per
// phaseY, with the last one again above and the first one again below.
layout(set = 0, binding = 0) uniform sampler2D curves;

int phaseX(int x) {
    if (push.periodX == floor(push.periodX)) return x % int(push.periodX);
    return min(int(fract((float(x) + 0.5) / push.periodX) * float(push.phasesX)), push.phasesX - 1);
}

// 0 to PHASES_Y; the middle of a phase is at its number plus a half.
float phaseY(int y) { return fract((float(y) + 0.5) / push.periodY) * float(PHASES_Y); }

vec3 putPattern(vec3 color, int phX, float phY) {
    vec2 size = vec2(textureSize(curves, 0));
    vec3 u = (clamp(color, 0.0, 1.0) * float(LEVELS - 1) + 0.5) / size.x;
    vec3 v = (vec3(phX * 3, phX * 3 + 1, phX * 3 + 2) * float(PHASES_Y + 2) + 1.0 + phY) / size.y;
    return vec3(textureLod(curves, vec2(u.r, v.r), 0.0).r,
                textureLod(curves, vec2(u.g, v.g), 0.0).r,
                textureLod(curves, vec2(u.b, v.b), 0.0).r);
}

#ifdef WITH_INVERSE
// [value][phaseX, channel, phaseY]: brightness without the pattern, and how sure that is.
layout(set = 0, binding = 4) uniform texture2D inverse;

// Adds what a pixel says the brightness is, by how well it can tell.
void addClean(vec3 color, int phX, int phY, inout vec3 sum, inout vec3 sure) {
    ivec3 value = ivec3(color * 255.0 + 0.5);
    int row = phX * 3 * PHASES_Y + phY;
    vec2 r = texelFetch(inverse, ivec2(value.r, row), 0).rg;
    vec2 g = texelFetch(inverse, ivec2(value.g, row + PHASES_Y), 0).rg;
    vec2 b = texelFetch(inverse, ivec2(value.b, row + 2 * PHASES_Y), 0).rg;
    vec3 weight = vec3(r.y, g.y, b.y);
    sum += vec3(r.x, g.x, b.x) * weight;
    sure += weight;
}
#endif
