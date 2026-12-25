#include <string.h>
#include "stm32f4.h"
#include "i2c.h"
#include "system.h"
#include "settings.h"
#include "audio.h"
#include "nr.h"

#define EEPROM_ADDR 0x50
#define EE_WORKPARAMS 0x0C00
#define EE_BANDS      0x0400
#define EE_FM         0x0800

workparams_t wp;
stock_settings_t stock_settings;
param2_t param2;
vfo_t memories[NUM_MEMORIES];
vfo_t band_slots[NUM_BAND_SLOTS];
uint8_t fm_channels[NUM_FM_CHANNELS];

/* Ham bands used for slot numbering (stock table 0x08038b3c). */
static const uint32_t ham[10][2] = {
    {1800000, 2000000}, {3500000, 4000000}, {5330500, 5405000}, {7000000, 7300000},
    {10100000, 10150000}, {14000000, 14350000}, {18068000, 18168000}, {21000000, 21450000},
    {24890000, 24990000}, {28000000, 29700000},
};

/* Default slot contents (stock 0x08038a94): even = general coverage, odd = ham band. */
static const vfo_t slot_defaults[NUM_BAND_SLOTS] = {
    {0, 7, 1500000}, {1, 0, 1800000}, {0, 7, 3150000}, {1, 0, 3500000}, {0, 7, 4500000},
    {1, 0, 5330500}, {0, 7, 6500000}, {1, 0, 7050000}, {0, 7, 9400000}, {1, 2, 10100000},
    {0, 7, 11500000}, {1, 2, 14270000}, {0, 7, 15500000}, {1, 2, 18068000}, {0, 7, 19500000},
    {1, 2, 21000000}, {0, 7, 22500000}, {1, 2, 24890000}, {0, 7, 27500000}, {1, 2, 28000000},
    {0, 7, 30000000},
};

int band_slot_of(uint32_t f)
{
    if (f < 1800000)
        return 0;
    if (f >= 30000000)
        return 20;
    for (int i = 0; i < 10; i++) {
        if (f <= ham[i][1])
            return f >= ham[i][0] ? 2 * i + 1 : 2 * i;
    }
    return 20;
}

uint32_t band_slot_default(int slot)
{
    return slot_defaults[slot].freq;
}

static uint32_t crc_words(const void *data, unsigned nwords);

static int ee_read(uint16_t addr, void *dst, unsigned len)
{
    uint8_t *p = dst;
    while (len) {
        unsigned n = len > 32 ? 32 : len;
        uint8_t a[2] = {addr >> 8, addr & 0xFF};
        if (i2c_write_read(I2C_BUS1, EEPROM_ADDR, a, 2, p, n) < 0)
            return -1;
        addr += n;
        p += n;
        len -= n;
    }
    return 0;
}

/* 24C64: 32-byte pages; after each page wait for the write cycle by polling for ACK.
 * Returns -1 if a page write was not acknowledged, -2 on write-cycle timeout. */
static int ee_write_once(uint16_t addr, const void *src, unsigned len)
{
    const uint8_t *p = src;
    while (len) {
        unsigned n = 32 - (addr & 31);
        if (n > len)
            n = len;
        uint8_t buf[2 + 32] = {addr >> 8, addr & 0xFF};
        memcpy(buf + 2, p, n);
        if (i2c_write(I2C_BUS1, EEPROM_ADDR, buf, 2 + n) < 0)
            return -1;
        int tries = 0;
        while (i2c_probe(I2C_BUS1, EEPROM_ADDR) < 0)
            if (++tries > 200)
                return -2;
        addr += n;
        p += n;
        len -= n;
    }
    return 0;
}

/* Retry a failed block write a couple of times (rare NACKs seen right after other I2C1 traffic). */
static int ee_write(uint16_t addr, const void *src, unsigned len)
{
    int rc = 0;
    for (int tries = 0; tries < 3; tries++) {
        rc = ee_write_once(addr, src, len);
        if (rc == 0)
            return 0;
        delay_ms(10);
        i2c_init(I2C_BUS1);
    }
    return rc;
}

int settings_write_memory(int ch, const vfo_t *v)
{
    if (ch < 0 || ch >= NUM_MEMORIES)
        return -1;
    if (ee_write(ch * sizeof(vfo_t), v, sizeof *v) < 0)
        return -1;
    memories[ch] = *v;
    return 0;
}

int settings_save_fm_channels(void)
{
    return ee_write(EE_FM, fm_channels, sizeof fm_channels);
}

int settings_save_settings(void)
{
    stock_settings.crc = crc_words(&stock_settings, 16);
    return ee_write(0x0540, &stock_settings, sizeof stock_settings);
}

