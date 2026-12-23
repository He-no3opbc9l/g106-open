/* Host test of the controlled envelope SSB stage (src/cessb.c): `make test-cessb`.
 * The TX chain around it as in audio.c tx16(): band-pass, peak limiter to |x| <= 1 on the audio,
 * 191-tap Hilbert -> cessb_run() -> x3 interpolation to 48 kHz, where the envelope is measured.
 * Signals: speech-like (glottal pulses through formants, syllables), two tones, noise.
 * Reported with CESSB off / on: envelope peak, mean power at equal peak (what the PA delivers at a
 * given PEP), opposite sideband and out-of-channel power; then pass-band gain and delay. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "cessb.h"

#define FS   CESSB_FS
#define NT   191
#define SEC  20
#define N    (SEC * FS)
#define NI   66
#define NFFT 4096

static int fails;
static void check(int ok, const char *what)
{
    if (!ok) {
        printf("  FAIL: %s\n", what);
        fails++;
    }
}

static unsigned long long rng = 88172645463325252ull;
static double urand(void)
{
    rng ^= rng << 13;
    rng ^= rng >> 7;
    rng ^= rng << 17;
    return (rng >> 11) * (1.0 / 9007199254740992.0);
}
static double db(double r) { return 10 * log10(r > 1e-30 ? r : 1e-30); }
static double bl(int n, int len)
{
    return 0.42 - 0.5 * cos(2 * M_PI * n / (len - 1)) + 0.08 * cos(4 * M_PI * n / (len - 1));
}

static float x[N], zi[N], zq[N], oi[N], oq[N];

static void band_pass(float lo, float hi)
{
    static float t[N];
    double h[NT], fl = lo / FS, fh = hi / FS;
    for (int n = 0; n < NT; n++) {
        int k = n - NT / 2;
        h[n] = bl(n, NT) * (k ? (sin(2 * M_PI * fh * k) - sin(2 * M_PI * fl * k)) / (M_PI * k) : 2 * (fh - fl));
    }
    for (int n = 0; n < N; n++) {
        double a = 0;
        for (int j = 0; j < NT && j <= n; j++)
            a += h[j] * x[n - j];
        t[n] = a;
    }
    memcpy(x, t, sizeof x);
}

static void gen(int type)
{
    static const double vow[5][3] = {{730, 1090, 2440}, {270, 2290, 3010}, {300, 870, 2240},
                                     {530, 1840, 2480}, {570, 840, 2410}};
    if (type == 1) {
        for (int n = 0; n < N; n++)
            x[n] = 0.6 * (sin(2 * M_PI * 700 * n / FS) + sin(2 * M_PI * 1900 * n / FS));
        return;
    }
    if (type == 2) {
        for (int n = 0; n < N; n++)
            x[n] = 3 * (urand() + urand() + urand() - 1.5);
        return;
    }
    double y[3][2] = {{0}}, ph = 0;
    for (int n = 0; n < N; n++) {
        double t = (double)n / FS, f0 = 120 + 25 * sin(2 * M_PI * 0.7 * t), syl = sin(M_PI * fmod(t * 4, 1));
        const double *f = vow[(int)(t * 4) % 5];
        double s = 0;
        ph += f0 / FS;
        if (ph >= 1) {
            ph -= 1;
            s = 1;
        }
        s += 0.02 * (urand() - 0.5);
        double o = 0;
        for (int k = 0; k < 3; k++) {
            double r = exp(-M_PI * 90 / FS);
            double v = s + 2 * r * cos(2 * M_PI * f[k] / FS) * y[k][0] - r * r * y[k][1];
            y[k][1] = y[k][0];
            y[k][0] = v;
            o += v * (k == 0 ? 1 : k == 1 ? 0.7 : 0.5);
        }
        x[n] = 0.6 * o * syl;
    }
}

/* limiter + Hilbert as in tx16() */
static void analytic(void)
{
    float env = 0;
    for (int n = 0; n < N; n++) {
        float a = fabsf(x[n]);
        env = a > env ? a : env * 0.9995f;
        x[n] *= env > 1 ? 1 / env : 1;
    }
    double h[NT];
    for (int n = 0; n < NT; n++) {
        int k = n - NT / 2;
        h[n] = k & 1 ? 2 / (M_PI * k) * bl(n, NT) : 0;
    }
    for (int n = 0; n < N; n++) {
        double a = 0;
        for (int j = 0; j < NT && j <= n; j++)
            a += h[j] * x[n - j];
        zq[n] = a;
        zi[n] = n >= NT / 2 ? x[n - NT / 2] : 0;
    }
}

