/* Main receiver screen and controls, following stock behaviour (docs/stock_spec.md):
 *   screen: stock layout (0x08034374): top bar icons + mode, VFO label + big frequency with the
 *           tuning-step digit inverted, other VFO below, S-meter at y 42
 *   tune encoder: frequency += 10^digit, or 500 Hz with the cursor on the kHz / Hz dot (own)
 *                 (550 kHz .. 30 MHz), ignored when locked;
 *                 memory mode: next/previous stored channel;
 *                 while the soft-key panel is open it selects the page (1..5)
 *   tune push: step digit cursor right over Hz / kHz (own; stock: open/close the soft-key panel), long 0.5 s: RIT
 *              on / off (own); SETTINGS > SYSTEM > TUNE PUSH swaps the two. With RIT on the dial turns the
 *              receive offset (10 Hz steps, +-9.99 kHz) and the other press zeroes it
 *   aux encoder: volume 0..46 (stock curve)
 *   MODE short: next enabled mode (LSB L-D USB U-D CW NFM AM)   MODE long: preamp on/off
 *   BAND-/BAND+ short: band slot (memory mode: channel) down/up   long: step digit left/right
 *              (own: SETTINGS > SYSTEM > BAND PUSH swaps short and long)
 *   BAND- + BAND+: lock      volume push: PB0 toggle (stock), long 1 s: SETTINGS menu (own)
 *   F1..F4: soft keys of the current page; the first press only opens the panel (stock). Own: a set
 *           of up to 6 pages per mode group (phone / CW / data), assigned in SETTINGS > SYSTEM >
 *           SOFT KEYS; empty pages are skipped. Special ones:
 *                         FILT = RX/TX audio filter of the current mode (SSB, DATA, AM 2.0..6.0 kHz,
 *                         NFM 2.0..3.0 kHz; CW opens CWF),
 *                         ZOOM = scope zoom 1.0x..3.0x (AGC speed: SETTINGS > RX),
 *                         SQL = squelch level of the current mode (NFM, else SSB) OFF / 1..30
 *                               (S-meter threshold, arrow on the meter); long = squelch on / off,
 *                         SETT = SETTINGS menu (categories RX / TX / CW / DISPLAY / SYSTEM: all
 *                         own and advanced settings, see the SETTINGS menu section below)
 *   WFM (page 5 F1, stock 0x08033990): broadcast FM 87..108 MHz on the FM chip, see fm_key()
 *   dialogs: MW / MC (QUIT = F1, SAVE / CLR = F4, tune encoder = channel), VER, message box,
 *            setting editor (stock 0x080313a0: QUIT = F1, SAVE = F4 or tune push)
 * Deviations from stock: NFM (RX + TX) is enabled; see README for own settings and UI changes. */
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "keyer.h"
#include "cwdec.h"
#include "nr.h"
#include <math.h>
#include "stm32f4.h"
#include "system.h"
#include "display.h"
#include "input.h"
#include "beep.h"
#include "audio.h"
#include "codec.h"
#include "rf.h"
#include "settings.h"
#include "radio.h"
#include "spectrum.h"
#include "fm.h"
#include "board.h"
#include "cat.h"
#include "i2c.h"
#include "versaclock.h"
#include "bandplan.h"

#define F_MIN 550000u
#define F_MAX 30000000u

#define PANEL_MS 3000
#define POPUP_MS 2000
#define MSGBOX_MS 2000
#define BLINK_MS 500
#define BRAND "G106 OPEN"                /* caption when no call sign is set */

/* Boot / power-off caption (stock boot 0x0803458c): the call sign, else the brand line, centred
 * in (0,49)-(127,63). */
static void draw_caption(void)
{
    char cs[16];
    settings_read_callsign(cs);
    const char *t = cs[0] ? cs : BRAND;
    lcd_text_f(&font8, (128 - lcd_text_width(&font8, t)) / 2, 49 + (15 - font8.height) / 2, t, false);
}

typedef enum { UI_MAIN, UI_MW, UI_MC, UI_VER, UI_MSGBOX, UI_EDIT, UI_FM, UI_CSN, UI_MENU, UI_TXCAL, UI_DEBUG, UI_KEYS, UI_MSG } ui_state_t;

/* Bilingual string pair (EN / RU). */
typedef struct { const char *s[LANG_COUNT]; } lstr_t;
#define L(en, ru) {{(en), (ru)}}
static inline const char *tr(lstr_t l) { return l.s[ui_lang < LANG_COUNT ? ui_lang : 0]; }
#define TR(en, ru) (ui_lang == LANG_RU ? (ru) : (en))

/* Stock setting editor descriptor (0x080313a0): range, label, value text, storage. */
typedef enum { ST_SETTINGS, ST_PARAM2, ST_WORKPARAMS, ST_OWN } store_t;
typedef struct {
    int min, max;
    const char *label;
    const char *fmt;                /* printf format, or NULL if names are used;
                                       "%k" = value in 100 Hz shown as kHz with one decimal,
                                       "%z" = value x10 shown as a zoom factor "2.5x",
                                       "%e" = EQ value 0..24 shown as -12..+12 dB,
                                       "%h" = value in 0.5 dB shown as "12.5dB",
                                       "%o" = number, 0 shown as "OFF"/"ВЫКЛ",
                                       "%r" = signed offset from the middle of the range,
                                       "%p" = 0.01 ppm shown as "+1.23ppm",
                                       "%D" = signed dB / дБ,
                                       "%a" = dB, 0 shown as "AUTO"/"АВТО",
                                       "%c" = 0 shown as "OFF"/"ВЫКЛ", else value - 1 in dB,
                                       "%H" = integer Hz / Гц,
                                       "%M" = integer ms / мс,
                                       "%S" = integer s / с,
                                       "%W" = integer WPM / зн/м */
    const char *const *names;       /* EN value names indexed by value */
    const char *const *names_ru;    /* RU value names (NULL = use names) */
    void *var;
    uint8_t size;                   /* 1, 2 = int16 */
    store_t store;
} setting_t;

static const char *const cw_flt_names[] = {"50Hz ", "250Hz", "500Hz"};
static const char *const cw_flt_names_ru[] = {"50Гц ", "250Гц", "500Гц"};
static const char *const cw_ratio_names[] = {"2.0", "2.5", "3.0", "3.5", "4.0"};
static const char *const key_mode_names[] = {"MAN", "AUTO-L", "AUTO-R"};
static const char *const key_mode_names_ru[] = {"РУЧН", "АВТ-Л", "АВТ-П"};
static const char *const iambic_names[] = {"MODE-A", "MODE-B"};
static const char *const iambic_names_ru[] = {"РЕЖ-А", "РЕЖ-Б"};
static const char *const disp_names[] = {"SCOPE+S", "SCOPE", "BIG SCOPE:)"};
static const char *const disp_names_ru[] = {"СПЕКТР+S", "СПЕКТР", "БОЛЬШОЙ"};
static const char *const txp_names[] = {"LOW ", "MID ", "HIGH"};
static const char *const txp_names_ru[] = {"НИЗ ", "СРД ", "ВЫС "};

static const setting_t set_cw_flt = {0, 2, "CW FLT:", NULL, cw_flt_names, cw_flt_names_ru,
                                     &stock_settings.cw_filter, 2, ST_SETTINGS};
static const setting_t set_cw_tone = {500, 1000, "CW TONE:", "%H", NULL, NULL,
                                      &stock_settings.cw_tone, 2, ST_SETTINGS};
static const setting_t set_cw_ratio = {0, 4, "CW RATIO:", NULL, cw_ratio_names, NULL,
                                       &stock_settings.cw_ratio, 2, ST_SETTINGS};
static const setting_t set_qsk_time = {0, 1000, "QSK TIME:", "%M", NULL, NULL,
                                       &stock_settings.qsk_time, 2, ST_SETTINGS};
static const setting_t set_key_speed = {5, 50, "KEY SPEED:", "%W", NULL, NULL,
                                        &stock_settings.key_speed, 1, ST_SETTINGS};
static const setting_t set_key_mode = {0, 2, "M/L/R:", NULL, key_mode_names, key_mode_names_ru,
                                       &stock_settings.key_mode, 1, ST_SETTINGS};
static const setting_t set_iambic = {0, 1, "IAMBIC:", NULL, iambic_names, iambic_names_ru,
                                     &stock_settings.iambic, 1, ST_SETTINGS};
static const setting_t set_disp = {0, 2, "DISP:", NULL, disp_names, disp_names_ru,
                                   &stock_settings.disp, 1, ST_SETTINGS};
/* MG: stock 0..30 (MICPGA 0..15 dB), ours up to 60 = +30 dB; param2 keeps min(v, 30). */
static const setting_t set_mic_gain = {0, 60, "MIC GAIN:", "%h", NULL, NULL, &mic_gain, 1, ST_OWN};
/* Own (not in stock): SSB/AM receive high cut, 1.8..6.0 kHz in 0.1 kHz steps. */
static const setting_t set_filt[FILT_COUNT] = {
    {20, 60, "FILT SSB:", "%k", NULL, NULL, &filt_hi[FILT_SSB], 1, ST_OWN},
    {20, 60, "FILT DATA:", "%k", NULL, NULL, &filt_hi[FILT_DATA], 1, ST_OWN},
    {20, 60, "FILT AM:", "%k", NULL, NULL, &filt_hi[FILT_AM], 1, ST_OWN},
    {20, 30, "FILT NFM:", "%k", NULL, NULL, &filt_hi[FILT_NFM], 1, ST_OWN},
};
/* Own: common low cut (high-pass) for all modes, RX and TX. */
static const setting_t set_low_cut = {LOW_CUT_MIN, LOW_CUT_MAX, "LOW CUT:", "%H", NULL, NULL, &low_cut_hz, 2, ST_OWN};
/* Own: scope zoom around the centre, 1.0x..3.0x in 0.1x steps. */
static const setting_t set_zoom = {10, 30, "SCOPE ZOOM:", "%z", NULL, NULL, &scope_zoom, 1, ST_OWN};
/* Own: mic equaliser bands, -12..+12 dB (stored +12). */
static const setting_t set_eq_low = {0, 24, "MIC LOW:", "%e", NULL, NULL, &mic_eq[0], 1, ST_OWN};
static const setting_t set_eq_mid = {0, 24, "MIC MID:", "%e", NULL, NULL, &mic_eq[1], 1, ST_OWN};
static const setting_t set_eq_high = {0, 24, "MIC HIGH:", "%e", NULL, NULL, &mic_eq[2], 1, ST_OWN};
/* Own: RX equaliser bands, -12..+12 dB (stored +12); bypassed in data modes L-D / U-D. */
static const setting_t set_rx_eq_low = {0, 24, "RX LOW:", "%e", NULL, NULL, &rx_eq[0], 1, ST_OWN};
static const setting_t set_rx_eq_mid = {0, 24, "RX MID:", "%e", NULL, NULL, &rx_eq[1], 1, ST_OWN};
static const setting_t set_rx_eq_high = {0, 24, "RX HIGH:", "%e", NULL, NULL, &rx_eq[2], 1, ST_OWN};
/* Own: AM TX carrier level (HIGH power). The PA saturates quickly: the stock level (= 50 on this
 * scale) flattens the modulation and the sound is hoarse. */
static const setting_t set_am_drive = {1, AM_DRIVE_MAX, "AM DRIVE:", "%d", NULL, NULL, &am_drive, 1, ST_OWN};
/* Own: AM TX chain: own / stock G90 / stock G106 (audio.c am_stock). */
static const char *const am_tx_names[] = {"OWN ", "G90 ", "G106"};
static const char *const am_tx_names_ru[] = {"СВОЙ", "G90 ", "G106"};
static const setting_t set_am_tx = {AM_TX_OWN, AM_TX_G106, "AM TX:", NULL, am_tx_names, am_tx_names_ru,
                                    &am_tx_type, 1, ST_OWN};
/* Own: NFM deviation (TX at 1 kHz and RX full scale): 2.5 kHz narrow .. 5 kHz (29.6 MHz FM).
 * The highs exceed it by up to ~70 % (pre-emphasis), narrow receivers close on 5 kHz. */
static const char *const nfm_dev_names[] = {"2.5kHz", "3.5kHz", "4.0kHz", "5.0kHz"};
static const char *const nfm_dev_names_ru[] = {"2.5кГц", "3.5кГц", "4.0кГц", "5.0кГц"};
static const setting_t set_nfm_dev = {NFM_DEV_2K5, NFM_DEV_5K, "NFM DEV:", NULL, nfm_dev_names, nfm_dev_names_ru,
                                      &nfm_dev, 1, ST_OWN};
static const int nfm_dev_hz[NFM_DEV_COUNT] = {2500, 3500, 4000, 5000};
static const setting_t set_comp = {0, 10, "COMP:", "%o", NULL, NULL, &comp_level, 1, ST_OWN};
/* Own: receive AGC speed (HARD = stock). */
static const char *const agc_names[] = {"OFF ", "SOFT", "MED ", "HARD"};
static const char *const agc_names_ru[] = {"ВЫКЛ", "МЯГК", "СРЕД", "БЫСТ"};
static const setting_t set_agc = {AGC_OFF, AGC_HARD, "AGC:", NULL, agc_names, agc_names_ru, &agc_mode, 1, ST_OWN};
/* Own: NFM squelch (stock has no NFM): opens when the S-meter level reaches nfm_sql x 2 dB
 * (3 steps per S unit: 24 = S9, 30 = S9+12); shown as an arrow over the S-meter. */
static const setting_t set_sql = {0, 30, "NFM SQL:", "%o", NULL, NULL, &nfm_sql, 1, ST_OWN};
/* Own: SSB squelch (LSB / USB, not the data modes), same S-meter scale, longer hang (speech pauses). */
static const setting_t set_ssb_sql = {0, 30, "SSB SQL:", "%o", NULL, NULL, &ssb_sql, 1, ST_OWN};
static const setting_t set_tx_power = {0, 2, "TX POWER:", NULL, txp_names, txp_names_ru,
                                       &wp.dsp_opt, 2, ST_WORKPARAMS};
/* Own: LCD contrast, -10..+10 around the stock register value 0x38 (2 per step). */
static const setting_t set_contrast = {0, CONTRAST_MAX, "CONTRAST:", "%r", NULL, NULL,
                                       &lcd_contrast_lvl, 1, ST_OWN};
/* Own: FREQ CAL, VersaClock reference crystal error (+ = the crystal runs fast, the radio
 * would be tuned too high). */
static const setting_t set_freq_cal = {-FREQ_CAL_MAX, FREQ_CAL_MAX, "FREQ CAL:", "%p", NULL, NULL,
                                       &freq_cal, 2, ST_OWN};
/* Own: S-METER CAL, dB added to the received level (S-meter, squelch, CAT); applied in spectrum.c. */
static const setting_t set_smeter_cal = {-SMETER_CAL_MAX, SMETER_CAL_MAX, "S-METER:", "%D", NULL, NULL,
                                         &smeter_cal, 2, ST_OWN};
/* Own: CW decoder (cwdec.c), text in place of the VFO B line in CW / CWR; threshold AUTO or
 * 1..20 dB over the noise floor. */
static const char *const onoff_names[] = {"OFF", "ON"};
static const char *const onoff_names_ru[] = {"ВЫКЛ", "ВКЛ"};
static const setting_t set_cw_dec = {0, 1, "CW DECODER:", NULL, onoff_names, onoff_names_ru, &cw_dec, 1, ST_OWN};
/* Own: squelch master switch (NFM and SSB levels are kept while it is off). */
static const setting_t set_sql_on = {0, 1, "SQUELCH:", NULL, onoff_names, onoff_names_ru, &sql_on, 1, ST_OWN};
static const setting_t set_cw_dec_lvl = {0, CW_DEC_LEVEL_MAX, "DEC LEVEL:", "%a", NULL, NULL,
                                         &cw_dec_level, 1, ST_OWN};
/* Own: controlled envelope SSB (cessb.c), LSB / USB voice TX: OFF or 0..12 dB of drive. */
static const setting_t set_cessb = {0, CESSB_LEVEL_MAX, "CESSB:", "%c", NULL, NULL, &cessb_level, 1, ST_OWN};
/* Own: receive noise reduction (nr.c) on / off and strength (gain floor -6 .. -24 dB). */
static const setting_t set_nr = {0, 1, "NR:", NULL, onoff_names, onoff_names_ru, &nr_on, 1, ST_OWN};
static const setting_t set_nr_level = {1, NR_LEVEL_MAX, "NR LEVEL:", "%d", NULL, NULL, &nr_level, 1, ST_OWN};
/* Own: band label on the main screen; AUTO MODE = mode by band plan segment (bandplan.c). */
static const setting_t set_band_label = {0, 1, "BAND LABEL:", NULL, onoff_names, onoff_names_ru, &band_label, 1, ST_OWN};
static const setting_t set_auto_mode = {0, 1, "AUTO MODE:", NULL, onoff_names, onoff_names_ru, &auto_mode, 1, ST_OWN};
/* Own: what a short press of BAND-/BAND+ and of the tuning encoder does; holding does the other one. */
static const char *const band_push_names[] = {"BAND", "CURSOR"};
static const char *const band_push_names_ru[] = {"ДИАП.", "КУРСОР"};
static const setting_t set_band_push = {0, 1, "BAND PUSH:", NULL, band_push_names, band_push_names_ru, &band_push, 1, ST_OWN};
static const char *const tune_push_names[] = {"CURSOR", "RIT"};
static const char *const tune_push_names_ru[] = {"КУРСОР", "RIT"};
static const setting_t set_tune_push = {0, 1, "TUNE PUSH:", NULL, tune_push_names, tune_push_names_ru, &tune_push, 1, ST_OWN};
/* Own: IARU region of the band plan. */
static const char *const region_names[] = {"REG 1", "REG 2", "REG 3"};
static const char *const region_names_ru[] = {"РАЙОН 1", "РАЙОН 2", "РАЙОН 3"};
static const setting_t set_region = {0, 2, "REGION:", NULL, region_names, region_names_ru, &band_region, 1, ST_OWN};
/* Own: CW beacon: which message, pause after it. */
static const char *const msg_names[MSG_COUNT] = {"M1", "M2", "M3", "M4", "M5", "M6"};
static const setting_t set_beacon_msg = {0, MSG_COUNT - 1, "BEACON MSG:", NULL, msg_names, NULL, &beacon_msg, 1, ST_OWN};
static const setting_t set_beacon_pause = {BEACON_PAUSE_MIN, BEACON_PAUSE_MAX, "BCN PAUSE:", "%S", NULL, NULL,
                                           &beacon_pause, 2, ST_OWN};
/* Own: UI language (English / Russian). */
static const char *const lang_names[] = {"ENGLISH", "РУССКИЙ"};
static const setting_t set_lang = {LANG_EN, LANG_RU, "LANGUAGE:", NULL, lang_names, NULL, &ui_lang, 1, ST_OWN};
static const float tx_power[3] = {0.2f, 0.4f, 1.0f};      /* stock 0x10000080 */

static void apply_contrast(void)
{
    lcd_contrast(0x38 + 2 * (lcd_contrast_lvl - CONTRAST_STOCK));
}

static const char *const mode_names[MODE_COUNT] = {"LSB", "L-D", "USB", "U-D", "CW ", "CWR",
                                                   "NFM", "AM "};
/* Stock mode table 0x08038a54 disables CWR and NFM for the MODE key; NFM is ours. */
static const bool mode_enabled[MODE_COUNT] = {1, 1, 1, 1, 1, 0, 1, 1};

