/* Controlled Envelope SSB, see cessb.h. Per 16 kHz sample:
 *   shift the channel centre to 0 Hz -> clip the envelope to 1 (phase kept) -> low-pass ->
 *   overshoot control -> low-pass -> shift back.
 * The real low-pass around the shifted centre is a one-sided band-pass for the analytic signal:
 * it removes the clipping products next to the channel, on the opposite sideband and at the
 * carrier. Filtering brings overshoots back (the products it removes were holding the envelope
 * down), so the second stage divides by 1 + 1.95 (peak - 1), more than needed, peak = the largest
 * envelope of 3 neighbouring samples: what the second filter then restores ends up near 1. Gain
 * and window as in WDSP osctrl.c (0.3 / bandwidth, at least 3 samples = 3 for all our widths). */
#include <math.h>
#include <string.h>
#include "cessb.h"

#define PI_F    3.14159265f
#define HALF    (CESSB_N / 2)
#define OS_GAIN 1.95f

#ifdef __arm__
#define CCM __attribute__((section(".ccm")))    /* NOLOAD: cessb_reset() before use */
#else
#define CCM
#endif

typedef struct {
    float h[HALF + 1];                  /* symmetric FIR: first half + centre */
    float c, s;                         /* rotation per sample by the channel centre */
} band_t;
static band_t band[2];
static const band_t *volatile cur = &band[0];

typedef struct {
    float x[2 * 2 * CESSB_N];           /* I/Q pairs, stored twice: linear window at any position */
    unsigned pos;
} fir_t;
static fir_t f1 CCM, f2 CCM;
static float ph_c = 1.0f, ph_s;         /* channel centre oscillator */
static float z1_i, z1_q, e1, e2;        /* overshoot control: previous sample, last two envelopes */

void cessb_set_band(float lo_hz, float hi_hz)
{
    band_t *b = cur == &band[0] ? &band[1] : &band[0];
    float fc = (hi_hz - lo_hz) / 2 / CESSB_FS, sum = 0;
    for (int n = 0; n <= HALF; n++) {
        float k = n - HALF, w = 2 * PI_F * n / (CESSB_N - 1);
        float s = k != 0 ? sinf(2 * PI_F * fc * k) / (PI_F * k) : 2 * fc;
        b->h[n] = s * (0.54f - 0.46f * cosf(w));
        sum += n < HALF ? 2 * b->h[n] : b->h[n];
    }
    for (int n = 0; n <= HALF; n++)
        b->h[n] /= sum;
    float w0 = PI_F * (lo_hz + hi_hz) / CESSB_FS;
    b->c = cosf(w0);
    b->s = sinf(w0);
    cur = b;
}

void cessb_reset(void)
{
    memset(&f1, 0, sizeof f1);
    memset(&f2, 0, sizeof f2);
    ph_c = 1.0f;
    ph_s = z1_i = z1_q = e1 = e2 = 0;
}

static void fir(fir_t *f, const float *h, float *i, float *q)
{
    float *p = &f->x[2 * f->pos];
    p[0] = p[2 * CESSB_N] = *i;
    p[1] = p[2 * CESSB_N + 1] = *q;
    f->pos = f->pos == CESSB_N - 1 ? 0 : f->pos + 1;
    const float *a = &f->x[2 * f->pos], *b = a + 2 * (CESSB_N - 1), *end = h + HALF;
    float si = 0, sq = 0, ti = 0, tq = 0;
    while (h + 1 < end) {               /* two pairs per turn, own sums (VFMA latency) */
        float c0 = h[0], c1 = h[1];
        si += c0 * (a[0] + b[0]);
        sq += c0 * (a[1] + b[1]);
        ti += c1 * (a[2] + b[-2]);
        tq += c1 * (a[3] + b[-1]);
        h += 2;
        a += 4;
        b -= 4;
    }
    if (h < end) {
        si += h[0] * (a[0] + b[0]);
        sq += h[0] * (a[1] + b[1]);
        h++;
        a += 2;
    }
    si += ti;
    sq += tq;
    *i = si + *h * a[0];
    *q = sq + *h * a[1];
}

void cessb_run(float *pi, float *pq)
{
    const band_t *b = cur;
    float c = ph_c * b->c - ph_s * b->s, s = ph_s * b->c + ph_c * b->s;
    float k = 1.5f - 0.5f * (c * c + s * s);    /* keep the oscillator at amplitude 1 */
    ph_c = c *= k;
    ph_s = s *= k;

    float i = *pi * c + *pq * s, q = *pq * c - *pi * s;
    float e = i * i + q * q;
    if (e > 1.0f) {
        e = 1.0f / sqrtf(e);
        i *= e;
        q *= e;
    }
    fir(&f1, b->h, &i, &q);

    float e0 = i * i + q * q, m = e0 > e1 ? e0 : e1;    /* squared envelopes, output 1 sample late */
    m = m > e2 ? m : e2;
    e2 = e1;
    e1 = e0;
    float g = m > 1.0f ? 1.0f / (1.0f + OS_GAIN * (sqrtf(m) - 1.0f)) : 1.0f;
    float oi = z1_i * g, oq = z1_q * g;
    z1_i = i;
    z1_q = q;
    fir(&f2, b->h, &oi, &oq);

    *pi = oi * c - oq * s;
    *pq = oq * c + oi * s;
}
