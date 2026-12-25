/* Persistent state in the stock EEPROM format (see docs/stock_spec.md), so stock and this
 * firmware share settings, memories and calibration. Own settings live in a separate block at
 * 0x1F00 so the stock layout stays untouched. */
#ifndef SETTINGS_H
#define SETTINGS_H

#include <stdbool.h>
#include <stdint.h>

#define NUM_BAND_SLOTS 21
#define NUM_MEMORIES   50
#define NUM_FM_CHANNELS 211     /* 87.0 .. 108.0 MHz, 100 kHz */

enum { MODE_LSB, MODE_LD, MODE_USB, MODE_UD, MODE_CW, MODE_CWR, MODE_NFM, MODE_AM, MODE_COUNT };

typedef struct {
    uint16_t flags;         /* stock: 0xAA00 = valid marker, bit0 = preamp */
    uint16_t mode;
    uint32_t freq;
} vfo_t;

/* Stock "work params" at EEPROM 0x0C00 (RAM 0x2000205c in stock). */
typedef struct {
    vfo_t vfo[2];
    uint16_t flags;         /* bit0 memory mode, bit1 lock, bit4 beep, bit5 FM, bit7 PB0,
                               bit8 PC11, bit9 full band */
    int16_t page;           /* soft-key page 0..4 */
    uint8_t band;           /* band slot 0..20 */
    uint8_t mem_ch;         /* 0..49 */
    uint8_t cur_vfo;        /* 0 = A, 1 = B */
    uint8_t _pad0;
    int16_t volume;         /* 0..46 */
    int16_t dsp_opt;        /* 0..2 */
    uint32_t fm_freq;
    uint32_t _rsv;
    int16_t digit[3];       /* tuning-step digit for SSB / CW / AM+NFM modes */
    uint16_t _pad1;
    uint32_t crc;
} workparams_t;

_Static_assert(sizeof(workparams_t) == 0x30, "stock work params layout");
_Static_assert(__builtin_offsetof(workparams_t, volume) == 0x18, "stock work params layout");
_Static_assert(__builtin_offsetof(workparams_t, digit) == 0x24, "stock work params layout");
_Static_assert(__builtin_offsetof(workparams_t, crc) == 0x2C, "stock work params layout");

#define WP_FLAG_MEMORY    (1u << 0)
#define WP_FLAG_LOCK      (1u << 1)
#define WP_FLAG_SPLIT     (1u << 2)     /* split: TX on the other VFO (stock SPL soft key) */
#define WP_FLAG_QSK       (1u << 3)     /* QSK on: the key switches to TX itself (stock 0x08032c0c) */
#define WP_FLAG_BEEP      (1u << 4)
#define WP_FLAG_FM        (1u << 5)
#define WP_FLAG_BACKLIGHT (1u << 8)     /* PC11 */
#define WP_FLAG_FULLBAND  (1u << 9)

/* Stock "settings" block at EEPROM 0x0540 (RAM 0x20001fc4), CRC over 16 words at +0x40. */
typedef struct {
    int16_t cw_tone;        /* +0x00 500..1000 Hz */
    int16_t qsk_time;       /* +0x02 0..1000 ms */
    int16_t cw_ratio;       /* +0x04 0..4 = dash/dot 2.0..4.0 */
    int16_t cw_filter;      /* +0x06 0..2 = 50/250/500 Hz */
    uint8_t unk08;          /* +0x08 (default 1) */
    uint8_t disp;           /* +0x09 0..2 = SCOPE+S / SCOPE / BIG SCOPE */
    uint8_t key_speed;      /* +0x0A 5..50 WPM */
    uint8_t key_mode;       /* +0x0B 0..2 = MAN / AUTO-L / AUTO-R */
    uint8_t iambic;         /* +0x0C 0..1 = MODE-A / MODE-B */
    uint8_t _pad0d[3];
    int32_t tx_dc_i;        /* +0x10 TX carrier-null DC offset I (x256 int32 units) */
    int32_t tx_dc_q;        /* +0x14 Q */
    int16_t tx_iq[10][2];   /* +0x18 per-band TX IQ {amp 0.005 %, phase 0.005 deg}; unused by stock */
    uint32_t crc;
} stock_settings_t;

_Static_assert(sizeof(stock_settings_t) == 0x44, "stock settings layout");
_Static_assert(__builtin_offsetof(stock_settings_t, tx_dc_i) == 0x10, "stock settings layout");

