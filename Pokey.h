#ifndef UZEPOKEY_POKEY_H
#define UZEPOKEY_POKEY_H

#include <uzebox.h>

#ifndef UZEPOKEY_SAMPLE_RATE
#define UZEPOKEY_SAMPLE_RATE (262U * 60U)
#endif

#define UZEPOKEY_POKEY_DEFAULT_CLOCK 1789772UL
#define UZEPOKEY_MAX_CHIPS 2

typedef struct {
    u8 audf[4];
    u8 audc[4];
    u8 audctl;
    u8 skctl;
    u8 noise_active;
    u8 joined_low_mask;
    u32 period[4];
    u32 count[4];
    u8 out[4];
    s8 contribution[4];
    s16 mix;
    u16 poly4;
    u16 poly5;
    u16 poly9;
    u32 poly17;
} UzePokeyChip;

typedef struct {
    UzePokeyChip chip[UZEPOKEY_MAX_CHIPS];
    u32 clock_hz;
    u16 sample_accum;
    u16 cycles_base;
    u16 cycles_rem;
    u8 chip_count;
} UzePokey;

void UzePokeyInit(UzePokey *p, u32 clock_hz, u8 chip_count);
void UzePokeyReset(UzePokey *p);
void UzePokeyWrite(UzePokey *p, u8 chip, u8 reg, u8 value);
u8 UzePokeyRead(UzePokey *p, u8 chip, u8 reg);
void UzePokeyRender(UzePokey *p, u8 *dst, u16 count);

#endif
