// SPDX-License-Identifier: Apache-2.0
// Modified by KotoBox for StopWatch/Muse: tile-wise packed yomi reader.
// The full 92-class float readout exceeds the data cache. Preserve its
// accumulation order and first-index tie breaking, reusing each weight
// block across up to 32 slot rows per core.
void classifySlots(int n, const uint8_t *which, uint8_t *symbols) {
    both([&](int core) {
        auto &a = local[core]->classifier;
        const int end = (core + 1) * n / 2;
        for (int base = core * n / 2; base < end; base += 32) {
            int count = std::min(32, end - base);
            float best[32];
            for (int i = 0; i < count; ++i)
                norm<D>(s->state + (base + i) * D, a.input[i], w::normRead);
            for (int first = 0; first < 92; first += 20) {
                int width = std::min(20, 92 - first);
                memcpy(a.weights, fp(w::logits.w) + first * D, width * D * sizeof(float));
                for (int i = 0; i < count; ++i) {
                    int t = base + i;
                    auto &label = symbols[which[t / Slots] * Slots + t % Slots];
                    for (int j = 0; j < width; ++j) {
                        float score = fp(w::logits.b)[first + j];
                        for (int k = 0; k < D; ++k)
                            score += a.input[i][k] * a.weights[j][k];
                        if (first + j == 0 || score > best[i]) {
                            best[i] = score;
                            label = first + j;
                        }
                    }
                }
            }
        }
    });
}
