/*
 * Lightweight POKEY synthesis for Uzebox.
 *
 * Divider rules follow the Atari POKEY programming model: 64/15 kHz base
 * clocks use (AUDF+1)*28/114, 1.79 MHz channels use AUDF+4, and joined
 * 16-bit channels use AUDFhi*256+AUDFlo+7 at 1.79 MHz.
 *
 * This is intentionally smaller than a cycle-exact Atari emulator.  It keeps
 * the important tone/noise/distortion/high-pass behavior in the audio hot
 * path while SAP's 6502 is only used during one-time conversion.
 */
#include "Pokey.h"
#include <string.h>

#define AUDC_NOTPOLY5 0x80u
#define AUDC_POLY4    0x40u
#define AUDC_PURE     0x20u
#define AUDC_VOLONLY  0x10u
#define AUDC_VOLMASK  0x0fu

#define AUDCTL_POLY9      0x80u
#define AUDCTL_CH1_179    0x40u
#define AUDCTL_CH3_179    0x20u
#define AUDCTL_CH1_CH2    0x10u
#define AUDCTL_CH3_CH4    0x08u
#define AUDCTL_CH1_FILTER 0x04u
#define AUDCTL_CH2_FILTER 0x02u
#define AUDCTL_CLOCK_15   0x01u

#define DIV_64 28UL
#define DIV_15 114UL

/* POKEY's 4-bit volume is close enough to linear for the compact AVR
 * renderer.  Runtime scaling uses vol*6, avoiding a flash lookup per channel
 * per output sample. */

static inline u16 lfsr_step(u16 v, u8 bits, u8 tap){
    u16 fb = (u16)((v ^ (v >> tap)) & 1u);
    v = (u16)((v >> 1) | (fb << (bits - 1u)));
    if(v == 0) v = 1;
    return v;
}

static inline u32 lfsr17_step(u32 v){
    u32 fb = (v ^ (v >> 5)) & 1u;
    v = (v >> 1) | (fb << 16);
    if((v & 0x1ffffUL) == 0) v = 1;
    return v & 0x1ffffUL;
}


static inline u8 pokey_joined_low(const UzePokeyChip *c,u8 ch){
    return (u8)(((ch==0u)&&(c->audctl&AUDCTL_CH1_CH2)) ||
                ((ch==2u)&&(c->audctl&AUDCTL_CH3_CH4)));
}

/* Precompute the current signed contribution of each channel.  This moves the
 * volume/join/VOLONLY work out of the 15.72-kHz sample loop. */
static inline s8 pokey_channel_contribution(const UzePokeyChip *c,u8 ch){
    if(c->joined_low_mask & (u8)(1u<<ch)) return 0;
    u8 ac=c->audc[ch];
    u8 vol=(u8)(ac&AUDC_VOLMASK);
    if(!vol) return 0;
    s8 a=(s8)(vol*3u);
    if(ac&AUDC_VOLONLY) return a;
    return c->out[ch] ? a : (s8)-a;
}

static void pokey_recalc_mix(UzePokeyChip *c){
    s16 mix=0;
    c->joined_low_mask=(u8)(((c->audctl&AUDCTL_CH1_CH2)?0x01u:0u) |
                            ((c->audctl&AUDCTL_CH3_CH4)?0x04u:0u));
    for(u8 ch=0;ch<4;ch++){
        s8 v=pokey_channel_contribution(c,ch);
        c->contribution[ch]=v;
        mix+=(s16)v;
    }
    c->mix=mix;
}

static inline void pokey_set_out(UzePokeyChip *c,u8 ch,u8 value){
    value&=1u;
    if(c->out[ch]==value) return;
    s8 old=c->contribution[ch];
    c->out[ch]=value;
    s8 now=pokey_channel_contribution(c,ch);
    c->contribution[ch]=now;
    c->mix+=(s16)now-(s16)old;
}

/* Keep the original sample-domain noise behavior: whenever any audible
 * noise channel is active, all polynomial states advance together.  This
 * preserves the phase/timbre behavior of pass 1d when distortion modes are
 * changed later in a tune. */
static void pokey_recalc_activity(UzePokeyChip *c){
    u8 noisy=0;
    for(u8 ch=0;ch<4;ch++){
        if(pokey_joined_low(c,ch)) continue;
        u8 ac=c->audc[ch];
        if((ac&AUDC_VOLMASK) && !(ac&AUDC_VOLONLY) && !(ac&AUDC_PURE)){
            noisy=1;
            break;
        }
    }
    c->noise_active=noisy;
}

