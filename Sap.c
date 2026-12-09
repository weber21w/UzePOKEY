#include "Sap.h"
#include "Pokey6502.h"
#include <string.h>
#include <spiram.h>
#include <petitfatfs/pff.h>
#include <petitfatfs/diskio.h>
#include <avr/io.h>

extern FATFS fs;
extern u8 rcv_spi(void);
#define SD_DESELECT_LOCAL() do{ PORTD |= (1<<6); }while(0)

#define SAP_PAL_CLOCK  1773447UL
#define SAP_NTSC_CLOCK 1789772UL
#define SAP_DEFAULT_MS 180000UL
#define SAP_VGM_HEADER 0x100UL

static const SapInfo *g_hw_info;
static u32 g_capture_base, g_capture_pos, g_capture_cap;
static u8 g_capture_enabled, g_capture_overflow;
static u32 g_random = 0x1ffffUL;
static u8 g_pokey_shadow[2][16];
static u16 g_pokey_shadow_valid[2];

static u8 pff_read_some(void *dst,u16 len,u16 *got){
    UINT br=0; FRESULT r=pf_read(dst,len,&br); while(rcv_spi()!=0xff); SD_DESELECT_LOCAL();
    *got=(u16)br; return (r==FR_OK)?0:1;
}
static u8 pff_read_exact(void *dst,u16 len){ u16 got; return pff_read_some(dst,len,&got) || got!=len; }

static u32 crc32_update(u32 crc,const u8 *p,u16 n){
    while(n--){crc^=*p++;for(u8 b=0;b<8;b++)crc=(crc>>1)^((crc&1)?0xedb88320UL:0);}
    return crc;
}

static u8 sap_fingerprint(const char *path,u8 key[16]){
    if(pf_open(path)!=FR_OK)return 0;
    u32 crc=0xffffffffUL;u8 buf[64];u16 n;
    do{if(pff_read_some(buf,sizeof(buf),&n))return 0;crc=crc32_update(crc,buf,n);}while(n);
    crc^=0xffffffffUL;u32 size=fs.fsize;
    key[0]=(u8)crc;key[1]=(u8)(crc>>8);key[2]=(u8)(crc>>16);key[3]=(u8)(crc>>24);
    key[4]=(u8)size;key[5]=(u8)(size>>8);key[6]=(u8)(size>>16);key[7]=(u8)(size>>24);
    /* A second mixed half makes accidental key collisions less likely without
       carrying MD5 code solely for the cache. */
    u32 m=crc ^ (size*2654435761UL) ^ 0x53415031UL;
    for(u8 i=0;i<8;i++){m^=m<<13;m^=m>>17;m^=m<<5;key[8+i]=(u8)(m>>(8*(i&3)));}
    return 1;
}

static u16 parse_dec(const char *s){u16 v=0;while(*s>='0'&&*s<='9'){v=(u16)(v*10u+(u8)(*s-'0'));s++;}return v;}
static u16 parse_hex(const char *s){u16 v=0;for(;;s++){u8 c=(u8)*s,n;if(c>='0'&&c<='9')n=(u8)(c-'0');else if(c>='A'&&c<='F')n=(u8)(c-'A'+10);else if(c>='a'&&c<='f')n=(u8)(c-'a'+10);else break;v=(u16)((v<<4)|n);}return v;}
static u32 parse_time_ms(const char *s){
    u16 min=parse_dec(s);while(*s&&*s!=':')s++;if(*s==':')s++;
    u16 sec=parse_dec(s);while(*s>='0'&&*s<='9')s++;
    u16 ms=0;if(*s=='.'){s++;u16 scale=100;while(scale&&*s>='0'&&*s<='9'){ms=(u16)(ms+(u16)(*s-'0')*scale);scale/=10;s++;}}
    return (u32)min*60000UL+(u32)sec*1000UL+ms;
}
static void copy_quoted(char *dst,u8 cap,const char *s){
    u8 i=0;
    if(*s=='\"') s++;
    while(*s&&*s!='\"'&&(u16)i+1u<(u16)cap) dst[i++]=*s++;
    dst[i]=0;
}

static void parse_line(SapInfo *i,char *line,u8 *time_index){
    char *arg=strchr(line,' ');if(arg){*arg++=0;while(*arg==' ')arg++;}else arg=line+strlen(line);
    if(!strcmp(line,"AUTHOR"))copy_quoted(i->author,sizeof(i->author),arg);
    else if(!strcmp(line,"NAME"))copy_quoted(i->title,sizeof(i->title),arg);
    else if(!strcmp(line,"DATE"))copy_quoted(i->date,sizeof(i->date),arg);
    else if(!strcmp(line,"TYPE"))i->type=*arg;
    else if(!strcmp(line,"SONGS")){u16 v=parse_dec(arg);i->songs=(v>255)?255:(u8)v;}
    else if(!strcmp(line,"DEFSONG")){u16 v=parse_dec(arg);i->defsong=(v>255)?255:(u8)v;}
    else if(!strcmp(line,"FASTPLAY"))i->fastplay=parse_dec(arg);
    else if(!strcmp(line,"INIT"))i->init=parse_hex(arg);
    else if(!strcmp(line,"PLAYER"))i->player=parse_hex(arg);
    else if(!strcmp(line,"MUSIC"))i->music=parse_hex(arg);
    else if(!strcmp(line,"STEREO"))i->stereo=1;
    else if(!strcmp(line,"NTSC"))i->ntsc=1;
    else if(!strcmp(line,"TIME") && *time_index<SAP_MAX_SUBSONGS)i->length_ms[(*time_index)++]=parse_time_ms(arg);
}