/* envelope peak and mean power after x3 interpolation */
static void envelope(const float *i, const float *q, double *peak, double *mean)
{
    double h[NI], sum = 0, pk = 0, p = 0;
    for (int n = 0; n < NI; n++) {
        double k = n - (NI - 1) / 2.0;
        h[n] = sin(2 * M_PI * k / 6) / (M_PI * k) * bl(n, NI);
        sum += h[n];
    }
    long cnt = 0;
    for (int n = FS / 2; n < N; n++)
        for (int f = 0; f < 3; f++) {
            double a = 0, b = 0;
            for (int j = 0; f + 3 * j < NI; j++) {
                a += h[f + 3 * j] * i[n - j];
                b += h[f + 3 * j] * q[n - j];
            }
            double e = (a * a + b * b) * 9 / (sum * sum);
            pk = e > pk ? e : pk;
            p += e;
            cnt++;
        }
    *peak = sqrt(pk);
    *mean = p / cnt;
}

/* power in f1..f2 (Hz, signed) relative to the total, dB */
static double band_db(const float *i, const float *q, double f1, double f2)
{
    static double acc[NFFT];
    memset(acc, 0, sizeof acc);
    for (int s = FS / 2; s + NFFT <= N; s += NFFT * 4) {
        static double re[NFFT], im[NFFT];
        for (int n = 0, r = 0; n < NFFT; n++) {
            double w = bl(n, NFFT);
            re[r] = i[s + n] * w;
            im[r] = q[s + n] * w;
            int m = NFFT >> 1;
            while (m >= 1 && (r & m)) {
                r ^= m;
                m >>= 1;
            }
            r |= m;
        }
        for (int len = 2; len <= NFFT; len <<= 1)
            for (int k = 0; k < len / 2; k++) {
                double c = cos(2 * M_PI * k / len), d = -sin(2 * M_PI * k / len);
                for (int a = k; a < NFFT; a += len) {
                    int b = a + len / 2;
                    double tr = re[b] * c - im[b] * d, ti = re[b] * d + im[b] * c;
                    re[b] = re[a] - tr;
                    im[b] = im[a] - ti;
                    re[a] += tr;
                    im[a] += ti;
                }
            }
        for (int k = 0; k < NFFT; k++)
            acc[k] += re[k] * re[k] + im[k] * im[k];
    }
    double in = 0, all = 0;
    for (int k = 0; k < NFFT; k++) {
        double f = (k < NFFT / 2 ? k : k - NFFT) * (double)FS / NFFT;
        all += acc[k];
        if (f >= f1 && f < f2)
            in += acc[k];
    }
    return db(in / all);
}

static double tone(double f, double amp)
{
    double e = 0;
    cessb_reset();
    for (int n = 0; n < 4000; n++) {
        float a = amp * cos(2 * M_PI * f * n / FS), b = amp * sin(2 * M_PI * f * n / FS);
        cessb_run(&a, &b);
        if (n >= 2000)
            e += a * a + b * b;
    }
    return db(e / 2000 / (amp * amp));
}