static void pokey_recalc(UzePokeyChip *c){
    u32 base = (c->audctl & AUDCTL_CLOCK_15) ? DIV_15 : DIV_64;

    c->period[0] = (c->audctl & AUDCTL_CH1_179) ?
        (u32)c->audf[0] + 4UL : ((u32)c->audf[0] + 1UL) * base;

    if(c->audctl & AUDCTL_CH1_CH2){
        u32 w = ((u32)c->audf[1] << 8) | c->audf[0];
        c->period[1] = (c->audctl & AUDCTL_CH1_179) ?
            w + 7UL : (w + 1UL) * base;
    }else{
        c->period[1] = ((u32)c->audf[1] + 1UL) * base;
    }

    c->period[2] = (c->audctl & AUDCTL_CH3_179) ?
        (u32)c->audf[2] + 4UL : ((u32)c->audf[2] + 1UL) * base;

    if(c->audctl & AUDCTL_CH3_CH4){
        u32 w = ((u32)c->audf[3] << 8) | c->audf[2];
        c->period[3] = (c->audctl & AUDCTL_CH3_179) ?
            w + 7UL : (w + 1UL) * base;
    }else{
        c->period[3] = ((u32)c->audf[3] + 1UL) * base;
    }

    for(u8 i=0;i<4;i++){
        if(c->period[i] == 0) c->period[i] = 1;
        if(c->count[i] > c->period[i]) c->count[i] = c->period[i];
    }
}

static void pokey_chip_reset(UzePokeyChip *c){
    memset(c, 0, sizeof(*c));
    c->poly4 = 0x0fu;
    c->poly5 = 0x1fu;
    c->poly9 = 0x1ffu;
    c->poly17 = 0x1ffffUL;
    c->skctl = 3;
    for(u8 i=0;i<4;i++) c->count[i] = 1;
    pokey_recalc(c);
    pokey_recalc_activity(c);
    pokey_recalc_mix(c);
}

void UzePokeyInit(UzePokey *p, u32 clock_hz, u8 chip_count){
    memset(p, 0, sizeof(*p));
    p->clock_hz = clock_hz ? clock_hz : UZEPOKEY_POKEY_DEFAULT_CLOCK;
    p->cycles_base = (u16)(p->clock_hz / UZEPOKEY_SAMPLE_RATE);
    p->cycles_rem = (u16)(p->clock_hz % UZEPOKEY_SAMPLE_RATE);
    p->chip_count = (chip_count > 1u) ? 2u : 1u;
    UzePokeyReset(p);
}

void UzePokeyReset(UzePokey *p){
    p->sample_accum = 0;
    for(u8 i=0;i<UZEPOKEY_MAX_CHIPS;i++) pokey_chip_reset(&p->chip[i]);
}

void UzePokeyWrite(UzePokey *p, u8 chip, u8 reg, u8 value){
    if(chip >= p->chip_count) return;
    UzePokeyChip *c = &p->chip[chip];
    reg &= 0x0f;
    switch(reg){
        case 0: c->audf[0]=value; pokey_recalc(c); break;
        case 1: c->audc[0]=value; pokey_recalc_activity(c); pokey_recalc_mix(c); break;
        case 2: c->audf[1]=value; pokey_recalc(c); break;
        case 3: c->audc[1]=value; pokey_recalc_activity(c); pokey_recalc_mix(c); break;
        case 4: c->audf[2]=value; pokey_recalc(c); break;
        case 5: c->audc[2]=value; pokey_recalc_activity(c); pokey_recalc_mix(c); break;
        case 6: c->audf[3]=value; pokey_recalc(c); break;
        case 7: c->audc[3]=value; pokey_recalc_activity(c); pokey_recalc_mix(c); break;
        case 8: c->audctl=value; pokey_recalc(c); pokey_recalc_activity(c); pokey_recalc_mix(c); break;
        case 9: /* STIMER: restart all divider counters */
            for(u8 i=0;i<4;i++) c->count[i] = c->period[i];
            break;
        case 15: c->skctl=value; break;
        default: break;
    }
}

void UzePokeyWriteAllOff(UzePokey *p){
    for(u8 k=0;k<p->chip_count;k++)
        for(u8 ch=0;ch<4;ch++) UzePokeyWrite(p,k,(u8)(ch*2u+1u),0);
}

u8 UzePokeyRead(UzePokey *p, u8 chip, u8 reg){
    if(chip >= p->chip_count) return 0xff;
    UzePokeyChip *c = &p->chip[chip];
    reg &= 0x0f;
    if(reg == 0x0a){ /* RANDOM */
        c->poly17 = lfsr17_step(c->poly17);
        return (u8)c->poly17;
    }
    return 0xff;
}

static inline void pokey_noise_step(UzePokeyChip *c){
    /* Preserve pass-1d polynomial phase behavior. */
    c->poly4 = lfsr_step(c->poly4, 4, 1);
    c->poly5 = lfsr_step(c->poly5, 5, 2);
    c->poly9 = lfsr_step(c->poly9, 9, 4);
    c->poly17 = lfsr17_step(c->poly17);
}

