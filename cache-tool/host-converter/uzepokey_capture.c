/* Host SAP -> POKEY VGM converter.
 *
 * This links the exact Sap.c and Pokey6502.c used on AVR.  The host only
 * replaces SPI RAM and Petit FatFs with memory/stdio adapters, so bundled
 * cache generation exercises the same 6502 execution and POKEY-write capture
 * path as first-play conversion on the Uzebox.
 */
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <uzebox.h>
#include <spiram.h>
#include <petitfatfs/pff.h>
#include "Sap.h"

#define HOST_SPI_BANKS 255u
#define HOST_SPI_SIZE ((uint32_t)HOST_SPI_BANKS * 65536UL)
#define HOST_VGM_BASE 0x00010000UL

static uint8_t *g_spiram;
static uint32_t g_seq_pos;
static FILE *g_file;
static uint8_t g_workbuf_storage[512];
u8 *g_uzepokey_workbuf = g_workbuf_storage;
FATFS fs;
uint8_t PORTD;

static void die(const char *msg){ fprintf(stderr,"uzepokey_capture: %s\n",msg); exit(2); }
static uint32_t abs_addr(u8 bank,u16 adr){ return ((uint32_t)bank<<16)|adr; }
static void range_check(uint32_t p,uint32_t n){ if(p+n>HOST_SPI_SIZE) die("SPI RAM access out of bounds"); }

u8 SpiRamInitGetSize(void){ return HOST_SPI_BANKS; }
u8 SpiRamReadU8(u8 bank,u16 adr){ uint32_t p=abs_addr(bank,adr);range_check(p,1);return g_spiram[p]; }
void SpiRamWriteU8(u8 bank,u16 adr,u8 v){ uint32_t p=abs_addr(bank,adr);range_check(p,1);g_spiram[p]=v; }
void SpiRamReadInto(u8 bank,u16 adr,void *dst,u16 len){ uint32_t p=abs_addr(bank,adr);range_check(p,len);memcpy(dst,g_spiram+p,len); }
void SpiRamWriteFrom(u8 bank,u16 adr,const void *src,u16 len){ uint32_t p=abs_addr(bank,adr);range_check(p,len);memcpy(g_spiram+p,src,len); }
void SpiRamSeqWriteStart(u8 bank,u16 adr){ g_seq_pos=abs_addr(bank,adr); }
void SpiRamSeqWriteU8(u8 v){ range_check(g_seq_pos,1);g_spiram[g_seq_pos++]=v; }
void SpiRamSeqWriteEnd(void){}
void SpiRamSeqReadStart(u8 bank,u16 adr){ g_seq_pos=abs_addr(bank,adr); }
u8 SpiRamSeqReadU8(void){ range_check(g_seq_pos,1);return g_spiram[g_seq_pos++]; }
void SpiRamSeqReadEnd(void){}

BYTE rcv_spi(void){ return 0xff; }
FRESULT pf_mount(FATFS *f){ (void)f; return FR_OK; }
FRESULT pf_open(const char *path){
    long n;
    if(g_file){ fclose(g_file); g_file=NULL; }
    g_file=fopen(path,"rb"); if(!g_file)return FR_NOT_READY;
    if(fseek(g_file,0,SEEK_END)!=0)return FR_NOT_READY;
    n=ftell(g_file); if(n<0 || (unsigned long)n>UINT32_MAX)return FR_NOT_READY;
    fs.fsize=(uint32_t)n;
    if(fseek(g_file,0,SEEK_SET)!=0)return FR_NOT_READY;
    return FR_OK;
}
FRESULT pf_read(void *dst,UINT len,UINT *br){ size_t n;if(!g_file)return FR_NOT_READY;n=fread(dst,1,len,g_file);*br=(UINT)n;return ferror(g_file)?FR_NOT_READY:FR_OK; }
FRESULT pf_write(const void *src,UINT len,UINT *bw){ (void)src;(void)len;*bw=0;return FR_NOT_READY; }
FRESULT pf_lseek(DWORD pos){ return (!g_file || fseek(g_file,(long)pos,SEEK_SET)!=0)?FR_NOT_READY:FR_OK; }

static unsigned parse_u(const char *s,const char *what){ char *e;unsigned long v;errno=0;v=strtoul(s,&e,0);if(errno||e==s||*e||v>255){fprintf(stderr,"invalid %s: %s\n",what,s);exit(2);}return (unsigned)v; }
static void write_output(const char *path,uint32_t base,uint32_t size){ FILE *f=fopen(path,"wb");if(!f){fprintf(stderr,"cannot create %s: %s\n",path,strerror(errno));exit(2);}if(fwrite(g_spiram+base,1,size,f)!=size){fprintf(stderr,"write failed: %s\n",path);exit(2);}if(fclose(f)!=0)die("output close failed"); }

int main(int argc,char **argv){
    SapInfo info;u8 key[16];u32 size=0,length_ms=0;u8 r;unsigned subtune;
    if(argc!=4){fprintf(stderr,"Usage: %s INPUT.sap SUBTUNE OUTPUT.vgm\n",argv[0]);return 2;}
    subtune=parse_u(argv[2],"subtune");
    g_spiram=(uint8_t*)calloc(1,HOST_SPI_SIZE);if(!g_spiram)die("cannot allocate host SPI RAM");
    r=SapInspect(argv[1],&info,key);if(r!=SAP_OK){fprintf(stderr,"SAP inspect error %u: %s\n",r,argv[1]);return 3;}
    if(subtune>=info.songs){fprintf(stderr,"subtune %u out of range (songs=%u)\n",subtune,info.songs);return 3;}
    r=SapLoadExecutable(argv[1],&info);if(r!=SAP_OK){fprintf(stderr,"SAP load error %u: %s\n",r,argv[1]);return 3;}
    r=SapConvertLoadedToVgm(&info,(u8)subtune,HOST_VGM_BASE,HOST_SPI_SIZE-HOST_VGM_BASE,&size,&length_ms);
    if(r!=SAP_OK){fprintf(stderr,"SAP conversion error %u: %s subtune %u\n",r,argv[1],subtune);return 4;}
    write_output(argv[3],HOST_VGM_BASE,size);
    printf("%s: subtune %u/%u -> %u bytes, %u ms, %s, %s\n",argv[1],subtune+1u,info.songs,(unsigned)size,(unsigned)length_ms,info.ntsc?"NTSC":"PAL",info.stereo?"stereo":"mono");
    if(g_file) fclose(g_file);
    free(g_spiram);
    return 0;
}
