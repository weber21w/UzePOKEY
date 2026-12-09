#include "PokeyCache.h"
#include "Pokey6502.h"
#include <string.h>
#include <spiram.h>
#include <petitfatfs/pff.h>
#include <petitfatfs/diskio.h>
#include <avr/io.h>

extern FATFS fs;
extern u8 rcv_spi(void);
#define SD_DESELECT_LOCAL() do{ PORTD |= (1<<6); }while(0)

static u16 rd16(const u8 *p){ return (u16)p[0] | ((u16)p[1]<<8); }
static u32 rd32(const u8 *p){ return (u32)p[0] | ((u32)p[1]<<8) | ((u32)p[2]<<16) | ((u32)p[3]<<24); }
static void wr16(u8 *p,u16 v){ p[0]=(u8)v; p[1]=(u8)(v>>8); }
static void wr32(u8 *p,u32 v){ p[0]=(u8)v; p[1]=(u8)(v>>8); p[2]=(u8)(v>>16); p[3]=(u8)(v>>24); }

static u8 pff_read_exact(u32 off, void *dst_, u16 len){
    u8 *dst=dst_;
    while(len){
        UINT br;
        u16 in=(u16)(off&511UL);
        u16 count=512u-in;
        if(count>len)count=len;
        if(dst==g_uzepokey_workbuf && count<len)return 2;
        if(pf_lseek(off&~511UL)!=FR_OK)return 1;
        if(pf_read(g_uzepokey_workbuf,512,&br)!=FR_OK || br<in+count)return 2;
        while(rcv_spi()!=0xff){}
        SD_DESELECT_LOCAL();
        memmove(dst,g_uzepokey_workbuf+in,count);
        off+=count;dst+=count;len-=count;
    }
    return 0;
}

/* Petit FatFs cannot safely patch arbitrary bytes directly.  Preserve the
 * surrounding sector, exactly as UzeSID's writable cache does. */
static u8 pff_patch(u32 off, const void *src_, u16 len){
#if !PF_USE_WRITE
    (void)off;(void)src_;(void)len; return 1;
#else
    const u8 *src=(const u8*)src_;
    while(len){
        u32 sec=off & ~511UL;
        u16 in=(u16)(off & 511u);
        u16 n=(u16)(512u-in); if(n>len)n=len;
        UINT br,bw;
        /* Aligned full-sector data writes need no read/modify/write.  Besides
           being faster, this is required when src itself is the shared
           g_uzepokey_workbuf sector buffer. */
        if(in==0u && n==512u){
            if(pf_lseek(sec)!=FR_OK) return 2;
            if(pf_write(src,512,&bw)!=FR_OK || bw!=512) return 5;
            if(pf_write(0,0,&bw)!=FR_OK) return 6;
        }else{
            if(pf_lseek(sec)!=FR_OK) return 2;
            if(pf_read(g_uzepokey_workbuf,512,&br)!=FR_OK || br!=512) return 3;
            while(rcv_spi()!=0xff){}
            SD_DESELECT_LOCAL();
            memcpy(g_uzepokey_workbuf+in,src,n);
            if(pf_lseek(sec)!=FR_OK) return 4;
            if(pf_write(g_uzepokey_workbuf,512,&bw)!=FR_OK || bw!=512) return 5;
            if(pf_write(0,0,&bw)!=FR_OK) return 6;
        }
        off+=n;src+=n;len=(u16)(len-n);
    }
    return 0;
#endif
}

static void decode_entry(PokeyCacheEntry *e,const u8 *p){
    e->state=p[0];e->subtune=p[1];e->flags=rd16(p+2);memcpy(e->key,p+4,16);
    e->data_offset=rd32(p+20);e->data_size=rd32(p+24);e->length_ms=rd32(p+28);
    e->clock_hz=rd32(p+32);e->data_crc=rd32(p+36);
}
static void encode_entry(u8 *p,const PokeyCacheEntry *e){
    memset(p,0,UZEPOKEY_CACHE_ENTRY_SIZE);p[0]=e->state;p[1]=e->subtune;wr16(p+2,e->flags);memcpy(p+4,e->key,16);
    wr32(p+20,e->data_offset);wr32(p+24,e->data_size);wr32(p+28,e->length_ms);wr32(p+32,e->clock_hz);wr32(p+36,e->data_crc);
}

u8 PokeyCacheOpen(PokeyCache *c){
    u8 h[32];
    if(pf_open(UZEPOKEY_ROM_FILENAME)!=FR_OK) return 1;
    if(pff_read_exact(UZEPOKEY_CACHE_OFFSET,h,sizeof(h))) return 2;
    if(memcmp(h,"UPKC",4) || h[4]!=1 || h[5]!=UZEPOKEY_CACHE_ENTRY_SIZE || rd16(h+6)!=UZEPOKEY_CACHE_ENTRY_COUNT) return 3;
    c->cache_bytes=rd32(h+8);c->data_offset=rd32(h+12);c->next_data_offset=rd32(h+16);c->live_entries=rd16(h+20);
    if(c->next_data_offset<c->data_offset || c->next_data_offset>c->cache_bytes) return 4;
    return 0;
}

