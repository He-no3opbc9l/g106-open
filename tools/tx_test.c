/* Test of the whole SSB voice TX chain (src/audio.c process(): mic samples in, codec I/Q out), M4
 * build run as a bare Linux user binary under qemu-arm (`make test-tx`). Includes audio.c itself, so
 * the stages are joined as on the radio: tools/cessb_test.c alone missed that the chain's Hilbert has
 * the other sign, and CESSB removed the whole signal (no output).
 * For LSB / USB: level and sideband of a tone, CESSB off and at every level. */
#include "../src/audio.c"

static int fails;

static void put(const char *s)
{
    int n = strlen(s);                                  /* before the registers are set up */
    register int r0 __asm("r0") = 1;
    register const char *r1 __asm("r1") = s;
    register int r2 __asm("r2") = n;
    register int r7 __asm("r7") = 4;                    /* write(1, s, n) */
    __asm volatile("svc 0" : "+r"(r0) : "r"(r1), "r"(r2), "r"(r7) : "memory");
}

static void put_db(const char *name, float pow_ratio)   /* 0.1 dB, no printf */
{
    int v = (int)(100 * log10f(pow_ratio + 1e-15f));
    char b[12], *p = b + sizeof b;
    unsigned a = v < 0 ? -v : v;
    *--p = 0;
    *--p = '0' + a % 10;
    *--p = '.';
    a /= 10;
    do
        *--p = '0' + a % 10;
    while (a /= 10);
    if (v < 0)
        *--p = '-';
    put(name);
    put(p);
}

/* Mic tone at hz, amplitude amp: powers at +hz and -hz (I + jQ), relative to full PEP. */
static void run(audio_mode_t m, int cessb, float hz, float amp, float *pos, float *neg)
{
    enum { SKIP = 300, BLOCKS = 600 };                  /* 0.2 s settling, 0.2 s = whole periods */
    dsp_state_reset();
    cessb_live = false;
    audio_set_cessb(cessb);
    audio_set_tx(1.0f, 0, 0);
    audio_tx_ramp(true);
    mode = m;
    float ph = 0, pr = 0, pi = 0, nr = 0, ni = 0;
    for (int b = 0; b < BLOCKS; b++) {
        float s[AUDIO_BLOCK], c[AUDIO_BLOCK];
        for (int k = 0; k < AUDIO_BLOCK; k++) {
            s[k] = sinf(2 * PI_F * ph);
            c[k] = cosf(2 * PI_F * ph);
            ph += hz / AUDIO_FS;
            ph -= ph >= 1 ? 1 : 0;
            out_sample(&rx_buf[4 * k], amp * s[k]);
            out_sample(&rx_buf[4 * k + 2], 0);
        }
        process(&rx_buf[0], &tx_buf[0]);
        for (int k = 0; b >= SKIP && k < AUDIO_BLOCK; k++) {
            float i = in_sample(&tx_buf[4 * k]), q = in_sample(&tx_buf[4 * k + 2]);
            pr += i * c[k] + q * s[k];
            pi += q * c[k] - i * s[k];
            nr += i * c[k] - q * s[k];
            ni += q * c[k] + i * s[k];
        }
    }
    float n = (BLOCKS - SKIP) * AUDIO_BLOCK * 0.0636396f;
    *pos = (pr * pr + pi * pi) / (n * n);
    *neg = (nr * nr + ni * ni) / (n * n);
}

static void check(int ok, const char *what)
{
    if (!ok) {
        put("  FAIL: ");
        put(what);
        fails++;
    }
}

int test(void)
{
    dsp_init();
    audio_set_rx_filter(20, 2700);
    for (int u = 0; u < 2; u++)
        for (int loud = 0; loud < 2; loud++) {
            float w0 = 0;
            for (int l = 0; l <= CESSB_LEVEL_MAX; l++) {
                float p, n;
                run(u ? AUDIO_TX_SSB_U : AUDIO_TX_SSB_L, l, 1000, loud ? 0.5f : 0.02f, &p, &n);
                /* wanted sideband: whatever the chain gives with CESSB off */
                static int up;
                if (l == 0)
                    up = p > n;
                float w = up ? p : n, o = up ? n : p;
                put(u ? "USB" : "LSB");
                put(loud ? " loud" : " soft");
                put_db(l ? " CESSB on, wanted " : " CESSB off, wanted ", w);
                put_db(" dB, opposite ", o);
                put(" dB");
                check(o < w * 1e-4f, "opposite sideband");
                if (l == 0) {
                    w0 = w;
                } else {                                /* 0, 1, .. dB of drive, clipped at PEP */
                    float e = w0 * powf(10.0f, (l - 1) / 10.0f);
                    e = e > 1 ? 1 : e;
                    check(w > e * 0.89f && w < e * 1.12f, "level");
                }
                put("\n");
            }
        }
    check(dsp_resets == 0, "NaN in the DSP\n");
    put(fails ? "FAILED\n" : "all OK\n");
    return fails != 0;
}

__attribute__((naked, noreturn)) void _start(void)
{
    __asm volatile("bl test\n mov r7, #1\n svc 0\n");   /* Linux exit(test()) */
}