static inline u8 pokey_clock_events(UzePokeyChip *c,u8 ch,u16 cycles){
    u32 cnt=c->count[ch];
    if((u32)cycles<cnt){
        c->count[ch]=cnt-(u32)cycles;
        return 0;
    }

    /* At 1.79 MHz the DAC advances only about 114 POKEY clocks/sample.
       The old implementation repeatedly subtracted tiny periods here, so a
       period of 4 could loop ~28 times PER CHANNEL PER OUTPUT SAMPLE.  That
       can make the AVR miss double-buffer deadlines, which sounds like the
       whole VGM is slowed/stretched.

       Once period <= rem, both are <= ~114.  Do one cheap 8-bit quotient
       instead.  The common audible case (period > rem) still has no divide. */
    u16 rem=(u16)((u32)cycles-cnt);
    u32 period=c->period[ch];
    u8 events=1;
    if(period<=(u32)rem){
        u8 p8=(u8)period;       /* safe: period <= rem <= cycles (~114) */
        u8 r8=(u8)rem;
        u8 extra=(u8)(r8/p8);
        rem=(u16)(r8-(u8)(extra*p8));
        events=(u8)(events+extra);
    }
    c->count[ch]=period-(u32)rem;
    return events;
}

static inline void pokey_apply_events(UzePokeyChip *c,u8 ch,u8 events){
    u8 ac=c->audc[ch];
    if(ac&AUDC_VOLONLY){pokey_set_out(c,ch,1);return;}

    /* POLY5 gates changes unless NOTPOLY5 bypasses the gate. At DAC-rate
       synthesis we sample the polynomial state once for all events in this
       output sample. */
    if(!(ac&AUDC_NOTPOLY5) && !(c->poly5&1u))return;
    if(ac&AUDC_PURE)pokey_set_out(c,ch,(u8)(c->out[ch]^(events&1u)));
    else if(ac&AUDC_POLY4)pokey_set_out(c,ch,(u8)(c->poly4&1u));
    else if(c->audctl&AUDCTL_POLY9)pokey_set_out(c,ch,(u8)(c->poly9&1u));
    else pokey_set_out(c,ch,(u8)(c->poly17&1u));
}

static inline s16 pokey_chip_step(UzePokeyChip *c,u16 cycles){
    /* Pure-tone music does not use the polynomial generators at all.  This
       matters on AVR: a dual-POKEY VGM such as Atari Tetris/Loginska uses
       joined 16-bit pure tones on both chips, so unconditional LFSR stepping
       was a large amount of completely dead work. */
    if(c->noise_active) pokey_noise_step(c);

    u8 ev0=0,ev2=0;

    /* In 16-bit mode CH1 is the low divider byte for CH2, and CH3 is the low
       divider byte for CH4.  Keep event values in scalars so avr-gcc can hold
       them in registers rather than constructing a four-byte temporary array. */
    if(!(c->joined_low_mask&0x01u)) ev0=pokey_clock_events(c,0,cycles);
    u8 ev1=pokey_clock_events(c,1,cycles);
    if(!(c->joined_low_mask&0x04u)) ev2=pokey_clock_events(c,2,cycles);
    u8 ev3=pokey_clock_events(c,3,cycles);

    if(ev0)pokey_apply_events(c,0,ev0);
    if(ev1)pokey_apply_events(c,1,ev1);
    if(ev2)pokey_apply_events(c,2,ev2);
    if(ev3)pokey_apply_events(c,3,ev3);

    if(ev2 && (c->audctl&AUDCTL_CH1_FILTER))pokey_set_out(c,0,0);
    if(ev3 && (c->audctl&AUDCTL_CH2_FILTER))pokey_set_out(c,1,0);

    return c->mix;
}

static inline u16 pokey_next_cycles(UzePokey *p){
    u16 cycles=p->cycles_base;
    p->sample_accum=(u16)(p->sample_accum+p->cycles_rem);
    if(p->sample_accum>=UZEPOKEY_SAMPLE_RATE){
        p->sample_accum=(u16)(p->sample_accum-UZEPOKEY_SAMPLE_RATE);
        cycles++;
    }
    return cycles;
}

static inline u8 pokey_clip_sample(s16 mix){
    if(mix>127)mix=127;
    if(mix< -128)mix=-128;
    return (u8)(mix+128);
}

void UzePokeyRender(UzePokey *p, u8 *dst, u16 count){
    /* Split mono/dual outside the sample loop so the common hot path has no
       chip-count loop or per-sample chip-count branch. */
    if(p->chip_count==1u){
        UzePokeyChip *c=&p->chip[0];
        for(u16 i=0;i<count;i++)
            dst[i]=pokey_clip_sample(pokey_chip_step(c,pokey_next_cycles(p)));
    }else{
        UzePokeyChip *a=&p->chip[0],*b=&p->chip[1];
        for(u16 i=0;i<count;i++){
            u16 cycles=pokey_next_cycles(p);
            s16 mix=(s16)(pokey_chip_step(a,cycles)+pokey_chip_step(b,cycles));
            dst[i]=pokey_clip_sample((s16)(mix>>1));
        }
    }
}