/* Soft-key functions (FN_* in settings.h): label (stock table 0x08038c44 and own) and full name. */
#define NUM_PAGES KEY_PAGES             /* stock has 5 */
static const struct { const char *label; lstr_t name; } key_fns[FN_COUNT] = {
    [FN_NONE] = {"----", L("EMPTY", "ПУСТО")},
    [FN_VM] = {"V/M", L("VFO / MEMORY", "VFO / ПАМЯТЬ")},
    [FN_AB] = {"A/B", L("VFO A / B", "VFO A / B")},
    [FN_MW] = {"MW", L("MEMORY WRITE", "ЗАПИСЬ")},
    [FN_MC] = {"MC", L("MEMORY CLEAR", "СТИРАНИЕ")},
    [FN_CWF] = {"CWF", L("CW FILTER", "ФИЛЬТР CW")},
    [FN_CWT] = {"CWT", L("CW TONE", "ТОН CW")},
    [FN_CWR] = {"CWR", L("DOT:DASH", "ТЧК:ТИРЕ")},
    [FN_QSK] = {"QSK", L("QSK", "QSK")},
    [FN_KS] = {"KS", L("KEY SPEED", "СКОРОСТЬ")},
    [FN_KM] = {"KM", L("KEY MODE", "РЕЖ. КЛЮЧА")},
    [FN_IMB] = {"IMB", L("IAMBIC", "ЯМБИК")},
    [FN_CSN] = {"CSN", L("CALL SIGN", "ПОЗЫВНОЙ")},
    [FN_SPL] = {"SPL", L("SPLIT", "СПЛИТ")},
    [FN_DIS] = {"DIS", L("SCOPE", "СПЕКТР")},
    [FN_BP] = {"BP", L("KEY BEEP", "ЗВУК КНОП.")},
    [FN_VER] = {"VER", L("VERSION", "ПРОШИВКА")},
    [FN_WFM] = {"WFM", L("FM RADIO", "FM РАДИО")},
    [FN_BSM] = {"BSM", L("BANDS", "ДИАПАЗОНЫ")},
    [FN_MG] = {"MG", L("MIC GAIN", "УСИЛ. МИК")},
    [FN_TXP] = {"TXP", L("TX POWER", "МОЩНОСТЬ")},
    [FN_FILT] = {"FILT", L("FILTER", "ФИЛЬТР")},
    [FN_ZOOM] = {"ZOOM", L("SCOPE ZOOM", "МАСШТАБ")},
    [FN_SQL] = {"SQL", L("SQUELCH", "ШУМОДАВ")},
    [FN_SETT] = {"SETT", L("SETTINGS", "НАСТРОЙКИ")},
    [FN_RIT] = {"RIT", L("RIT", "RIT")},
    [FN_XIT] = {"XIT", L("XIT", "XIT")},
    [FN_NR] = {"NR", L("NOISE RED.", "ШУМОПОД.")},
    [FN_AGC] = {"AGC", L("AGC", "АРУ")},
    [FN_COMP] = {"COMP", L("COMPRESSOR", "КОМПРЕССОР")},
    [FN_CESSB] = {"CESS", L("CESSB", "CESSB")},
    [FN_LCUT] = {"LCUT", L("LOW CUT", "НИЗК. СРЕЗ")},
    [FN_DEC] = {"DEC", L("CW DECODER", "ДЕКОДЕР")},
    [FN_MSG] = {"MSG", L("CW MESSAGES", "СООБЩЕНИЯ")},
    [FN_BCN] = {"BCN", L("CW BEACON", "МАЯК")},
};

static bool dirty = true;
static ui_state_t state = UI_MAIN;
static bool menu_back;                       /* CSN / VER were opened from the SETTINGS menu */
static bool ee_ok;                           /* stock work params valid at boot (VERSION screen) */
static float smeter_lvl;                    /* stock 0x200006b8 smoothing state */
static int smeter_peak, smeter_hold;
static uint16_t scope_state[SCOPE_COLS];     /* smoothed column heights (stock 0x20002408) */
static uint32_t panel_until, popup_until, msgbox_until;   /* millis() deadlines, 0 = closed */
static const char *popup_text, *msgbox_title, *msgbox_text;
#define disp_mode (stock_settings.disp)          /* 0..2: SCOPE+S / SCOPE / BIG SCOPE */
static const setting_t *edit;                /* setting being edited (UI_EDIT) */
static int edit_value, edit_orig;
static int dlg_ch;                           /* channel shown in MW / MC */
static vfo_t mem_work;                       /* working copy of the recalled memory */

static bool memory_mode(void)
{
    return wp.flags & WP_FLAG_MEMORY;
}

static vfo_t *cur(void)
{
    return memory_mode() ? &mem_work : &wp.vfo[wp.cur_vfo];
}

/* Soft-key set of a mode. */
static int keyset_of(int mode)
{
    return mode == MODE_CW || mode == MODE_CWR ? KEYSET_CW
         : mode == MODE_LD || mode == MODE_UD ? KEYSET_DATA : KEYSET_PHONE;
}

static bool page_used(int page)
{
    for (int k = 0; k < 4; k++)
        if (soft_keys[keyset_of(cur()->mode)][page * 4 + k] != FN_NONE)
            return true;
    return false;
}

/* The soft-key page in direction d from wp.page that has keys (d = 0: wp.page itself if it has). */
static int key_page(int d)
{
    int p = wp.page;
    for (int i = 0; i < NUM_PAGES; i++) {
        if ((i || !d) && page_used(p))
            return p;
        p = (p + (d < 0 ? NUM_PAGES - 1 : 1)) % NUM_PAGES;
    }
    return wp.page;
}

static int mode_class(int mode)
{
    return mode <= MODE_UD ? 0 : mode <= MODE_CWR ? 1 : 2;
}

/* Tuning step cursor of the current mode class, right to left: 1 Hz, 10 Hz, 100 Hz, STEP_DOT = the
 * dot between kHz and Hz = 500 Hz (own), 1 kHz .. 10 MHz. Stock's digit field only knows 0..7: on
 * the dot it holds STEP_DOT_DIGIT (100 Hz) and the own block has the rest. */
enum { STEP_1HZ, STEP_DOT = 3, STEP_100KHZ = 6, STEP_10MHZ = 8 };

static int step_pos(void)
{
    int c = mode_class(cur()->mode), d = wp.digit[c];
    if (d == STEP_DOT_DIGIT && (step_dot >> c & 1))
        return STEP_DOT;
    return d < STEP_DOT ? d : d + 1;
}

static void step_set(int pos)
{
    int c = mode_class(cur()->mode);
    step_dot &= ~(1u << c);
    if (pos == STEP_DOT)
        step_dot |= 1u << c;
    wp.digit[c] = pos == STEP_DOT ? STEP_DOT_DIGIT : pos < STEP_DOT ? pos : pos - 1;
}

static uint32_t step_hz(void)
{
    static const uint32_t hz[] = {1, 10, 100, 500, 1000, 10000, 100000, 1000000, 10000000};
    return hz[step_pos()];
}

/* The digipot powers up at full volume. A boot-time write can get lost (stock retries 3 times
 * with 100 ms pauses, 0x08030890; we used to ignore the result): a failed write is retried from
 * radio_poll every 100 ms, and the volume is written once more 1 s after boot. */
static uint32_t vol_retry_at;
static bool vol_retry;

/* Stock volume curve (0x0802b3d4): 0..46 -> digipot 0..127, 0 mutes the HP driver. */
static void apply_volume(void)
{
    int v = wp.volume, pot;
    if (v <= 9)
        pot = v;
    else if (v < 20)
        pot = 2 * v - 10;
    else if (v < 30)
        pot = 3 * (v - 10);
    else if (v < 46)
        pot = 4 * v - 60;
    else
        pot = 127;
    if (state == UI_FM)
        fm_mute(v == 0);                /* WFM: HP drivers stay muted, the FM chip mutes */
    else
        codec_hp_gain(v ? 28 : -7);
    if (volume_set(pot) < 0) {
        vol_retry = true;
        vol_retry_at = millis() + 100;
    }
}

static void apply_preamp(void)
{
    GPIOC->BSRR = cur()->flags & 1 ? 1u << 9 : 1u << (9 + 16);
    GPIOC->MODER = (GPIOC->MODER & ~(3u << 18)) | (1u << 18);
}

static void apply_pb0(void)
{
    GPIOB->BSRR = wp.flags & 0x80 ? 1u : 1u << 16;
    GPIOB->MODER = (GPIOB->MODER & ~3u) | 1u;
}

/* LO offset per mode in RX, as stock radio_trx_task: CW -tone, CWR +tone, AM +100 Hz;
 * NFM (own) +100 Hz too, so an unmodulated carrier is not taken out by the DC block. */
static bool txing;
static bool ext_ptt;            /* PC4 (rear connector PTT line, active low), debounced; see radio_poll */

/* Own RIT / XIT: one offset for the receiver (RIT), the transmitter (XIT) or both; the dial frequency
 * stays. While one of them is on the tune encoder turns the offset; switching both off zeroes it, and
 * it is never stored. It belongs to the VFO / memory channel, frequency and mode it was switched on
 * with: apply_freq() drops it as soon as any of them changes (band, mode, A/B, V/M, CAT). */
#define RIT_MAX  9990
#define RIT_STEP 10
static bool rit_on, xit_on;
static int32_t rit_hz;                       /* 0 while both are off */
static const vfo_t *rit_vfo;
static vfo_t rit_ref;
static int rit_ch;

static bool offset_on(void)
{
    return rit_on || xit_on;
}

static void offset_off(void)
{
    rit_on = xit_on = false;
    rit_hz = 0;
}

static void offset_toggle(bool *which)
{
    if (!offset_on()) {
        rit_vfo = cur();
        rit_ref = *cur();
        rit_ch = wp.mem_ch;
    }
    *which = !*which;
    if (!offset_on())
        rit_hz = 0;
}

static void offset_check(void)
{
    if (offset_on() && (rit_vfo != cur() || rit_ref.freq != cur()->freq || rit_ref.mode != cur()->mode ||
                        (memory_mode() && rit_ch != wp.mem_ch)))
        offset_off();
}

static int32_t rx_offset(void)
{
    return rit_on ? rit_hz : 0;
}

/* Split (stock flags bit2): RX on the current VFO, TX on the other one (frequency only; the mode
 * stays the current VFO's). Not in memory mode: stock refuses TX there (error beep). */
static uint32_t tx_freq(void)
{
    return ((wp.flags & WP_FLAG_SPLIT) && !memory_mode() ? wp.vfo[!wp.cur_vfo].freq : cur()->freq) +
           (xit_on ? rit_hz : 0);
}

static int32_t lo_offset(void)
{
    if (txing)
        return 0;                       /* TX: carrier exactly on the dial frequency */
    switch (cur()->mode) {
    case MODE_CW: return rx_offset() - stock_settings.cw_tone;
    case MODE_CWR: return rx_offset() + stock_settings.cw_tone;
    case MODE_AM:
    case MODE_NFM: return rx_offset() + 100;
    default: return rx_offset();
    }
}

static void apply_freq(void);
static void fm_enter(void);
static void draw_list_title(const char *text, int pos, int n);
static void toggle_vm(void);

/* FILT group of a mode, -1 for CW / CWR (they use CWF; the band-pass is not in their chain). */
static int filt_group(int mode)
{
    switch (mode) {
    case MODE_LSB: case MODE_USB: return FILT_SSB;
    case MODE_LD: case MODE_UD: return FILT_DATA;
    case MODE_AM: return FILT_AM;
    case MODE_NFM: return FILT_NFM;
    default: return -1;
    }
}

/* CW band-pass and own FILT; safe while transmitting (no routing / mode change). */
static void apply_filters(void)
{
    static const float cw_bw[3] = {50, 250, 500};
    float bw = cw_bw[stock_settings.cw_filter];
    audio_set_cw_filter(stock_settings.cw_tone, bw);
    /* Own FILT per mode group (RX and TX share the taps); NFM from 300 Hz: no CTCSS hum.
     * In CW/CWR the 191-tap FIR provides the steep skirt (>75 dB stopband); for 50 Hz the two
     * biquads narrow the passband on top of a 100 Hz FIR. */
    audio_set_low_cut(low_cut_hz);
    int fg = filt_group(cur()->mode);
    if (fg < 0) {
        float w = bw < 100.0f ? 100.0f : bw;
        float lo = stock_settings.cw_tone - 0.5f * w;
        if (lo < 50.0f)
            lo = 50.0f;
        audio_set_rx_filter(lo, stock_settings.cw_tone + 0.5f * w);
    } else {
        audio_set_rx_filter(fg == FILT_NFM ? 300 : 20, filt_hi[fg] * 100.0f);
    }
}

/* Own RX EQ: active in all modes except L-D / U-D (data decoders want flat audio). */
static void apply_rx_eq(void)
{
    int m = cur()->mode;
    if (m == MODE_LD || m == MODE_UD)
        audio_set_rx_eq(0, 0, 0);
    else
        audio_set_rx_eq(rx_eq[0] - 12, rx_eq[1] - 12, rx_eq[2] - 12);
}

/* Own NR: in the RX chain of every mode except the data modes (decoder software wants the
 * unprocessed audio). TX-safe (only a request to the DSP interrupt). */
static bool nr_active(int mode)
{
    return nr_on && mode != MODE_LD && mode != MODE_UD;
}

static void apply_nr(void)
{
    audio_set_nr(nr_active(cur()->mode) ? nr_level : 0);
}

static void apply_mode(void)
{
    static const int demod[MODE_COUNT] = {AUDIO_LSB, AUDIO_LSB, AUDIO_USB, AUDIO_USB,
                                          AUDIO_CW, AUDIO_CWR, AUDIO_NFM, AUDIO_AM};
    codec_route_rx_iq();
    audio_set_gain(1.0f);
    apply_filters();
    audio_set_mode(demod[cur()->mode]);
    apply_rx_eq();
    apply_nr();
    apply_freq();                       /* LO offset depends on the mode */
}

/* Band of the stock per-band TX IQ table (0x08038bb8): <2, 2-4, 4-7, 7-10, 10-14, 14-18, 18-21,
 * 21-24, 24-28, 28-30 MHz. Stock's first entry starts at 5.5 MHz (a typo: nothing matches below
 * 2 MHz there); here band 0 covers everything below 2 MHz. */
static int txiq_band(uint32_t f)
{
    static const uint32_t lim[9] = {2000000, 4000000, 7000000, 10000000, 14000000, 18000000,
                                    21000000, 24000000, 28000000};
    int b = 0;
    while (b < 9 && f >= lim[b])
        b++;
    return b;
}

static void apply_txiq(void)
{
    const int16_t *c = stock_settings.tx_iq[txiq_band(tx_freq())];
    audio_set_tx_iq(c[0], c[1]);
}

static void apply_freq(void)
{
    offset_check();
    apply_txiq();
    rf_set_freq_lo(txing ? tx_freq() : cur()->freq, lo_offset());
    if (!memory_mode())
        wp.band = band_slot_of(cur()->freq);
    dirty = true;
}

static void apply_all(void)
{
    apply_preamp();
    apply_mode();
}

void radio_set_freq(uint32_t hz)
{
    cur()->freq = hz < F_MIN ? F_MIN : hz > F_MAX ? F_MAX : hz;
    apply_freq();
}

static bool fm_channels_changed;

/* Stock power-off (0x08029d6c) saves the FM channels, work params and band slots. */
void radio_save(void)
{
    if (state == UI_FM)
        fm_mute(true);
    if (fm_channels_changed && settings_save_fm_channels() == 0)
        fm_channels_changed = false;
    settings_save_workparams();
}

void radio_toggle_backlight(void)
{
    wp.flags ^= WP_FLAG_BACKLIGHT;      /* saved with the work params at power-off */
    lcd_backlight(wp.flags & WP_FLAG_BACKLIGHT);
    if (wp.flags & WP_FLAG_BEEP)
        beep(523, 100);                 /* stock sequence 0x08038a24 */
}

/* Stock power-off (0x08029d6c): save, mute, RF lines and relays off, falling three-tone beep
 * (0x080389dc: 392, 330, 262 Hz x 100 ms) under the power-off screen for 2 s, backlight off,
 * drop the latch. */
void radio_power_off(void)
{
    radio_tx_stop();
    radio_save();
    fm_mute(true);
    delay_ms(50);
    codec_hp_gain(-7);
    codec_hpr_gain(-7);
    board_rf_off_state();
    rf_off();
    lcd_clear();
    /* "73" in the big WFM digits, the call sign (or brand line) under it as on the boot screen. */
    lcd_text_f(&font_fm, (128 - lcd_text_width(&font_fm, "73")) / 2, 8, "73", false);
    draw_caption();
    lcd_flush();
    uint32_t t0 = millis();
    if (wp.flags & WP_FLAG_BEEP) {
        static const uint16_t tones[3] = {392, 330, 262};
        for (int k = 0; k < 3; k++) {
            beep(tones[k], 100);
            delay_ms(100);
        }
    }
    while (millis() - t0 < 2000)
        ;
    lcd_backlight(false);
    power_off();
}

uint32_t radio_freq(void)
{
    return cur()->freq;
}

int radio_mode(void)
{
    return cur()->mode;
}

void radio_set_mode(int m)
{
    cur()->mode = m;
    apply_mode();
}

/* Own AUTO MODE: mode for a move from `from` to `to` Hz (from = 0: always a new segment). Only
 * entering another band plan segment changes the mode, so a mode picked by hand stays inside it;
 * CWR counts as CW, frequencies outside the plan keep the mode. */
static int auto_mode_for(uint32_t from, uint32_t to, int mode)
{
    int seg = bandplan_find(to);
    if (!auto_mode || seg < 0 || (from && bandplan_find(from) == seg))
        return mode;
    int m = bandplan_mode(seg);
    return m == MODE_CW && mode == MODE_CWR ? mode : m;
}

/* Recall channel `ch` into the working copy (memory mode). */
static void memory_recall(int ch)
{
    wp.mem_ch = ch;
    mem_work = memories[ch];
    apply_all();
}

static int wrap_ch(int ch)
{
    return ch < 0 ? NUM_MEMORIES - 1 : ch >= NUM_MEMORIES ? 0 : ch;
}

/* Memory mode: step to the next valid channel in direction dir (stock 0x080263fa + 0x08032634). */
static void memory_step(int dir)
{
    int ch = memory_find(wrap_ch(wp.mem_ch + dir), dir);
    if (ch >= 0)
        memory_recall(ch);
}

/* ---- TX ----
 * Stock radio_trx_task order. RX->TX: PB1 (T/R) = 1, codec to TX routing, PA8 = 0, PC5 (PA)
 * = 1, LED red (PC10 = 0), PA15 = 1. TX->RX in reverse. Own addition: 10 ms for the T/R relay
 * before the PA is enabled and a 10 ms output ramp on both edges. */
static void pin(GPIO_TypeDef *port, int n, bool on)
{
    port->BSRR = on ? 1u << n : 1u << (n + 16);
}

bool radio_tx_active(void)
{
    return txing;
}

int radio_tx_start(int signal, int power_idx)
{
    if (txing)
        return 0;
    if (state == UI_FM)
        return -1;
    if ((wp.flags & WP_FLAG_SPLIT) && memory_mode()) {      /* stock 0x0802a136: no TX in split + memory */
        static uint32_t last_beep;
        if (!last_beep || millis() - last_beep > 1000) {
            last_beep = millis() | 1;
            beep(523, 100);
        }
        return -1;
    }
    if (power_idx < 0 || power_idx > 2)
        power_idx = wp.dsp_opt;
    audio_tx_ramp(false);
    audio_set_tx(tx_power[power_idx], stock_settings.tx_dc_i, stock_settings.tx_dc_q);
    rf_set_freq_lo(tx_freq(), 0);       /* TX: no CW / AM LO offset */
    bool data = cur()->mode == MODE_LD || cur()->mode == MODE_UD;
    audio_set_tx_source(data);
    audio_set_mode(signal);

    pin(GPIOB, 1, true);                /* T/R */
    codec_route_tx(data, mic_gain);
    pin(GPIOA, 8, false);
    delay_ms(10);
    if (!ext_ptt)                       /* stock 0x0802a1e0: not for a PC4 request (PC4 is only */
        pin(GPIOC, 5, true);            /* sampled while PC5 is low); PA on */
    pin(GPIOC, 10, false);              /* LED red */
    pin(GPIOA, 15, true);
    audio_tx_ramp(signal != AUDIO_TX_CARRIER);     /* CW: the keyer ramps the carrier */
    txing = true;
    dirty = true;
    return 0;
}

void radio_tx_stop(void)
{
    if (!txing)
        return;
    audio_tx_ramp(false);
    delay_ms(15);
    pin(GPIOC, 5, false);               /* PA off */
    pin(GPIOA, 8, true);
    delay_ms(5);
    pin(GPIOB, 1, false);               /* T/R back to RX */
    pin(GPIOC, 10, true);               /* LED green */
    pin(GPIOA, 15, false);
    txing = false;
    apply_mode();                       /* RX routing, demodulator, LO offset */
    dirty = true;
}

/* ---- CAT access (cat.c) ---- */

/* Frequency / mode / VFO changes are refused while transmitting (no relay switching under
 * power) and in WFM (the HF chain is off). */
