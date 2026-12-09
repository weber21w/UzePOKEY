#ifndef UZEPOKEY_H
#define UZEPOKEY_H

#include <avr/io.h>
#include <stdlib.h>
#include <string.h>
#include <avr/pgmspace.h>
#include <uzebox.h>
#include <spiram.h>
#include <petitfatfs/pffconf.h>
#include <petitfatfs/diskio.h>
#include <petitfatfs/pff.h>
#include "data/tiles.inc"
#include "Pokey.h"
#include "Sap.h"
#include "PokeyCache.h"

extern u8 ram_tiles[];
extern u8 vram[];
extern u8 mix_buf[];
extern u16 joypad1_status_lo,joypad2_status_lo,joypad1_status_hi,joypad2_status_hi;
extern volatile u8 mix_bank;
extern BYTE rcv_spi();

#define SD_SELECT() PORTD &= ~(1<<6)
#define SD_DESELECT() PORTD |= (1<<6)

#define VGM_BASE_ADDR 0x000400UL
#define SAP_TEMP_BASE 0x010000UL
#define POKEY_SR (262U*60U)
#define BUFFER_SIZE 262

#define CONT_BTN_W 16
#define CONT_BAR_X 40
#define CONT_BAR_W (13*CONT_BTN_W)
#define CONT_BTN_H CONT_BTN_W
#define CONT_BAR_Y 0
#define CONT_BAR_H CONT_BTN_H

#define TILE_CURSOR 129
#define TILE_WIN_TLC (TILE_CURSOR+1)
#define TILE_WIN_TRC (TILE_WIN_TLC+1)
#define TILE_WIN_BLC (TILE_WIN_TRC+3)
#define TILE_WIN_BRC (TILE_WIN_BLC+1)
#define TILE_WIN_TBAR (TILE_WIN_TRC+1)
#define TILE_WIN_BBAR (TILE_WIN_TBAR+1)
#define TILE_WIN_LBAR (TILE_WIN_BRC+1)
#define TILE_WIN_RBAR (TILE_WIN_LBAR+1)
#define TILE_WIN_SCRU (TILE_WIN_RBAR+1)
#define TILE_WIN_SCRD (TILE_WIN_SCRU+1)

#define UZENET_EEPROM_ID0 32
#define UZENET_EEPROM_ID1 (UZENET_EEPROM_ID0+1)
#define PTIME_X (SCREEN_TILES_H-9)
#define PTIME_Y 2
#define DEFAULT_COLOR_MASK 0b00000111

#define PS_LOADED 1
#define PS_PLAYING 2
#define PS_STOP 4
#define PS_PAUSE 8
#define PS_SHUFFLE 16
#define PS_DRAWN 32

extern FATFS fs;

static s16 accum_span[BUFFER_SIZE];
static u8 cony=2;
static u32 detected_ram;
static u16 oldpad=0,pad=0;
static u8 play_state=0;
static u8 masterVolume=64;
static u16 total_files=0;
static u8 dirty_sectors=0;
static u8 ptime_min=0,ptime_sec=0,ptime_frame=0;
static u8 g_ff_mul=1;

static const u8 bad_masks[] PROGMEM={
 0,1,2,3,8,9,10,11,16,17,18,19,24,25,26,27,64,65,66,67,72,73,74,75,80,81,82,83,88,89,90,91
};

typedef u8 (*pokey_reader8_t)(u32 abs_addr);
typedef struct{
 u32 vgm_base,vgm_size,data_off,loop_off,eof_off,pos;
 u16 wait_44k,carry_44k;
 u8 paused,looping;
 u16 tempo_q8_8;
 pokey_reader8_t rd8;
} pokey_vgm_t;

static pokey_vgm_t g_pokey_vgm;
static UzePokey g_pokey;
static u32 g_pokey_clock_hz=UZEPOKEY_POKEY_DEFAULT_CLOCK;
static u8 g_pokey_dual=0;

enum{
 VGM_CMD_END=0x66,
 VGM_CMD_DATA_BLOCK=0x67,
 VGM_CMD_WAIT_N_SAMPLES=0x61,
 VGM_CMD_WAIT_735=0x62,
 VGM_CMD_WAIT_882=0x63,
 VGM_CMD_WAIT_SHORT_MIN=0x70,
 VGM_CMD_POKEY_WRITE=0xBB
};
enum{
 OFF_VGM_IDENT=0x00,
 OFF_EOF_REL=0x04,
 OFF_VERSION=0x08,
 OFF_TOTAL_SAMPLES=0x18,
 OFF_LOOP_OFFSET_ABS=0x1c,
 OFF_RATE=0x24,
 OFF_DATA_OFFSET_REL=0x34,
 OFF_POKEY_CLOCK=0xb0
};

#define VGM_CACHE_BYTES 128
typedef struct{u32 base,size,pos;u8 buf_pos,buf_len;u8 buf[VGM_CACHE_BYTES];}vgm_cache_t;
static vgm_cache_t vgmC;


/* Internal UI/player declarations retained from UzePSG. */
static void Intro(void);
static void PlayerInterface(void);
static void DrawWindow(u8 x,u8 y,u8 w,u8 h,const char *title,const char *lb,const char *rb);
static void FileSelectWindow(void);
static u8 LoadDirData(u8 entry,u8 root);
static u8 SpiRamPrintString(u8 x,u8 y,u32 pos,u8 invert,u8 fill);
static void SpiRamWriteStringEntryFlash(u32 pos,const char *s);
static void SpiRamWriteStringEntry(u32 pos,char prefix,char *s);
static u16 SpiRamStringLen(u32 pos);
static void SpiRamCopyStringNoBuffer(u32 dst,u32 src,u8 max);
static void NextDir(char *s);
static void PreviousDir(void);
static u8 IsRootDir(void);
static void UMPrint(u8 x,u8 y,const char *s);
static void UMPrintRam(u8 x,u8 y,char *s);
static void UMPrintChar(u8 x,u8 y,char c);
static void PrintSongTitle(u8 x,u8 y,u8 len);
static void InputDeviceHandler(void);
static void UpdateCursor(u8 ylimit);
static u8 ButtonHit(u8 x,u8 y,u8 w,u8 h);
static void SilenceBuffer(void);
static void spi_read_block(u32 addr,u8 *dst,u16 len);

static void UpdateCurrentTitleFromLoadedVGM(void);
#define SONG_TITLE_VISIBLE_CHARS PLAYER_TITLE_COLUMNS

#endif