int main(void)
{
    static const char *const names[] = {"speech", "2 tones", "noise"};
    static const float his[] = {2000, 2700, 3500, 6000};
    printf("signal   FILT | peak off   on | gain at equal PEP | opposite sb off   on | above FILT+500 off   on\n");
    for (int t = 0; t < 3; t++)
        for (int k = 0; k < 4; k++) {
            float hi = his[k];
            double p0, m0, p1, m1;
            gen(t);
            band_pass(20, hi);
            analytic();
            cessb_set_band(20, hi + 100);       /* as audio_set_rx_filter() */
            cessb_reset();
            for (int n = 0; n < N; n++) {
                oi[n] = zi[n];
                oq[n] = zq[n];
                cessb_run(&oi[n], &oq[n]);
            }
            envelope(zi, zq, &p0, &m0);
            envelope(oi, oq, &p1, &m1);
            double g = db(m1 / (p1 * p1)) - db(m0 / (p0 * p0));
            double s0 = band_db(zi, zq, -8000, -300), s1 = band_db(oi, oq, -8000, -300);
            double u0 = band_db(zi, zq, hi + 500, 8000), u1 = band_db(oi, oq, hi + 500, 8000);
            printf("%-8s %4.0f | %.3f  %.3f | %+5.2f dB          | %6.1f  %6.1f dB   | %6.1f  %6.1f dB\n",
                   names[t], hi, p0, p1, g, s0, s1, u0, u1);
            /* 6 kHz: only ~2.7 samples per period of the bandwidth, peaks fall between the samples */
            check(p1 < (hi > 4000 ? 1.10 : 1.06), "envelope peak");
            check(s1 < -50, "opposite sideband < -50 dB");
            check(u1 < -50, "above the channel < -50 dB");
        }

    printf("speech, FILT 2700: CESSB level -> envelope peak, mean power at equal PEP vs off, out of band\n");
    double last = 0;
    for (int d = 0; d <= 12; d += 3) {
        double p0, m0, p1, m1, k = pow(10, d / 20.0);
        gen(0);
        band_pass(20, 2700);
        analytic();
        cessb_set_band(20, 2800);
        cessb_reset();
        for (int n = 0; n < N; n++) {
            oi[n] = k * zi[n];
            oq[n] = k * zq[n];
            cessb_run(&oi[n], &oq[n]);
        }
        envelope(zi, zq, &p0, &m0);
        envelope(oi, oq, &p1, &m1);
        double g = db(m1 / (p1 * p1)) - db(m0 / (p0 * p0)), u = band_db(oi, oq, 3200, 8000);
        printf("  %2d dB: %.3f  %+5.2f dB  %6.1f dB\n", d, p1, g, u);
        check(p1 < 1.12, "envelope peak with drive");
        check(g > last, "more drive, more mean power");
        check(u < -50, "out of band with drive");
        last = g;
    }

    cessb_set_band(20, 2800);
    printf("FILT 2700, tone at 0.5:");
    static const double fs[] = {-300, -100, 0, 50, 100, 200, 300, 1000, 2400, 2700, 3100};
    for (unsigned k = 0; k < sizeof fs / sizeof fs[0]; k++)
        printf(" %.0f Hz %.1f%s", fs[k], tone(fs[k], 0.5), k + 1 < sizeof fs / sizeof fs[0] ? "," : " dB\n");
    check(fabs(tone(1000, 0.5)) < 0.05, "unity gain below the clip level");
    check(fabs(tone(400, 0.5)) < 0.2 && fabs(tone(2300, 0.5)) < 0.2, "flat 400..2300 Hz");
    check(tone(-400, 0.5) < -70, "one-sided filter");

    cessb_reset();                                      /* envelope step: delay to half amplitude */
    int d = -1;
    for (int n = 0; n < 1000 && d < 0; n++) {
        float a = 0.5 * cos(2 * M_PI * 1375 * n / FS), b = 0.5 * sin(2 * M_PI * 1375 * n / FS);
        cessb_run(&a, &b);
        if (hypot(a, b) >= 0.25)
            d = n;
    }
    printf("delay %d samples = %.1f ms\n", d, d * 1000.0 / FS);
    check(abs(d - CESSB_DELAY) <= 1, "delay = CESSB_DELAY");

    cessb_reset();                                      /* absurd levels, then silence */
    float a = 0, b = 0;
    int fin = 1;
    for (int n = 0; n < 5000; n++) {
        a = n < 4000 ? (urand() - 0.5) * 1e6 : 0;
        b = n < 4000 ? (urand() - 0.5) * 1e6 : 0;
        cessb_run(&a, &b);
        fin &= isfinite(a) && isfinite(b) && hypot(a, b) < 2;
    }
    check(fin && a == 0 && b == 0, "bounded on overload, silent after it");
    printf(fails ? "%d FAILED\n" : "all OK\n", fails);
    return fails != 0;
}