bool radio_cat_can_tune(void)
{
    return !txing && state != UI_FM;
}

uint32_t radio_vfo_freq(int v)
{
    return wp.vfo[v & 1].freq;
}

int radio_vfo_mode(int v)
{
    return wp.vfo[v & 1].mode;
}

/* Set VFO v (A = 0, B = 1) directly, as stock CI-V 0x25 / 0x26; applied if it is the one in
 * use. freq 0 / mode < 0 = keep. */
void radio_set_vfo(int v, uint32_t freq, int mode)
{
    vfo_t *p = &wp.vfo[v & 1];
    if (freq)
        p->freq = freq < F_MIN ? F_MIN : freq > F_MAX ? F_MAX : freq;
    if (mode >= 0 && mode < MODE_COUNT)
        p->mode = mode;
    if (!memory_mode() && p == cur())
        apply_mode();
    dirty = true;
}

int radio_cur_vfo(void)
{
    return wp.cur_vfo;
}

/* v = 0 / 1, or -1 = toggle (A/B soft key). */
void radio_select_vfo(int v)
{
    wp.cur_vfo = v < 0 ? !wp.cur_vfo : v & 1;
    if (!memory_mode())
        apply_all();
    dirty = true;
}

void radio_leave_memory(void)
{
    if (memory_mode())
        toggle_vm();
    dirty = true;
}

/* Stock 0x0803396c (CI-V 07 A0): the other VFO = the current one. */
void radio_copy_vfo(void)
{
    wp.vfo[!wp.cur_vfo] = wp.vfo[wp.cur_vfo];
    dirty = true;
}

bool radio_preamp(void)
{
    return (cur()->flags & 1) != 0;
}

void radio_set_preamp(bool on)
{
    cur()->flags = on ? cur()->flags | 1 : cur()->flags & ~1u;
    apply_preamp();
    dirty = true;
}

bool radio_split(void)
{
    return wp.flags & WP_FLAG_SPLIT;
}

void radio_set_split(bool on)
{
    wp.flags = on ? wp.flags | WP_FLAG_SPLIT : wp.flags & ~WP_FLAG_SPLIT;
    dirty = true;
}

bool radio_lock(void)
{
    return wp.flags & WP_FLAG_LOCK;
}

void radio_set_lock(bool on)
{
    wp.flags = on ? wp.flags | WP_FLAG_LOCK : wp.flags & ~WP_FLAG_LOCK;
    dirty = true;
}

int radio_volume(void)
{
    return wp.volume;
}

void radio_set_volume(int v)
{
    wp.volume = v < 0 ? 0 : v > 46 ? 46 : v;
    apply_volume();
    dirty = true;
}

int radio_tx_power(void)
{
    return wp.dsp_opt;
}

void radio_set_tx_power(int idx)
{
    wp.dsp_opt = idx < 0 ? 0 : idx > 2 ? 2 : idx;       /* used at the next TX start */
}

void radio_set_pb0(bool on)
{
    wp.flags = on ? wp.flags | 0x80 : wp.flags & ~0x80;
    apply_pb0();
    dirty = true;
}

/* Receive filter width of the current mode in Hz (CWF for CW, FILT otherwise). */
int radio_filter_hz(void)
{
    static const int cw_bw[3] = {50, 250, 500};
    int fg = filt_group(cur()->mode);
    return fg < 0 ? cw_bw[stock_settings.cw_filter] : filt_hi[fg] * 100;
}

/* Stock boot screen (0x0803458c): backlight from flags bit8, rising beep (0x080389b0: 261.6,
 * 329.6, 392 Hz x 100 ms) if beep is on, logo @(39,0), call sign (default: brand name; ours: "G106 OPEN")
 * centred in (0,49)-(127,63), 3 s. Audio is still off (no demod mode set yet), as stock unmutes later. */
static void boot_screen(void)
{
    lcd_backlight(wp.flags & WP_FLAG_BACKLIGHT);
    lcd_clear();
    lcd_bitmap(&img_boot, 39, 0);
    draw_caption();
    lcd_flush();
    uint32_t t0 = millis();
    if (wp.flags & WP_FLAG_BEEP) {
        static const uint16_t tones[3] = {262, 330, 392};
        for (int k = 0; k < 3; k++) {
            beep(tones[k], 100);
            delay_ms(100);
        }
    }
    while (millis() - t0 < 3000)
        ;
}

static void apply_keyer(void);

/* Everything that follows the stored settings (boot, factory reset from SETTINGS). */
static void apply_settings(void)
{
    offset_off();
    if (memory_mode()) {
        int ch = memory_find(wp.mem_ch, 0);
        if (ch < 0)
            ch = memory_find(0, 1);
        if (ch < 0)
            wp.flags &= ~WP_FLAG_MEMORY;
        else
            mem_work = memories[wp.mem_ch = ch];
    }
    audio_set_mic_eq(mic_eq[0] - 12, mic_eq[1] - 12, mic_eq[2] - 12);
    audio_set_comp(comp_level);
    audio_set_cessb(cessb_level);
    audio_set_am_drive(am_drive);
    audio_set_am_type(am_tx_type);
    audio_set_nfm_dev(nfm_dev_hz[nfm_dev]);
    audio_set_agc(agc_mode);
    cwdec_set_level(cw_dec_level);
    apply_keyer();
    apply_volume();
    vol_retry = true;                   /* once more after the digipot had time to settle */
    vol_retry_at = millis() + 1000;
    apply_preamp();
    apply_pb0();
    apply_contrast();
    vc_set_ref_cal(freq_cal);
    apply_all();
}

static void draw_msgbox(void);

/* Stock FACTORY RESET (boot 0x0803458c): MODE held at power-on asks "FACTORY RESET?", YES = F1 /
 * F2, NO = F3 / F4; then the defaults are written and boot goes on after all keys are released
 * (stock waits at most 10 s). Own: the own block is reset too (settings_factory_reset). */
static void factory_reset_prompt(void)
{
    delay_ms(50);                       /* key scans only run since the tick hook was set */
    if ((input_keys_down() & KEY_MODE) != KEY_MODE)
        return;
    lcd_backlight(true);
    lcd_clear();
    msgbox_title = TR("FACTORY RESET?", "СБРОС НАСТРОЕК?");
    msgbox_text = TR("MEMORIES STAY", "ПАМЯТЬ ОСТАНЕТСЯ");
    draw_msgbox();
    lcd_hline(0, 127, 55, true);
    const char *yes = TR("YES", "ДА"), *no = TR("NO", "НЕТ");
    lcd_text_f(&font8, (64 - lcd_text_width(&font8, yes)) / 2, 57, yes, false);
    lcd_text_f(&font8, 64 + (64 - lcd_text_width(&font8, no)) / 2, 57, no, false);
    lcd_flush();
    while (input_keys_down())
        ;
    bool reset = false;
    for (;;) {
        uint16_t k = input_keys_down();
        if (k == KEY_F1 || k == KEY_F2) {
            reset = true;
            break;
        }
        if (k == KEY_F3 || k == KEY_F4)
            break;
    }
    if (reset) {
        int rc = settings_factory_reset();
        lcd_clear();
        msgbox_title = TR("FACTORY RESET", "СБРОС НАСТРОЕК");
        msgbox_text = rc < 0 ? TR("CAN'T SAVE!", "НЕ СОХРАНИТЬ!") : TR("INIT OK!", "ГОТОВО");
        draw_msgbox();
        lcd_flush();
        delay_ms(1500);
    }
    for (uint32_t t0 = millis(); input_keys_down() && millis() - t0 < 10000;)
        ;
    input_flush();
}

void radio_init(void)
{
    rf_init();
    spectrum_init();
    ee_ok = settings_load() == 0;
    apply_volume();                     /* before the boot melody: the digipot powers up at full volume */
    factory_reset_prompt();
    boot_screen();
    /* Cold power-on can leave the I2S slaves shifted while the codec's clocks settle (S9+50 noise);
     * after the 3 s boot screen BCLK / WCLK are stable and audio is still AUDIO_OFF, so re-lock
     * silently now before starting RX. */
    audio_i2s_restart();
    keyer_init();
    apply_settings();
    fm_init();                          /* stock boot: FM chip muted */
    if (wp.flags & WP_FLAG_FM)          /* stock ui_task: WFM survives power cycles */
        fm_enter();
}

/* Stock band change (0x08031d88): save the VFO into its slot, load the next slot. */
static void band_step(int dir)
{
    int slot = band_slot_of(cur()->freq), next;
    if (wp.flags & WP_FLAG_FULLBAND) {
        next = slot + dir;
        next = next < 0 ? 20 : next > 20 ? 0 : next;
    } else {
        next = slot + ((slot & 1) ? 2 * dir : dir);
        next = next < 0 ? 19 : next > 19 ? 1 : next;
    }
    band_slots[slot] = *cur();
    vfo_t v = band_slots[next];
    if (v.freq < F_MIN || v.freq > F_MAX || band_slot_of(v.freq) != next)
        v.freq = band_slot_default(next);
    if (v.freq == band_slot_default(next))      /* never tuned: no mode of the user's to keep */
        v.mode = auto_mode_for(0, v.freq, v.mode);
    *cur() = v;
    apply_all();
}

static void fmt_freq(char *buf, uint32_t f)
{
    snprintf(buf, 12, "%02lu.%03lu.%03lu", (unsigned long)(f / 1000000),
             (unsigned long)(f / 1000 % 1000), (unsigned long)(f % 1000));
}

/* Big frequency; the character at step cursor position `hl` (step_pos: STEP_10MHZ .. STEP_1HZ, own:
 * also the kHz / Hz dot) is drawn inverted, hl < 0: no highlight. */
static void draw_main_freq(uint32_t f, int hl)
{
    char s[12], one[2] = {0};
    fmt_freq(s, f);
    int x = 13;
    for (int i = 0; s[i]; i++) {        /* "MM.kkk.hhh": the MHz dot (i = 2) is no step */
        one[0] = s[i];
        bool inv = hl >= 0 && i != 2 && hl == (i < 2 ? STEP_10MHZ - i : STEP_10MHZ + 1 - i);
        x = lcd_text_f(&font_freq, x, 10, one, inv);
    }
}

/* Own CW decoder: runs in CW / CWR with the decoder on, in RX on the main screens (also while
 * the SETTINGS menu is open), not for 150 ms after TX (relay switching). Frames come from the
 * DSP interrupt (audio_cwdec_read); a new character asks for a redraw. */
static bool cwdec_shown(int mode)
{
    return cw_dec && (mode == MODE_CW || mode == MODE_CWR);
}

static void cwdec_poll(uint32_t now)
{
    static bool on;
    static uint32_t rx_since, seq;
    bool want = cwdec_shown(cur()->mode) && !txing && state != UI_FM && state != UI_TXCAL;
    if (txing)
        rx_since = now;
    if (want != on) {
        on = want;
        audio_cwdec_enable(on);
        if (on)
            cwdec_reset();      /* new signal conditions; the text stays */
    }
    float p[32];
    int n;
    while ((n = audio_cwdec_read(p, 32)) > 0)
        if (now - rx_since >= 150)
            for (int i = 0; i < n; i++)
                cwdec_feed(p[i]);
    if (cwdec_seq() != seq) {
        seq = cwdec_seq();
        dirty = true;
    }
}

/* Decoded text on the VFO B line (y 31), newest character on the right end; speed at the right
 * edge, drawn inverted while the detector sees the key down (tuning aid). In memory mode the
 * "MEMO" tag keeps x >= 85 and the speed is not shown. The text starts at `left` or later. */
static void draw_cwdec(int left)
{
    char t[CWDEC_TEXT_N + 1];
    int right = 127;
    if (!memory_mode()) {
        int wpm = cwdec_wpm();
        if (wpm)
            snprintf(t, sizeof t, "%d", wpm > 99 ? 99 : wpm);
        else
            snprintf(t, sizeof t, "--");
        int w = lcd_text_width(&font8, t);
        lcd_text_f(&font8, 127 - w, 31, t, cwdec_key());
        right = 127 - w - 3;
    } else {
        right = 83;
    }
    int n = cwdec_text(t, (right - left + 1) / 6);
    lcd_text_f(&font8, right + 1 - n * 6, 31, t, false);
}

/* Squelch threshold of the current mode on the S-meter scale (0..100 = -121..-21 dBm), 0 = off
 * (or the squelch switched off). */
static int sql_level(void)
{
    if (!sql_on)
        return 0;
    int m = cur()->mode;
    return m == MODE_NFM ? nfm_sql * 2 : m == MODE_LSB || m == MODE_USB ? ssb_sql * 2 : 0;
}

/* Squelch gate (NFM, SSB) from the FFT S-meter level of each new scope frame (~40 ms): opens at
 * the threshold, closes 3 dB below it after a hang (NFM 150 ms: no chopping on short fades; SSB
 * 500 ms: no carrier, the level drops between words). */
static void squelch_poll(bool fresh, uint32_t now)
{
    static bool open = true;
    static uint32_t below_since;
    int thr = sql_level();
    uint32_t hang = cur()->mode == MODE_NFM ? 150 : 500;
    if (!thr || txing) {
        open = true;
        below_since = 0;
    } else if (fresh) {
        float lvl = spectrum_dbm() + 121.0f;
        if (lvl >= thr) {
            open = true;
            below_since = 0;
        } else if (lvl < thr - 3) {
            if (!below_since)
                below_since = now | 1;
            else if (now - below_since >= hang)
                open = false;
        }
    }
    audio_set_sql_gate(open);
}

/* Passband of the receiver for the S-meter: offsets from the LO in Hz, + = higher RF. The lowest
 * 150 Hz next to the LO stay out in SSB / data (DC, hum). */
#define METER_LO_MIN 150.0f
static void meter_band(float *lo, float *hi)
{
    static const float cw_half[3] = {94, 125, 250};     /* 50 Hz: the FFT needs +-2 bins for a carrier */
    int m = cur()->mode, fg = filt_group(m);
    if (fg < 0) {
        float c = m == MODE_CW ? stock_settings.cw_tone : -stock_settings.cw_tone;
        *lo = c - cw_half[stock_settings.cw_filter];
        *hi = c + cw_half[stock_settings.cw_filter];
        return;
    }
    float h = filt_hi[fg] * 100.0f;
    if (m == MODE_AM || m == MODE_NFM) {
        if (m == MODE_NFM)
            h += nfm_dev_hz[nfm_dev];                   /* Carson */
        *lo = -100 - h;                                 /* the LO is 100 Hz above the carrier */
        *hi = -100 + h;
        return;
    }
    float l = low_cut_hz > METER_LO_MIN ? low_cut_hz : METER_LO_MIN;
    bool lsb = m == MODE_LSB || m == MODE_LD;
    *lo = lsb ? -h : l;
    *hi = lsb ? -l : h;
}

/* Stock S-meter 0x0802f848: dBm (FFT based, see spectrum.c) clamped to -121..-21, smoothed
 * (attack 0.5, decay 0.05) to a 0..100 level; S0 = -121 dBm, 6 dB per S unit, S9 = 48;
 * bar x 25.., peak held 50 frames; the scale text follows the held peak. Own: dB over S9 in 5 dB
 * steps, rounded down (stock writes S9+10 from S9 + 1 dB on). */
static void draw_smeter_at(int y0)
{
    float dbm = spectrum_dbm();
    dbm = dbm < -121.0f ? -121.0f : dbm > -21.0f ? -21.0f : dbm;
    float x = dbm + 121.0f;
    smeter_lvl += (x - smeter_lvl) * (x > smeter_lvl ? 0.5f : 0.05f);
    int lvl = (int)smeter_lvl;

    int shown;
    if (lvl > smeter_peak) {
        smeter_peak = lvl;
        smeter_hold = 50;
        shown = lvl;
    } else if (smeter_hold == 0) {
        smeter_peak = 0;
        shown = lvl;
    } else {
        smeter_hold--;
        shown = smeter_peak;
    }

    if (lvl > 0)
        lcd_fill(25, y0, 24 + lvl, y0 + 4, true);
    if (smeter_peak > 0)
        for (int y = y0; y <= y0 + 4; y++)
            lcd_pixel(25 + smeter_peak, y, true);
    int sql = sql_level();
    if (sql) {                          /* own: squelch arrow (pointing down) over the bar */
        for (int dx = -1; dx <= 1; dx++)
            lcd_pixel(25 + sql + dx, y0 - 2, true);
        lcd_pixel(25 + sql, y0 - 1, true);
    }

    char t[8];
    if (shown < 1)
        snprintf(t, sizeof t, "   S0");
    else if (shown < 53)
        snprintf(t, sizeof t, "   S%d", shown < 48 ? shown / 6 + 1 : 9);
    else
        snprintf(t, sizeof t, shown < 58 ? " S9+%d" : "S9+%d", (shown - 48) / 5 * 5);
    lcd_text_f(&font6, 4, y0, t, false);
}

static void draw_smeter(void)
{
    draw_smeter_at(42);
}

/* Stock scope 0x0802f4f0: columns smoothed 0.2 new + 0.8 old, filled from the bottom.
 * Tuning marker with stock timing: shown for 50 scope draws after the frequency changes (stock
 * counter 0x20000338), at x 63 (CW/CWR: shifted by the tone). Deviation (user request): a plain
 * full-height line over the spectrum instead of stock's triangle + bar. */
static void draw_scope(int bottom, int height)
{
    static uint32_t marker_freq;
    static int marker_left;
    if (cur()->freq + rx_offset() != marker_freq) {
        marker_freq = cur()->freq + rx_offset();
        marker_left = 50;
    }
    const uint16_t *raw = spectrum_columns();
    for (int c = 0; c < SCOPE_COLS; c++) {
        int v = (int)(raw[c] * 0.2f + scope_state[c] * 0.8f);
        scope_state[c] = v;
        if (v > height)
            v = height;
        for (int y = bottom - v; y <= bottom; y++)
            lcd_pixel(c, y, true);
    }
    if (marker_left > 0) {
        marker_left--;
        int off = (int)(stock_settings.cw_tone * 128.0f * (scope_zoom / 10.0f) / 48000.0f + 0.5f);
        int m = 63 + (cur()->mode == MODE_CW ? off : cur()->mode == MODE_CWR ? -off : 0);
        lcd_fill(m, bottom - height, m, bottom, true);
    }
}

/* Double rule + four 32 px label cells (stock 0x0802f67c). */
static void draw_labels(const char *const labels[4])
{
    lcd_hline(0, 127, 48, true);
    lcd_hline(0, 127, 49, true);
    for (int k = 0; k < 4; k++) {
        int w = lcd_text_width(&font8, labels[k]);
        lcd_text_f(&font8, 32 * k + (32 - w) / 2, 54, labels[k], false);
    }
}

/* Soft-key panel (stock 0x0802f76c): labels + "[page/5]". emWin draws text with background,
 * so the page indicator cuts a gap into the double rule. */
static void draw_panel(void)
{
    char t[8];
    const char *lbl[4];
    int page = key_page(0), pos = 0, n = 0;
    for (int k = 0; k < 4; k++) {
        int fn = soft_keys[keyset_of(cur()->mode)][page * 4 + k];
        lbl[k] = fn == FN_NONE ? "" : fn == FN_SETT ? TR("SETT", "МЕНЮ") : key_fns[fn].label;
    }
    draw_labels(lbl);
    for (int p = 0; p < NUM_PAGES; p++)
        if (page_used(p)) {
            n++;
            pos += p <= page;
        }
    snprintf(t, sizeof t, "[%d/%d]", pos, n);
    lcd_fill(6, 45, 5 + lcd_text_width(&font8, t), 45 + font8.height - 1, false);
    lcd_text_f(&font8, 6, 45, t, false);
}

/* Text centred in a box (emWin GUI_DispStringInRect with GUI_TA_HCENTER | GUI_TA_VCENTER),
 * '\n' separates lines. */
static void text_in_rect(const char *s, int x0, int y0, int x1, int y1)
{
    int lines = 1;
    for (const char *p = s; *p; p++)
        lines += *p == '\n';
    int y = y0 + (y1 - y0 + 1 - lines * font8.height) / 2;
    char line[32];
    while (*s) {
        int n = 0;
        while (*s && *s != '\n' && n < (int)sizeof line - 1)
            line[n++] = *s++;
        line[n] = 0;
        if (*s == '\n')
            s++;
        int w = lcd_text_width(&font8, line);
        lcd_text_f(&font8, x0 + (x1 - x0 + 1 - w) / 2, y, line, false);
        y += font8.height;
    }
}