int settings_save_param2(void)
{
    param2.crc = crc_words(&param2, 1);
    return ee_write(0x1000, &param2, sizeof param2);
}

/* Our own block (outside the stock layout, which leaves 0x1F00.. unused; 0x1F00..0x1F3F since v12). */
#define EE_OWN      0x1F00
#define OWN_MAGIC   0x4E504F47u     /* "GOPN": v1, CRC over 2 words */
#define OWN_MAGIC2  0x32504F47u     /* "GOP2": v2, CRC over 3 words (+ mic EQ) */
#define OWN_MAGIC3  0x33504F47u     /* "GOP3": v3, CRC over 4 words (+ mic gain, AGC) */
#define OWN_MAGIC4  0x34504F47u     /* "GOP4": v4, CRC over 4 words (+ NFM squelch) */
#define OWN_MAGIC5  0x35504F47u     /* "GOP5": v5, CRC over 5 words (+ filters DATA / AM / NFM) */
#define OWN_MAGIC6  0x36504F47u     /* "GOP6": v6, CRC over 5 words (+ LCD contrast) */
#define OWN_MAGIC7  0x37504F47u     /* "GOP7": v7, CRC over 6 words (+ FREQ CAL) */
#define OWN_MAGIC8  0x38504F47u     /* "GOP8": v8, CRC over 6 words (+ AM MOD in the former pad2) */
#define OWN_MAGIC9  0x39504F47u     /* "GOP9": v9, CRC over 6 words (+ LOW CUT in the former pad3) */
#define OWN_MAGICA  0x41504F47u     /* "GOPA": v10, CRC over 7 words (+ CW decoder) */
#define OWN_MAGICB  0x42504F47u     /* "GOPB": v11, CRC over 7 words (+ SSB squelch, squelch on/off in pad4) */
#define OWN_MAGICC  0x43504F47u     /* "GOPC": v12, 64 bytes (two EEPROM pages), CRC over 15 words
                                       (+ noise reduction in word 8) */