/* Stock "param2" at EEPROM 0x1000 (RAM 0x2000037c), CRC over 1 word at +4. */
typedef struct {
    uint8_t mic_gain;       /* 0..30 = MICPGA 0..15 dB (ours: min(mic_gain, 30)) */
    uint8_t flags;
    uint8_t _pad[2];
    uint32_t crc;
} param2_t;

extern param2_t param2;

/* TX calibration limits (TX IQ CAL editor and the EEPROM load clamp). */
#define CAL_DC_MAX 1000000
#define CAL_IQ_MAX 2000                 /* +-10 % / +-10 degrees */

extern stock_settings_t stock_settings;
extern vfo_t memories[NUM_MEMORIES];       /* EEPROM 0x0000, valid if (flags & 0xFF00) == 0xAA00 */

#define MEM_VALID(v) (((v).flags & 0xFF00) == 0xAA00)
extern workparams_t wp;
/* Stock FM channel table at EEPROM 0x0800: one byte per 100 kHz from 87.0 MHz, 0xAA = stored
 * (marked by SEEK). */
extern uint8_t fm_channels[NUM_FM_CHANNELS];
extern vfo_t band_slots[NUM_BAND_SLOTS];
/* Own setting FILT: RX/TX audio high cut per mode group, 100 Hz units (SSB / DATA / AM 20..60,
 * NFM 20..30: wider audio no longer fits the 16 kHz channel at 2.5 kHz deviation). */
enum { FILT_SSB, FILT_DATA, FILT_AM, FILT_NFM, FILT_COUNT };
extern uint8_t filt_hi[FILT_COUNT];
extern uint8_t scope_zoom;              /* own setting: scope zoom x10, 10..30 */
extern uint8_t mic_eq[3];               /* own setting: mic EQ low/mid/high, dB + 12 (0..24) */
extern uint8_t rx_eq[3];                /* own setting (v13): RX EQ low/mid/high, dB + 12 (0..24) */
extern uint8_t comp_level;              /* own setting: speech compressor 0 (off)..10 */
extern uint8_t mic_gain;                /* own setting: MICPGA 0..60 (0.5 dB), stock MG <= 30 */
extern uint8_t agc_mode;                /* own setting: AGC_OFF..AGC_HARD (audio.h) */
#define NFM_SQL_DEFAULT 16
extern uint8_t nfm_sql;                 /* own setting: NFM squelch 0 (open)..30, 2 dB steps on the S-meter */
extern uint8_t ssb_sql;                 /* own setting (v11): SSB squelch 0 (open)..30, same scale */
extern uint8_t sql_on;                  /* own setting (v11): squelch master switch 0 off / 1 on */
/* Own setting: LCD contrast level 0..CONTRAST_MAX, CONTRAST_STOCK = stock register value 0x38. */
#define CONTRAST_MAX   20
#define CONTRAST_STOCK 10
extern uint8_t lcd_contrast_lvl;
/* Own setting FREQ CAL: VersaClock reference crystal error in 0.01 ppm (+-50 ppm). */
#define FREQ_CAL_MAX 5000
extern int16_t freq_cal;
/* Own setting S-METER CAL: dB added to the RX level (S-meter, squelch, CAT) (own block v23). */
#define SMETER_CAL_MAX 30
extern int16_t smeter_cal;
/* Own setting LOW CUT: common high-pass, 50..400 Hz (own block v9; at first 10..400). */
#define LOW_CUT_MIN 50
#define LOW_CUT_MAX 400
extern int16_t low_cut_hz;
#define AM_DRIVE_DEFAULT 6
#define AM_DRIVE_MAX     20
extern uint8_t am_drive;                /* own: AM TX carrier level 1..20 (own block v8 byte; old values > 20 = default) */
/* Own: CW decoder on/off and its threshold, 0 = AUTO, 1..CW_DEC_LEVEL_MAX dB over the noise
 * floor (own block v10). */
#define CW_DEC_LEVEL_MAX 20
extern uint8_t cw_dec;
extern uint8_t cw_dec_level;
/* Own: receive noise reduction on/off and its level 1..NR_LEVEL_MAX (nr.h) (own block v12). */
#define NR_LEVEL_DEFAULT 5
extern uint8_t nr_on;
extern uint8_t nr_level;
/* Own: tuning step 0.5 kHz (cursor on the kHz / Hz dot), bit per mode class like wp.digit[] (own
 * block v18). Only valid while wp.digit[] of the class is STEP_DOT_DIGIT (what stock sees). */