/* Stock message box 0x0802f7bc: title box (10,5)-(117,18), body box (10,18)-(117,52). */
static void msgbox(const char *title, const char *text)
{
    msgbox_title = title;
    msgbox_text = text;
    msgbox_until = millis() + MSGBOX_MS;
    state = UI_MSGBOX;
}

static void draw_msgbox(void)
{
    lcd_fill(10, 5, 117, 52, false);
    lcd_rect(10, 5, 117, 18, true);
    lcd_rect(10, 18, 117, 52, true);
    text_in_rect(msgbox_title, 10, 5, 117, 18);
    text_in_rect(msgbox_text, 10, 18, 117, 52);
}

/* Stock VER screen 0x0803198c, with this firmware's identity. */
/* ---- CSN: call sign editor (stock 0x08033dec). The tune dial moves a cursor over a strip of
 * ten consecutive ASCII characters (0x20..0x7E, wraps) and scrolls it at the ends; dial push
 * appends the character under the cursor (max 15), F2 / F3 delete the last one, F4 saves (empty
 * clears), F1 quits. Shown at boot instead of the brand line. */
#define CSN_MAX 15
#define CSN_CHARS 95
static char csn_buf[MSG_LEN + 1];
static int csn_len, csn_base, csn_cur;
static int csn_msg = -1;                /* own: CW message being edited, -1 = the call sign */
static int msg_sel;                     /* own: cursor of the message list */
static bool msg_changed = true;         /* own: read the messages from the EEPROM again */

static void open_csn(void)
{
    if (csn_msg >= 0)
        settings_read_message(csn_msg, csn_buf);
    else
        settings_read_callsign(csn_buf);
    csn_len = strlen(csn_buf);
    csn_base = 'A' - ' ';               /* stock starts the strip at 'A' */
    csn_cur = 0;
    state = UI_CSN;
}

static char csn_char(int i)
{
    return ' ' + (csn_base + i) % CSN_CHARS;
}

static void draw_csn(bool blink)
{
    lcd_clear();
    char title[32];
    snprintf(title, sizeof title, TR("MESSAGE M%d", "СООБЩЕНИЕ M%d"), csn_msg + 1);
    text_in_rect(csn_msg < 0 ? TR("CALL SIGN EDITOR", "ПОЗЫВНОЙ") : title, 0, 0, 127, 8);
    lcd_text_f(&font8, 0, 55, TR("QUIT", "ВЫХ."), false);
    lcd_text_f(&font8, 51, 55, TR("BACK", "СТЕР"), false);
    lcd_text_f(&font8, 104, 55, TR("SAVE", "СОХР"), false);
    lcd_hline(0, 127, 9, true);
    lcd_hline(0, 127, 53, true);
    if (csn_msg < 0) {
        lcd_text_f(&font16, (128 - lcd_text_width(&font16, csn_buf)) / 2, 12, csn_buf, false);
    } else {                            /* three lines of 21 characters, then a cursor */
        for (int l = 0; l * 21 <= csn_len; l++) {
            char line[22];
            snprintf(line, sizeof line, "%s", csn_buf + l * 21);
            int x = 1 + lcd_text_width(&font8, line);
            lcd_text_f(&font8, 1, 11 + 9 * l, line, false);
            if (csn_len < l * 21 + 21)
                lcd_hline(x, x + 4, 18 + 9 * l, true);
        }
    }
    for (int i = 0; i < 10; i++) {
        char c[2] = {csn_char(i), 0};
        lcd_text_f(&font8, 4 + 12 * i, 39, c, false);
    }
    if (!blink) {                       /* cursor: two-pixel underline under the character */
        lcd_hline(3 + 12 * csn_cur, 9 + 12 * csn_cur, 47, true);
        lcd_hline(3 + 12 * csn_cur, 9 + 12 * csn_cur, 48, true);
    }
}

static void csn_close(void)
{
    if (csn_msg >= 0) {                 /* back to the message list, which keeps menu_back */
        state = UI_MSG;
        return;
    }
    state = menu_back ? UI_MENU : UI_MAIN;
    menu_back = false;
}

static void csn_key(int code)
{
    if (code == KEY_F1) {
        csn_close();
    } else if (code == KEY_F2 || code == KEY_F3) {
        if (csn_len > 0)
            csn_buf[--csn_len] = 0;
    } else if (code == KEY_TUNE_PUSH) {
        if (csn_len < (csn_msg < 0 ? CSN_MAX : MSG_LEN)) {
            csn_buf[csn_len++] = csn_char(csn_cur);
            csn_buf[csn_len] = 0;
        }
    } else if (code == KEY_F4) {
        csn_close();
        msg_changed = true;
        if ((csn_msg < 0 ? settings_write_callsign(csn_buf) : settings_write_message(csn_msg, csn_buf)) < 0)
            msgbox(TR("ERROR", "ОШИБКА"), TR("CAN'T SAVE!", "НЕ СОХРАНИТЬ!"));
    }
}

static void csn_dial(int d)
{
    csn_cur += d;
    if (csn_cur < 0) {
        csn_cur = 0;
        csn_base = (csn_base + CSN_CHARS - 1) % CSN_CHARS;
    } else if (csn_cur > 9) {
        csn_cur = 9;
        csn_base = (csn_base + 1) % CSN_CHARS;
    }
}

/* Stock apply functions 0x080333a8 ..: KS / KM / IMB / CWR (value name "2.0".. as a number) /
 * QSK time / CWT go to the keyer. */
static void apply_keyer(void)
{
    keyer_set_speed(stock_settings.key_speed);
    keyer_set_mode(stock_settings.key_mode);
    keyer_set_iambic(stock_settings.iambic);
    keyer_set_ratio(2.0f + 0.5f * stock_settings.cw_ratio);
    keyer_set_hang(stock_settings.qsk_time);
    keyer_set_tone(stock_settings.cw_tone);
}

/* QSK soft key / menu item (stock 0x08032c0c): toggles the saved flag and copies it to the keyer.
 * The keyer itself starts with QSK enabled after power-up whatever the saved flag is (stock init
 * 0x20002008+0x24 = 1, nothing else copies the flag), so a straight key works right away. */
static void toggle_qsk(void)
{
    wp.flags ^= WP_FLAG_QSK;
    keyer_set_qsk(wp.flags & WP_FLAG_QSK);
}

static int setting_get(const setting_t *s)
{
    return s->size == 1 ? *(uint8_t *)s->var : *(int16_t *)s->var;
}

static void setting_set(const setting_t *s, int v)
{
    if (s->size == 1)
        *(uint8_t *)s->var = v;
    else
        *(int16_t *)s->var = v;
    /* DSP filters follow the filter settings; in TX (SETTINGS menu) only the taps change,
     * the RX routing comes back with radio_tx_stop(). */
    if (s == &set_cw_tone || s == &set_cw_flt || s == &set_low_cut || (s >= set_filt && s < set_filt + FILT_COUNT)) {
        if (txing)
            apply_filters();
        else
            apply_mode();
    }
    if (s == &set_mic_gain && txing)
        codec_micpga(mic_gain);         /* live while talking from the SETTINGS menu */
    if (s == &set_tx_power && txing)
        audio_set_tx(tx_power[wp.dsp_opt], stock_settings.tx_dc_i, stock_settings.tx_dc_q);
    if (s == &set_contrast)
        apply_contrast();
    if (s == &set_freq_cal) {
        vc_set_ref_cal(freq_cal);
        apply_freq();                   /* LO again; TX-safe (same frequency, no routing) */
    }
    if (s == &set_eq_low || s == &set_eq_mid || s == &set_eq_high)
        audio_set_mic_eq(mic_eq[0] - 12, mic_eq[1] - 12, mic_eq[2] - 12);
    if (s == &set_rx_eq_low || s == &set_rx_eq_mid || s == &set_rx_eq_high)
        apply_rx_eq();
    if (s == &set_comp)
        audio_set_comp(comp_level);
    if (s == &set_cessb)
        audio_set_cessb(cessb_level);
    if (s == &set_am_drive)
        audio_set_am_drive(am_drive);
    if (s == &set_am_tx)
        audio_set_am_type(am_tx_type);
    if (s == &set_nfm_dev)
        audio_set_nfm_dev(nfm_dev_hz[nfm_dev]);
    if (s == &set_mic_gain)
        param2.mic_gain = mic_gain > 30 ? 30 : mic_gain;   /* stock block: stock range only */
    if (s == &set_agc)
        audio_set_agc(agc_mode);
    if (s == &set_cw_dec_lvl)
        cwdec_set_level(cw_dec_level);
    if (s == &set_nr || s == &set_nr_level)
        apply_nr();
    if ((s == &set_auto_mode || s == &set_region) && !memory_mode() && !txing)
        radio_set_mode(auto_mode_for(0, cur()->freq, cur()->mode));
    if (s == &set_cw_tone || s == &set_key_speed || s == &set_key_mode || s == &set_iambic ||
        s == &set_cw_ratio || s == &set_qsk_time)
        apply_keyer();
}

static void open_edit(const setting_t *s)
{
    edit = s;
    edit_value = edit_orig = setting_get(s);
    state = UI_EDIT;
}

/* Apply and store a changed value (work params: at power-off, as stock). */
static void commit_setting(const setting_t *s, int value, int orig)
{
    if (value == orig) {
        setting_set(s, orig);
        return;
    }
    setting_set(s, value);
    int err = s->store == ST_SETTINGS ? settings_save_settings()
            : s->store == ST_PARAM2 ? settings_save_param2()
            : s->store == ST_OWN ? settings_save_own() : 0;
    if (s == &set_mic_gain && err >= 0)
        err = settings_save_param2();
    if (err < 0)
        msgbox(TR("ERROR", "ОШИБКА"), TR("CAN'T SAVE!", "НЕ СОХРАНИТЬ!"));
}

static void close_edit(bool save)
{
    state = UI_MAIN;
    if (!save) {
        setting_set(edit, edit_orig);
        return;
    }
    commit_setting(edit, edit_value, edit_orig);
}

/* Value text of a setting. */
static void setting_text(const setting_t *s, int val, char *v, size_t n)
{
    const char *const *names = ui_lang == LANG_RU && s->names_ru ? s->names_ru : s->names;
    if (names)
        snprintf(v, n, "%s", names[val - s->min]);
    else if (!strcmp(s->fmt, "%k"))
        snprintf(v, n, "%d.%d%s", val / 10, val % 10, TR("kHz", "кГц"));
    else if (!strcmp(s->fmt, "%z"))
        snprintf(v, n, "%d.%dx", val / 10, val % 10);
    else if (!strcmp(s->fmt, "%e"))
        snprintf(v, n, "%+d%s", val - 12, TR("dB", "дБ"));
    else if (!strcmp(s->fmt, "%o"))
        val ? snprintf(v, n, "%d", val) : snprintf(v, n, "%s", TR("OFF", "ВЫКЛ"));
    else if (!strcmp(s->fmt, "%r"))
        snprintf(v, n, "%+d", val - (s->min + s->max) / 2);
    else if (!strcmp(s->fmt, "%p"))
        snprintf(v, n, "%c%d.%02dppm", val < 0 ? '-' : '+', abs(val) / 100, abs(val) % 100);
    else if (!strcmp(s->fmt, "%D"))
        snprintf(v, n, "%+d %s", val, TR("dB", "дБ"));
    else if (!strcmp(s->fmt, "%a"))
        val ? snprintf(v, n, "%d %s", val, TR("dB", "дБ")) : snprintf(v, n, "%s", TR("AUTO", "АВТО"));
    else if (!strcmp(s->fmt, "%c"))
        val ? snprintf(v, n, "%d %s", val - 1, TR("dB", "дБ")) : snprintf(v, n, "%s", TR("OFF", "ВЫКЛ"));
    else if (!strcmp(s->fmt, "%h"))
        snprintf(v, n, "%d.%d%s", val / 2, val % 2 * 5, TR("dB", "дБ"));
    else if (!strcmp(s->fmt, "%H"))
        snprintf(v, n, "%d %s", val, TR("Hz", "Гц"));
    else if (!strcmp(s->fmt, "%M"))
        snprintf(v, n, "%d %s", val, TR("ms", "мс"));
    else if (!strcmp(s->fmt, "%S"))
        snprintf(v, n, "%d %s", val, TR("s", "с"));
    else if (!strcmp(s->fmt, "%W"))
        snprintf(v, n, "%d %s", val, TR("WPM", "зн/м"));
    else
        snprintf(v, n, s->fmt, val);
}

static const char *setting_menu_label(const setting_t *s);

static void draw_mw_mc_labels(bool mc)
{
    const char *lbl[4] = {TR("QUIT", "ВЫХ."), " ", " ",
                         mc ? TR("CLR", "СБР") : TR("SAVE", "СОХР")};
    draw_labels(lbl);
}

static void draw_edit(bool blink)
{
    char v[20], l[24];
    const char *ml = ui_lang == LANG_RU ? setting_menu_label(edit) : NULL;
    if (ml)
        snprintf(l, sizeof l, "%s:", ml);
    else
        snprintf(l, sizeof l, "%s", edit->label);
    lcd_fill(0, 31, 127, 38, false);
    if (blink)
        lcd_text_f(&font8, 3, 31, l, false);
    setting_text(edit, edit_value, v, sizeof v);
    lcd_text_f(&font8, 3 + lcd_text_width(&font8, l), 31, v, false);
    draw_mw_mc_labels(false);           /* QUIT · · SAVE (stock 0x08038c8c) */
}

static void popup(const char *text)
{
    popup_text = text;
    popup_until = millis() + POPUP_MS;
}

static void open_mw(void)
{
    dlg_ch = wp.mem_ch < NUM_MEMORIES ? wp.mem_ch : NUM_MEMORIES - 1;
    state = UI_MW;
}

static void open_mc(void)
{
    int ch = memory_find(wp.mem_ch, 0);
    if (ch < 0)
        ch = memory_find(0, 1);
    if (ch < 0) {
        msgbox(TR("INFO", "ИНФО"), TR("NO VALID MOMOEY!", "ПАМЯТЬ ПУСТА!"));     /* sic, as stock */
        return;
    }
    dlg_ch = ch;
    state = UI_MC;
}

static void toggle_vm(void)
{
    if (memory_mode()) {
        wp.flags &= ~WP_FLAG_MEMORY;
        apply_all();
        return;
    }
    int ch = memory_find(wp.mem_ch, 1);
    if (ch < 0)
        return;                                 /* no stored channel: stay in VFO mode */
    wp.flags |= WP_FLAG_MEMORY;
    memory_recall(ch);
}

/* ---- VERSION screen (own; stock VER only shows its version text): firmware version, build,
 * live state for diagnostics. Tune encoder scrolls, any key goes back (as stock). ---- */
#ifndef FW_VERSION
#define FW_VERSION "dev"
#endif
#ifndef FW_COMMIT
#define FW_COMMIT "?"
#endif
static int ver_top;
static char ver_i2c[24];                     /* I2C devices that did not answer, probed on open */

static void open_version(void)
{
    static const struct { int bus; uint8_t addr; const char *name; } dev[] = {
        {I2C_BUS1, 0x6A, "VC"}, {I2C_BUS1, 0x50, "EE"}, {I2C_BUS1, 0x60, "FM"},
        {I2C_BUS1, 0x2E, "POT"}, {I2C_BUS2, 0x18, "CODEC"},
    };
    ver_i2c[0] = 0;
    for (unsigned k = 0; k < sizeof dev / sizeof dev[0]; k++)
        if (i2c_probe(dev[k].bus, dev[k].addr) < 0)
            snprintf(ver_i2c + strlen(ver_i2c), sizeof ver_i2c - strlen(ver_i2c), "%s%s",
                     ver_i2c[0] ? " " : "NO ", dev[k].name);
    ver_top = 0;
    state = UI_VER;
    panel_until = 0;
}

#define VER_ROWS 5                      /* rows after the title bar (version is in the title) */
#define VER_VIS  5                      /* visible rows: no soft-key bar on this screen */
static void ver_row(int i, char *v, size_t n, const char **label)
{
    static const lstr_t labels[VER_ROWS] = {
        L("DATE", "ДАТА"), L("DSP LOAD", "НАГР. DSP"), L("DSP RESETS", "СБОИ DSP"),
        L("EEPROM", "EEPROM"), L("I2C", "I2C")
    };
    static const char mon[] = "JanFebMarAprMayJunJulAugSepOctNovDec";
    static const char date[] = __DATE__, time[] = __TIME__;   /* "Nov 13 2026", "12:56:03" */
    *label = tr(labels[i]);
    switch (i) {
    case 0: {
        int m = 0;
        while (m < 11 && strncmp(mon + 3 * m, date, 3))
            m++;
        snprintf(v, n, "%c%c.%02d.%c%c %.5s", date[4] == ' ' ? '0' : date[4], date[5], m + 1,
                 date[9], date[10], time);
        break;
    }
    case 1: {
        uint32_t avg, max;
        audio_cpu_load(&avg, &max);     /* since the last call: one draw period */
        snprintf(v, n, "%lu%% / %lu%%", (unsigned long)avg, (unsigned long)max);
        break;
    }
    case 2: {
        uint32_t resets, first;
        audio_dsp_faults(&resets, &first);
        if (resets)
            snprintf(v, n, "%lu (%lu)", (unsigned long)resets, (unsigned long)first);
        else
            snprintf(v, n, "0");
        break;
    }
    case 3: snprintf(v, n, ee_ok ? "OK" : TR("DEFAULTS", "УМОЛЧ.")); break;
    default: snprintf(v, n, "%s", ver_i2c[0] ? ver_i2c : "OK"); break;
    }
}

static void draw_list_title(const char *text, int pos, int n);
static void draw_scrollbar(int top, int n, int rows);

static void draw_version(void)
{
    char v[24], t[28];
    const char *label;
    lcd_clear();
    snprintf(t, sizeof t, "G106 OPEN %s", FW_VERSION);
    draw_list_title(t, 0, 0);
    for (int r = 0; r < VER_VIS && ver_top + r < VER_ROWS; r++) {
        int y = 12 + 9 * r;
        ver_row(ver_top + r, v, sizeof v, &label);
        lcd_text_f(&font8, 4, y, label, false);
        lcd_text_f(&font8, 119 - lcd_text_width(&font8, v), y, v, false);
    }
    draw_scrollbar(ver_top, VER_ROWS, VER_VIS);
}

/* ---- TX IQ CAL (stock "SYSTEM CAL" -> "1.TX IQ CAL", 0x08032e00), opened from SETTINGS > CAL.
 * Stock edits the TX carrier-null DC offsets TXI / TXQ (settings +0x10 / +0x14, -1000000..1000000,
 * live in the DSP): TUNE push = I / Q, tune encoder = value x MAG, BAND- / BAND+ = MAG x1..x1000
 * (default x100), F1 BACK (asks "SAVE CHANGES?" NO / YES if anything changed), F2 TX on / off (TX without the microphone: only the carrier leakage
 * is left), F3 CLR (the selected value = 0), F4 SAVE (settings block). Own additions:
 *  - AMP / PHASE rows = the stock per-band TX IQ table (settings +0x18) for the band of the TX
 *    frequency; stock never applies it, here it corrects the TX I/Q balance (audio_set_tx_iq).
 *    TX on these rows sends a 1 kHz tone (USB, LSB in LSB / L-D / CWR): adjust for the least
 *    opposite sideband (1 kHz on the other side of the carrier) on another receiver.
 *  - Tune encoder = row cursor, TUNE push = edit the row (encoder = value), TUNE push again = done
 *    (stock: encoder always edits, TUNE push toggles I / Q); PTT transmits like F2 while held.
 *  - NO restores the old values (stock keeps the edited DC offsets live until power-off).
 *  - Keys work in TX (stock polls them in its own loop). Leaving the screen ends TX. ---- */
enum { CAL_DC_I, CAL_DC_Q, CAL_AMP, CAL_PHASE, CAL_ROWS };
static int cal_row, cal_mag = 2, cal_band;
static bool cal_tx, cal_edit, cal_confirm;           /* cal_edit: the tune encoder changes the value, not the row */
static int32_t cal_orig_dc[2];
static int16_t cal_orig_iq[2];
static const char *const cal_band_names[10] = {"160m", "80m", "60m", "40m", "30m", "20m", "17m",
                                               "15m", "12m", "10m"};