#define OWN_MAGICD  0x44504F47u     /* "GOPD": v13, 64 bytes, CRC over 15 words (+ RX EQ in word 9) */
#define OWN_MAGICE  0x45504F47u     /* "GOPE": v14, 64 bytes, CRC over 15 words (+ UI language in word 9) */
#define OWN_MAGICF  0x46504F47u     /* "GOPF": v15, 64 bytes, CRC over 15 words (+ AM TX type in word 10) */
#define OWN_MAGICG  0x47504F47u     /* "GOPG": v16, 64 bytes, CRC over 15 words (+ NFM deviation in word 10) */
#define OWN_MAGICH  0x48504F47u     /* "GOPH": v17, 64 bytes, CRC over 15 words (+ band label, AUTO MODE in word 10) */
#define OWN_MAGICI  0x49504F47u     /* "GOPI": v18, 64 bytes, CRC over 15 words (+ 0.5 kHz step in word 11) */
#define OWN_MAGICJ  0x4A504F47u     /* "GOPJ": v19, 64 bytes, CRC over 15 words (+ CESSB in word 11) */
#define OWN_MAGICK  0x4B504F47u     /* "GOPK": v20, 64 bytes, CRC over 15 words (+ BAND PUSH, TUNE PUSH in word 11) */
#define OWN_MAGICL  0x4C504F47u     /* "GOPL": v21, 64 bytes, CRC over 15 words (+ band plan region in word 12) */
#define OWN_MAGICM  0x4D504F47u     /* "GOPM": v22, 64 bytes, CRC over 15 words (+ beacon in word 12) */
#define OWN_MAGICO  0x4F504F47u     /* "GOPO": v23, 64 bytes, CRC over 15 words (+ S-METER CAL in word 13); "GOPN" = v1 */
typedef struct {
    uint32_t magic;
    uint8_t preamp;             /* unused (was global preamp; now stock per-VFO / band in flags bit0) */
    uint8_t ssb_filter_hi;      /* FILT SSB, 100 Hz units (v1..v4: one filter for all modes, 18..60) */
    uint8_t page;               /* soft-key page incl. our pages (stock only knows 0..4) */
    uint8_t scope_zoom;         /* scope zoom x10, 10..30 */
    uint8_t mic_eq[3];          /* v2: mic EQ low / mid / high, dB + 12 (0..24) */
    uint8_t comp;               /* v2: speech compressor 0..10 */
    uint8_t mic_gain;           /* v3: MICPGA 0..60 (0.5 dB); param2 holds min(this, 30) */
    uint8_t agc;                /* v3: AGC_OFF..AGC_HARD */
    uint8_t nfm_sql;            /* v4: NFM squelch 0..30 (S-meter threshold, 2 dB steps) */
    uint8_t contrast;           /* v6: LCD contrast 0..20, 10 = stock (v1..v5: pad, 0) */
    uint8_t filt[3];            /* v5: FILT DATA / AM / NFM */
    uint8_t am_drive;             /* v8: AM TX carrier level 1..20 (was the AM depth 0..100 %; v1..v7: pad) */
    int16_t freq_cal;           /* v7: reference crystal error, 0.01 ppm */
    uint16_t low_cut;           /* v9: LOW CUT 50..400 Hz (v1..v8: pad, 0; may hold 10..49 from older builds) */
    uint8_t cw_dec;             /* v10: CW decoder 0 off / 1 on */
    uint8_t cw_dec_level;       /* v10: 0 = AUTO, 1..20 dB over the noise floor */
    uint8_t ssb_sql;            /* v11: SSB squelch 0..30 (v1..v10: pad, 0) */
    uint8_t sql_on;             /* v11: squelch master switch (v1..v10: pad; on) */
    uint32_t crc_v11;           /* v10/v11: CRC (v1..v9: in word 2..6, see load); v12: 0 */
    /* v12: second page */
    uint8_t nr_on;              /* v12: noise reduction 0 off / 1 on */
    uint8_t nr_level;           /* v12: 1..NR_LEVEL_MAX */
    uint8_t pad12[2];
    uint8_t rx_eq[3];           /* v13: RX EQ low / mid / high, dB + 12 (0..24) */
    uint8_t lang;               /* v14: UI language (LANG_EN / LANG_RU) */
    uint8_t am_tx;              /* v15: AM TX chain (AM_TX_OWN / AM_TX_G90 / AM_TX_G106) */
    uint8_t nfm_dev;            /* v16: NFM deviation, see nfm_dev_code */
    uint8_t band_label;         /* v17: band label 0 off / 1 on (v12..v16: pad, 0) */
    uint8_t auto_mode;          /* v17: mode by band plan segment 0 off / 1 on */
    uint8_t step_dot;           /* v18: 0.5 kHz tuning step, bit 0..2 = SSB / CW / AM+NFM (v12..v17: 0) */
    uint8_t cessb;              /* v19: controlled envelope SSB 0 off / 1.. = 0, 1.. dB (v12..v18: 0) */
    uint8_t band_push;          /* v20: BAND-/BAND+ short press 0 band / 1 step cursor (v12..v19: 0) */
    uint8_t tune_push;          /* v20: TUNE short press 0 step cursor / 1 RIT (v12..v19: 0) */
    uint8_t band_region;        /* v21: band plan region 0..2 = 1..3 (v12..v20: 0) */
    uint8_t beacon_msg;         /* v22: beacon message 0..5 */
    uint16_t beacon_pause;      /* v22: beacon pause, s */
    int16_t smeter_cal;         /* v23: S-meter correction, dB (v12..v22: 0) */
    uint8_t pad23[2];
    uint32_t rsv;               /* free for later versions, 0 */
    uint32_t crc;               /* v12+: word 15 */
} own_block_t;
_Static_assert(sizeof(own_block_t) == 64, "own block = two EEPROM pages");
_Static_assert(__builtin_offsetof(own_block_t, crc_v11) == 28, "v1..v11 layout");

/* Own settings: defaults in own_defaults() (boot and factory reset). */
uint8_t filt_hi[FILT_COUNT];
uint8_t scope_zoom;
uint8_t mic_eq[3];
uint8_t rx_eq[3];
uint8_t comp_level;
uint8_t mic_gain;
uint8_t agc_mode;
uint8_t nfm_sql;
uint8_t ssb_sql;
uint8_t sql_on;
uint8_t lcd_contrast_lvl;
uint8_t am_drive;
int16_t freq_cal;
int16_t smeter_cal;
int16_t low_cut_hz;
uint8_t cw_dec;
uint8_t cw_dec_level;
uint8_t nr_on;
uint8_t nr_level;
uint8_t ui_lang;
uint8_t am_tx_type;
uint8_t nfm_dev;
uint8_t band_label;
uint8_t auto_mode;
uint8_t step_dot;
uint8_t cessb_level;
uint8_t band_push;
uint8_t tune_push;
uint8_t band_region;
uint8_t beacon_msg;
int16_t beacon_pause;

/* Soft-key sets, own EEPROM block at 0x1E00: magic, function numbers, CRC over 19 words. */
#define EE_KEYS    0x1E00
#define KEYS_MAGIC 0x3159454Bu     /* "KEY1" */
typedef struct {
    uint32_t magic;
    uint8_t fn[KEYSET_COUNT][KEY_SLOTS];
    uint32_t crc;
} keys_block_t;
_Static_assert(sizeof(keys_block_t) == 80, "soft-key block layout");

