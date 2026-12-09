#ifndef UZEPOKEY_CACHE_H
#define UZEPOKEY_CACHE_H
#include <uzebox.h>

#ifndef UZEPOKEY_CACHE_OFFSET
#define UZEPOKEY_CACHE_OFFSET 61952UL
#endif
#ifndef UZEPOKEY_ROM_FILENAME
#define UZEPOKEY_ROM_FILENAME "UZEPOKEY.UZE"
#endif

#define UZEPOKEY_CACHE_ENTRY_COUNT 256u
#define UZEPOKEY_CACHE_ENTRY_SIZE 40u

typedef struct {
    u8 state;
    u8 subtune;
    u16 flags;
    u8 key[16];
    u32 data_offset;
    u32 data_size;
    u32 length_ms;
    u32 clock_hz;
    u32 data_crc;
} PokeyCacheEntry;

typedef struct {
    u32 cache_bytes;
    u32 data_offset;
    u32 next_data_offset;
    u16 live_entries;
} PokeyCache;

u8 PokeyCacheOpen(PokeyCache *c);
u8 PokeyCacheFind(PokeyCache *c, const u8 key[16], u8 subtune, PokeyCacheEntry *out, u16 *index_out);
u8 PokeyCacheLoadToSpi(PokeyCache *c, const PokeyCacheEntry *e, u32 spi_base);
u8 PokeyCacheSaveFromSpi(PokeyCache *c, const u8 key[16], u8 subtune, u32 spi_base, u32 size, u32 length_ms, u32 clock_hz);

#endif