static void open_txcal(void)
{
    cal_band = txiq_band(tx_freq());
    cal_orig_dc[0] = stock_settings.tx_dc_i;
    cal_orig_dc[1] = stock_settings.tx_dc_q;
    cal_orig_iq[0] = stock_settings.tx_iq[cal_band][0];
    cal_orig_iq[1] = stock_settings.tx_iq[cal_band][1];
    cal_tx = cal_edit = cal_confirm = false;
    state = UI_TXCAL;
}

/* TX signal of the screen: no modulation for the DC rows, a test tone for AMP / PHASE. */
static int cal_signal(void)
{
    if (cal_row < CAL_AMP)
        return AUDIO_TX_NULL;
    int m = cur()->mode;
    return m == MODE_LSB || m == MODE_LD || m == MODE_CWR ? AUDIO_TX_LSB : AUDIO_TX_USB;
}

static void cal_apply(void)
{
    audio_set_tx(tx_power[wp.dsp_opt], stock_settings.tx_dc_i, stock_settings.tx_dc_q);
    apply_txiq();
}

static int32_t *cal_dc(int row)
{
    return row == CAL_DC_I ? &stock_settings.tx_dc_i : &stock_settings.tx_dc_q;
}

static void cal_dial(int d)
{
    static const int32_t mag[4] = {1, 10, 100, 1000};      /* stock step table 0x08038f2c */
    int64_t step = (int64_t)d * mag[cal_mag];
    if (cal_row < CAL_AMP) {
        int64_t v = *cal_dc(cal_row) + step;
        *cal_dc(cal_row) = v < -CAL_DC_MAX ? -CAL_DC_MAX : v > CAL_DC_MAX ? CAL_DC_MAX : (int32_t)v;
    } else {
        int16_t *p = &stock_settings.tx_iq[cal_band][cal_row - CAL_AMP];
        int64_t v = *p + step;
        *p = v < -CAL_IQ_MAX ? -CAL_IQ_MAX : v > CAL_IQ_MAX ? CAL_IQ_MAX : (int16_t)v;
    }
    cal_apply();
}

static void cal_close(bool save)
{
    cal_tx = false;
    radio_tx_stop();
    if (save) {
        if (settings_save_settings() < 0)
            msgbox(TR("ERROR", "ОШИБКА"), TR("CAN'T SAVE!", "НЕ СОХРАНИТЬ!"));
    } else {
        stock_settings.tx_dc_i = cal_orig_dc[0];
        stock_settings.tx_dc_q = cal_orig_dc[1];
        stock_settings.tx_iq[cal_band][0] = cal_orig_iq[0];
        stock_settings.tx_iq[cal_band][1] = cal_orig_iq[1];
        cal_apply();
    }
    if (state == UI_TXCAL)
        state = UI_MENU;
}

static bool cal_changed(void)
{
    return stock_settings.tx_dc_i != cal_orig_dc[0] || stock_settings.tx_dc_q != cal_orig_dc[1] ||
           stock_settings.tx_iq[cal_band][0] != cal_orig_iq[0] ||
           stock_settings.tx_iq[cal_band][1] != cal_orig_iq[1];
}

static void cal_key(int code, bool lng)
{
    if (lng)
        return;
    if (cal_confirm) {                  /* "SAVE CHANGES?": NO = discard, YES = save, both leave */
        if (code == KEY_F1)
            cal_close(false);
        else if (code == KEY_F4)
            cal_close(true);
        return;
    }
    switch (code) {
    case KEY_TUNE_PUSH:
        cal_edit = !cal_edit;
        break;
    case KEY_BAND_DOWN:
        if (cal_mag > 0)
            cal_mag--;
        break;
    case KEY_BAND_UP:
        if (cal_mag < 3)
            cal_mag++;
        break;
    case KEY_F1:                        /* BACK: ask only if something changed */
        cal_edit = false;
        if (cal_changed()) {
            cal_tx = false;
            cal_confirm = true;
        } else {
            cal_close(false);
        }
        break;
    case KEY_F2:
        cal_tx = !cal_tx;
        break;
    case KEY_F3:
        if (cal_row < CAL_AMP)
            *cal_dc(cal_row) = 0;
        else
            stock_settings.tx_iq[cal_band][cal_row - CAL_AMP] = 0;
        cal_apply();
        break;
    case KEY_F4:
        cal_close(true);
        break;
    default:
        break;
    }
}

/* TX in the cal screen (radio_poll): F2 toggle or PTT; the signal follows the selected row. */
static void cal_poll_tx(bool ptt)
{
    bool on = cal_tx || ptt;
    if (on && !txing) {
        if (radio_tx_start(cal_signal(), -1) < 0)
            cal_tx = false;
    } else if (!on && txing) {
        radio_tx_stop();
    } else if (txing) {
        audio_set_mode(cal_signal());
    }
}

/* Value with 3 decimals: v x 5 thousandths (0.005 % / 0.005 degree units). */
static void cal_fixed(int v, const char *unit, char *t, size_t n)
{
    int a = abs(v) * 5;
    snprintf(t, n, "%c%d.%03d%s", v < 0 ? '-' : v > 0 ? '+' : ' ', a / 1000, a % 1000, unit);
}

static void menu_chevron(int x, int cy, bool on);
static void menu_chevron_left(int x, int cy, bool on);

static void draw_txcal(void)
{
    const char *const l_cal[4] = {TR("BACK", "НАЗАД"), "TX", TR("CLR", "СБР"), TR("SAVE", "СОХР")};
    const char *const l_ask[4] = {TR("NO", "НЕТ"), " ", " ", TR("YES", "ДА")};
    const lstr_t label[CAL_ROWS] = {
        L("CARRIER I", "НЕСУЩАЯ I"), L("CARRIER Q", "НЕСУЩАЯ Q"),
        L("AMPLITUDE", "АМПЛИТУДА"), L("PHASE", "ФАЗА"),
    };
    static const char *const mag_names[4] = {"x1", "x10", "x100", "x1000"};
    char t[20];
    lcd_clear();
    /* title bar: name + band left, MAG and the TX flag right */
    lcd_fill(0, 0, 127, 8, true);
    snprintf(t, sizeof t, TR("TX IQ %s", "КАЛ. IQ %s"), cal_band_names[cal_band]);
    lcd_text_f(&font8, 3, 1, t, true);
    int x = 125;
    if (txing) {
        int w = lcd_text_width(&font8, "TX");
        lcd_fill(123 - w, 1, 126, 7, false);
        lcd_text_f(&font8, 125 - w, 1, "TX", false);
        x = 120 - w;
    }
    lcd_text_f(&font8, x - lcd_text_width(&font8, mag_names[cal_mag]), 1, mag_names[cal_mag], true);

    if (cal_confirm) {
        const char *ask = TR("SAVE CHANGES?", "СОХРАНИТЬ?");
        lcd_text_f(&font8, (128 - lcd_text_width(&font8, ask)) / 2, 24, ask, false);
        draw_labels(l_ask);
        return;
    }
    for (int r = 0; r < CAL_ROWS; r++) {
        int y = 11 + 9 * r;
        bool on = r == cal_row;
        if (r < CAL_AMP)
            snprintf(t, sizeof t, "%ld", (long)*cal_dc(r));
        else
            cal_fixed(stock_settings.tx_iq[cal_band][r - CAL_AMP],
                      r == CAL_AMP ? "%" : TR("deg", "гр"), t, sizeof t);
        bool ed = on && cal_edit;       /* editing: only the value box is inverted, with arrows */
        if (on && !ed)
            lcd_fill(0, y, 127, y + 8, true);
        lcd_text_f(&font8, 4, y + 1, tr(label[r]), on && !ed);
        int w = lcd_text_width(&font8, t);
        if (ed) {
            int bx = 120 - w;
            lcd_fill(bx - 6, y, 126, y + 8, true);
            lcd_text_f(&font8, bx, y + 1, t, true);
            menu_chevron_left(bx - 5, y + 4, false);
            menu_chevron(122, y + 4, false);
        } else {
            lcd_text_f(&font8, 124 - w, y + 1, t, on);
        }
    }
    draw_labels(l_cal);
}

/* ---- SETTINGS menu (own, G90-style vertical menus, EN/RU): category list -> item list ->
 * submenus / editor.
 *   root: RECEIVE / TRANSMIT / CW / DISPLAY / SYSTEM / CALIBRATION
 *   tune encoder: cursor (wraps); while editing: value (fast spin = x10 on wide ranges)
 *   TUNE push / F4: open category or submenu, toggle 2-option items at once, open editor / OK
 *   TUNE push hold (0.5 s) / F1: back / cancel (editor -> submenu -> category -> root -> main screen)
 *   F1 long: leave the menu at once
 * Edited values are applied live; OK (F4 / TUNE push) stores them like the stock setting editor.
 * Cursor positions per category survive closing; opening SETTINGS always starts at the root
 * category list (CI-V 1D 01 jumps directly to CALIBRATION). PTT / CAT PTT transmit from the menu
 * (not in CW), so MIC GAIN / EQ / COMP / TX POWER / FILTER can be tuned while talking. ---- */
struct mcat;
typedef enum { MI_SUB, MI_SET, MI_PREAMP, MI_QSK, MI_BEEP, MI_BANDS, MI_CSN, MI_VER, MI_TXCAL, MI_RESET, MI_KEYS, MI_MSG } mi_kind_t;
typedef struct {
    lstr_t label;
    mi_kind_t kind;
    const void *arg;                    /* MI_SET -> setting_t *, MI_SUB -> mcat_t * */
} mitem_t;
typedef struct mcat {
    lstr_t name;
    const mitem_t *items;
    int n;
} mcat_t;

#define MCAT(en, ru, a) {L(en, ru), a, (int)(sizeof a / sizeof a[0])}

static const mitem_t mi_rx_filt[] = {
    {L("SSB FILTER", "SSB ФИЛЬТР"), MI_SET, &set_filt[FILT_SSB]},
    {L("DATA FILTER", "DATA ФИЛЬТР"), MI_SET, &set_filt[FILT_DATA]},
    {L("AM FILTER", "AM ФИЛЬТР"), MI_SET, &set_filt[FILT_AM]},
    {L("NFM FILTER", "NFM ФИЛЬТР"), MI_SET, &set_filt[FILT_NFM]},
    {L("LOW CUT", "НИЗК. СРЕЗ"), MI_SET, &set_low_cut},
};
static const mcat_t cat_rx_filt = MCAT("FILTERS", "ФИЛЬТРЫ", mi_rx_filt);

static const mitem_t mi_rx_eq[] = {
    {L("EQ 300Hz", "ЭКВ 300 Гц"), MI_SET, &set_rx_eq_low},
    {L("EQ 1.2kHz", "ЭКВ 1.2 кГц"), MI_SET, &set_rx_eq_mid},
    {L("EQ 2.5kHz", "ЭКВ 2.5 кГц"), MI_SET, &set_rx_eq_high},
};
static const mcat_t cat_rx_eq = MCAT("RX EQ", "ЭКВ ПРМ", mi_rx_eq);

static const mitem_t mi_rx[] = {
    {L("FILTERS", "ФИЛЬТРЫ"), MI_SUB, &cat_rx_filt},
    {L("EQUALIZER", "ЭКВ ПРМ"), MI_SUB, &cat_rx_eq},
    {L("AGC", "АРУ"), MI_SET, &set_agc},
    {L("NOISE REDUCER", "ШУМОПОД."), MI_SET, &set_nr},
    {L("NR LEVEL", "УРОВЕНЬ NR"), MI_SET, &set_nr_level},
    {L("SQUELCH", "ШУМОДАВ"), MI_SET, &set_sql_on},
    {L("NFM SQUELCH", "ПШ NFM"), MI_SET, &set_sql},
    {L("SSB SQUELCH", "ПШ SSB"), MI_SET, &set_ssb_sql},
    {L("PREAMP", "УВЧ"), MI_PREAMP, NULL},
};
static const mcat_t cat_rx = MCAT("RECEIVE", "ПРИЁМ", mi_rx);

static const mitem_t mi_tx_eq[] = {
    {L("EQ 300Hz", "ЭКВ 300 Гц"), MI_SET, &set_eq_low},
    {L("EQ 1.2kHz", "ЭКВ 1.2 кГц"), MI_SET, &set_eq_mid},
    {L("EQ 2.5kHz", "ЭКВ 2.5 кГц"), MI_SET, &set_eq_high},
};
static const mcat_t cat_tx_eq = MCAT("MIC EQ", "ЭКВ МИК", mi_tx_eq);

static const mitem_t mi_tx[] = {
    {L("TX POWER", "МОЩНОСТЬ"), MI_SET, &set_tx_power},
    {L("MIC GAIN", "УСИЛ. МИК"), MI_SET, &set_mic_gain},
    {L("AM TX TYPE", "ТИП AM"), MI_SET, &set_am_tx},
    {L("AM DRIVE", "УРОВЕНЬ AM"), MI_SET, &set_am_drive},
    {L("NFM DEV", "ДЕВИАЦ. NFM"), MI_SET, &set_nfm_dev},
    {L("COMPRESSOR", "КОМПРЕССОР"), MI_SET, &set_comp},
    {L("CESSB", "CESSB"), MI_SET, &set_cessb},
    {L("MIC EQ", "ЭКВ МИК"), MI_SUB, &cat_tx_eq},
};
static const mcat_t cat_tx = MCAT("TRANSMIT", "ПЕРЕДАЧА", mi_tx);

static const mitem_t mi_cw[] = {
    {L("KEY SPEED", "СКОРОСТЬ"), MI_SET, &set_key_speed},
    {L("KEY MODE", "РЕЖ. КЛЮЧА"), MI_SET, &set_key_mode},
    {L("IAMBIC", "ЯМБИК"), MI_SET, &set_iambic},
    {L("DOT:DASH", "ТЧК:ТИРЕ"), MI_SET, &set_cw_ratio},
    {L("CW TONE", "ТОН CW"), MI_SET, &set_cw_tone},
    {L("CW FILTER", "ФИЛЬТР CW"), MI_SET, &set_cw_flt},
    {L("QSK", "QSK"), MI_QSK, NULL},
    {L("QSK DELAY", "ЗАД. QSK"), MI_SET, &set_qsk_time},
    {L("DECODER", "ДЕКОДЕР"), MI_SET, &set_cw_dec},
    {L("DEC LEVEL", "ПОРОГ ДЕК."), MI_SET, &set_cw_dec_lvl},
    {L("MESSAGES", "СООБЩЕНИЯ"), MI_MSG, NULL},
    {L("BEACON MSG", "ТЕКСТ МАЯКА"), MI_SET, &set_beacon_msg},
    {L("BEACON PAUSE", "ПАУЗА МАЯКА"), MI_SET, &set_beacon_pause},
};
static const mcat_t cat_cw = MCAT("CW", "CW", mi_cw);

static const mitem_t mi_disp[] = {
    {L("SCOPE", "СПЕКТР"), MI_SET, &set_disp},
    {L("SCOPE ZOOM", "МАСШТАБ"), MI_SET, &set_zoom},
    {L("CONTRAST", "КОНТРАСТ"), MI_SET, &set_contrast},
    {L("BAND LABEL", "МЕТКА ДИАП."), MI_SET, &set_band_label},
};
static const mcat_t cat_disp = MCAT("DISPLAY", "ЭКРАН", mi_disp);

static const mitem_t mi_sys[] = {
    {L("LANGUAGE", "ЯЗЫК"), MI_SET, &set_lang},
    {L("KEY BEEP", "ЗВУК КНОП."), MI_BEEP, NULL},
    {L("BANDS", "ДИАПАЗОНЫ"), MI_BANDS, NULL},
    {L("AUTO MODE", "АВТОМОДУЛЯЦИЯ"), MI_SET, &set_auto_mode},
    {L("REGION", "РАЙОН IARU"), MI_SET, &set_region},
    {L("SOFT KEYS", "КНОПКИ F1-F4"), MI_KEYS, NULL},
    {L("BAND PUSH", "НАЖАТИЕ BAND"), MI_SET, &set_band_push},
    {L("TUNE PUSH", "НАЖАТИЕ TUNE"), MI_SET, &set_tune_push},
    {L("CALL SIGN", "ПОЗЫВНОЙ"), MI_CSN, NULL},
    {L("VERSION", "О ПРОШИВКЕ"), MI_VER, NULL},
    {L("FACTORY RESET", "СБРОС НАСТРОЕК"), MI_RESET, NULL},
};
static const mcat_t cat_sys = MCAT("SYSTEM", "СИСТЕМА", mi_sys);

static const mitem_t mi_cal[] = {
    {L("TX IQ CAL", "КАЛ. TX IQ"), MI_TXCAL, NULL},
    {L("FREQ CAL", "ЧАСТОТА"), MI_SET, &set_freq_cal},
    {L("S-METER CAL", "S-МЕТР"), MI_SET, &set_smeter_cal},
};
static const mcat_t cat_cal = MCAT("CALIBRATION", "КАЛИБРОВКА", mi_cal);

#define MENU_CATS    6
#define MENU_CAT_CAL 5
#define MENU_ROWS    5
static const mcat_t *const menu_cats[MENU_CATS] = {
    &cat_rx, &cat_tx, &cat_cw, &cat_disp, &cat_sys, &cat_cal
};

static int menu_root_sel, menu_root_top;
static int menu_cat = -1;               /* -1 = root category list, 0..MENU_CATS-1 = inside category */
static int menu_cat_sel[MENU_CATS], menu_cat_top[MENU_CATS];
static const mcat_t *menu_sub;
static int menu_sub_sel, menu_sub_top;
static bool menu_editing;
static bool menu_reset_ask;             /* SYSTEM > FACTORY RESET: "RESET ALL SETTINGS?" on screen */
static int menu_ed_top;

static const mcat_t *menu_cat_cur(void)
{
    return menu_sub ? menu_sub : menu_cats[menu_cat];
}

static void menu_cursor(int d)
{
    int n = menu_cat < 0 ? MENU_CATS : menu_cat_cur()->n;
    int *sel = menu_cat < 0 ? &menu_root_sel : menu_sub ? &menu_sub_sel : &menu_cat_sel[menu_cat];
    int *top = menu_cat < 0 ? &menu_root_top : menu_sub ? &menu_sub_top : &menu_cat_top[menu_cat];
    *sel = ((*sel + d) % n + n) % n;
    if (*sel < *top)
        *top = *sel;
    else if (*sel >= *top + MENU_ROWS)
        *top = *sel - MENU_ROWS + 1;
}

static void open_menu_at(int cat)
{
    menu_cat = cat;
    menu_sub = NULL;
    menu_editing = false;
    menu_reset_ask = false;
    panel_until = 0;
    state = UI_MENU;
}

static void open_menu(void)
{
    open_menu_at(-1);
}

/* Translated menu label of a setting (for the stock-style one-line editor), NULL if none. */
static const char *setting_menu_label(const setting_t *s)
{
    for (int c = 0; c < MENU_CATS; c++)
        for (int i = 0; i < menu_cats[c]->n; i++) {
            const mitem_t *it = &menu_cats[c]->items[i];
            if (it->kind == MI_SET && it->arg == s)
                return tr(it->label);
            if (it->kind == MI_SUB) {
                const mcat_t *sub = it->arg;
                for (int j = 0; j < sub->n; j++)
                    if (sub->items[j].kind == MI_SET && sub->items[j].arg == s)
                        return tr(sub->items[j].label);
            }
        }
    return NULL;
}

static const mitem_t *menu_item(void)
{
    int sel = menu_sub ? menu_sub_sel : menu_cat_sel[menu_cat];
    return &menu_cat_cur()->items[sel];
}

static bool menu_opens(const mitem_t *it)
{
    return it->kind == MI_SUB || it->kind == MI_CSN || it->kind == MI_VER || it->kind == MI_TXCAL ||
           it->kind == MI_RESET || it->kind == MI_KEYS || it->kind == MI_MSG;
}

static bool menu_is_toggle(const mitem_t *it)
{
    if (it->kind == MI_PREAMP || it->kind == MI_QSK || it->kind == MI_BEEP || it->kind == MI_BANDS)
        return true;
    if (it->kind == MI_SET) {
        const setting_t *s = it->arg;
        return s->names && s->max - s->min == 1;
    }
    return false;
}

/* The filter that is in use in the current mode (marked in the list). */
static const setting_t *active_filter(void)
{
    int fg = filt_group(cur()->mode);
    return fg < 0 ? &set_cw_flt : &set_filt[fg];
}