uint8_t soft_keys[KEYSET_COUNT][KEY_SLOTS];

void settings_default_keys(int set)
{
    static const uint8_t def[KEYSET_COUNT][KEY_SLOTS] = {
        [KEYSET_PHONE] = {FN_VM, FN_AB, FN_MW, FN_MC,  FN_FILT, FN_NR, FN_SQL, FN_AGC,
                          FN_MG, FN_COMP, FN_CESSB, FN_TXP,  FN_SPL, FN_RIT, FN_XIT, FN_ZOOM,
                          FN_LCUT, FN_DIS, FN_WFM, FN_SETT},
        [KEYSET_CW] = {FN_VM, FN_AB, FN_MW, FN_MC,  FN_CWF, FN_CWT, FN_KS, FN_QSK,
                       FN_MSG, FN_BCN, FN_DEC, FN_NR,  FN_SPL, FN_RIT, FN_XIT, FN_ZOOM,
                       FN_TXP, FN_DIS, FN_WFM, FN_SETT},
        [KEYSET_DATA] = {FN_VM, FN_AB, FN_MW, FN_MC,  FN_FILT, FN_AGC, FN_LCUT, FN_TXP,
                         FN_SPL, FN_RIT, FN_XIT, FN_ZOOM,  FN_NONE, FN_DIS, FN_WFM, FN_SETT},
    };
    memcpy(soft_keys[set], def[set], KEY_SLOTS);
}

int settings_save_keys(void)
{
    keys_block_t b = {.magic = KEYS_MAGIC};
    memcpy(b.fn, soft_keys, sizeof b.fn);
    b.crc = crc_words(&b, 19);
    return ee_write(EE_KEYS, &b, sizeof b);
}

static void load_keys(void)
{
    keys_block_t b;
    for (int s = 0; s < KEYSET_COUNT; s++)
        settings_default_keys(s);
    if (ee_read(EE_KEYS, &b, sizeof b) < 0 || b.magic != KEYS_MAGIC || crc_words(&b, 19) != b.crc)
        return;
    for (int s = 0; s < KEYSET_COUNT; s++)
        for (int k = 0; k < KEY_SLOTS; k++)
            soft_keys[s][k] = b.fn[s][k] < FN_COUNT ? b.fn[s][k] : FN_NONE;
}

/* CW messages: 64-byte records {0xA5, text[62], sum of the text bytes}. */
#define EE_MSG 0x1C00

static uint8_t msg_sum(const uint8_t *rec)
{
    uint8_t s = 0;
    for (int k = 1; k < 63; k++)
        s += rec[k];
    return s;
}

void settings_read_message(int i, char out[MSG_LEN + 1])
{
    static const char *const def[MSG_COUNT] = {"CQ CQ CQ DE * * K", "* * K", "UR 5NN 5NN TU", "", "", "VVV DE * *"};
    uint8_t rec[64];
    strcpy(out, def[i]);                    /* never written */
    if (ee_read(EE_MSG + 64 * i, rec, sizeof rec) < 0 || rec[0] != 0xA5 || msg_sum(rec) != rec[63])
        return;
    memcpy(out, rec + 1, MSG_LEN);
    out[MSG_LEN] = 0;
}

int settings_write_message(int i, const char *s)
{
    uint8_t rec[64] = {0xA5};
    strncpy((char *)rec + 1, s, MSG_LEN);
    rec[63] = msg_sum(rec);
    return ee_write(EE_MSG + 64 * i, rec, sizeof rec);
}

static void own_defaults(void)
{
    static const uint8_t filt[FILT_COUNT] = {27, 30, 40, 30};
    memcpy(filt_hi, filt, sizeof filt_hi);
    scope_zoom = 10;
    memset(mic_eq, 12, sizeof mic_eq);
    memset(rx_eq, 12, sizeof rx_eq);
    comp_level = 0;
    mic_gain = 20;
    agc_mode = AGC_HARD;
    nfm_sql = NFM_SQL_DEFAULT;
    ssb_sql = 0;
    sql_on = 1;
    lcd_contrast_lvl = CONTRAST_STOCK;
    am_drive = AM_DRIVE_DEFAULT;
    freq_cal = 0;
    smeter_cal = 0;
    low_cut_hz = LOW_CUT_MIN;
    cw_dec = 0;
    cw_dec_level = 0;
    nr_on = 0;
    nr_level = NR_LEVEL_DEFAULT;
    ui_lang = LANG_EN;
    am_tx_type = AM_TX_OWN;
    nfm_dev = NFM_DEV_2K5;
    band_label = 0;
    auto_mode = 0;
    step_dot = 0;
    cessb_level = 0;
    band_push = 0;
    tune_push = 0;
    band_region = 0;
    beacon_msg = 0;
    beacon_pause = 30;
}