static u8 parse_header(const char *path,SapInfo *info){
    if(pf_open(path)!=FR_OK)return SAP_ERR_OPEN;
    memset(info,0,sizeof(*info));info->songs=1;
    char line[128];u8 llen=0,timei=0,first=1;u32 off=0;u8 chunk[64];u16 n;
    for(;;){
        if(pff_read_some(chunk,sizeof(chunk),&n))return SAP_ERR_TRUNCATED;
        if(!n)return SAP_ERR_FORMAT;
        for(u16 j=0;j<n;j++,off++){
            u8 c=chunk[j];
            if(c==0xff){info->binary_offset=off;goto HEADER_DONE;}
            if(c=='\n'){
                if(llen && line[llen-1]=='\r') llen--;
                line[llen]=0;
                if(first){if(strcmp(line,"SAP"))return SAP_ERR_FORMAT;first=0;}else parse_line(info,line,&timei);
                llen=0;
            }else if((u16)llen+1u<(u16)sizeof(line)) line[llen++]=(char)c;
        }
    }
HEADER_DONE:
    if(first || (info->type!='B'&&info->type!='C'))return SAP_ERR_TYPE;
    if(!info->fastplay)info->fastplay=info->ntsc?262u:312u;
    if(info->fastplay>800u)return SAP_ERR_FASTPLAY;
    if(info->defsong>=info->songs)info->defsong=0;
    return SAP_OK;
}

static u8 read_u16_file(u16 *v,u32 *pos){
    u8 b[2];if(pff_read_exact(b,2))return 1;*pos+=2;*v=(u16)b[0]|((u16)b[1]<<8);return 0;
}

static u8 load_blocks(const char *path,const SapInfo *info){
    if(pf_open(path)!=FR_OK)return SAP_ERR_OPEN;
    if(pf_lseek(info->binary_offset)!=FR_OK)return SAP_ERR_TRUNCATED;
    MemoryClear();u32 pos=info->binary_offset;u16 marker,start,end;u8 buf[64];
    if(read_u16_file(&marker,&pos) || marker!=0xffffu)return SAP_ERR_FORMAT;
    while(pos<fs.fsize){
        if(read_u16_file(&start,&pos))return SAP_ERR_TRUNCATED;
        if(start==0xffffu){
            if(pos>=fs.fsize)break;
            if(read_u16_file(&start,&pos))return SAP_ERR_TRUNCATED;
        }
        if(read_u16_file(&end,&pos))return SAP_ERR_TRUNCATED;
        if(end<start)return SAP_ERR_FORMAT;
        u32 remain=(u32)end-(u32)start+1UL;u16 adr=start;
        while(remain){
            u16 want=(remain>sizeof(buf))?sizeof(buf):(u16)remain;
            if(pff_read_exact(buf,want))return SAP_ERR_TRUNCATED;
            pos+=want;CPUPokeBlock(adr,buf,want);adr=(u16)(adr+want);remain-=want;
        }
    }
    return SAP_OK;
}

u8 SapInspect(const char *path,SapInfo *info,u8 key[16]){
    if(!sap_fingerprint(path,key))return SAP_ERR_OPEN;
    return parse_header(path,info);
}

u8 SapLoadExecutable(const char *path,const SapInfo *info){
    return load_blocks(path,info);
}

static void emit8(u8 v){
    if(g_capture_pos>=g_capture_cap){g_capture_overflow=1;return;}
    SpiRamWriteU8((u8)((g_capture_base+g_capture_pos)>>16),(u16)(g_capture_base+g_capture_pos),v);g_capture_pos++;
}
static void emit_wait(u16 w){emit8(0x61);emit8((u8)w);emit8((u8)(w>>8));}

u8 UzePokeySapHwRead(u16 adr){
    if((adr&0xff00u)==0xd200u){
        u8 reg=(u8)(adr&0x0f);if(reg==0x0a){g_random=(g_random>>1)|(((g_random^(g_random>>5))&1UL)<<16);return (u8)g_random;}return 0xff;
    }
    if((adr&0xff00u)==0xd000u){if((adr&0x1fu)==0x14u)return (g_hw_info&&g_hw_info->ntsc)?0x0f:0x01;if((adr&0x1fu)==0x1fu)return 0x07;return CPUPeekByte(adr);}
    if((adr&0xff00u)==0xd400u){if((adr&0x0fu)==0x0bu)return 0;return CPUPeekByte(adr);}
    return CPUPeekByte(adr);
}