static void trim(char *s)
{
    size_t n = strlen(s);
    while (n && s[n - 1] == ' ')
        s[--n] = 0;
    char *p = s;
    while (*p == ' ')
        p++;
    memmove(s, p, strlen(p) + 1);
}

static void menu_value(const mitem_t *it, char *v, size_t n)
{
    if (it->kind == MI_SET) {
        const setting_t *s = it->arg;
        setting_text(s, menu_editing && s == edit ? edit_value : setting_get(s), v, n);
        trim(v);
        return;
    }
    switch (it->kind) {
    case MI_PREAMP: snprintf(v, n, "%s", cur()->flags & 1 ? TR("ON", "ВКЛ") : TR("OFF", "ВЫКЛ")); break;
    case MI_QSK: snprintf(v, n, "%s", wp.flags & WP_FLAG_QSK ? TR("ON", "ВКЛ") : TR("OFF", "ВЫКЛ")); break;
    case MI_BEEP: snprintf(v, n, "%s", wp.flags & WP_FLAG_BEEP ? TR("ON", "ВКЛ") : TR("OFF", "ВЫКЛ")); break;
    case MI_BANDS: snprintf(v, n, "%s", wp.flags & WP_FLAG_FULLBAND ? TR("FULL", "ВСЕ") : TR("HAM", "ЛЮБ")); break;
    default: v[0] = 0; break;
    }
}

/* Small right-pointing triangle, 3 px wide, centred on cy. */
static void menu_chevron(int x, int cy, bool on)
{
    for (int k = 0; k < 3; k++)
        for (int y = cy - (2 - k); y <= cy + (2 - k); y++)
            lcd_pixel(x + k, y, on);
}

static void menu_chevron_left(int x, int cy, bool on)
{
    for (int k = 0; k < 3; k++)
        for (int y = cy - k; y <= cy + k; y++)
            lcd_pixel(x + k, y, on);
}

/* List screens (submenus, VERSION): inverted title bar, text left; on the right "TX" while
 * transmitting, else "pos/n" (pos 0 = none). */
static void draw_list_title(const char *text, int pos, int n)
{
    char t[12];
    lcd_fill(0, 0, 127, 7, true);       /* bar 0..7, row 8 stays blank above the list */
    lcd_text_f(&font8, 3, 0, text, true);
    if (txing) {
        int w = lcd_text_width(&font8, "TX");
        lcd_fill(123 - w, 0, 126, 7, false);
        lcd_text_f(&font8, 125 - w, 0, "TX", false);
    } else if (pos) {
        snprintf(t, sizeof t, "%d/%d", pos, n);
        lcd_text_f(&font8, 125 - lcd_text_width(&font8, t), 0, t, true);
    }
}

/* Scroll bar at the right edge of the list rows, starting at y0, if needed. */
static void draw_scrollbar_at(int y0, int top, int n, int rows)
{
    if (n <= rows)
        return;
    int h = rows * 9 - 1;
    for (int y = y0; y <= y0 + h; y += 2)
        lcd_pixel(126, y, true);
    int th = h * rows / n < 4 ? 4 : h * rows / n;
    int ty = y0 + (h + 1 - th) * top / (n - rows);
    lcd_fill(125, ty, 127, ty + th - 1, true);
}

static void draw_scrollbar(int top, int n, int rows)
{
    draw_scrollbar_at(11, top, n, rows);
}

static void draw_menu_footer(const char *left, const char *mid_l, const char *mid_r, const char *right)
{
    lcd_hline(0, 127, 55, true);
    if (left)
        lcd_text_f(&font8, 2, 57, left, false);
    if (mid_l)
        lcd_text_f(&font8, 32 + (32 - lcd_text_width(&font8, mid_l)) / 2, 57, mid_l, false);
    if (txing) {
        lcd_fill(57, 56, 70, 63, true);
        lcd_text_f(&font8, 58, 57, "TX", true);
    }
    if (mid_r)
        lcd_text_f(&font8, 64 + (32 - lcd_text_width(&font8, mid_r)) / 2, 57, mid_r, false);
    if (right)
        lcd_text_f(&font8, 126 - lcd_text_width(&font8, right), 57, right, false);
}

static void draw_menu_editor(void)
{
    char v[24];
    const mitem_t *it = menu_item();
    const char *const *names = ui_lang == LANG_RU && edit->names_ru ? edit->names_ru : edit->names;
    if (names) {
        int n = edit->max - edit->min + 1;
        int sel = edit_value - edit->min;
        if (sel < menu_ed_top)
            menu_ed_top = sel;
        else if (sel >= menu_ed_top + MENU_ROWS)
            menu_ed_top = sel - MENU_ROWS + 1;
        if (menu_ed_top > n - MENU_ROWS)
            menu_ed_top = n > MENU_ROWS ? n - MENU_ROWS : 0;
        if (menu_ed_top < 0)
            menu_ed_top = 0;

        draw_list_title(tr(it->label), sel + 1, n);
        int x1 = n > MENU_ROWS ? 122 : 127;
        for (int r = 0; r < MENU_ROWS && menu_ed_top + r < n; r++) {
            int i = menu_ed_top + r, y = 9 + 9 * r;
            bool on = i == sel;
            if (on)
                lcd_fill(0, y, x1, y + 8, true);
            snprintf(v, sizeof v, "%s", names[i]);
            trim(v);
            lcd_text_f(&font8, 5, y + 1, v, on);
            if (edit->min + i == edit_orig)
                lcd_fill(x1 - 5, y + 3, x1 - 3, y + 5, !on);
        }
        draw_scrollbar_at(9, menu_ed_top, n, MENU_ROWS);
        draw_menu_footer(TR("CANCEL", "ОТМЕНА"), NULL, NULL, TR("OK", "ОК"));
        return;
    }

    draw_list_title(tr(it->label), 0, 0);
    setting_text(edit, edit_value, v, sizeof v);
    trim(v);
    lcd_text_f(&font16, (128 - lcd_text_width(&font16, v)) / 2, 13, v, false);

    const int x0 = 8, x1 = 119, y0 = 33, y1 = 38, w = x1 - x0;
    lcd_rect(x0, y0, x1, y1, true);
    int px = x0 + (edit_value - edit->min) * w / (edit->max - edit->min);
    bool bipolar = edit->min < 0 || (edit->fmt && (!strcmp(edit->fmt, "%e") || !strcmp(edit->fmt, "%r")));
    if (bipolar) {
        int z = edit->min < 0 ? 0 : (edit->min + edit->max) / 2;
        int pc = x0 + (z - edit->min) * w / (edit->max - edit->min);
        int a = px < pc ? px : pc, b = px < pc ? pc : px;
        if (b > a)
            lcd_fill(a < x0 + 1 ? x0 + 1 : a, y0 + 1, b > x1 - 1 ? x1 - 1 : b, y1 - 1, true);
        lcd_fill(pc, y0 - 2, pc, y1, true);
    } else if (px > x0) {
        lcd_fill(x0 + 1, y0 + 1, px > x1 - 1 ? x1 - 1 : px, y1 - 1, true);
    }
    for (int k = 0; k <= 10; k++) {
        int x = x0 + k * w / 10;
        lcd_fill(x, y1 + 2, x, y1 + (k % 5 == 0 ? 4 : 3), true);
    }
    setting_text(edit, edit->min, v, sizeof v);
    trim(v);
    lcd_text_f(&font8, x0, 45, v, false);
    setting_text(edit, edit->max, v, sizeof v);
    trim(v);
    lcd_text_f(&font8, x1 + 1 - lcd_text_width(&font8, v), 45, v, false);
    draw_menu_footer(TR("CANCEL", "ОТМЕНА"), NULL, NULL, TR("OK", "ОК"));
}

static void draw_menu(void)
{
    char t[32], v[24];
    lcd_clear();
    if (menu_editing) {
        draw_menu_editor();
        return;
    }
    if (menu_reset_ask) {
        draw_list_title(TR("FACTORY RESET", "СБРОС НАСТРОЕК"), 0, 0);
        static const lstr_t ask[3] = {L("RESET ALL SETTINGS?", "СБРОСИТЬ НАСТРОЙКИ?"),
                                      L("MEMORIES AND", "ПАМЯТЬ И КАЛИБРОВКА"), L("CALIBRATION STAY", "ОСТАНУТСЯ")};
        for (int k = 0; k < 3; k++)
            lcd_text_f(&font8, (128 - lcd_text_width(&font8, tr(ask[k]))) / 2, 16 + 11 * k, tr(ask[k]), false);
        draw_menu_footer(TR("NO", "НЕТ"), NULL, NULL, TR("YES", "ДА"));
        return;
    }

    if (menu_cat < 0) {
        draw_list_title(TR("SETTINGS", "НАСТРОЙКИ"), menu_root_sel + 1, MENU_CATS);
        int x1 = MENU_CATS > MENU_ROWS ? 122 : 127;
        for (int r = 0; r < MENU_ROWS && menu_root_top + r < MENU_CATS; r++) {
            int i = menu_root_top + r, y = 9 + 9 * r;
            bool on = i == menu_root_sel;
            if (on)
                lcd_fill(0, y, x1, y + 8, true);
            lcd_text_f(&font8, 5, y + 1, tr(menu_cats[i]->name), on);
            menu_chevron(x1 - 6, y + 4, !on);
        }
        draw_scrollbar_at(9, menu_root_top, MENU_CATS, MENU_ROWS);
        draw_menu_footer(TR("EXIT", "ВЫХОД"), NULL, NULL, TR("OPEN", "ОТКР"));
        return;
    }

    const mcat_t *c = menu_cat_cur();
    int n = c->n;
    int top = menu_sub ? menu_sub_top : menu_cat_top[menu_cat];
    int sel = menu_sub ? menu_sub_sel : menu_cat_sel[menu_cat];
    if (menu_sub) {
        snprintf(t, sizeof t, "%s>%s", tr(menu_cats[menu_cat]->name), tr(c->name));
        draw_list_title(lcd_text_width(&font8, t) <= 98 ? t : tr(c->name), sel + 1, n);
    } else {
        draw_list_title(tr(c->name), sel + 1, n);
    }

    int x1 = n > MENU_ROWS ? 122 : 127;
    for (int r = 0; r < MENU_ROWS && top + r < n; r++) {
        int i = top + r, y = 9 + 9 * r;
        bool on = i == sel;
        const mitem_t *it = &c->items[i];
        if (on)
            lcd_fill(0, y, x1, y + 8, true);
        if (it->kind == MI_SET && it->arg == active_filter())
            lcd_fill(1, y + 3, 2, y + 5, !on);
        lcd_text_f(&font8, 5, y + 1, tr(it->label), on);
        if (menu_opens(it)) {
            menu_chevron(x1 - 6, y + 4, !on);
        } else {
            menu_value(it, v, sizeof v);
            int w = lcd_text_width(&font8, v);
            lcd_text_f(&font8, x1 - 3 - w, y + 1, v, on);
        }
    }

    draw_scrollbar_at(9, top, n, MENU_ROWS);

    const mitem_t *it = menu_item();
    const char *right = menu_opens(it) ? TR("OPEN", "ОТКР") : menu_is_toggle(it) ? TR("TOGG", "ПЕР.") : TR("EDIT", "ИЗМ.");
    draw_menu_footer(TR("BACK", "НАЗАД"), NULL, NULL, right);
}

/* ---- SOFT KEYS (own): all 24 keys of a set on one screen, one row per page. Tune encoder = cursor
 * or, while assigning, the function; TUNE push / F4 = assign / OK (stored at once), F1 = back / cancel,
 * F2 = next set, F3 = defaults of the set (asks). ---- */
static int sk_set, sk_pos, sk_orig;
static bool sk_edit, sk_ask;

static void open_keys(void)
{
    sk_set = keyset_of(cur()->mode);
    sk_pos = 0;
    sk_edit = sk_ask = false;
    state = UI_KEYS;
}

static void draw_keys(bool blink)
{
    static const lstr_t set_names[KEYSET_COUNT] = {L("PHONE", "ГОЛОС"), L("CW", "CW"), L("DATA", "ЦИФРА")};
    char t[32];
    lcd_clear();
    if (sk_ask) {
        draw_list_title(tr(set_names[sk_set]), 0, 0);
        const char *q = TR("DEFAULT KEYS?", "ВЕРНУТЬ ИСХОДНЫЕ?");
        lcd_text_f(&font8, (128 - lcd_text_width(&font8, q)) / 2, 26, q, false);
        draw_menu_footer(TR("NO", "НЕТ"), NULL, NULL, TR("YES", "ДА"));
        return;
    }
    snprintf(t, sizeof t, "%s: %s", tr(set_names[sk_set]), tr(key_fns[soft_keys[sk_set][sk_pos]].name));
    draw_list_title(t, 0, 0);
    for (int i = 0; i < KEY_SLOTS; i++) {
        int x = 8 + 30 * (i % 4), y = 8 + 8 * (i / 4);
        const char *l = key_fns[soft_keys[sk_set][i]].label;
        bool on = i == sk_pos && !(sk_edit && blink);
        if (i % 4 == 0) {
            snprintf(t, sizeof t, "%d", i / 4 + 1);
            lcd_text_f(&font8, 0, y, t, false);
        }
        if (on)
            lcd_fill(x, y, x + 28, y + 7, true);
        lcd_text_f(&font8, x + (30 - lcd_text_width(&font8, l)) / 2, y, l, on);
    }
    draw_menu_footer(sk_edit ? TR("CANC", "ОТМ.") : TR("BACK", "НАЗ."), sk_edit ? NULL : TR("SET", "НАБ."),
                     sk_edit ? NULL : TR("DEF", "ИСХ."), sk_edit ? TR("OK", "ОК") : TR("EDIT", "ИЗМ."));
}

static void keys_save(void)
{
    if (settings_save_keys() < 0)
        msgbox(TR("ERROR", "ОШИБКА"), TR("CAN'T SAVE!", "НЕ СОХРАНИТЬ!"));
}

static void keys_key(int code, bool lng)
{
    uint8_t *fn = &soft_keys[sk_set][sk_pos];
    bool back = code == KEY_F1 || (lng && code == KEY_TUNE_PUSH);
    bool ok = !lng && (code == KEY_F4 || code == KEY_TUNE_PUSH);
    if (sk_ask) {
        if (!lng && code == KEY_F4) {
            settings_default_keys(sk_set);
            sk_ask = false;
            keys_save();
        } else if (back) {
            sk_ask = false;
        }
    } else if (sk_edit) {
        if (back) {
            *fn = sk_orig;
            sk_edit = false;
        } else if (ok) {
            sk_edit = false;
            if (*fn != sk_orig)
                keys_save();
        }
    } else if (back) {
        state = UI_MENU;
    } else if (ok) {
        sk_orig = *fn;
        sk_edit = true;
    } else if (code == KEY_F2) {
        sk_set = (sk_set + 1) % KEYSET_COUNT;
    } else if (code == KEY_F3) {
        sk_ask = true;
    }
}

static void keys_dial(int d)
{
    if (sk_ask)
        return;
    uint8_t *fn = &soft_keys[sk_set][sk_pos];
    if (sk_edit)
        *fn = ((*fn + d) % FN_COUNT + FN_COUNT) % FN_COUNT;
    else
        sk_pos = ((sk_pos + d) % KEY_SLOTS + KEY_SLOTS) % KEY_SLOTS;
}

/* ---- CW messages and beacon (own). MSG soft key / SETTINGS > CW > MESSAGES: list of the messages,
 * TUNE push / F4 = send, F2 = edit (call sign editor), F1 = back. '*' in a text = the call sign. Only
 * in CW / CWR. The beacon repeats one message with a pause and stops on any key, a paddle, PTT or a
 * change of frequency or mode; it never survives a power cycle. ---- */
static bool beacon_on;
static bool beacon_wait;                /* message done, pause running */
static uint32_t beacon_at, beacon_freq;
static int beacon_mode;
static int msg_playing;

/* Text of message i, cached (the list redraws several times a second). */
static const char *msg_text(int i)
{
    static char text[MSG_COUNT][MSG_LEN + 1];
    if (msg_changed) {
        for (int k = 0; k < MSG_COUNT; k++)
            settings_read_message(k, text[k]);
        msg_changed = false;
    }
    return text[i];
}

static bool is_cw(int mode)
{
    return mode == MODE_CW || mode == MODE_CWR;
}

static void msg_stop(void)
{
    beacon_on = false;
    keyer_stop();
}

/* Queue message i for the keyer; false (with a popup) if it cannot be sent. */
static bool msg_send(int i)
{
    char call[16], t[KEYER_TEXT_MAX + 1];
    const char *raw = msg_text(i);
    unsigned n = 0;
    settings_read_callsign(call);
    state = UI_MAIN;
    menu_back = false;
    if (!is_cw(cur()->mode)) {
        popup(TR("ONLY IN CW", "ТОЛЬКО В CW"));
        return false;
    }
    if (!raw[0]) {
        popup(TR("EMPTY MESSAGE", "НЕТ ТЕКСТА"));
        return false;
    }
    if (strchr(raw, '*') && !call[0]) {
        popup(TR("SET CALL SIGN", "НЕТ ПОЗЫВНОГО"));
        return false;
    }
    for (const char *p = raw; *p; p++) {
        const char *s = *p == '*' ? call : (char[2]){*p, 0};
        unsigned l = strlen(s);
        if (n + l > KEYER_TEXT_MAX)
            break;
        memcpy(t + n, s, l);
        n += l;
    }
    t[n] = 0;
    panel_until = popup_until = 0;
    msg_playing = i;
    keyer_send(t);
    return true;
}

static void beacon_toggle(void)
{
    if (beacon_on) {
        msg_stop();
        return;
    }
    beacon_freq = cur()->freq;
    beacon_mode = cur()->mode;
    beacon_wait = false;
    beacon_on = msg_send(beacon_msg);
}

static void beacon_poll(uint32_t now)
{
    if (keyer_sending() && (state != UI_MAIN || !is_cw(cur()->mode)))
        msg_stop();
    if (!beacon_on)
        return;
    if (keyer_send_aborted() || state != UI_MAIN || cur()->freq != beacon_freq || cur()->mode != beacon_mode) {
        msg_stop();
        dirty = true;
    } else if (keyer_sending() || txing) {
        beacon_wait = false;
    } else if (!beacon_wait) {
        beacon_wait = true;
        beacon_at = now + beacon_pause * 1000u;
    } else if ((int32_t)(now - beacon_at) >= 0) {
        beacon_wait = false;
        beacon_on = msg_send(beacon_msg);
    }
}

/* Line 2 while a message is sent (the text up to the character being sent) or the beacon waits. */
static bool msg_line(char *t, size_t n)
{
    if (keyer_sending()) {
        int pos, room = memory_mode() || offset_on() ? 9 : 17;
        const char *s = keyer_text(&pos);
        snprintf(t, n, "M%d %.*s", msg_playing + 1, pos < room ? pos : room, s + (pos < room ? 0 : pos - room));
        return true;
    }
    if (beacon_on) {
        int left = beacon_wait ? (int)(beacon_at - millis() + 999) / 1000 : beacon_pause;
        snprintf(t, n, "BCN M%d %d%s", beacon_msg + 1, left < 0 ? 0 : left, TR("s", "с"));
        return true;
    }
    return false;
}

static void draw_msg_list(void)
{
    char t[24];
    lcd_clear();
    draw_list_title(TR("CW MESSAGES", "СООБЩЕНИЯ CW"), msg_sel + 1, MSG_COUNT);
    int top = msg_sel < MENU_ROWS ? 0 : msg_sel - MENU_ROWS + 1;
    for (int r = 0; r < MENU_ROWS; r++) {
        int i = top + r, y = 9 + 9 * r;
        bool on = i == msg_sel;
        const char *s = msg_text(i);
        snprintf(t, sizeof t, "M%d %.16s", i + 1, s[0] ? s : "----");
        if (on)
            lcd_fill(0, y, 122, y + 8, true);
        lcd_text_f(&font8, 3, y + 1, t, on);
    }
    draw_scrollbar_at(9, top, MSG_COUNT, MENU_ROWS);
    draw_menu_footer(TR("BACK", "НАЗ."), TR("EDIT", "ИЗМ."), NULL, TR("SEND", "ПЕРЕД."));
}