/* Stored code of each NFM_DEV_*: 0 / 1 were 2.5 / 5 kHz before the steps between them came. */
static const uint8_t nfm_dev_code[NFM_DEV_COUNT] = {0, 2, 3, 1};

int settings_save_own(void)
{
    own_block_t own = {OWN_MAGICO, (uint8_t)(wp.vfo[wp.cur_vfo].flags & 1), filt_hi[FILT_SSB], (uint8_t)wp.page, scope_zoom,
                       {mic_eq[0], mic_eq[1], mic_eq[2]}, comp_level, mic_gain, agc_mode,
                       nfm_sql, lcd_contrast_lvl, {filt_hi[FILT_DATA], filt_hi[FILT_AM], filt_hi[FILT_NFM]}, am_drive,
                       freq_cal, (uint16_t)low_cut_hz, cw_dec, cw_dec_level, ssb_sql, sql_on, 0,
                       nr_on, nr_level, {0, 0}, {rx_eq[0], rx_eq[1], rx_eq[2]}, ui_lang, am_tx_type, nfm_dev_code[nfm_dev],
                       band_label, auto_mode, step_dot, cessb_level, band_push, tune_push,
                       band_region, beacon_msg, (uint16_t)beacon_pause, smeter_cal, {0, 0}, 0, 0};
    own.crc = crc_words(&own, 15);
    return ee_write(EE_OWN, &own, sizeof own);
}

int settings_save_workparams(void)
{
    /* Stock indexes its 5-entry soft-key table with this; never store our page 6 there. */
    workparams_t w = wp;
    if (w.page > 4)
        w.page = 4;
    w.crc = crc_words(&w, 11);
    if (ee_write(EE_WORKPARAMS, &w, sizeof w) < 0)
        return -1;
    if (ee_write(EE_BANDS, band_slots, sizeof band_slots) < 0)
        return -1;
    return settings_save_own();
}

int memory_find(int ch, int dir)
{
    if (ch < 0)
        return -1;
    if (dir == 0)
        return ch < NUM_MEMORIES && MEM_VALID(memories[ch]) ? ch : -1;
    int step = dir > 0 ? 1 : -1;
    for (int i = 0; i < NUM_MEMORIES; i++) {
        if (ch < NUM_MEMORIES && MEM_VALID(memories[ch]))
            return ch;
        ch += step;
        ch = ch < 0 ? NUM_MEMORIES - 1 : ch >= NUM_MEMORIES ? 0 : ch;
    }
    return -1;
}

/* STM32 hardware CRC unit, as stock (CRC_ResetDR + CRC_CalcBlockCRC). */
static uint32_t crc_words(const void *data, unsigned nwords)
{
    RCC->AHB1ENR |= 1u << 12;
    __dsb();
    REG32(0x40023008) = 1;                      /* CRC_CR.RESET */
    const uint32_t *w = data;
    while (nwords--)
        REG32(0x40023000) = *w++;
    return REG32(0x40023000);
}

static void workparams_defaults(void)
{
    memset(&wp, 0, sizeof wp);
    wp.vfo[0] = (vfo_t){0, MODE_USB, 14270000};
    wp.vfo[1] = (vfo_t){0, MODE_LSB, 7050000};
    wp.flags = 0x100;
    wp.volume = 24;
    wp.dsp_opt = 2;
    wp.fm_freq = 95800000;
    wp.digit[0] = 3;
    wp.digit[1] = 2;
    wp.digit[2] = 4;
}

/* Stock settings defaults (boot 0x0803458c / factory reset): the CW / scope fields only, the TX
 * IQ calibration (+0x10..) is left alone as stock does on FACTORY RESET. */
static void stock_settings_defaults(void)
{
    stock_settings.cw_tone = 800;
    stock_settings.qsk_time = 100;
    stock_settings.cw_ratio = 2;
    stock_settings.cw_filter = 0;
    stock_settings.unk08 = 1;
    stock_settings.disp = 0;
    stock_settings.key_speed = 20;
    stock_settings.key_mode = 0;
    stock_settings.iambic = 1;
}