void UzePokeySapHwWrite(u16 adr,u8 value){
    if((adr&0xff00u)==0xd200u){
        if(g_capture_enabled){
            u8 chip=(g_hw_info&&g_hw_info->stereo&&(adr&0x10u))?1u:0u;
            u8 reg=(u8)(adr&0x0fu);
            /* The runtime synthesizer only needs the audio registers. Repeated
               AUDF/AUDC/AUDCTL/SKCTL values are redundant and many SAP
               players rewrite them every tick, so suppress those to keep the
               cached VGM practical on 128K SPI RAM. STIMER is never folded:
               repeated writes deliberately restart the channel dividers. */
            if(reg<=9u || reg==15u){
                u16 bit=(u16)1u<<reg;
                u8 side_effect=(reg==9u);
                if(side_effect || !(g_pokey_shadow_valid[chip]&bit) || g_pokey_shadow[chip][reg]!=value){
                    emit8(0xbb);emit8((u8)(reg|(chip?0x80u:0u)));emit8(value);
                    g_pokey_shadow[chip][reg]=value;g_pokey_shadow_valid[chip]|=bit;
                }
            }
        }
        return;
    }
    /* WSYNC/GTIA writes are accepted for compatibility but are not audio VGM
       events in the initial B/C converter. */
    if((adr&0xff00u)==0xd000u||(adr&0xff00u)==0xd400u)return;
    CPUPokeByte(adr,value);
}

static void write_vgm_header(u32 base,u32 size,u32 total_samples,u32 clock,u8 stereo){
    memset(g_uzepokey_workbuf,0,256);
    u8 *h=g_uzepokey_workbuf;h[0]='V';h[1]='g';h[2]='m';h[3]=' ';
#define W32(o,v) do{u32 _v=(v);h[o]=(u8)_v;h[o+1]=(u8)(_v>>8);h[o+2]=(u8)(_v>>16);h[o+3]=(u8)(_v>>24);}while(0)
    W32(0x04,size-4UL);W32(0x08,0x00000161UL);W32(0x18,total_samples);W32(0x34,0x100UL-0x34UL);W32(0xb0,clock|(stereo?0x40000000UL:0));
#undef W32
    SpiRamWriteFrom((u8)(base>>16),(u16)base,h,256);
}

u8 SapConvertLoadedToVgm(const SapInfo *info,u8 subsong,u32 temp_base,u32 temp_capacity,u32 *vgm_size,u32 *length_ms){
    if(!info||temp_capacity<=SAP_VGM_HEADER+4)return SAP_ERR_VGM_OVERFLOW;
    if(subsong>=info->songs)subsong=info->defsong;
    u32 clock=info->ntsc?SAP_NTSC_CLOCK:SAP_PAL_CLOCK;
    u32 target_ms=(subsong<SAP_MAX_SUBSONGS&&info->length_ms[subsong])?info->length_ms[subsong]:SAP_DEFAULT_MS;
    u32 target_samples=(target_ms/10UL)*441UL + ((target_ms%10UL)*441UL)/10UL;
    u32 wait_num=5027400UL*(u32)info->fastplay; /* 44100 * 114 * FASTPLAY; <=32-bit for supported <=800 */
    u32 wait_rem=0,total=0;

    g_hw_info=info;g_capture_base=temp_base;g_capture_pos=SAP_VGM_HEADER;g_capture_cap=temp_capacity;g_capture_overflow=0;g_capture_enabled=1;g_random=0x1ffffUL;
    memset(g_pokey_shadow,0,sizeof(g_pokey_shadow));g_pokey_shadow_valid[0]=g_pokey_shadow_valid[1]=0;

    /* Required SAP power-on POKEY state is already represented by a reset VGM
       POKEY. The init writes below are captured in-order. */
    if(info->type=='B')CPUExecute(info->init,subsong,0,0,1000000UL);
    else if(info->type=='C'){
        CPUExecute((u16)(info->player+3u),0x70,(u8)info->music,(u8)(info->music>>8),1000000UL);
        CPUExecute((u16)(info->player+3u),0x00,subsong,0,1000000UL);
    }else{g_capture_enabled=0;return SAP_ERR_TYPE;}

    u16 play=(info->type=='C')?(u16)(info->player+6u):info->player;
    while(total<target_samples && !g_capture_overflow){
        /* SAP initializes first, then calls PLAYER every FASTPLAY scanlines.
           Preserve the init-written POKEY state for the first interval rather
           than calling PLAYER immediately at t=0. */
        wait_rem+=wait_num;
        u32 w=wait_rem/clock;wait_rem%=clock;
        if(w==0)w=1;
        if(w>target_samples-total)w=target_samples-total;
        while(w>65535UL){emit_wait(65535u);total+=65535UL;w-=65535UL;}
        if(w){emit_wait((u16)w);total+=w;}
        if(total<target_samples && !g_capture_overflow)CPUExecute(play,0,0,0,250000UL);
    }
    emit8(0x66);g_capture_enabled=0;
    if(g_capture_overflow)return SAP_ERR_VGM_OVERFLOW;
    write_vgm_header(temp_base,g_capture_pos,total,clock,info->stereo);
    if(vgm_size) *vgm_size=g_capture_pos;
    if(length_ms) *length_ms=(total*10UL)/441UL;
    return SAP_OK;
}
