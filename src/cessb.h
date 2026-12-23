/* Own Controlled Envelope SSB (stock has none), after D. Hershberger W9GR, QEX Nov/Dec 2014: the
 * SSB envelope is clipped to 1 and kept there through the band filters, so the audio limiter's
 * Hilbert overshoots no longer reach the PA. Runs at 16 kHz on the analytic TX signal, see cessb.c.
 * Pure logic (no hardware), host-tested by `make test-cessb` (tools/cessb_test.c). */
#ifndef CESSB_H
#define CESSB_H

#define CESSB_FS     16000
#define CESSB_N      97                 /* taps of each of the two channel filters (odd) */
#define CESSB_DELAY  (CESSB_N)          /* input -> output delay in samples (~6 ms) */

/* Audio channel lo..hi Hz (-6 dB edges). Not from the DSP interrupt: designs the taps into the
 * inactive buffer, then swaps. */
void cessb_set_band(float lo_hz, float hi_hz);
/* Drop the signal history. */
void cessb_reset(void);
/* One sample of the analytic signal (upper sideband: q = Hilbert(i)), in place. */
void cessb_run(float *i, float *q);

#endif