int settings_load(void)
{
    own_defaults();
    int ok = ee_read(EE_WORKPARAMS, &wp, sizeof wp) == 0 &&
             crc_words(&wp, 11) == wp.crc;
    if (!ok)
        workparams_defaults();
    if (wp.cur_vfo > 1)
        wp.cur_vfo = 0;
    for (int i = 0; i < 2; i++) {
        if (wp.vfo[i].mode >= MODE_COUNT)
            wp.vfo[i].mode = MODE_USB;
        if (wp.vfo[i].freq < 550000 || wp.vfo[i].freq > 30000000)
            wp.vfo[i].freq = 7050000;
    }
    for (int i = 0; i < 3; i++)
        if (wp.digit[i] < 0 || wp.digit[i] > 7)
            wp.digit[i] = 3;
    if (wp.page < 0 || wp.page > 4)
        wp.page = 0;
    if (wp.volume < 0 || wp.volume > 46)
        wp.volume = 24;
    if (wp.band >= NUM_BAND_SLOTS)
        wp.band = band_slot_of(wp.vfo[wp.cur_vfo].freq);

    if (ee_read(EE_FM, fm_channels, sizeof fm_channels) < 0)
        memset(fm_channels, 0, sizeof fm_channels);         /* as stock WFM entry */
    if (wp.fm_freq < 87000000 || wp.fm_freq > 108000000)
        wp.fm_freq = 87000000;

    if (ee_read(0x0000, memories, sizeof memories) < 0)
        memset(memories, 0, sizeof memories);
    for (int i = 0; i < NUM_MEMORIES; i++)          /* unusable records count as empty (RAM only) */
        if (MEM_VALID(memories[i]) && (memories[i].freq < 550000 || memories[i].freq > 30000000 ||
                                       memories[i].mode >= MODE_COUNT))
            memories[i].flags &= 0x00FF;
    if (wp.mem_ch >= NUM_MEMORIES)
        wp.mem_ch = NUM_MEMORIES - 1;

    /* Band slots: validate like stock (frequency must fall into its own slot). */
    if (ee_read(EE_BANDS, band_slots, sizeof band_slots) < 0)
        memcpy(band_slots, slot_defaults, sizeof band_slots);
    for (int i = 0; i < NUM_BAND_SLOTS; i++)
        if (band_slots[i].freq < 550000 || band_slots[i].freq > 30000000 ||
            band_slot_of(band_slots[i].freq) != i || band_slots[i].mode >= MODE_COUNT)
            band_slots[i] = slot_defaults[i];

    if (ee_read(0x0540, &stock_settings, sizeof stock_settings) < 0 ||
        crc_words(&stock_settings, 16) != stock_settings.crc) {
        memset(&stock_settings, 0, sizeof stock_settings);
        stock_settings_defaults();
    }
    #define CLAMP(v, lo, hi) ((v) = (v) < (lo) ? (lo) : (v) > (hi) ? (hi) : (v))
    CLAMP(stock_settings.cw_tone, 500, 1000);
    CLAMP(stock_settings.qsk_time, 0, 1000);
    CLAMP(stock_settings.cw_ratio, 0, 4);
    CLAMP(stock_settings.cw_filter, 0, 2);
    CLAMP(stock_settings.disp, 0, 2);
    CLAMP(stock_settings.key_speed, 5, 50);
    CLAMP(stock_settings.key_mode, 0, 2);
    CLAMP(stock_settings.iambic, 0, 1);
    /* TX calibration: a valid CRC with foreign values (other firmware / fork) must not reach the DSP. */
    CLAMP(stock_settings.tx_dc_i, -CAL_DC_MAX, CAL_DC_MAX);
    CLAMP(stock_settings.tx_dc_q, -CAL_DC_MAX, CAL_DC_MAX);
    for (int b = 0; b < 10; b++)
        for (int k = 0; k < 2; k++)
            CLAMP(stock_settings.tx_iq[b][k], -CAL_IQ_MAX, CAL_IQ_MAX);

    if (ee_read(0x1000, &param2, sizeof param2) < 0 || crc_words(&param2, 1) != param2.crc) {
        memset(&param2, 0, sizeof param2);
        param2.mic_gain = 20;
    }
    CLAMP(param2.mic_gain, 0, 30);
    CLAMP(wp.dsp_opt, 0, 2);
    mic_gain = param2.mic_gain;

    /* Own block at 0x1F00 (filters, zoom, EQ, NR, ...). Preamp stays per VFO / band as stock. */
    own_block_t own;
    const uint32_t *ow = (const uint32_t *)&own;
    bool own_ok = false;
    if (ee_read(EE_OWN, &own, sizeof own) == 0) {
        bool v23 = own.magic == OWN_MAGICO && crc_words(&own, 15) == ow[15];
        bool v22 = v23 || (own.magic == OWN_MAGICM && crc_words(&own, 15) == ow[15]);
        bool v21 = v22 || (own.magic == OWN_MAGICL && crc_words(&own, 15) == ow[15]);
        bool v20 = v21 || (own.magic == OWN_MAGICK && crc_words(&own, 15) == ow[15]);
        bool v19 = v20 || (own.magic == OWN_MAGICJ && crc_words(&own, 15) == ow[15]);
        bool v18 = v19 || (own.magic == OWN_MAGICI && crc_words(&own, 15) == ow[15]);
        bool v17 = v18 || (own.magic == OWN_MAGICH && crc_words(&own, 15) == ow[15]);
        bool v16 = v17 || (own.magic == OWN_MAGICG && crc_words(&own, 15) == ow[15]);
        bool v15 = v16 || (own.magic == OWN_MAGICF && crc_words(&own, 15) == ow[15]);
        bool v14 = v15 || (own.magic == OWN_MAGICE && crc_words(&own, 15) == ow[15]);
        bool v13 = v14 || (own.magic == OWN_MAGICD && crc_words(&own, 15) == ow[15]);
        bool v12 = v13 || (own.magic == OWN_MAGICC && crc_words(&own, 15) == ow[15]);
        bool v11 = v12 || (own.magic == OWN_MAGICB && crc_words(&own, 7) == ow[7]);
        bool v10 = v11 || (own.magic == OWN_MAGICA && crc_words(&own, 7) == ow[7]);
        bool v9 = v10 || (own.magic == OWN_MAGIC9 && crc_words(&own, 6) == ow[6]);
        bool v8 = v9 || (own.magic == OWN_MAGIC8 && crc_words(&own, 6) == ow[6]);
        bool v7 = v8 || (own.magic == OWN_MAGIC7 && crc_words(&own, 6) == ow[6]);
        bool v6 = v7 || (own.magic == OWN_MAGIC6 && crc_words(&own, 5) == ow[5]);
        bool v5 = v6 || (own.magic == OWN_MAGIC5 && crc_words(&own, 5) == ow[5]);
        bool v4 = v5 || (own.magic == OWN_MAGIC4 && crc_words(&own, 4) == ow[4]);
        bool v3 = v4 || (own.magic == OWN_MAGIC3 && crc_words(&own, 4) == ow[4]);
        bool v2 = own.magic == OWN_MAGIC2 && crc_words(&own, 3) == ow[3];
        bool v1 = own.magic == OWN_MAGIC && crc_words(&own, 2) == ow[2];    /* no EQ yet */
        own_ok = v1 || v2 || v3;
        if (v2 || v3) {
            for (int k = 0; k < 3; k++)
                mic_eq[k] = own.mic_eq[k] <= 24 ? own.mic_eq[k] : 12;
            comp_level = own.comp <= 10 ? own.comp : 0;
        }
        if (v3) {
            /* Gain above stock's 30 only if stock left MIC GAIN at 30 (else stock changed it). */
            if (own.mic_gain > 30 && own.mic_gain <= 60 && param2.mic_gain == 30)
                mic_gain = own.mic_gain;
            agc_mode = own.agc <= AGC_HARD ? own.agc : AGC_HARD;
        }
        if (v4)
            nfm_sql = own.nfm_sql <= 30 ? own.nfm_sql : NFM_SQL_DEFAULT;
        if (v5) {
            static const uint8_t max[3] = {60, 60, 30};
            for (int k = 0; k < 3; k++)
                if (own.filt[k] >= 20 && own.filt[k] <= max[k])
                    filt_hi[FILT_DATA + k] = own.filt[k];
        }
        if (v6)
            lcd_contrast_lvl = own.contrast <= CONTRAST_MAX ? own.contrast : CONTRAST_STOCK;
        if (v7)
            freq_cal = own.freq_cal >= -FREQ_CAL_MAX && own.freq_cal <= FREQ_CAL_MAX ? own.freq_cal : 0;
        if (v9)
            low_cut_hz = own.low_cut >= LOW_CUT_MIN && own.low_cut <= LOW_CUT_MAX ? own.low_cut : LOW_CUT_MIN;
        if (v8)
            am_drive = own.am_drive >= 1 && own.am_drive <= AM_DRIVE_MAX ? own.am_drive : AM_DRIVE_DEFAULT;
        if (v10) {
            cw_dec = own.cw_dec & 1;
            cw_dec_level = own.cw_dec_level <= CW_DEC_LEVEL_MAX ? own.cw_dec_level : 0;
        }
        if (v11) {
            ssb_sql = own.ssb_sql <= 30 ? own.ssb_sql : 0;
            sql_on = own.sql_on & 1;
        }
        if (v12) {
            nr_on = own.nr_on & 1;
            nr_level = own.nr_level >= 1 && own.nr_level <= NR_LEVEL_MAX ? own.nr_level : NR_LEVEL_DEFAULT;
        }
        if (v13) {
            for (int k = 0; k < 3; k++)
                rx_eq[k] = own.rx_eq[k] <= 24 ? own.rx_eq[k] : 12;
        }
        if (v14)
            ui_lang = own.lang < LANG_COUNT ? own.lang : LANG_EN;
        if (v15)
            am_tx_type = own.am_tx < AM_TX_COUNT ? own.am_tx : AM_TX_OWN;
        if (v16) {
            nfm_dev = NFM_DEV_2K5;
            for (int k = 0; k < NFM_DEV_COUNT; k++)
                if (own.nfm_dev == nfm_dev_code[k])
                    nfm_dev = k;
        }
        if (v17) {
            band_label = own.band_label & 1;
            auto_mode = own.auto_mode & 1;
        }
        if (v18)
            step_dot = own.step_dot & 7;
        if (v19)
            cessb_level = own.cessb <= CESSB_LEVEL_MAX ? own.cessb : 0;
        if (v20) {
            band_push = own.band_push & 1;
            tune_push = own.tune_push & 1;
        }
        if (v21)
            band_region = own.band_region <= 2 ? own.band_region : 0;
        if (v22) {
            beacon_msg = own.beacon_msg < MSG_COUNT ? own.beacon_msg : 0;
            beacon_pause = own.beacon_pause >= BEACON_PAUSE_MIN && own.beacon_pause <= BEACON_PAUSE_MAX ? own.beacon_pause : 30;
        }
        /* The S-meter shows the power in the whole passband since v23: receiver noise reads ~14 dB
         * (NFM) / ~9 dB (SSB) higher than the strongest bin did. Move older thresholds along. */
        if (v4 && !v23 && nfm_sql)
            nfm_sql = nfm_sql + 7 > 30 ? 30 : nfm_sql + 7;
        if (v11 && !v23 && ssb_sql)
            ssb_sql = ssb_sql + 5 > 30 ? 30 : ssb_sql + 5;
        if (v23)
            smeter_cal = own.smeter_cal >= -SMETER_CAL_MAX && own.smeter_cal <= SMETER_CAL_MAX ? own.smeter_cal : 0;
    }
    if (own_ok) {
        filt_hi[FILT_SSB] = own.ssb_filter_hi < 20 ? 20 : own.ssb_filter_hi <= 60 ? own.ssb_filter_hi : 27;
        scope_zoom = own.scope_zoom >= 10 && own.scope_zoom <= 30 ? own.scope_zoom : 10;
        if (own.page == 5 && wp.page == 4)
            wp.page = own.page;                 /* our page 6 survives power cycles */
    }
    load_keys();
    return ok ? 0 : -1;
}

