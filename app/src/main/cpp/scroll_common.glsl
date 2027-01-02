// In a 2D game most of the picture moves as one piece. Framegen looks at each place by
// itself, so it gets lost where things repeat, such as a striped wall. Here the movement of
// the whole picture since the frame before is found, in three stages: each tries movements
// around the best one of the stage before, in smaller steps.
const ivec2 TRIES[3] = ivec2[](ivec2(49, 33), ivec2(9, 9), ivec2(7, 7));
const float STEP[3] = float[](4.0, 1.0, 0.25);  // pixels

layout(set = 0, binding = 0) buffer Motion {
    uvec4 best;  // per stage: score, and in the low 12 bits which try; w: see scroll_vote.comp
    vec4 reach;  // where to read for a place in a generated frame: xy in real frame 0, zw in 1
    uvec4 tileGroups;  // see scroll_decide.comp
    uvec4 fixGroups;
    uint found;  // counts the frames that did scroll, or were still
} motion;

vec2 tryOf(int stage, int index) {
    return vec2(ivec2(index % TRIES[stage].x, index / TRIES[stage].x) - TRIES[stage] / 2) * STEP[stage];
}

// The best movement after so many stages.
vec2 movement(int stages) {
    vec2 sum = vec2(0.0);
    for (int i = 0; i < stages; ++i) sum += tryOf(i, int(motion.best[i] & 4095u));
    return sum;
}

// Whether the picture moves as one piece.
bool scrolls() {
    float best = float(motion.best[2] >> 12), none = float(motion.best.w);
    vec2 move = movement(3);
    return (best - none) > 0.3 * max(1048575.0 - none, 1.0) && dot(move, move) > 0.25;
}