static void msg_key(int code, bool lng)
{
    if (code == KEY_F1 || (lng && code == KEY_TUNE_PUSH)) {
        state = menu_back ? UI_MENU : UI_MAIN;
        menu_back = false;
    } else if (lng) {
        return;
    } else if (code == KEY_F2) {
        csn_msg = msg_sel;
        open_csn();
    } else if (code == KEY_F4 || code == KEY_TUNE_PUSH) {
        beacon_on = false;
        msg_send(msg_sel);
    }
}

static void menu_end_edit(bool save)
{
    menu_editing = false;
    if (save)
        commit_setting(edit, edit_value, edit_orig);
    else
        setting_set(edit, edit_orig);
}

static void menu_activate(void)
{
    if (menu_cat < 0) {
        menu_cat = menu_root_sel;
        menu_sub = NULL;
        return;
    }
    const mitem_t *it = menu_item();
    if (it->kind == MI_SUB) {
        menu_sub = it->arg;
        menu_sub_sel = menu_sub_top = 0;
        return;
    }
    if (it->kind == MI_SET) {
        const setting_t *s = it->arg;
        if (s->names && s->max - s->min == 1) {
            int cur_v = setting_get(s);
            commit_setting(s, cur_v == s->min ? s->max : s->min, cur_v);
            return;
        }
        edit = s;
        edit_value = edit_orig = setting_get(s);
        menu_ed_top = 0;
        menu_editing = true;
        return;
    }
    switch (it->kind) {
    case MI_PREAMP:
        cur()->flags ^= 1;
        apply_preamp();
        break;
    case MI_QSK:
        toggle_qsk();
        break;
    case MI_BEEP:
        wp.flags ^= WP_FLAG_BEEP;
        break;
    case MI_BANDS:
        wp.flags ^= WP_FLAG_FULLBAND;
        break;
    case MI_KEYS:
        open_keys();
        break;
    case MI_MSG:
        menu_back = true;
        state = UI_MSG;
        break;
    case MI_CSN:
        menu_back = true;
        csn_msg = -1;
        open_csn();
        break;
    case MI_VER:
        menu_back = true;
        open_version();
        break;
    case MI_TXCAL:
        open_txcal();
        break;
    case MI_RESET:
        menu_reset_ask = true;
        break;
    default:
        break;
    }
}

/* SYSTEM > FACTORY RESET confirmed: the same defaults as the power-on reset (MODE held), applied
 * live, back to the main screen. Ignored while transmitting. */
static void menu_factory_reset(void)
{
    if (txing)
        return;                         /* the question stays until RX */
    menu_reset_ask = false;
    int rc = settings_factory_reset();
    menu_root_sel = menu_root_top = 0;
    menu_cat = -1;
    memset(menu_cat_sel, 0, sizeof menu_cat_sel);
    memset(menu_cat_top, 0, sizeof menu_cat_top);
    menu_sub = NULL;
    apply_settings();
    lcd_backlight(wp.flags & WP_FLAG_BACKLIGHT);
    msgbox(TR("FACTORY RESET", "СБРОС НАСТРОЕК"), rc < 0 ? TR("CAN'T SAVE!", "НЕ СОХРАНИТЬ!") : TR("INIT OK!", "ГОТОВО"));
}

static void menu_key(int code, bool lng)
{
    if (menu_reset_ask) {
        if (lng && code == KEY_F1) {
            menu_reset_ask = false;
            state = UI_MAIN;
        } else if (code == KEY_F1 || (lng && code == KEY_TUNE_PUSH)) {
            menu_reset_ask = false;     /* NO; TUNE push alone does not confirm */
        } else if (!lng && code == KEY_F4) {
            menu_factory_reset();
        }
        return;
    }
    if (lng) {
        if (code == KEY_F1) {           /* F1 long: straight back to the main screen */
            if (menu_editing)
                menu_end_edit(false);
            state = UI_MAIN;
        } else if (code == KEY_TUNE_PUSH) {
            if (menu_editing)
                menu_end_edit(false);
            else if (menu_sub)
                menu_sub = NULL;
            else if (menu_cat >= 0)
                menu_cat = -1;
            else
                state = UI_MAIN;
        }
        return;
    }
    if (menu_editing) {
        if (code == KEY_F1)
            menu_end_edit(false);
        else if (code == KEY_F4 || code == KEY_TUNE_PUSH)
            menu_end_edit(true);
        return;
    }
    if (code == KEY_F1) {
        if (menu_sub)
            menu_sub = NULL;
        else if (menu_cat >= 0)
            menu_cat = -1;
        else
            state = UI_MAIN;
    } else if (code == KEY_F4 || code == KEY_TUNE_PUSH) {
        menu_activate();
    }
}


/* ---- DEBUG menu (own): hold the VER soft key (page 4, F4) for 1 s on the main screen. Live I2S /
 * codec diagnostics for the "I/Q swapped after power-on" problem, plus actions: IN / OUT SWAP
 * exchange L/R of the codec input (RX I/Q, TX mic) / output (TX I/Q), RESTART re-locks the I2S
 * slaves on the running codec clocks. Nothing is stored: every power-on starts clean. Tune
 * encoder = cursor, TUNE push = run the action, any other key = back. ---- */
enum { DBG_SWAP_IN, DBG_SWAP_OUT, DBG_RESTART, DBG_WS, DBG_SR, DBG_POS, DBG_LOAD, DBG_RESETS, DBG_ROWS };
static int dbg_sel;
#define DBG_VIEW 5                      /* list rows: the soft-key bar is not drawn here */

static void open_debug(void)
{
    dbg_sel = 0;
    state = UI_DEBUG;
    panel_until = 0;
}

static void dbg_row(int i, char *v, size_t n, const char **label)
{
    static const char *const labels[DBG_ROWS] = {"IN SWAP", "OUT SWAP", "I2S RESTART", "WS/CHSIDE",
                                                 "SR RX/TX", "POS RX/TX", "DSP LOAD", "DSP RESETS"};
    audio_i2s_info_t in;
    audio_i2s_info(&in);
    *label = labels[i];
    switch (i) {
    case DBG_SWAP_IN: snprintf(v, n, in.swap_in ? "ON" : "OFF"); break;
    case DBG_SWAP_OUT: snprintf(v, n, in.swap_out ? "ON" : "OFF"); break;
    case DBG_RESTART:
        snprintf(v, n, "%lu %s", (unsigned long)in.restarts,
                 !in.restarts ? "-" : in.last ? "NO WS" : "OK");
        break;
    case DBG_WS: snprintf(v, n, "%d / %lu %lu", in.ws, (unsigned long)(in.rx_sr >> 2 & 1),
                                      (unsigned long)(in.tx_sr >> 2 & 1)); break;
    case DBG_SR: snprintf(v, n, "%03lX/%03lX", (unsigned long)in.rx_sr, (unsigned long)in.tx_sr); break;
    case DBG_POS: snprintf(v, n, "%lu/%lu", (unsigned long)in.rx_pos, (unsigned long)in.tx_pos); break;
    case DBG_LOAD: {
        uint32_t avg, max;
        audio_cpu_load(&avg, &max);
        snprintf(v, n, "%lu%% / %lu%%", (unsigned long)avg, (unsigned long)max);
        break;
    }
    default: {
        uint32_t resets, first;
        audio_dsp_faults(&resets, &first);
        if (resets)
            snprintf(v, n, "%lu (%lu)", (unsigned long)resets, (unsigned long)first);
        else
            snprintf(v, n, "0");
        break;
    }
    }
}

static void draw_debug(void)
{
    char v[20];
    const char *label;
    int top = dbg_sel >= DBG_VIEW ? dbg_sel - DBG_VIEW + 1 : 0;

    lcd_clear();
    draw_list_title("DEBUG", dbg_sel + 1, DBG_ROWS);
    for (int r = 0; r < DBG_VIEW && top + r < DBG_ROWS; r++) {
        int i = top + r, y = 11 + 9 * r;
        bool on = i == dbg_sel;
        if (on)
            lcd_fill(0, y, 121, y + 8, true);
        dbg_row(i, v, sizeof v, &label);
        lcd_text_f(&font8, 4, y + 1, label, on);
        lcd_text_f(&font8, 119 - lcd_text_width(&font8, v), y + 1, v, on);
    }
    draw_scrollbar(top, DBG_ROWS, DBG_VIEW);    /* no soft-key bar: any key leaves */
}

static void debug_run(void)
{
    audio_i2s_info_t in;
    audio_i2s_info(&in);
    if (dbg_sel == DBG_SWAP_IN)
        audio_set_swap(!in.swap_in, in.swap_out);
    else if (dbg_sel == DBG_SWAP_OUT)
        audio_set_swap(in.swap_in, !in.swap_out);
    else if (dbg_sel == DBG_RESTART)
        audio_i2s_restart();
}

static void debug_key(int code, bool lng)
{
    if (!lng && code == KEY_TUNE_PUSH && dbg_sel <= DBG_RESTART)
        debug_run();                    /* TUNE push on an action row runs it */
    else
        state = UI_MAIN;                /* any other key leaves */
}

static void toggle_nr(void)
{
    nr_on ^= 1;
    apply_nr();
    popup(nr_on ? TR("NR ON", "NR ВКЛ") : TR("NR OFF", "NR ВЫКЛ"));
    if (settings_save_own() < 0)
        msgbox(TR("ERROR", "ОШИБКА"), TR("CAN'T SAVE!", "НЕ СОХРАНИТЬ!"));
}

/* Soft key k (0..3) of the page on screen. Long press: VER = DEBUG menu, QSK = QSK TIME, FILT = NR on /
 * off, NR = NR LEVEL, SQL = squelch on / off, the others nothing. */
static void softkey(int k, bool lng)
{
    int fn = soft_keys[keyset_of(cur()->mode)][key_page(0) * 4 + k];
    if (lng) {
        panel_until = 0;
        switch (fn) {
        case FN_VER: open_debug(); break;
        case FN_QSK: open_edit(&set_qsk_time); break;
        case FN_FILT: toggle_nr(); break;
        case FN_NR: open_edit(&set_nr_level); break;
        case FN_SQL:
            sql_on ^= 1;
            popup(sql_on ? TR("SQL ON", "ПШ ВКЛ") : TR("SQL OFF", "ПШ ВЫКЛ"));
            if (settings_save_own() < 0)
                msgbox(TR("ERROR", "ОШИБКА"), TR("CAN'T SAVE!", "НЕ СОХРАНИТЬ!"));
            break;
        default: break;
        }
        return;
    }
    panel_until = millis() + PANEL_MS;  /* stays open unless the key leaves the main screen */
    switch (fn) {
    case FN_VM: toggle_vm(); break;
    case FN_AB:
        wp.cur_vfo = !wp.cur_vfo;
        if (!memory_mode())
            apply_all();
        break;
    case FN_MW: open_mw(); break;
    case FN_MC: open_mc(); break;
    case FN_CWF: open_edit(&set_cw_flt); break;
    case FN_CWT: open_edit(&set_cw_tone); break;
    case FN_CWR: open_edit(&set_cw_ratio); break;
    case FN_QSK: toggle_qsk(); break;   /* key-controlled TX on / off, icon on the main screen */
    case FN_KS: open_edit(&set_key_speed); break;
    case FN_KM: open_edit(&set_key_mode); break;
    case FN_IMB: open_edit(&set_iambic); break;
    case FN_CSN:
        csn_msg = -1;
        open_csn();
        break;
    case FN_SPL: wp.flags ^= WP_FLAG_SPLIT; break;
    case FN_DIS: open_edit(&set_disp); break;
    case FN_BP:
        wp.flags ^= WP_FLAG_BEEP;
        popup(wp.flags & WP_FLAG_BEEP ? TR("BEEP ON", "ЗВУК ВКЛ") : TR("BEEP OFF", "ЗВУК ВЫКЛ"));
        break;
    case FN_VER: open_version(); break;
    case FN_WFM: fm_enter(); break;
    case FN_BSM:
        wp.flags ^= WP_FLAG_FULLBAND;
        popup(wp.flags & WP_FLAG_FULLBAND ? TR("FULL BAND", "ВСЕ ЧАСТОТЫ") : TR("HAM BAND", "ЛЮБ. ДИАП."));
        break;
    case FN_MG: open_edit(&set_mic_gain); break;
    case FN_TXP: open_edit(&set_tx_power); break;
    case FN_FILT: {                     /* the current mode's filter */
        int fg = filt_group(cur()->mode);
        open_edit(fg < 0 ? &set_cw_flt : &set_filt[fg]);
        break;
    }
    case FN_ZOOM: open_edit(&set_zoom); break;
    case FN_SQL:                        /* level of the current mode */
        open_edit(cur()->mode == MODE_LSB || cur()->mode == MODE_USB ? &set_ssb_sql : &set_sql);
        break;
    case FN_SETT: open_menu(); break;
    case FN_RIT:
        offset_toggle(&rit_on);
        apply_freq();
        panel_until = 0;                /* the dial turns the offset now, not the page */
        break;
    case FN_XIT:
        offset_toggle(&xit_on);
        apply_freq();
        panel_until = 0;
        break;
    case FN_NR: toggle_nr(); break;
    case FN_AGC: open_edit(&set_agc); break;
    case FN_COMP: open_edit(&set_comp); break;
    case FN_CESSB: open_edit(&set_cessb); break;
    case FN_LCUT: open_edit(&set_low_cut); break;
    case FN_DEC: open_edit(&set_cw_dec); break;
    case FN_MSG:
        menu_back = false;
        state = UI_MSG;
        break;
    case FN_BCN: beacon_toggle(); break;
    default: break;
    }
    if (state != UI_MAIN)
        panel_until = 0;
}

/* Right part of the second line in memory mode / MW / MC: "MEMO|MW|MC" @85 + channel @115. */
static void draw_channel_tag(const char *tag, int ch, bool show_tag)
{
    char n[4];
    lcd_fill(85, 31, 127, 38, false);
    if (show_tag)
        lcd_text_f(&font8, 85, 31, tag, false);
    snprintf(n, sizeof n, "%02d", ch);
    lcd_text_f(&font8, 115, 31, n, false);
}

/* ---- WFM (stock 0x08033990) ----
 * Screen: "FM RADIO", frequency in 100 kHz in the huge font, labels QUIT < >.
 * Tune encoder: +-100 kHz (87.0..108.0 MHz). F2 / F3: SEEK down / up (100 kHz steps, a channel
 * with level > 9 stops it and is stored as 0xAA, passed ones are cleared). BAND- / BAND+: previous /
 * next stored channel. F1: back to HF. Volume encoder and volume push (PB0) work as usual.
 * The codec HP drivers are muted: the FM chip's audio goes straight to the amplifier.
 * Deviation: BAND-/BAND+ search from the current frequency (stock from the last stored channel). */
static int fm_seek_dir;                 /* 0 = idle, +-1 = seeking */
static bool fm_seek_level;              /* tuned, level read due at fm_seek_at */
static uint32_t fm_seek_at;

static int fm_index(uint32_t f)
{
    return (f - FM_MIN) / FM_STEP;
}

static void fm_tune(uint32_t f)
{
    wp.fm_freq = f;
    fm_set_freq(f);
    dirty = true;
}

static void fm_mark(uint32_t f, bool stored)
{
    uint8_t v = stored ? 0xAA : 0;
    if (fm_channels[fm_index(f)] != v) {
        fm_channels[fm_index(f)] = v;
        fm_channels_changed = true;
    }
}

static void fm_enter(void)
{
    codec_hp_gain(-7);
    codec_hpr_gain(-7);
    rf_fm_path();
    if (wp.fm_freq < FM_MIN || wp.fm_freq > FM_MAX)
        wp.fm_freq = FM_MIN;
    state = UI_FM;
    wp.flags |= WP_FLAG_FM;
    panel_until = 0;
    fm_seek_dir = 0;
    fm_mute(wp.volume == 0);
    delay_ms(100);
    fm_tune(wp.fm_freq);
}

static void fm_exit(void)
{
    fm_mute(true);
    if (fm_channels_changed && settings_save_fm_channels() == 0)
        fm_channels_changed = false;
    delay_ms(50);
    state = UI_MAIN;
    wp.flags &= ~WP_FLAG_FM;
    codec_hpr_gain(0);                  /* init value */
    apply_volume();
    apply_all();                        /* HF filters, LO, demodulator */
}

static void fm_seek_start(int dir)
{
    fm_seek_dir = dir;
    fm_seek_level = false;
    fm_seek_at = millis();
}

/* One seek step per call when due: tune, 50 ms later read the level, next step 50 ms after that. */
static void fm_seek_poll(uint32_t now)
{
    if (!fm_seek_dir || (int32_t)(now - fm_seek_at) < 0)
        return;
    if (fm_seek_level) {
        bool found = fm_level() > 9;
        fm_mark(wp.fm_freq, found);
        fm_seek_level = false;
        if (found)
            fm_seek_dir = 0;
        fm_seek_at = now + 50;
        dirty = true;
        return;
    }
    uint32_t f = wp.fm_freq + fm_seek_dir * (int32_t)FM_STEP;
    if (f < FM_MIN || f > FM_MAX) {     /* band edge: stop */
        fm_seek_dir = 0;
        dirty = true;
        return;
    }
    fm_tune(f);
    fm_seek_level = true;
    fm_seek_at = now + 50;
}

static void fm_channel_step(int dir)
{
    int i = fm_index(wp.fm_freq);
    for (int n = 0; n < NUM_FM_CHANNELS; n++) {
        i += dir;
        i = i < 0 ? NUM_FM_CHANNELS - 1 : i >= NUM_FM_CHANNELS ? 0 : i;
        if (fm_channels[i] == 0xAA) {
            fm_tune(FM_MIN + i * FM_STEP);
            return;
        }
    }
}

static void fm_key(int code)
{
    if (code == KEY_F1) {
        fm_exit();
    } else if (code == KEY_VOL_PUSH) {
        wp.flags ^= 0x80;
        apply_pb0();
    } else if (fm_seek_dir) {
        return;                         /* stock: only QUIT and PB0 while seeking */
    } else if (code == KEY_F2 || code == KEY_F3) {
        fm_seek_start(code == KEY_F3 ? 1 : -1);
    } else if (code == KEY_BAND_DOWN || code == KEY_BAND_UP) {
        fm_channel_step(code == KEY_BAND_UP ? 1 : -1);
    }
}

/* Stock 0x08033990 / 0x0802fca4. */
static void draw_fm(void)
{
    char s[8];
    lcd_clear();
    lcd_text_f(&font8, 0, 0, TR("FM RADIO", "FM РАДИО"), false);
    if (fm_seek_dir)
        lcd_text_f(&font8, 54, 0, TR("SEEK", "ПОИСК"), false);
    snprintf(s, sizeof s, "%3lu", (unsigned long)(wp.fm_freq / 1000000));
    lcd_text_f(&font_fm, 0, 15, s, false);
    snprintf(s, sizeof s, "%lu", (unsigned long)(wp.fm_freq / 100000 % 10));
    lcd_text_f(&font_fm, 88, 15, s, false);
    lcd_text_f(&font16, 116, 35, "M", false);
    lcd_pixel(79, 42, true);            /* decimal point: emWin GUI_FillCircle(79, 44, 2) */
    lcd_hline(78, 80, 43, true);
    lcd_hline(77, 81, 44, true);
    lcd_hline(78, 80, 45, true);
    lcd_pixel(79, 46, true);
    lcd_text_f(&font8, 0, 55, TR("QUIT   <     >", "ВЫХ.   <     >"), false);
}

/* Own band label (SETTINGS > DISPLAY > BAND LABEL) of the frequency on the main line: top right
 * corner; the icons there keep their stock places, so the label takes the rightmost gap that is
 * wide enough. No gap: right end of line 2 if that is free (`line2`). */
static void draw_band_label(const vfo_t *v, bool line2)
{
    char t[16];
    int seg = band_label ? bandplan_find(v->freq) : -1;
    if (seg < 0)
        return;
    bandplan_label(seg, ui_lang, t, sizeof t);
    int w = lcd_text_width(&font8, t);
    const struct { int x, w; bool on; } icon[] = {      /* top bar, right to left */
        {109, icon_x109.w, wp.flags & WP_FLAG_QSK}, {86, icon_x86.w, wp.flags & WP_FLAG_SPLIT},
        {75, icon_cat.w, cat_link()}, {63, icon_x63.w, wp.flags & WP_FLAG_LOCK},
        {50, icon_x50.w, v->flags & 1}, {26, 18, true},   /* the last one = mode name */
    };
    int right = 128;                    /* first column not available */
    for (unsigned i = 0; i < sizeof icon / sizeof icon[0]; i++) {
        if (!icon[i].on)
            continue;
        if (right - w >= icon[i].x + icon[i].w + 2) {
            lcd_text_f(&font8, right - w, 1, t, false);
            return;
        }
        right = icon[i].x - 2;
    }
    if (line2)
        lcd_text_f(&font8, 128 - w, 31, t, false);
}

