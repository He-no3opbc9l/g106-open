/* Band edges: the SDR++ band plans (GPL-3, root/res/bandplans): russia.json (Raov), gaps filled
 * from united-kingdom.json (John Donkersley: 60 m, 41 m, marine, aeronautical, ...). CW / digital /
 * voice parts of the ham bands: the same file, refined with the IARU Region 1 HF band plan
 * (16 Oct 2020). Deviations:
 *  - the 2 kHz beacon slots inside digital segments (14.100, 18.110, 24.930 MHz) are not separate
 *    (the mode would flip twice while tuning through them);
 *  - FT8 dial frequencies outside the digital segments (5357, 7074 kHz) are 3 kHz U-D segments.
 * Digital = U-D on every band (FT8 / PSK convention).
 * Regions 2 and 3 (`band_region`) have their own 160 / 80 / 60 / 40 m, 41 / 75 m and MW rows: IARU
 * Region 2 band plan (September 2020), Region 3 document R3-004 (3 September 2019), broadcast edges
 * from SDR++ usa.json / australia.json. Where those plans allow phone together with narrow modes the
 * row is phone, with a 3 kHz U-D segment at the FT8 frequency. */
#include <stdio.h>
#include "bandplan.h"
#include "settings.h"

enum { K_HAM, K_BC, K_MW, K_AIR, K_SEA, K_CB };

typedef struct {
    uint32_t lo, hi;        /* 100 Hz units, lo <= f < hi */
    uint8_t kind, metres, mode;
    uint8_t regions;        /* R1 | R2 | R3, ALL = 0 */
} seg_t;

enum { ALL = 0, R1 = 1, R2 = 2, R3 = 4 };

