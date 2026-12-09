#ifndef UZEPOKEY_CACHE_H
#define UZEPOKEY_CACHE_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#ifndef UZEPOKEY_BASE_TYPES_DEFINED
#define UZEPOKEY_BASE_TYPES_DEFINED 1
typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
#endif

#define UZEPOKEY_LIDX_MAGIC 0x5844494cUL /* 'LIDX' */
#define UZEPOKEY_LIDX_REC_INLINE_SINGLE 0x0001U

#define UZEPOKEY_USDC_MAGIC 0x43445355UL /* 'USDC' */
#define UZEPOKEY_USDC_ENTRY_FREE      0
#define UZEPOKEY_USDC_ENTRY_LIVE      1
#define UZEPOKEY_USDC_ENTRY_BUILDING  2
#define UZEPOKEY_USDC_ENTRY_DELETED   3
#define UZEPOKEY_USDC_ENTRY_TYPE_USD  1

#define UZEPOKEY_UZSD_MAGIC 0x44505a55UL /* 'UZPD' */
#define UZEPOKEY_UZSD_VERSION_V3 3
#define UZEPOKEY_UZSD_VERSION_V4 4
#define UZEPOKEY_UZSD_VERSION UZEPOKEY_UZSD_VERSION_V3 /* runtime capture remains v3 */
#define UZEPOKEY_UZSD_INIT_REG_COUNT 32
#define UZEPOKEY_UZSD_HEADER_SIZE 56

/*
 * Playback and raw-SAP capture are mutually exclusive on the AVR.  Keep their
 * transient byte buffers in one shared arena rather than reserving separate
 * storage for both.  160 bytes still amortizes several UZSD ticks per SPI-RAM
 * read while recovering enough SRAM to preserve the 512-byte stack margin.
 */
#ifndef UZEPOKEY_RUNTIME_SCRATCH_SIZE
#define UZEPOKEY_RUNTIME_SCRATCH_SIZE 160u
#endif
extern u8 g_uzepokey_runtime_scratch[UZEPOKEY_RUNTIME_SCRATCH_SIZE];

#define UZEPOKEY_UZSD_OP_SKIP  0x00u
#define UZEPOKEY_UZSD_OP_PAIRS 0x01u
#define UZEPOKEY_UZSD_OP_MASK  0x02u
#define UZEPOKEY_UZSD_OP_END   0xffu

#define UZEPOKEY_UZSD_FLAG_TRUNCATED      0x01u
#define UZEPOKEY_UZSD_FLAG_EVENT_OVERFLOW 0x02u
#define UZEPOKEY_UZSD_FLAG_CAPACITY       0x04u
#define UZEPOKEY_UZSD_FLAG_MASK           0x07u
/* Byte 5 stores tick rate bits 0..7.  The previously reserved upper five
 * bits of byte 7 store bits 8..12, preserving the 49-byte stream header and
 * compatibility with existing 50/60 Hz streams. */
#define UZEPOKEY_UZSD_TICK_HI_SHIFT       3u
#define UZEPOKEY_UZSD_TICK_MAX            8191u

/* UZSD v4 compact event tokens. Legacy SID registers 0..24 occupied the low five bits.
 * Codes 0..6 select a fixed signed delta; code 7 stores an absolute byte.
 * Low-five-bit values 25..31 are reserved for stream control tokens. */
#define UZEPOKEY_UZSD_V4_CTRL_END_TICK 25u
#define UZEPOKEY_UZSD_V4_CTRL_SKIP     26u
#define UZEPOKEY_UZSD_V4_CTRL_END      27u

typedef u8 (*UzepokeyReadAtFn)(void *user, u32 abs_offset, void *dst, u16 len);

typedef struct
{
	void *user;
	UzepokeyReadAtFn read_at;
} UzepokeyReader;

u16 UzepokeyRd16(const u8 *p);
u32 UzepokeyRd24(const u8 *p);
u32 UzepokeyRd32(const u8 *p);
int UzepokeyReadExact(const UzepokeyReader *io, u32 abs_offset, void *dst, u16 len);

#ifdef UZEPOKEY_HAVE_PFF
typedef struct
{
	u8 reserved;
} UzepokeyPffContext;

u8 UzepokeyPffReadAt(void *user, u32 abs_offset, void *dst, u16 len);
void UzepokeyPffInitReader(UzepokeyReader *io, UzepokeyPffContext *ctx);
#endif

typedef struct
{
	u8 reserved;
} UzepokeySpiContext;

u8 UzepokeySpiReadAt(void *user, u32 abs_offset, void *dst, u16 len);
void UzepokeySpiInitReader(UzepokeyReader *io, UzepokeySpiContext *ctx);

typedef struct
{
	u8 magic[4];
	u8 version;
	u8 bucket_bits;
	u16 header_size;
	u32 flags;
	u32 bucket_count;
	u32 record_count;
	u32 bucket_table_offset;
	u32 record_table_offset;
	u32 lengths_blob_offset;
	u32 lengths_blob_size;
	u32 record_size;
	u32 build_unix_time;
	u32 crc32;
	u8 reserved[16];
} UzepokeyLidxHeader;

typedef struct
{
	u8 md5[16];
	u16 subtune_count;
	u16 flags;
	u32 data_or_length;
} UzepokeyLidxRecord;

typedef struct
{
	UzepokeyReader io;
	u32 base_offset;
	u32 next_region_offset;
	UzepokeyLidxHeader header;
} UzepokeyLidx;

