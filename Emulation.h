#ifndef UZEPOKEY_EMULATION_H
#define UZEPOKEY_EMULATION_H

#include <stdint.h>
#include "Cache.h"

#ifdef __cplusplus
extern "C" {
#endif

#ifndef UZEPOKEY_BASE_TYPES_DEFINED
#define UZEPOKEY_BASE_TYPES_DEFINED 1
typedef uint8_t  u8;
typedef uint16_t u16;
typedef uint32_t u32;
#endif
#ifndef UZEPOKEY_SIGNED_BASE_TYPES_DEFINED
#define UZEPOKEY_SIGNED_BASE_TYPES_DEFINED 1
typedef int8_t   s8;
typedef int16_t  s16;
typedef int32_t  s32;
#endif
#ifndef UZEPOKEY_64_TYPES_DEFINED
#define UZEPOKEY_64_TYPES_DEFINED 1
typedef uint64_t u64;
#endif
#ifndef CYCLE_T_DEFINED
#define CYCLE_T_DEFINED 1
typedef u32 cycle_t;
#endif

#ifndef POKEY_PAL_CLOCK_HZ
#define POKEY_PAL_CLOCK_HZ 1773447UL
#endif
#ifndef POKEY_NTSC_CLOCK_HZ
#define POKEY_NTSC_CLOCK_HZ 1789773UL
#endif

#define RAM_SIZE ((u32)0x10000UL)

enum
{
	UZEPOKEY_SAP_ERROR_NONE = 0,
	UZEPOKEY_SAP_ERROR_INVALID = 1,
	UZEPOKEY_SAP_ERROR_TRUNCATED = 2,
	UZEPOKEY_SAP_ERROR_TOO_LARGE = 3,
	UZEPOKEY_SAP_ERROR_UNSUPPORTED_TYPE = 4
};

/* Compatibility names retained while the inherited UzeSID UI is being
 * renamed.  They map to SAP errors, not PSID errors. */
#define UZEPOKEY_PSID_ERROR_NONE UZEPOKEY_SAP_ERROR_NONE
#define UZEPOKEY_PSID_ERROR_INVALID UZEPOKEY_SAP_ERROR_INVALID
#define UZEPOKEY_PSID_ERROR_TRUNCATED UZEPOKEY_SAP_ERROR_TRUNCATED
#define UZEPOKEY_PSID_ERROR_TOO_LARGE UZEPOKEY_SAP_ERROR_TOO_LARGE


void CPUInit(void);
void CPUExit(void);
void CPUExecute(u16 startadr, u8 init_ra, u8 init_rx, u8 init_ry, cycle_t max_cycles);

void MemoryInit(void);
void MemoryExit(void);
void MemoryClear(void);

u8 CPUPeekByte(u16 adr);
void CPUPokeByte(u16 adr, u8 byte);
void CPUPokeBlock(u16 adr, const u8 *src, u16 len);

void cia_tl_write(u8 byte);
void cia_th_write(u8 byte);
u32 sid_read(u32 adr, cycle_t now);
void sid_write(u32 adr, u32 byte, cycle_t now, u8 rmw);
void SIDReset(cycle_t now);
void UzePOKEY_CopyRegs(u8 *dst, u8 count);


extern int number_of_songs;
extern int current_song;
extern u16 play_adr;
extern cycle_t cycles_per_second;
extern u16 cia_timer;

int UzepokeyParseMd5Hex(const char *hex, u8 md5[16]);

extern u8 g_uzepokey_capture_enabled;
/* Capture preserves ordered POKEY register transitions within each player tick.
 * Repeated control-register writes (for example gate off/on) are musically
 * significant and must not be collapsed to one final value. */
void UzepokeyCaptureNoteWrite(u8 reg, u8 val);
extern u8 g_uzepokey_workbuf[512];
extern u8 g_uzepokey_sap_loaded;
extern u8 g_uzepokey_sap_error;
extern u16 g_uzepokey_init_adr;
extern u16 g_uzepokey_music_adr;
extern u16 g_uzepokey_fastplay;
extern u8 g_uzepokey_sap_type;
extern u8 g_uzepokey_sap_ntsc;
extern u8 g_uzepokey_sap_stereo;

/* Transitional aliases for the inherited player shell. */
#define g_uzepokey_psid_loaded g_uzepokey_sap_loaded
#define g_uzepokey_psid_error g_uzepokey_sap_error

void EmulationUpdatePlayAdr(void);
u8 IsSAPLoaded(void);
u8 IsPSIDLoaded(void);
void SelectSong(u8 num);
#define UZEPOKEY_SAP_SCRATCH_SIZE 0x7c
#define UZEPOKEY_PSID_SCRATCH_SIZE UZEPOKEY_SAP_SCRATCH_SIZE
u8 LoadSAPFilePff(const char *file, u8 md5_out[16], UzepokeyUsdcEntry *scratch_entry, s16 requested_song);
u8 LoadPSIDFilePff(const char *file, u8 md5_out[16], UzepokeyUsdcEntry *scratch_entry, s16 requested_song);
u8 UzepokeyCaptureCurrentSongToSpi(u32 temp_ofs, u32 temp_capacity, u32 song_length_ms, u32 *out_total_size, u32 *out_song_length_ms, u16 *out_tick_hz);

#ifdef __cplusplus
}
#endif

#endif