u8 PokeyCacheFind(PokeyCache *c,const u8 key[16],u8 subtune,PokeyCacheEntry *out,u16 *index_out){
    (void)c;
    u8 raw[UZEPOKEY_CACHE_ENTRY_SIZE];
    for(u16 i=0;i<UZEPOKEY_CACHE_ENTRY_COUNT;i++){
        u32 off=UZEPOKEY_CACHE_OFFSET+512UL+(u32)i*UZEPOKEY_CACHE_ENTRY_SIZE;
        if(pff_read_exact(off,raw,sizeof(raw))) return 2;
        if(raw[0]==1 && raw[1]==subtune && memcmp(raw+4,key,16)==0){
            if(out) decode_entry(out,raw);
            if(index_out) *index_out=i;
            return 0;
        }
    }
    return 1;
}

u8 PokeyCacheLoadToSpi(PokeyCache *c,const PokeyCacheEntry *e,u32 spi_base){
    (void)c;
    if(!e || e->state!=1) return 1;
    if(pf_open(UZEPOKEY_ROM_FILENAME)!=FR_OK) return 2;
    u32 src=UZEPOKEY_CACHE_OFFSET+e->data_offset, dst=spi_base, remain=e->data_size;
    while(remain){
        u16 n=(remain>512UL)?512u:(u16)remain;
        if(pff_read_exact(src,g_uzepokey_workbuf,n)) return 3;
        SpiRamWriteFrom((u8)(dst>>16),(u16)dst,g_uzepokey_workbuf,n);
        src+=n;dst+=n;remain-=n;
    }
    return 0;
}

static u32 crc32_spi(u32 addr,u32 size){
    u32 crc=0xffffffffUL;
    while(size){
        u16 n=(size>512UL)?512u:(u16)size;
        SpiRamReadInto((u8)(addr>>16),(u16)addr,g_uzepokey_workbuf,n);
        for(u16 i=0;i<n;i++){
            crc^=g_uzepokey_workbuf[i];
            for(u8 b=0;b<8;b++)crc=(crc>>1)^((crc&1)?0xedb88320UL:0);
        }
        addr+=n;size-=n;
    }
    return crc^0xffffffffUL;
}

u8 PokeyCacheSaveFromSpi(PokeyCache *c,const u8 key[16],u8 subtune,u32 spi_base,u32 size,u32 length_ms,u32 clock_hz){
#if !PF_USE_WRITE
    (void)c;(void)key;(void)subtune;(void)spi_base;(void)size;(void)length_ms;(void)clock_hz;return 1;
#else
    PokeyCacheEntry olde;u16 dummy;
    if(PokeyCacheOpen(c)) return 2;
    if(PokeyCacheFind(c,key,subtune,&olde,&dummy)==0) return 0;
    u16 free_index=0xffff;u8 raw[UZEPOKEY_CACHE_ENTRY_SIZE];
    for(u16 i=0;i<UZEPOKEY_CACHE_ENTRY_COUNT;i++){
        if(pff_read_exact(UZEPOKEY_CACHE_OFFSET+512UL+(u32)i*UZEPOKEY_CACHE_ENTRY_SIZE,raw,sizeof(raw)))return 3;
        if(raw[0]==0){free_index=i;break;}
    }
    if(free_index==0xffff) return 4;
    u32 data=(c->next_data_offset+511UL)&~511UL;
    u32 alloc=(size+511UL)&~511UL;
    if(data+alloc>c->cache_bytes) return 5;

    u32 src=spi_base,off=UZEPOKEY_CACHE_OFFSET+data,remain=size;
    while(remain){
        u16 n=(remain>512UL)?512u:(u16)remain;
        memset(g_uzepokey_workbuf,0,512);
        SpiRamReadInto((u8)(src>>16),(u16)src,g_uzepokey_workbuf,n);
        if(pff_patch(off,g_uzepokey_workbuf,512))return 6;
        src+=n;off+=512;remain-=n;
    }
    PokeyCacheEntry e;memset(&e,0,sizeof(e));e.state=1;e.subtune=subtune;memcpy(e.key,key,16);
    e.data_offset=data;e.data_size=size;e.length_ms=length_ms;e.clock_hz=clock_hz;e.data_crc=crc32_spi(spi_base,size);
    encode_entry(raw,&e);
    if(pff_patch(UZEPOKEY_CACHE_OFFSET+512UL+(u32)free_index*UZEPOKEY_CACHE_ENTRY_SIZE,raw,sizeof(raw)))return 7;

    c->next_data_offset=data+alloc;c->live_entries++;
    u8 h[8];wr32(h,c->next_data_offset);wr16(h+4,c->live_entries);h[6]=h[7]=0;
    if(pff_patch(UZEPOKEY_CACHE_OFFSET+16UL,h,6))return 8;
    return 0;
#endif
}