u8 UzepokeyLidxOpen(UzepokeyLidx *lidx, const UzepokeyReader *io, u32 base_offset);
u16 UzepokeyLidxBucketFromMd5(const UzepokeyLidx *lidx, const u8 md5[16]);
u8 UzepokeyLidxReadRecord(const UzepokeyLidx *lidx, u32 index, UzepokeyLidxRecord *rec);
u8 UzepokeyLidxFindRecordIndex(const UzepokeyLidx *lidx, const u8 md5[16], u32 *index_out);
u8 UzepokeyLidxGetLengthMs(const UzepokeyLidx *lidx, const u8 md5[16], u16 subtune_index, u32 *length_ms);

typedef struct
{
	u8 magic[4];
	u8 version;
	u8 block_shift;
	u16 dir_entry_size;
	u32 flags;
	u32 cache_bytes;
	u32 dir_entry_count;
	u32 dir_offset;
	u32 bitmap_offset;
	u32 data_offset;
	u32 total_blocks;
	u32 used_blocks;
	u32 next_alloc_hint;
	u32 live_entries;
	u32 crc32;
	u8 reserved[12];
} UzepokeyUsdcHeader;

typedef struct
{
	u8 state;
	u8 type;
	u16 flags;
	u8 md5[16];
	u32 usd_size;
	u32 length_ms;
	u16 subtune_index;
	u16 subtune_count;
	u16 tick_hz;
	u16 reserved0;
	u32 first_block;
	u32 block_count;
	char title[32];
	char author[32];
	char released[16];
	u32 entry_crc;
} UzepokeyUsdcEntry;

typedef struct
{
	UzepokeyReader io;
	u32 base_offset;
	UzepokeyUsdcHeader header;
	u32 block_size;
	u32 bitmap_size;
	u32 data_area_bytes;
} UzepokeyUsdc;

u8 UzepokeyUsdcOpen(UzepokeyUsdc *usdc, const UzepokeyReader *io, u32 base_offset);
u8 UzepokeyUsdcReadEntry(const UzepokeyUsdc *usdc, u32 index, UzepokeyUsdcEntry *entry);
u8 UzepokeyUsdcFindEntryIndex(const UzepokeyUsdc *usdc, const u8 md5[16], u16 subtune_index, u32 *entry_index);
u8 UzepokeyUsdcFindEntry(const UzepokeyUsdc *usdc, const u8 md5[16], u16 subtune_index, UzepokeyUsdcEntry *entry, u32 *entry_index);
u8 UzepokeyUsdcReadData(const UzepokeyUsdc *usdc, u32 first_block, u32 offset_in_usd, void *dst, u16 len);

u8 UzepokeyUsdcWriteHeader(UzepokeyUsdc *usdc);
u8 UzepokeyUsdcWriteEntry(UzepokeyUsdc *usdc, u32 index, const UzepokeyUsdcEntry *entry);
u8 UzepokeyUsdcFindFreeEntry(UzepokeyUsdc *usdc, u32 *index_out);
u8 UzepokeyUsdcFindFreeBlocks(const UzepokeyUsdc *usdc, u32 block_count, u32 *first_block_out);
u8 UzepokeyUsdcCommitBlocks(UzepokeyUsdc *usdc, u32 first_block, u32 block_count);
u8 UzepokeyUsdcWriteData(UzepokeyUsdc *usdc, u32 first_block, u32 offset_in_usd, const void *src, u16 len);

typedef struct
{
	u32 magic;
	u8 version;
	u16 tick_hz;
	u8 subtune_index;
	u8 flags;
	u32 clock_hz;
	u32 song_length_ms;
	u32 total_ticks;
	u32 data_size;
	u8 init_regs[UZEPOKEY_UZSD_INIT_REG_COUNT];
} UzepokeyUzsdHeader;

#if !defined(UZEPOKEY_DIRECT_SID_ONLY) || !(UZEPOKEY_DIRECT_SID_ONLY)
typedef struct
{
	u8 reg[UZEPOKEY_UZSD_INIT_REG_COUNT];
	u8 val[UZEPOKEY_UZSD_INIT_REG_COUNT];
	u8 count;
	u8 ended;
} UzepokeyUzsdTick;
#endif

typedef struct
{
	UzepokeyReader io;
	u32 base_offset;
	u32 total_size;
	UzepokeyUzsdHeader header;
	u32 payload_offset;
	u32 cur_offset;
	u32 data_end;
	u32 ticks_done;
	u32 pending_skip;
	u8 current_regs[UZEPOKEY_UZSD_INIT_REG_COUNT]; /* v4 delta decoder state */
} UzepokeyUzsdStream;

int UzepokeyUzsdOpenFromReader(UzepokeyUzsdStream *st, const UzepokeyReader *io, u32 base_offset, u32 total_size);
int UzepokeyUzsdOpenFromSpi(UzepokeyUzsdStream *st, u32 base_offset, u32 total_size);
int UzepokeyUzsdOpenFromEntry(UzepokeyUzsdStream *st, const UzepokeyUsdc *usdc, const UzepokeyUsdcEntry *entry);
int UzepokeyUzsdRestart(UzepokeyUzsdStream *st);
#if !defined(UZEPOKEY_DIRECT_SID_ONLY) || !(UZEPOKEY_DIRECT_SID_ONLY)
int UzepokeyUzsdNextTick(UzepokeyUzsdStream *st, UzepokeyUzsdTick *tick);
#endif
int UzepokeyUzsdApplyNextTickToSid(UzepokeyUzsdStream *st, void *sink_user, u8 *ended_out);

#ifdef __cplusplus
}
#endif

#endif
