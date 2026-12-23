/* Band plan 0.55..30 MHz for the band label and AUTO MODE (own; stock has neither). */
#ifndef BANDPLAN_H
#define BANDPLAN_H

#include <stddef.h>
#include <stdint.h>

/* Segment holding the frequency, or -1 (not in the plan). */
int bandplan_find(uint32_t hz);
/* Usual mode of a segment (MODE_*). */
int bandplan_mode(int seg);
/* "40m", "BC 49m", "BC MW", "AIR", "SEA", "CB" or the Russian text, at most 8 characters. */
void bandplan_label(int seg, int lang, char *t, size_t n);

#endif