/* Stock FACTORY RESET (boot 0x0803458c, MODE held at power-on): work params, param2, band slots,
 * call sign and the CW / scope settings back to defaults; memories, FM channels and the TX IQ
 * calibration stay (own: the CW messages too). Own: the own block and the soft keys too, except FREQ CAL, S-METER CAL and the UI language.
 * Call after settings_load(). Returns <0 if a block could not be written. */
int settings_factory_reset(void)
{
    workparams_defaults();
    memset(&param2, 0, sizeof param2);
    param2.mic_gain = 20;
    memcpy(band_slots, slot_defaults, sizeof band_slots);
    stock_settings_defaults();
    int16_t cal = freq_cal, scal = smeter_cal;
    uint8_t lang = ui_lang;
    own_defaults();
    freq_cal = cal;
    smeter_cal = scal;
    ui_lang = lang;

    int rc = 0;
    if (settings_write_callsign("") < 0)
        rc = -1;
    if (settings_save_workparams() < 0)
        rc = -1;
    if (settings_save_param2() < 0)
        rc = -1;
    if (settings_save_settings() < 0)
        rc = -1;
    if (settings_save_own() < 0)
        rc = -1;
    for (int s = 0; s < KEYSET_COUNT; s++)
        settings_default_keys(s);
    if (settings_save_keys() < 0)
        rc = -1;
    return rc;
}

/* Stock CSN save (0x0803186c): the whole 0x12-byte record at 0x0500; empty = {0, 0}. */
int settings_write_callsign(const char *s)
{
    uint8_t rec[0x12] = {0};
    unsigned n = strlen(s);
    if (n > 15)
        n = 15;
    if (n) {
        rec[0] = 0xAA;
        rec[1] = n;
        memcpy(&rec[2], s, n);
    }
    return ee_write(0x0500, rec, sizeof rec);
}

/* Stock boot (0x0803458c): length = min(len, strlen), at most 15 characters. */
void settings_read_callsign(char out[16])
{
    uint8_t rec[0x12];
    out[0] = 0;
    if (ee_read(0x0500, rec, sizeof rec) < 0 || rec[0] != 0xAA)
        return;
    unsigned n = 0;
    while (n < 15 && n < rec[1] && rec[2 + n])
        n++;
    memcpy(out, &rec[2], n);
    out[n] = 0;
}
