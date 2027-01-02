layout(push_constant) uniform Push {
    float periodX, periodY;
    int phasesX;
    int newest;  // of the two real frames
    float time;  // of a generated frame: 0 the older real one, 1 the newest
    int stage;   // of scroll_vote.comp
} push;
