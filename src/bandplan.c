/* Band edges: the SDR++ band plans (GPL-3, root/res/bandplans): russia.json (Raov), gaps filled
 * from united-kingdom.json (John Donkersley: 60 m, 41 m, marine, aeronautical, ...). CW / digital /
 * voice parts of the ham bands: the same file, refined with the IARU Region 1 HF band plan
 * (16 Oct 2020). Deviations:
 *  - the 2 kHz beacon slots inside digital segments (14.100, 18.110, 24.930 MHz) are not separate
 *    (the mode would flip twice while tuning through them);
 *  - FT8 dial frequencies outside the digital segments (5357, 7074 kHz) are 3 kHz U-D segments.
 * Digital = U-D on every band (FT8 / PSK convention). */
#include <stdio.h>
#include "bandplan.h"
#include "settings.h"

enum { K_HAM, K_BC, K_MW, K_AIR, K_SEA, K_CB };

typedef struct {
    uint32_t lo, hi;        /* 100 Hz units, lo <= f < hi */
    uint8_t kind, metres, mode;
} seg_t;

static const seg_t plan[] = {   /* ascending, no overlaps */
    {5200, 16065, K_MW, 0, MODE_AM},
    {18100, 18380, K_HAM, 160, MODE_CW},
    {18380, 18430, K_HAM, 160, MODE_UD},
    {18430, 20000, K_HAM, 160, MODE_LSB},
    {20450, 23000, K_SEA, 0, MODE_USB},
    {23000, 24950, K_BC, 120, MODE_AM},
    {25000, 28500, K_SEA, 0, MODE_USB},
    {28500, 31550, K_AIR, 0, MODE_USB},
    {32000, 34000, K_BC, 90, MODE_AM},
    {34000, 35000, K_AIR, 0, MODE_USB},
    {35000, 35700, K_HAM, 80, MODE_CW},
    {35700, 36000, K_HAM, 80, MODE_UD},
    {36000, 38000, K_HAM, 80, MODE_LSB},
    {39000, 40000, K_BC, 75, MODE_AM},
    {40630, 44380, K_SEA, 0, MODE_USB},
    {46500, 47500, K_AIR, 0, MODE_USB},
    {47500, 50600, K_BC, 60, MODE_AM},
    {52585, 53515, K_HAM, 60, MODE_USB},
    {53515, 53540, K_HAM, 60, MODE_CW},
    {53540, 53570, K_HAM, 60, MODE_USB},
    {53570, 53600, K_HAM, 60, MODE_UD},
    {53600, 54065, K_HAM, 60, MODE_USB},
    {54500, 57300, K_AIR, 0, MODE_USB},
    {59000, 62000, K_BC, 49, MODE_AM},
    {62000, 65250, K_SEA, 0, MODE_USB},
    {65250, 67650, K_AIR, 0, MODE_USB},
    {70000, 70400, K_HAM, 40, MODE_CW},
    {70400, 70530, K_HAM, 40, MODE_UD},
    {70530, 70740, K_HAM, 40, MODE_LSB},
    {70740, 70770, K_HAM, 40, MODE_UD},
    {70770, 72000, K_HAM, 40, MODE_LSB},
    {72000, 74500, K_BC, 41, MODE_AM},
    {81950, 88150, K_SEA, 0, MODE_USB},
    {88150, 90400, K_AIR, 0, MODE_USB},
    {94000, 99000, K_BC, 31, MODE_AM},
    {100050, 101000, K_AIR, 0, MODE_USB},
    {101000, 101300, K_HAM, 30, MODE_CW},
    {101300, 101500, K_HAM, 30, MODE_UD},
    {111750, 114000, K_AIR, 0, MODE_USB},
    {116000, 122300, K_BC, 25, MODE_AM},
    {122300, 132000, K_SEA, 0, MODE_USB},
    {132000, 133600, K_AIR, 0, MODE_USB},
    {135700, 138700, K_BC, 22, MODE_AM},
    {140000, 140700, K_HAM, 20, MODE_CW},
    {140700, 141120, K_HAM, 20, MODE_UD},
    {141120, 143500, K_HAM, 20, MODE_USB},
    {150100, 151000, K_AIR, 0, MODE_USB},
    {151000, 158000, K_BC, 19, MODE_AM},
    {163600, 174100, K_SEA, 0, MODE_USB},
    {174800, 179000, K_BC, 16, MODE_AM},
    {179000, 180300, K_AIR, 0, MODE_USB},
    {180680, 180950, K_HAM, 17, MODE_CW},
    {180950, 181200, K_HAM, 17, MODE_UD},
    {181200, 181680, K_HAM, 17, MODE_USB},
    {187800, 189000, K_SEA, 0, MODE_USB},
    {189000, 190200, K_BC, 15, MODE_AM},
    {196800, 199900, K_SEA, 0, MODE_USB},
    {210000, 210700, K_HAM, 15, MODE_CW},
    {210700, 211200, K_HAM, 15, MODE_UD},
    {211200, 211510, K_HAM, 15, MODE_CW},
    {211510, 214500, K_HAM, 15, MODE_USB},
    {214500, 218500, K_BC, 13, MODE_AM},
    {218700, 220000, K_AIR, 0, MODE_USB},
    {232000, 233500, K_AIR, 0, MODE_USB},
    {248900, 249150, K_HAM, 12, MODE_CW},
    {249150, 249400, K_HAM, 12, MODE_UD},
    {249400, 249900, K_HAM, 12, MODE_USB},
    {256500, 261000, K_BC, 11, MODE_AM},
    {269600, 274100, K_CB, 0, MODE_AM},
    {276000, 280000, K_CB, 0, MODE_NFM},
    {280000, 280700, K_HAM, 10, MODE_CW},
    {280700, 281900, K_HAM, 10, MODE_UD},
    {281900, 283000, K_HAM, 10, MODE_CW},       /* beacons */
    {283000, 283200, K_HAM, 10, MODE_UD},
    {283200, 291000, K_HAM, 10, MODE_USB},
    {291000, 293000, K_HAM, 10, MODE_NFM},
    {293000, 295100, K_HAM, 10, MODE_USB},      /* satellites */
    {295100, 297000, K_HAM, 10, MODE_NFM},
};
#define SEGS ((int)(sizeof plan / sizeof plan[0]))

int bandplan_find(uint32_t hz)
{
    for (int i = 0; i < SEGS && hz >= plan[i].lo * 100; i++)
        if (hz < plan[i].hi * 100)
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
