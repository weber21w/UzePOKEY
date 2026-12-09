#ifndef UZEPOKEY_SAP_H
#define UZEPOKEY_SAP_H
#include <uzebox.h>

#define SAP_MAX_SUBSONGS 32

typedef struct {
    char type;
    u8 songs;
    u8 defsong;
    u8 stereo;
    u8 ntsc;
    u16 fastplay;
    u16 init;
    u16 player;
    u16 music;
    u32 binary_offset;
    u32 length_ms[SAP_MAX_SUBSONGS];
    char title[32];
    char author[32];
    char date[16];
} SapInfo;

enum {
    SAP_OK=0,
    SAP_ERR_OPEN=1,
    SAP_ERR_FORMAT=2,
    SAP_ERR_TYPE=3,
    SAP_ERR_TRUNCATED=4,
    SAP_ERR_FASTPLAY=5,
    SAP_ERR_VGM_OVERFLOW=6
};

u8 SapInspect(const char *path, SapInfo *info, u8 key[16]);
u8 SapLoadExecutable(const char *path, const SapInfo *info);
u8 SapConvertLoadedToVgm(const SapInfo *info, u8 subsong, u32 temp_base, u32 temp_capacity, u32 *vgm_size, u32 *length_ms);

/* Hooks used by the extracted UzeSID 6502 core. */
u8 UzePokeySapHwRead(u16 adr);
void UzePokeySapHwWrite(u16 adr, u8 value);

#endif