/* Own: RIT / XIT offset on line 2. With the CW decoder a short form at the left end ("R+0.12", the text
 * follows it), in memory mode in place of the other VFO (the MEMO tag has the right end), else at the
 * right end next to the other VFO. Returns the first free column after the short form. */
static int draw_rit(bool cwd)
{
    char t[16];
    int a = rit_hz < 0 ? -rit_hz : rit_hz;
    snprintf(t, sizeof t, "%s%c%d.%02d", rit_on && xit_on ? (cwd ? "RX" : "R/X") : rit_on ? (cwd ? "R" : "RIT") : (cwd ? "X" : "XIT"), rit_hz < 0 ? '-' : '+', a / 1000, a / 10 % 100);
    int w = lcd_text_width(&font8, t);
    int x = cwd || memory_mode() ? 3 : 128 - w;
    lcd_text_f(&font8, x, 31, t, false);
    return x + w + 3;
}

static void draw(void)
{
    char s[12];
    uint32_t now = millis();
    bool blink = (now / BLINK_MS) & 1;

    if (state == UI_FM) {
        draw_fm();
        lcd_flush();
        return;
    }
    if (state == UI_VER) {
        draw_version();
        lcd_flush();
        return;
    }

    if (state == UI_MENU) {
        draw_menu();
        lcd_flush();
        return;
    }
    if (state == UI_DEBUG) {
        draw_debug();
        lcd_flush();
        return;
    }
    if (state == UI_TXCAL) {
        draw_txcal();
        lcd_flush();
        return;
    }
    if (state == UI_CSN) {
        draw_csn(blink);
        lcd_flush();
        return;
    }
    if (state == UI_KEYS || state == UI_MSG) {
        if (state == UI_KEYS)
            draw_keys(blink);
        else
            draw_msg_list();
        lcd_flush();
        return;
    }

    /* Split TX (stock 0x08033400): the TX VFO takes over the main line, the RX one moves down. */
    bool stx = txing && (wp.flags & WP_FLAG_SPLIT) && !memory_mode();
    int vi = stx ? !wp.cur_vfo : wp.cur_vfo;
    const vfo_t *v = state == UI_MC ? &memories[dlg_ch] : stx ? &wp.vfo[vi] : cur();
    lcd_clear();
    lcd_bitmap(txing ? &icon_tx : &icon_vfo, 2, 1);
    lcd_text_f(&font8, 26, 1, mode_names[v->mode < MODE_COUNT ? v->mode : 0], false);
    if (wp.flags & 0x80)                /* PB0 (volume push), stock 0x0802fd3c */
        lcd_bitmap(&icon_x14, 14, 1);
    if (v->flags & 1)
        lcd_bitmap(&icon_x50, 50, 1);
    if (wp.flags & WP_FLAG_LOCK)
        lcd_bitmap(&icon_x63, 63, 1);
    if (wp.flags & WP_FLAG_QSK)
        lcd_bitmap(&icon_x109, 109, 1);
    if (wp.flags & WP_FLAG_SPLIT)
        lcd_bitmap(&icon_x86, 86, 1);
    if (cat_link())                     /* stock 0x08033400: CAT frames seen recently */
        lcd_bitmap(&icon_cat, 75, 1);

    if (nr_active(v->mode) && state != UI_MC)  /* own: NR on, small tag over the VFO letter */
        lcd_text_f(&font6, 2, 11, "NR", false);
    lcd_text_f(&font8, 3, 19, vi ? "B" : "A", false);
    draw_main_freq(v->freq, (state == UI_MAIN || state == UI_MSGBOX) && !offset_on() ? step_pos() : -1);

    bool cwd = cwdec_shown(v->mode) && state != UI_MC && state != UI_MW && state != UI_EDIT && !stx;
    bool rit = offset_on() && state != UI_MW && state != UI_MC;
    char ml[24];
    bool sending = state == UI_MAIN && msg_line(ml, sizeof ml);
    if (popup_until && now < popup_until) {
        lcd_text_f(&font8, 3, 31, popup_text, false);
    } else if (sending) {
        lcd_text_f(&font8, 3, 31, ml, false);
    } else if (cwd) {
        draw_cwdec(rit ? draw_rit(true) : 3);
    } else {
        if (disp_mode != 2 && !(rit && memory_mode())) {
            lcd_text_f(&font8, 3, 31, vi ? "A " : "B ", false);
            fmt_freq(s, wp.vfo[!vi].freq);
            lcd_text_f(&font8, 16, 31, s, false);
        }
        if (rit)
            draw_rit(false);
    }
    draw_band_label(v, disp_mode != 2 && !cwd && !rit && !sending && !memory_mode() && state != UI_MW && state != UI_MC);

    switch (state) {
    case UI_MW:
        draw_channel_tag("MW", dlg_ch, blink);
        if (!MEM_VALID(memories[dlg_ch]))
            lcd_bitmap(&icon_e, 99, 33);
        draw_mw_mc_labels(false);
        break;
    case UI_MC:
        draw_channel_tag("MC", dlg_ch, blink);
        draw_mw_mc_labels(true);
        break;
    case UI_EDIT:
        draw_edit(blink);
        if (edit == &set_sql || edit == &set_ssb_sql)
            draw_smeter();              /* own: the squelch arrow moves while editing */
        break;
    default:
        if (memory_mode())
            draw_channel_tag("MEMO", wp.mem_ch, true);
        if (panel_until && now < panel_until) {
            draw_panel();
        } else if (disp_mode == 2) {
            /* Own: S-meter in BIG SCOPE too (above the spectrum at y 31; drops to y 42 whenever
             * line 2 is taken by a popup, CW decoder, RIT or MEMO tag). */
            bool line2 = (popup_until && now < popup_until) || cwd || rit || sending || memory_mode();
            draw_smeter_at(line2 ? 42 : 31);
            draw_scope(63, line2 ? 15 : 26);
        } else {
            if (disp_mode == 0)
                draw_smeter();
            draw_scope(63, disp_mode == 0 ? 15 : 22);
        }
        if (state == UI_MSGBOX)
            draw_msgbox();
        break;
    }
    lcd_flush();
}

/* MW / MC dialogs: F1 quits, F4 saves / clears, tune encoder selects the channel. */
static void dialog_key(int code)
{
    if (code == KEY_F1) {
        state = UI_MAIN;
    } else if (code == KEY_F4 && state == UI_MW) {
        vfo_t rec = *cur();
        rec.flags = (rec.flags & 0x00FF) | 0xAA00;
        state = UI_MAIN;
        if (settings_write_memory(dlg_ch, &rec) < 0)
            msgbox(TR("ERROR", "ОШИБКА"), TR("CAN'T WRITE MEMORY!", "ОШИБКА ЗАПИСИ!"));
    } else if (code == KEY_F4 && state == UI_MC) {
        vfo_t rec = memories[dlg_ch];
        rec.flags &= 0x00FF;                    /* drop the 0xAA marker */
        state = UI_MAIN;
        if (settings_write_memory(dlg_ch, &rec) < 0) {
            msgbox(TR("ERROR", "ОШИБКА"), TR("CAN'T WRITE MEMORY!", "ОШИБКА ЗАПИСИ!"));
        } else if (memory_mode()) {
            int ch = memory_find(dlg_ch, 1);
            if (ch < 0) {
                wp.flags &= ~WP_FLAG_MEMORY;
                apply_all();
            } else {
                memory_recall(ch);
            }
        }
    }
}

static void handle_key(int ev)
{
    int code = KEY_CODE(ev);
    bool lng = ev & KEY_LONG;

    if (state == UI_FM) {
        fm_key(code);
    } else if (state == UI_VER && lng && code == KEY_F4) {
        menu_back = false;
        open_debug();                   /* hidden: hold F4 in VERSION (or the VER soft key) */
    } else if (state == UI_VER || state == UI_MSGBOX) {
        state = state == UI_VER && menu_back ? UI_MENU : UI_MAIN;
        menu_back = false;
    } else if (state == UI_MENU) {
        menu_key(code, lng);
    } else if (state == UI_DEBUG) {
        debug_key(code, lng);
    } else if (state == UI_TXCAL) {
        cal_key(code, lng);
    } else if (state == UI_EDIT) {
        if (!lng && code == KEY_F1)
            close_edit(false);
        else if (!lng && (code == KEY_F4 || code == KEY_TUNE_PUSH))
            close_edit(true);
    } else if (state == UI_CSN) {
        if (!lng)
            csn_key(code);
    } else if (state == UI_KEYS) {
        keys_key(code, lng);
    } else if (state == UI_MSG) {
        msg_key(code, lng);
    } else if (state == UI_MW || state == UI_MC) {
        if (!lng)
            dialog_key(code);
    } else if (!lng && code == (KEY_BAND_DOWN | KEY_BAND_UP)) {
        wp.flags ^= WP_FLAG_LOCK;
    } else if (code == KEY_MODE) {
        if (lng) {
            cur()->flags ^= 1;
            apply_preamp();
        } else {
            int m = cur()->mode;
            do
                m = (m + 1) % MODE_COUNT;
            while (!mode_enabled[m]);
            radio_set_mode(m);
        }
    } else if (code == KEY_BAND_DOWN || code == KEY_BAND_UP) {
        int dir = code == KEY_BAND_UP ? 1 : -1;
        if (lng != (band_push != 0)) {          /* own BAND PUSH: short and long swapped */
            int p = step_pos() - dir;           /* BAND- long: one place to the left */
            if (!offset_on())                   /* RIT: the dial does not use the step */
                step_set(p < 0 ? STEP_10MHZ : p > STEP_10MHZ ? 0 : p);
        } else if (memory_mode()) {
            memory_step(dir);
        } else {
            band_step(dir);
        }
    } else if (code == KEY_VOL_PUSH) {
        if (lng) {
            open_menu();                /* own: hold the volume push 1 s = SETTINGS menu */
        } else {
            wp.flags ^= 0x80;
            apply_pb0();
        }
    } else if (code == KEY_TUNE_PUSH) {
        /* own (stock: open / close the soft-key panel, which F1..F4 open anyway): push = step digit
         * cursor one place to the right (smaller step) over Hz, the dot (0.5 kHz) and kHz, wraps, never
         * MHz (a digit set to MHz by BAND goes to 100 kHz); hold 0.5 s = RIT on / off. TUNE PUSH = RIT
         * swaps them. While RIT is on the cursor press zeroes the offset instead. */
        if (lng != (tune_push != 0)) {
            if (offset_on())
                offset_off();
            else
                offset_toggle(&rit_on);
            apply_freq();
        } else if (offset_on()) {
            rit_hz = 0;
            apply_freq();
        } else {
            int p = step_pos();
            step_set(p == STEP_1HZ || p > STEP_100KHZ ? STEP_100KHZ : p - 1);
        }
    } else if (code == KEY_F1 || code == KEY_F2 || code == KEY_F3 || code == KEY_F4) {
        bool open = panel_until && millis() < panel_until;
        panel_until = millis() + PANEL_MS;
        wp.page = key_page(0);          /* the set of this mode may have other pages */
        if (open)
            softkey(code == KEY_F1 ? 0 : code == KEY_F2 ? 1 : code == KEY_F3 ? 2 : 3, lng);
    } else {
        return;
    }
    dirty = true;
}

/* Setting editor / SETTINGS menu value change. Wide ranges (CW TONE, QSK TIME: 500..1000
 * values) step x10 while the dial is spun fast (detents < 50 ms apart); own, stock steps by 1. */
static void edit_spin(int d, uint32_t now)
{
    static uint32_t last;
    if (edit != &set_freq_cal && edit->max - edit->min >= 100 && (now - last < 50 || d > 1 || d < -1))
        d *= 10;                        /* FREQ CAL: always 0.01 ppm */
    last = now;
    int v = edit_value + d;
    edit_value = v < edit->min ? edit->min : v > edit->max ? edit->max : v;
    setting_set(edit, edit_value);
}

static void tune(int d, uint32_t now)
{
    if (state == UI_FM) {
        if (fm_seek_dir)
            return;                     /* stock ignores the dial while seeking */
        int64_t f = (int64_t)wp.fm_freq + (int64_t)d * FM_STEP;
        fm_tune(f < FM_MIN ? FM_MIN : f > FM_MAX ? FM_MAX : (uint32_t)f);
    } else if (state == UI_EDIT || (state == UI_MENU && menu_editing)) {
        edit_spin(d, now);              /* stock applies live, restores on QUIT */
    } else if (state == UI_MENU) {
        menu_cursor(d > 0 ? 1 : -1);
    } else if (state == UI_DEBUG) {
        int c = dbg_sel + (d > 0 ? 1 : -1);
        dbg_sel = c < 0 ? 0 : c >= DBG_ROWS ? DBG_ROWS - 1 : c;
    } else if (state == UI_TXCAL) {
        if (cal_confirm)
            return;
        if (cal_edit)
            cal_dial(d);
        else
            cal_row = ((cal_row + (d > 0 ? 1 : -1)) % CAL_ROWS + CAL_ROWS) % CAL_ROWS;
    } else if (state == UI_VER) {
        int t = ver_top + (d > 0 ? 1 : -1);
        ver_top = t < 0 ? 0 : t > VER_ROWS - VER_VIS ? VER_ROWS - VER_VIS : t;
    } else if (state == UI_CSN) {
        csn_dial(d);
    } else if (state == UI_KEYS) {
        keys_dial(d);
    } else if (state == UI_MSG) {
        msg_sel = ((msg_sel + d) % MSG_COUNT + MSG_COUNT) % MSG_COUNT;
    } else if (state == UI_MW) {
        dlg_ch = wrap_ch(dlg_ch + d);
    } else if (state == UI_MC) {
        int ch = memory_find(wrap_ch(dlg_ch + d), d);
        if (ch >= 0)
            dlg_ch = ch;
    } else if (panel_until && now < panel_until) {
        wp.page = key_page(d > 0 ? 1 : -1);
        panel_until = now + PANEL_MS;
    } else if (wp.flags & WP_FLAG_LOCK) {
        return;
    } else if (offset_on()) {
        int32_t r = rit_hz + d * RIT_STEP;
        rit_hz = r < -RIT_MAX ? -RIT_MAX : r > RIT_MAX ? RIT_MAX : r;
        apply_freq();
    } else if (memory_mode()) {
        memory_step(d > 0 ? 1 : -1);
    } else {
        int64_t f = (int64_t)cur()->freq + (int64_t)d * step_hz();
        uint32_t from = cur()->freq;
        radio_set_freq(f < (int64_t)F_MIN ? F_MIN : (uint32_t)f);
        int m = auto_mode_for(from, cur()->freq, cur()->mode);
        if (m != cur()->mode && !txing)         /* a mode change would reroute the codec in TX */
            radio_set_mode(m);
    }
    dirty = true;
}

void radio_poll(void)
{
    static uint32_t last_draw;
    uint32_t now = millis();

    if (state == UI_MSGBOX && now >= msgbox_until)
        state = UI_MAIN;

    if (vol_retry && (int32_t)(now - vol_retry_at) >= 0) {
        vol_retry = false;
        apply_volume();                 /* sets vol_retry again if the write failed */
    }

    int d = input_encoder_delta(ENC_TUNE);
    if (d)
        tune(d, now);

    d = input_encoder_delta(ENC_AUX);
    if (d) {
        int v = wp.volume + d;
        wp.volume = v < 0 ? 0 : v > 46 ? 46 : v;
        apply_volume();
        dirty = true;
    }

    /* PTT (PC2, active low, 20 ms debounce) or CAT PTT (CI-V 1C 00, stock 0x20000318):
     * voice/data TX in SSB, AM and NFM, level-triggered as stock radio_trx_task. No band
     * limits (user choice; stock allows ham bands only). CW keying: TODO. */
    static uint32_t ptt_since;
    static bool ptt_state;
    bool ptt_raw = input_raw_misc() & 1;
    if (ptt_raw != ptt_state) {
        if (!ptt_since)
            ptt_since = now;
        if (now - ptt_since >= 20) {
            ptt_state = ptt_raw;
            ptt_since = 0;
        }
    } else {
        ptt_since = 0;
    }
    /* Second TX request, stock 0x0802a000: PC4 low (3 ms debounce), sampled only while PC5 is low
     * (PC5 stays low for a TX started by this request, so the release is seen too). */
    static uint32_t ext_since;
    if (GPIOC->ODR & (1u << 5)) {
        ext_ptt = false;
        ext_since = 0;
    } else {
        bool ext_raw = input_raw_misc() & 4;
        if (ext_raw == ext_ptt)
            ext_since = 0;
        else if (!ext_since)
            ext_since = now;
        else if (now - ext_since >= 3) {
            ext_ptt = ext_raw;
            ext_since = 0;
        }
    }
    bool want_tx = ptt_state || cat_ptt() || ext_ptt;
    int m = cur()->mode;
    bool cw = m == MODE_CW || m == MODE_CWR;
    keyer_enable(cw && state == UI_MAIN);
    if (state == UI_TXCAL) {
        cal_poll_tx(want_tx);
    } else if (cw) {
        /* CW (stock radio_trx_task + keyer): the paddles request TX, the keyer ramps the carrier
         * and stays "active" for the QSK time after the last element. PTT / CAT PTT only switch
         * to TX (as stock); the carrier comes from the key alone. */
        if (want_tx && (beacon_on || keyer_sending()))
            msg_stop();                 /* own: PTT takes over from a message / the beacon */
        bool req = keyer_request() && (keyer_qsk() || keyer_sending());
        if ((want_tx || req) && !txing && state == UI_MAIN) {
            if (radio_tx_start(AUDIO_TX_CARRIER, -1) == 0)
                keyer_set_ready(true);
            else
                msg_stop();
        } else if (txing && !want_tx && !keyer_active() && !keyer_sending()) {
            keyer_set_ready(false);
            radio_tx_stop();
        }
    } else if (want_tx && !txing && (state == UI_MAIN || state == UI_MENU)) {
        int sig = m == MODE_AM ? AUDIO_TX_AM : m == MODE_NFM ? AUDIO_TX_NFM
                : (m == MODE_USB || m == MODE_UD) ? AUDIO_TX_SSB_U : AUDIO_TX_SSB_L;
        radio_tx_start(sig, -1);
    } else if (!want_tx && txing) {
        radio_tx_stop();
    }

    beacon_poll(now);

    static bool cat_shown;
    if (cat_link() != cat_shown) {
        cat_shown = !cat_shown;
        dirty = true;
    }

    int ev;
    while ((ev = input_key_event()) >= 0) {
        if (beacon_on || keyer_sending()) {     /* any key stops a message / the beacon */
            msg_stop();
            dirty = true;
            continue;
        }
        if (txing && state != UI_TXCAL) /* keys are ignored in TX (not in TX IQ CAL, as stock) */
            continue;
        if ((wp.flags & WP_FLAG_BEEP) && !txing)
            beep(2000, 20);
        handle_key(ev);
    }

    if (state == UI_FM) {
        fm_seek_poll(now);
        if (dirty || now - last_draw >= 200) {
            dirty = false;
            last_draw = now;
            draw();
        }
        return;
    }

    float mlo, mhi;
    meter_band(&mlo, &mhi);
    bool fresh = spectrum_poll(cur()->mode, disp_mode, cur()->flags & 1, scope_zoom / 10.0f, txing, mlo, mhi);
    squelch_poll(fresh, now);
    cwdec_poll(now);
    if (dirty || (fresh && now - last_draw >= 40) || now - last_draw >= 200) {
        dirty = false;
        last_draw = now;
        draw();
    }
}

/* CI-V 1D 01 (Xiegu): stock opens its SYSTEM CAL menu (0x080330b0) from the main loop; here the
 * SETTINGS > CAL category. Only from the main screen in RX. */
void radio_cat_syscal(void)
{
    if (txing || state != UI_MAIN)
        return;
    open_menu_at(MENU_CAT_CAL);
    dirty = true;
}
