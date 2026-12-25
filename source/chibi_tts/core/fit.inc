// SPDX-License-Identifier: Apache-2.0
// StopWatch: avoid a second analysis and a cut inside a word for small
// overflows. Take a few frames from the start/end pause tokens first.
// Retain every phone, every original zero and at least 2 frames for
// all phones that had 2 or more. Larger overflows still split on text.
static bool fitPhrase(int n, int *counts, int &frames) {
    if (n < 3 || frames <= F || frames > F + 26) return false;
    const int excess = frames - F;
    int lead = std::min(6, std::max(0, counts[0] - 7));
    int trail = std::min(6, std::max(0, counts[n-1] - 7));
    int edges = std::min(lead + trail, excess);
    int left = std::min(lead, std::max(edges - trail, (edges+1)/2));
    int trim = excess - edges;
    int room = 0;
    for(int i=1;i<n-1;i++) room+=std::max(0, counts[i]-2);
    if(trim > 16 || trim * 8 > room) return false;
    counts[0] -= left;
    counts[n-1] -= edges-left;
    if(trim) {
        int error=room/2;
        for(int i=1;i<n-1;i++) {
            error += trim*std::max(0, counts[i]-2);
            counts[i] -= error/room;
            error %= room;
        }
    }
    frames=F;
    return true;
}