#define STEP_DOT_DIGIT 2
extern uint8_t step_dot;
/* Own: UI language (own block v14). */
enum { LANG_EN, LANG_RU, LANG_COUNT };
extern uint8_t ui_lang;
/* Own: AM TX chain AM_TX_OWN / AM_TX_G90 / AM_TX_G106 (audio.h), own block v15. */
extern uint8_t am_tx_type;
/* Own: NFM deviation 2.5 / 3.5 / 4 / 5 kHz (own block v16, stored as 0 / 2 / 3 / 1). */
enum { NFM_DEV_2K5, NFM_DEV_3K5, NFM_DEV_4K, NFM_DEV_5K, NFM_DEV_COUNT };
extern uint8_t nfm_dev;
/* Own: band label on the main screen, mode by band plan segment (bandplan.h) (own block v17). */
extern uint8_t band_label;
extern uint8_t auto_mode;
/* Own: controlled envelope SSB on TX (cessb.h) (own block v19): 0 = off, 1.. = 0, 1, .. dB. */
extern uint8_t cessb_level;
/* Own: short press of BAND-/BAND+ (0 = band, 1 = step cursor) and of the tuning encoder (0 = step
 * cursor, 1 = RIT); holding does the other one (own block v20). */
extern uint8_t band_push;
extern uint8_t tune_push;
/* Own: IARU region of the band plan, 0..2 = Region 1..3 (own block v21). */
extern uint8_t band_region;
/* Own: CW beacon (own block v22): message 0..MSG_COUNT-1 and the pause after it in seconds. */
#define MSG_COUNT 6
#define MSG_LEN   61                    /* characters */
#define BEACON_PAUSE_MIN 5
#define BEACON_PAUSE_MAX 600
extern uint8_t beacon_msg;
extern int16_t beacon_pause;

/* Own: soft keys, a set of 6 pages x 4 keys per mode group, own EEPROM block at 0x1E00. The numbers
 * are stored: append only. */
enum {
    FN_NONE, FN_VM, FN_AB, FN_MW, FN_MC, FN_CWF, FN_CWT, FN_CWR, FN_QSK, FN_KS, FN_KM, FN_IMB, FN_CSN,
    FN_SPL, FN_DIS, FN_BP, FN_VER, FN_WFM, FN_BSM, FN_MG, FN_TXP, FN_FILT, FN_ZOOM, FN_SQL, FN_SETT,
    FN_RIT, FN_XIT, FN_NR, FN_AGC, FN_COMP, FN_CESSB, FN_LCUT, FN_DEC, FN_MSG, FN_BCN, FN_COUNT
};
enum { KEYSET_PHONE, KEYSET_CW, KEYSET_DATA, KEYSET_COUNT };
#define KEY_PAGES 6
#define KEY_SLOTS (KEY_PAGES * 4)
extern uint8_t soft_keys[KEYSET_COUNT][KEY_SLOTS];
void settings_default_keys(int set);
int settings_save_keys(void);           /* <0 on EEPROM error */
/* Own: CW messages at EEPROM 0x1C00, 64 bytes each; '*' stands for the call sign. */
void settings_read_message(int i, char out[MSG_LEN + 1]);
int settings_write_message(int i, const char *s);

/* Returns 0 if the stock work params were valid (CRC ok), <0 if defaults were used. */
int settings_load(void);
/* Call sign record at EEPROM 0x0500 {0xAA, len, char[16]} (stock CSN); "" if not set. */
void settings_read_callsign(char out[16]);
/* Write the call sign (stock CSN, at most 15 characters; "" clears it). <0 on EEPROM error. */
int settings_write_callsign(const char *s);
int band_slot_of(uint32_t freq);    /* stock 0x08031b98: 0..20 */
/* Write one memory channel (stock format, 8 bytes at ch * 8). <0 on EEPROM error. */
int settings_write_memory(int ch, const vfo_t *v);
/* Save stock blocks (CRC recomputed). <0 on EEPROM error. */
int settings_save_settings(void);
int settings_save_param2(void);
int settings_save_workparams(void);     /* + band slots, as stock does at power-off */
int settings_save_fm_channels(void);
int settings_save_own(void);            /* our block: filters, page, zoom, EQ, NR, ... */
/* Stock FACTORY RESET + own block (FREQ CAL and language kept); <0 on EEPROM error. */
int settings_factory_reset(void);
/* Next valid memory from `ch` in direction dir (0 = only `ch` itself), stock 0x08032634.
 * Returns the channel or -1. */
int memory_find(int ch, int dir);
uint32_t band_slot_default(int slot);

#endif
