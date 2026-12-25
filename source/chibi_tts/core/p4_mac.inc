// SPDX-License-Identifier: Apache-2.0
// ESP32-P4: broadcast one signed activation into 16 independent MACs.
// A stripe is transposed at boot, so consecutive loads feed QACC directly.
int8_t *packedDecoder;
void stripe(int8_t *data, Dense d) {
    auto *buf = reinterpret_cast<int8_t *>(s->wide);
    for (int first = 0; first + 16 <= d.out; first += 16) {
        auto *w = data + d.w + first * d.in;
        memcpy(buf, w, 16 * d.in);
        for (int k = 0; k < d.in; ++k) {
#pragma GCC unroll 16
            for (int j = 0; j < 16; ++j)
                w[k * 16 + j] = buf[j * d.in + k];
        }
    }
}

inline void mac16(const int8_t *x, const int8_t *w, int n, int *out) {
#if defined(CONFIG_IDF_TARGET_ESP32P4)
    asm volatile("mv x30,%[x]\n"
                 "mv x31,%[w]\n"
                 "mv x29,%[n]\n"
                 ".balign 4\n"
                 "esp.zero.qacc\n"
                 "esp.vld.128.ip q0,x31,16\n"
                 "esp.vld.128.ip q2,x31,16\n"
                 "1: esp.vld.128.ip q1,x30,16\n"
                 "addi x29,x29,-16\n"
                 "esp.vsmulas.s8.qacc.ld.incp q0,x31,q0,q1,0\n"
                 "esp.vsmulas.s8.qacc.ld.incp q2,x31,q2,q1,1\n"
                 "esp.vsmulas.s8.qacc.ld.incp q0,x31,q0,q1,2\n"
                 "esp.vsmulas.s8.qacc.ld.incp q2,x31,q2,q1,3\n"
                 "esp.vsmulas.s8.qacc.ld.incp q0,x31,q0,q1,4\n"
                 "esp.vsmulas.s8.qacc.ld.incp q2,x31,q2,q1,5\n"
                 "esp.vsmulas.s8.qacc.ld.incp q0,x31,q0,q1,6\n"
                 "esp.vsmulas.s8.qacc.ld.incp q2,x31,q2,q1,7\n"
                 "esp.vsmulas.s8.qacc.ld.incp q0,x31,q0,q1,8\n"
                 "esp.vsmulas.s8.qacc.ld.incp q2,x31,q2,q1,9\n"
                 "esp.vsmulas.s8.qacc.ld.incp q0,x31,q0,q1,10\n"
                 "esp.vsmulas.s8.qacc.ld.incp q2,x31,q2,q1,11\n"
                 "esp.vsmulas.s8.qacc.ld.incp q0,x31,q0,q1,12\n"
                 "esp.vsmulas.s8.qacc.ld.incp q2,x31,q2,q1,13\n"
                 "beqz x29,2f\n"
                 "esp.vsmulas.s8.qacc.ld.incp q0,x31,q0,q1,14\n"
                 "esp.vsmulas.s8.qacc.ld.incp q2,x31,q2,q1,15\n"
                 "j 1b\n"
                 "2: esp.vsmulas.s8.qacc q0,q1,14\n"
                 "esp.vsmulas.s8.qacc q2,q1,15\n"
                 "mv x30,%[out]\n"
                 "esp.st.qacc.l.l.128.ip x30,16\n"
                 "esp.st.qacc.l.h.128.ip x30,16\n"
                 "esp.st.qacc.h.l.128.ip x30,16\n"
                 "esp.st.qacc.h.h.128.ip x30,16\n" ::[x] "r"(x),
                 [w] "r"(w), [n] "r"(n), [out] "r"(out)
                 : "x29", "x30", "x31", "memory");
#else
    for (int j = 0; j < 16; j++) {
        int sum = 0;
        for (int k = 0; k < n; k++)
            sum += x[k] * w[k * 16 + j];
        out[j] = sum;
    }
#endif
}