static const seg_t plan[] = {   /* no overlaps within a region */
    {5200, 16065, K_MW, 0, MODE_AM, R1 | R3},
    {5200, 17050, K_MW, 0, MODE_AM, R2},
    {18100, 18380, K_HAM, 160, MODE_CW, R1},
    {18380, 18430, K_HAM, 160, MODE_UD, R1},
    {18430, 20000, K_HAM, 160, MODE_LSB, ALL},
    {18000, 18100, K_HAM, 160, MODE_UD, R2},
    {18100, 18400, K_HAM, 160, MODE_CW, R2},
    {18400, 18430, K_HAM, 160, MODE_UD, R2},
    {18000, 18300, K_HAM, 160, MODE_CW, R3},
    {18300, 18430, K_HAM, 160, MODE_UD, R3},
    {20450, 23000, K_SEA, 0, MODE_USB, ALL},
    {23000, 24950, K_BC, 120, MODE_AM, ALL},
    {25000, 28500, K_SEA, 0, MODE_USB, ALL},
    {28500, 31550, K_AIR, 0, MODE_USB, ALL},
    {32000, 34000, K_BC, 90, MODE_AM, ALL},
    {34000, 35000, K_AIR, 0, MODE_USB, ALL},
    {35000, 35700, K_HAM, 80, MODE_CW, R1 | R2},
    {35700, 36000, K_HAM, 80, MODE_UD, R1 | R2},
    {36000, 38000, K_HAM, 80, MODE_LSB, R1},
    {39000, 40000, K_BC, 75, MODE_AM, R1},
    {36000, 40000, K_HAM, 80, MODE_LSB, R2},
    {35000, 35350, K_HAM, 80, MODE_CW, R3},
    {35350, 35730, K_HAM, 80, MODE_LSB, R3},
    {35730, 35760, K_HAM, 80, MODE_UD, R3},
    {35760, 39000, K_HAM, 80, MODE_LSB, R3},
    {39500, 40000, K_BC, 75, MODE_AM, R3},
    {40630, 44380, K_SEA, 0, MODE_USB, ALL},
    {46500, 47500, K_AIR, 0, MODE_USB, ALL},
    {47500, 50600, K_BC, 60, MODE_AM, ALL},
    {52585, 53515, K_HAM, 60, MODE_USB, R1},
    {53515, 53540, K_HAM, 60, MODE_CW, R1},
    {53540, 53570, K_HAM, 60, MODE_USB, ALL},
    {53570, 53600, K_HAM, 60, MODE_UD, ALL},
    {53600, 54065, K_HAM, 60, MODE_USB, R1},
    {53515, 53540, K_HAM, 60, MODE_CW, R2 | R3},
    {53600, 53660, K_HAM, 60, MODE_USB, R2 | R3},
    {53660, 53665, K_HAM, 60, MODE_UD, R2 | R3},
    {54500, 57300, K_AIR, 0, MODE_USB, ALL},
    {59000, 62000, K_BC, 49, MODE_AM, ALL},
    {62000, 65250, K_SEA, 0, MODE_USB, ALL},
    {65250, 67650, K_AIR, 0, MODE_USB, ALL},
    {70000, 70400, K_HAM, 40, MODE_CW, R1 | R2},
    {70400, 70530, K_HAM, 40, MODE_UD, R1},
    {70530, 70740, K_HAM, 40, MODE_LSB, R1},
    {70740, 70770, K_HAM, 40, MODE_UD, ALL},
    {70770, 72000, K_HAM, 40, MODE_LSB, R1},
    {72000, 74500, K_BC, 41, MODE_AM, R1 | R3},
    {70400, 70500, K_HAM, 40, MODE_UD, R2},
    {70500, 70740, K_HAM, 40, MODE_LSB, R2},
    {70770, 73000, K_HAM, 40, MODE_LSB, R2},
    {73000, 74500, K_BC, 41, MODE_AM, R2},
    {70000, 70300, K_HAM, 40, MODE_CW, R3},
    {70300, 70400, K_HAM, 40, MODE_UD, R3},
    {70400, 70740, K_HAM, 40, MODE_LSB, R3},
    {70770, 72000, K_HAM, 40, MODE_LSB, R3},
    {81950, 88150, K_SEA, 0, MODE_USB, ALL},
    {88150, 90400, K_AIR, 0, MODE_USB, ALL},
    {94000, 99000, K_BC, 31, MODE_AM, ALL},
    {100050, 101000, K_AIR, 0, MODE_USB, ALL},
    {101000, 101300, K_HAM, 30, MODE_CW, ALL},
    {101300, 101500, K_HAM, 30, MODE_UD, ALL},
    {111750, 114000, K_AIR, 0, MODE_USB, ALL},
    {116000, 122300, K_BC, 25, MODE_AM, ALL},
    {122300, 132000, K_SEA, 0, MODE_USB, ALL},
    {132000, 133600, K_AIR, 0, MODE_USB, ALL},
    {135700, 138700, K_BC, 22, MODE_AM, ALL},
    {140000, 140700, K_HAM, 20, MODE_CW, ALL},
    {140700, 141120, K_HAM, 20, MODE_UD, ALL},
    {141120, 143500, K_HAM, 20, MODE_USB, ALL},
    {150100, 151000, K_AIR, 0, MODE_USB, ALL},
    {151000, 158000, K_BC, 19, MODE_AM, ALL},
    {163600, 174100, K_SEA, 0, MODE_USB, ALL},
    {174800, 179000, K_BC, 16, MODE_AM, ALL},
    {179000, 180300, K_AIR, 0, MODE_USB, ALL},
    {180680, 180950, K_HAM, 17, MODE_CW, ALL},
    {180950, 181200, K_HAM, 17, MODE_UD, ALL},
    {181200, 181680, K_HAM, 17, MODE_USB, ALL},
    {187800, 189000, K_SEA, 0, MODE_USB, ALL},
    {189000, 190200, K_BC, 15, MODE_AM, ALL},
    {196800, 199900, K_SEA, 0, MODE_USB, ALL},
    {210000, 210700, K_HAM, 15, MODE_CW, ALL},
    {210700, 211200, K_HAM, 15, MODE_UD, ALL},
    {211200, 211510, K_HAM, 15, MODE_CW, ALL},
    {211510, 214500, K_HAM, 15, MODE_USB, ALL},
    {214500, 218500, K_BC, 13, MODE_AM, ALL},
    {218700, 220000, K_AIR, 0, MODE_USB, ALL},
    {232000, 233500, K_AIR, 0, MODE_USB, ALL},
    {248900, 249150, K_HAM, 12, MODE_CW, ALL},
    {249150, 249400, K_HAM, 12, MODE_UD, ALL},
    {249400, 249900, K_HAM, 12, MODE_USB, ALL},
    {256500, 261000, K_BC, 11, MODE_AM, ALL},
    {269600, 274100, K_CB, 0, MODE_AM, ALL},
    {276000, 280000, K_CB, 0, MODE_NFM, R1},
    {280000, 280700, K_HAM, 10, MODE_CW, ALL},
    {280700, 281900, K_HAM, 10, MODE_UD, ALL},
    {281900, 283000, K_HAM, 10, MODE_CW, ALL},       /* beacons */
    {283000, 283200, K_HAM, 10, MODE_UD, ALL},
    {283200, 291000, K_HAM, 10, MODE_USB, R1 | R3},
    {291000, 293000, K_HAM, 10, MODE_NFM, R1 | R3},
    {283200, 290000, K_HAM, 10, MODE_USB, R2},
    {290000, 292000, K_HAM, 10, MODE_AM, R2},
    {292000, 293000, K_HAM, 10, MODE_USB, R2},
    {293000, 295100, K_HAM, 10, MODE_USB, ALL},      /* satellites */
    {295100, 297000, K_HAM, 10, MODE_NFM, ALL},
};
#define SEGS ((int)(sizeof plan / sizeof plan[0]))

int bandplan_find(uint32_t hz)
{
    for (int i = 0; i < SEGS; i++)
        if ((!plan[i].regions || (plan[i].regions & 1 << band_region)) &&
            hz >= plan[i].lo * 100 && hz < plan[i].hi * 100)
            return i;
    return -1;
}

int bandplan_mode(int seg)
{
    return plan[seg].mode;
}

void bandplan_label(int seg, int lang, char *t, size_t n)
{
    static const char *const fmt[][LANG_COUNT] = {
        [K_HAM] = {"%dm", "%dм"}, [K_BC] = {"BC %dm", "ВЕЩ %dм"}, [K_MW] = {"BC MW", "ВЕЩ СВ"},
        [K_AIR] = {"AIR", "АВИА"}, [K_SEA] = {"SEA", "МОРЕ"}, [K_CB] = {"CB", "СИ-БИ"},
    };
    snprintf(t, n, fmt[plan[seg].kind][lang == LANG_RU], plan[seg].metres);
}
