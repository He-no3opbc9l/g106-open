/* Host test of the S-meter level (src/spectrum.c): `make test-smeter`.
 * Synthetic front-end I/Q frames go through spectrum_poll(); expected level of a carrier with
 * envelope A = 20 log10(A * 511.5 / 2048) + 1 dB (stock formula, carrier on a bin). */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include "audio.h"
#include "settings.h"
#include "spectrum.h"

#define N  1024
#define FS 48000.0

int16_t smeter_cal;
static float *cap;
void audio_spectrum_capture(float *buf, unsigned n) { (void)n; cap = buf; }
bool audio_spectrum_ready(void) { return true; }

static int fails;
static void check(const char *what, double got, double want, double tol)
{
    int ok = fabs(got - want) <= tol;
    printf("%-46s %8.2f dBm, want %8.2f +-%.1f  %s\n", what, got, want, tol, ok ? "ok" : "FAIL");
    fails += !ok;
}

static double urand(void) { return (rand() + 1.0) / (RAND_MAX + 2.0); }
static double carrier_dbm(double a) { return 20 * log10(a * 511.5 / 2048) + 1; }

static void clear(void)
{
    for (int i = 0; i < 2 * N; i++)
        cap[i] = 0;
}
/* The raw spectrum is inverted: RF offset +f is exp(-jwt). */
static void add_tone(double a, double f)
{
    double p = 2 * M_PI * urand();
    for (int i = 0; i < N; i++) {
        cap[2 * i] += a * cos(2 * M_PI * f * i / FS + p);
        cap[2 * i + 1] -= a * sin(2 * M_PI * f * i / FS + p);
    }
}
static void add_noise(double rms)       /* complex white noise, total rms over 48 kHz */
{
    for (int i = 0; i < 2 * N; i++)
        cap[i] += rms * sqrt(-log(urand())) * cos(2 * M_PI * urand());
}
static double level(int mode, bool preamp, double lo, double hi)
{
    if (!spectrum_poll(mode, 0, preamp, 1.0f, false, lo, hi))
        fails++;
    return spectrum_dbm();
}

int main(void)
{
    const double a = 1e-3, ref = carrier_dbm(a);
    spectrum_init();

    double mn = 1e9, mx = -1e9;
    for (double f = 300; f <= 2500; f += 7) {
        clear();
        add_tone(a, f);
        double l = level(MODE_USB, false, 150, 2700);
        mn = l < mn ? l : mn;
        mx = l > mx ? l : mx;
    }
    check("USB carrier 300..2500 Hz, lowest", mn, ref, 0.2);
    check("USB carrier 300..2500 Hz, highest", mx, ref, 0.2);

    clear(); add_tone(a, -1000);
    check("LSB carrier", level(MODE_LSB, false, -2700, -150), ref, 0.2);
    clear(); add_tone(a, 1000); add_tone(100 * a, -1000);
    check("USB carrier, +40 dB in the other sideband", level(MODE_USB, false, 150, 2700), ref, 0.3);
    clear(); add_tone(a, 1500); add_tone(100 * a, 9000);
    check("U-D carrier, +40 dB neighbour at 9 kHz", level(MODE_UD, false, 150, 3000), ref, 0.3);

    mn = 1e9, mx = -1e9;
    for (double t = 500; t <= 1000; t += 3) {
        clear(); add_tone(a, t);
        double l = level(MODE_CW, false, t - 94, t + 94);
        mn = l < mn ? l : mn;
        mx = l > mx ? l : mx;
    }
    check("CW 50 Hz filter, tone 500..1000 Hz, lowest", mn, ref, 0.3);
    check("CW 50 Hz filter, tone 500..1000 Hz, highest", mx, ref, 0.3);

    clear(); add_tone(a, -100);
    for (int i = 0; i < N; i++) {
        cap[2 * i] += 20 * a;
        cap[2 * i + 1] -= 7 * a;
    }
    check("AM carrier (LO + 100 Hz), DC offset +26 dB", level(MODE_AM, false, -4100, 3900), ref, 0.7);

    static const double bw[3] = {1200, 2400, 5850};
    for (int k = 0; k < 3; k++) {
        double p = 0, rms = 1e-2;
        for (int i = 0; i < 400; i++) {
            clear(); add_noise(rms);
            p += pow(10, level(MODE_USB, false, 150, 150 + bw[k]) / 10);
        }
        char t[64];
        snprintf(t, sizeof t, "noise in %.0f Hz = carrier of equal power", bw[k]);
        check(t, 10 * log10(p / 400), carrier_dbm(rms * sqrt(bw[k] / FS)), 0.4);
    }

    clear(); add_tone(a, 1000);
    check("preamp on", level(MODE_USB, true, 150, 2700), ref - 12, 0.2);
    smeter_cal = -7;
    clear(); add_tone(a, 1000);
    check("S-METER CAL -7 dB", level(MODE_USB, false, 150, 2700), ref - 7, 0.2);
    clear(); add_tone(a, 46.875 * 20);
    spectrum_poll(MODE_USB, 0, false, 1.0f, true, 150, 2700);
    check("TX as stock (peak bin - 60 dB), no CAL", spectrum_dbm(), ref - 45, 0.2);

    printf(fails ? "%d FAILED\n" : "all ok\n", fails);
    return fails != 0;
}
