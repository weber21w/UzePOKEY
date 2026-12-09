#include "UzePOKEY.h"
#include "player_config.h"
#include "player_common/player_network_adapter.h"
#include "player_common/vgm_metadata.h"
#include "player_common/title_scroll.h"

static u8 song_title_len, song_title_scroll, song_title_hold, song_title_tick;

#include "Pokey6502.h"

FATFS fs;

/* The 524-byte UI scratch buffer is idle during SAP CPU emulation.  Reuse its
 * first 512 bytes as the 6502 block cache and as the writable-cache sector
 * buffer instead of spending another 512 bytes of AVR SRAM. */
u8 *g_uzepokey_workbuf = (u8 *)accum_span;

/* Keep the relatively large SAP/cache descriptors out of the 512-byte AVR
 * stack while CPUExecute() is active. */
static SapInfo g_sap_info;
static u8 g_sap_key[16];
static PokeyCache g_sap_cache;
static PokeyCacheEntry g_sap_entry;

/* Build-time SAPs are represented by a small filename -> cache-key index in
 * flash, just like UzeSID's prebuilt SID browser rows.  The actual generated
 * VGM remains in the appended UPKC dependency; this table only makes cached
 * songs discoverable when the original .SAP is not present on the SD card. */
typedef struct {
    char name[32];
    u8 key[16];
    u8 songs;
    u8 defsong;
} UzePokeyPrebuiltInfo;

#include "db-tool/prebuilt_saps.inc"
#ifndef UZEPOKEY_PREBUILT_COUNT
#define UZEPOKEY_PREBUILT_COUNT 0u
#endif

static u8 FindPrebuilt(const char *name,u8 key[16],u8 *songs,u8 *defsong){
#if UZEPOKEY_PREBUILT_COUNT > 0
    if(!name)return 0;
    for(u16 n=0;n<(u16)UZEPOKEY_PREBUILT_COUNT;n++){
        u8 matched=1;
        for(u8 i=0;i<32u;i++){
            char a=name[i];
            char b=(char)pgm_read_byte(&g_prebuilt_saps[n].name[i]);
            if(a>='a'&&a<='z')a=(char)(a-32);
            if(b>='a'&&b<='z')b=(char)(b-32);
            if(a!=b){matched=0;break;}
            if(a==0)break;
        }
        if(matched){
            if(key)for(u8 i=0;i<16u;i++)key[i]=pgm_read_byte(&g_prebuilt_saps[n].key[i]);
            if(songs)*songs=pgm_read_byte(&g_prebuilt_saps[n].songs);
            if(defsong)*defsong=pgm_read_byte(&g_prebuilt_saps[n].defsong);
            return 1;
        }
    }
#else
    (void)name;(void)key;(void)songs;(void)defsong;
#endif
    return 0;
}

static void CopyPrebuiltName(u16 index,char *dst){
#if UZEPOKEY_PREBUILT_COUNT > 0
    for(u8 i=0;i<31u;i++){
        dst[i]=(char)pgm_read_byte(&g_prebuilt_saps[index].name[i]);
        if(dst[i]==0){for(u8 j=(u8)(i+1u);j<32u;j++)dst[j]=0;return;}
    }
    dst[31]=0;
#else
    (void)index;if(dst)dst[0]=0;
#endif
}

static void SilenceBuffer(void){
	for(u16 i=0;i<262u*2u;i++)
		mix_buf[i]=0x80;
}


static u8 pokey_spi_read8(u32 abs_addr){
	return SpiRamReadU8((u8)(abs_addr>>16), (u16)(abs_addr&0xFFFF));
}


static void spi_read_block(u32 addr, u8 *dst, u16 len){
	while(len){
		u8  bank = (u8)(addr>>16);
		u16 off  = (u16)(addr&0xFFFF);
		u32 room = 0x10000UL - (u32)off;
		u16 chunk= (u16)((room < len) ? room : len);
		SpiRamReadInto(bank, off, dst, chunk);
		addr += chunk; dst += chunk; len -= chunk;
	}
}


static void vgm_cache_init(u32 base_addr, u32 file_size){
	vgmC.base = base_addr;
	vgmC.size = file_size;
	vgmC.pos = 0;
	vgmC.buf_pos = 0;
	vgmC.buf_len = 0;
}


static void vgm_seek(u32 abs_off){
	if(abs_off >= vgmC.size)
		abs_off = vgmC.size ? (vgmC.size-1) : 0;
	vgmC.pos = abs_off;
	vgmC.buf_pos = 0;
	vgmC.buf_len = 0;
}


static inline u8 vgm_getc(){
	/* Playback is overwhelmingly sequential.  Keep a simple byte cursor in
	 * the 128-byte SPI window instead of doing 32-bit range arithmetic for
	 * every VGM command byte.  Any seek invalidates the window. */
	if(vgmC.buf_pos>=vgmC.buf_len){
		u32 remain=vgmC.size-vgmC.pos;
		u16 want=(u16)(remain>VGM_CACHE_BYTES?VGM_CACHE_BYTES:remain);
		if(!want)want=1;
		spi_read_block(vgmC.base+vgmC.pos,vgmC.buf,want);
		vgmC.buf_pos=0;
		vgmC.buf_len=(u8)want;
	}
	u8 b=vgmC.buf[vgmC.buf_pos++];
	vgmC.pos++;
	return b;
}


void _pokey_defaults(pokey_vgm_t *s){
	memset(s,0,sizeof(*s));
	s->tempo_q8_8 = 0x0100;
	s->rd8        = pokey_spi_read8;
}


static inline u8  _rd8(pokey_vgm_t* s, u32 abs){
	return s->rd8? s->rd8(abs):0;
}


static inline u32 _rd32(pokey_vgm_t* s, u32 abs){
	u32 b0 = _rd8(s,abs+0), b1 = _rd8(s,abs+1), b2 = _rd8(s,abs+2), b3 = _rd8(s,abs+3);
	return b0 | (b1<<8) | (b2<<16) | (b3<<24);
}


void pokey_vgm_pause(u8 on){
	g_pokey_vgm.paused = on ? 1 : 0;
}


void pokey_vgm_set_ff_mul(u8 mul){
	g_ff_mul = mul ? mul : 1;
}


void pokey_vgm_init_from_header(pokey_vgm_t *s, u32 vgm_base, u32 vgm_size){
	_pokey_defaults(s);
	s->vgm_base=vgm_base;s->vgm_size=vgm_size;
	u32 eof_rel=_rd32(s,vgm_base+OFF_EOF_REL);
	s->eof_off=eof_rel?(0x04UL+eof_rel):vgm_size;
	u32 data_rel=_rd32(s,vgm_base+OFF_DATA_OFFSET_REL);
	s->data_off=data_rel?(0x34UL+data_rel):0x40UL;
	u32 loop_rel=_rd32(s,vgm_base+OFF_LOOP_OFFSET_ABS);
	s->loop_off=loop_rel?(0x1cUL+loop_rel):0;
	s->looping=(s->loop_off!=0);s->pos=s->data_off;
	u32 pc=_rd32(s,vgm_base+OFF_POKEY_CLOCK);
	g_pokey_dual=(pc&0x40000000UL)?1:0;
	g_pokey_clock_hz=pc&0x3fffffffUL;if(!g_pokey_clock_hz)g_pokey_clock_hz=UZEPOKEY_POKEY_DEFAULT_CLOCK;
	UzePokeyInit(&g_pokey,g_pokey_clock_hz,g_pokey_dual?2:1);
}

static inline void _pokey_vgm_seek(pokey_vgm_t *s, u32 rel_off){
	if(rel_off >= s->vgm_size)
		rel_off = s->vgm_size ? (s->vgm_size - 1) : 0;
	vgm_seek(rel_off);
	s->pos = rel_off;
}


static inline u8 _pokey_vgm_getc(pokey_vgm_t *s){
	u8 b = vgm_getc();
	s->pos = vgmC.pos;
	return b;
}


static inline u16 _pokey_vgm_get16(pokey_vgm_t *s){
	u16 lo = _pokey_vgm_getc(s);
	return (u16)(lo | ((u16)_pokey_vgm_getc(s)<<8));
}


static inline u32 _pokey_vgm_get32(pokey_vgm_t *s){
	u32 b0 = _pokey_vgm_getc(s), b1 = _pokey_vgm_getc(s), b2 = _pokey_vgm_getc(s), b3 = _pokey_vgm_getc(s);
	return b0 | (b1<<8) | (b2<<16) | (b3<<24);
}


static inline u8 _pokey_apply_wait(pokey_vgm_t *s, u16 w44){
	/* VGM waits are in 44.1-kHz units.  Preserve sub-DAC-sample waits in
	 * carry_44k instead of rounding every command up to one 15.72-kHz
	 * sample.  Sample-accurate VGM files often contain many 0x70..0x7f
	 * short waits; forcing each one to a sample both stretches local timing
	 * and adds jitter/distortion. */
	u32 scaled = ((u32)w44 * (u32)s->tempo_q8_8) >> 8;
	u32 num    = s->carry_44k + scaled * (u32)POKEY_SR;
	u16 n      = (u16)(num / 44100u);
	s->carry_44k = (u16)(num % 44100u);
	s->wait_44k = n;
	return (u8)(n != 0);
}


static u8 _pokey_parse_until_wait(pokey_vgm_t *s){
	for(;;){
		if(s->pos>=s->eof_off){if(s->looping&&s->loop_off){_pokey_vgm_seek(s,s->loop_off);continue;}s->paused=1;return 0;}
		u8 c=_pokey_vgm_getc(s);
		if(c==VGM_CMD_WAIT_N_SAMPLES){if(_pokey_apply_wait(s,_pokey_vgm_get16(s)))return 1;continue;}
		if(c==VGM_CMD_WAIT_735){if(_pokey_apply_wait(s,735))return 1;continue;}
		if(c==VGM_CMD_WAIT_882){if(_pokey_apply_wait(s,882))return 1;continue;}
		if(c>=VGM_CMD_WAIT_SHORT_MIN&&c<=0x7f){if(_pokey_apply_wait(s,(u16)((c&15u)+1u)))return 1;continue;}
		if(c==VGM_CMD_END){if(s->looping&&s->loop_off){_pokey_vgm_seek(s,s->loop_off);continue;}s->paused=1;return 0;}
		if(c==VGM_CMD_DATA_BLOCK){(void)_pokey_vgm_getc(s);(void)_pokey_vgm_getc(s);u32 n=_pokey_vgm_get32(s);_pokey_vgm_seek(s,s->pos+n);continue;}
		if(c==VGM_CMD_POKEY_WRITE){u8 a=_pokey_vgm_getc(s),v=_pokey_vgm_getc(s);UzePokeyWrite(&g_pokey,(a&0x80u)?1u:0u,(u8)(a&0x0fu),v);continue;}
		/* Skip known fixed-size writes for chips UzePOKEY does not synthesize. */
		if((c>=0x51&&c<=0x5f)||(c>=0xa0&&c<=0xaf)||(c>=0xb0&&c<=0xbf)){_pokey_vgm_seek(s,s->pos+2);continue;}
		if(c>=0xc0&&c<=0xcf){_pokey_vgm_seek(s,s->pos+3);continue;}
	}
}

static void pokey_vgm_mix_frame(u8 *dst_262){
	pokey_vgm_t *s=&g_pokey_vgm;
	if(s->paused){for(u16 i=0;i<262;i++)dst_262[i]=0x80;return;}
	u16 remain=262;
	while(remain){
		if(!s->wait_44k){if(!_pokey_parse_until_wait(s)){u8 *p=dst_262+(262-remain);for(u16 i=0;i<remain;i++)p[i]=0x80;return;}}
		u16 chunk=s->wait_44k/g_ff_mul;if(!chunk)chunk=1;if(chunk>remain)chunk=remain;
		UzePokeyRender(&g_pokey,dst_262+(262-remain),chunk);
		u32 sub=(u32)chunk*g_ff_mul;s->wait_44k=(s->wait_44k>sub)?(u16)(s->wait_44k-sub):0;remain-=chunk;
	}
}

static void setup_loaded_vgm(u32 size){
    vgm_cache_init(VGM_BASE_ADDR,size);
}

static void spiram_copy(u32 dst,u32 src,u32 len){
    u8 *buf=(u8*)accum_span;
    while(len){
        u16 n=(len>128UL)?128u:(u16)len;
        spi_read_block(src,buf,n);
        SpiRamWriteFrom((u8)(dst>>16),(u16)dst,buf,n);
        dst+=n;src+=n;len-=n;
    }
}

static u8 path_is_sap(const char *p){
    while(*p){
        if(p[0]=='.' && (p[1]=='S'||p[1]=='s') && (p[2]=='A'||p[2]=='a') && (p[3]=='P'||p[3]=='p') && p[4]==0)return 1;
        p++;
    }
    return 0;
}

static FRESULT load_sap_vgm(void){
    char *path=(char *)accum_span;
    u8 subtune=0,songs=0,prebuilt=0;
    SpiRamReadInto(0,0,(u8*)path,64);path[63]=0;

    /* A bundled SAP may not exist on the SD card at all.  Resolve its cache
       key from the generated browser index before attempting SapInspect(). */
    prebuilt=FindPrebuilt(path,g_sap_key,&songs,&subtune);
    if(prebuilt){
        if(PokeyCacheOpen(&g_sap_cache)==0 && PokeyCacheFind(&g_sap_cache,g_sap_key,subtune,&g_sap_entry,0)==0){
            UMPrint(3,cony++,PSTR("CACHE HIT"));
            if(g_sap_entry.data_size > detected_ram-VGM_BASE_ADDR-512UL){
                UMPrint(3,cony++,PSTR("CACHE TOO LARGE"));
                return FR_NOT_READY;
            }
            if(PokeyCacheLoadToSpi(&g_sap_cache,&g_sap_entry,VGM_BASE_ADDR)==0){setup_loaded_vgm(g_sap_entry.data_size);return FR_OK;}
        }
        /* If a same-named SAP really is on the card, fall through to runtime
           inspection/conversion as a recovery path for a damaged cache. */
    }

    SpiRamReadInto(0,0,(u8*)path,64);path[63]=0;
    u8 r=SapInspect(path,&g_sap_info,g_sap_key);
    if(r!=SAP_OK){UMPrint(3,cony++,PSTR("SAP HEADER ERROR"));PrintByte(22,cony-1,r,0);return FR_NOT_READY;}
    subtune=g_sap_info.defsong;
    if(!prebuilt && PokeyCacheOpen(&g_sap_cache)==0 && PokeyCacheFind(&g_sap_cache,g_sap_key,subtune,&g_sap_entry,0)==0){
        UMPrint(3,cony++,PSTR("CACHE HIT"));
        if(g_sap_entry.data_size > detected_ram-VGM_BASE_ADDR-512UL){
            UMPrint(3,cony++,PSTR("CACHE TOO LARGE"));
            return FR_NOT_READY;
        }
        if(PokeyCacheLoadToSpi(&g_sap_cache,&g_sap_entry,VGM_BASE_ADDR)==0){setup_loaded_vgm(g_sap_entry.data_size);return FR_OK;}
    }

    UMPrint(3,cony++,PSTR("PRE-EMULATING SAP"));
    /* SapLoadExecutable opens the file before MemoryClear/CPUPokeBlock starts
       using accum_span as the CPU cache, so it is safe for path to live in
       that same phase-shared scratch area. */
    SpiRamReadInto(0,0,(u8*)path,64);path[63]=0;
    r=SapLoadExecutable(path,&g_sap_info);
    if(r!=SAP_OK){PrintByte(22,cony-1,r,0);return FR_NOT_READY;}
    if(detected_ram<=SAP_TEMP_BASE+1024UL){UMPrint(3,cony++,PSTR("NEED 128K SPI RAM"));return FR_NOT_READY;}
    u32 cap=detected_ram-SAP_TEMP_BASE-512UL,vgm_size=0,length_ms=0;
    r=SapConvertLoadedToVgm(&g_sap_info,subtune,SAP_TEMP_BASE,cap,&vgm_size,&length_ms);
    if(r!=SAP_OK){UMPrint(3,cony++,PSTR("SAP CONVERT ERROR"));PrintByte(22,cony-1,r,0);return FR_NOT_READY;}

    UMPrint(3,cony++,PSTR("SAVING CACHE"));
    if(PokeyCacheOpen(&g_sap_cache)==0)
        (void)PokeyCacheSaveFromSpi(&g_sap_cache,g_sap_key,subtune,SAP_TEMP_BASE,vgm_size,length_ms,g_sap_info.ntsc?1789772UL:1773447UL);
    spiram_copy(VGM_BASE_ADDR,SAP_TEMP_BASE,vgm_size);
    setup_loaded_vgm(vgm_size);
    return FR_OK;
}

static FRESULT load_vgm(u8 reload){
	(void)reload;
	u8 *as8 = (u8 *)accum_span;
	ptime_min = ptime_sec = ptime_frame = 0;

	SetRenderingParameters(33, 10*8);
	cony = 1;
	DrawWindow(1, 0, 28,8,NULL,NULL,NULL);
	SpiRamReadInto(0,0,as8,32);

	FRESULT fr = pf_open((const char *)as8);
	if(fr)
		return fr;

	while(rcv_spi()!=0xFF);
	SD_DESELECT();

	u32 addr  = VGM_BASE_ADDR;
	u8  bank  = (u8)(addr >> 16);
	u16 off16 = (u16)(addr & 0xFFFF);

	UINT br;
	u8 buf[128];
	u32 vgm_size = 0;

	while(1){
		fr = pf_read(buf, sizeof(buf), &br);
		while(rcv_spi()!=0xFF);
		SD_DESELECT();
		if(fr)
			return fr;
		if(br==0)
			break;
		if(vgm_size + (u32)br > detected_ram - VGM_BASE_ADDR - 512UL){
			UMPrint(3,cony++,PSTR("VGM TOO LARGE"));
			return FR_NOT_READY;
		}

		SpiRamSeqWriteStart(bank, off16);
		for(u16 i=0; i<br; i++){
			SpiRamSeqWriteU8(buf[i]);
			if(++off16==0)
				bank++;
		}
		SpiRamSeqWriteEnd();
		vgm_size += br;
	}

	setup_loaded_vgm(vgm_size);
	return FR_OK;
}


static FRESULT load_selected(void){
    char *path=(char *)accum_span;
    SpiRamReadInto(0,0,(u8*)path,64);path[63]=0;
    return path_is_sap(path)?load_sap_vgm():load_vgm(0);
}

static u8 start_vgm(u8 looping){
	(void)looping;
	SilenceBuffer();
	g_pokey_vgm.paused = 0;

	pokey_vgm_init_from_header(&g_pokey_vgm, VGM_BASE_ADDR, vgmC.size);

	vgm_seek(g_pokey_vgm.data_off);
	g_pokey_vgm.wait_44k = 0;
	g_pokey_vgm.carry_44k = 0;

		for(u16 i=0; g_pokey_vgm.wait_44k == 0 && !g_pokey_vgm.paused && i<4096; i++){
		if(!_pokey_parse_until_wait(&g_pokey_vgm))
			break;
	}
	if(g_pokey_vgm.wait_44k==0)
		g_pokey_vgm.wait_44k = 1;

	return 0;
}


static void Intro(){
	SetFontTilesIndex(0);
	SetTileTable((const char*)tile_data);
	SetSpritesTileTable((const char*)tile_data);
	return;
}


static void UMPrintChar(u8 x, u8 y, char c){
	if(c>='a') c-=32;
	SetTile(x,y,(u8)(c-32));
}


static void UMPrint(u8 x, u8 y, const char *s){
	u8 i = 0;
	while(1){
		char c = pgm_read_byte(&s[i++]);
		if(!c)
			break;
		UMPrintChar(x++,y,c);
	}
}


static void UMPrintRam(u8 x, u8 y, char *s){
	u8 i = 0;
	while(1){
		char c = s[i++];
		if(!c)
			break;
		UMPrintChar(x++,y,c);
	}
}


static void DrawWindow(u8 x, u8 y, u8 w, u8 h, const char *title, const char *lb, const char *rb){
	SetTile(x+0,y+0,TILE_WIN_TLC);
	SetTile(x+w,y+0,TILE_WIN_TRC);
	SetTile(x+0,y+h,TILE_WIN_BLC);
	SetTile(x+w,y+h,TILE_WIN_BRC);
	for(u8 y2=y+1; y2<y+h; y2++){
		for(u8 x2=x+1; x2<(x+w); x2++){
			SetTile(x2,y2,0);
		}
	}
	for(u8 x2=x+1; x2<x+w; x2++){
		SetTile(x2,y,TILE_WIN_TBAR);
		SetTile(x2,y+h,TILE_WIN_BBAR);
	}
	for(u8 y2=y+1; y2<y+h; y2++){
		SetTile(x,y2,TILE_WIN_LBAR);
		SetTile(x+w,y2,TILE_WIN_RBAR);
	}
	if(title)
		UMPrint(x+1,y,title);
	if(lb)
		UMPrint(x+1,y+h,lb);
	if(rb){
		u8 xo = x+w;
		for(u8 i=0;i<16;i++){
			if(pgm_read_byte(&rb[i])=='\0')
				break;
			xo--;
		}
		UMPrint(xo,y+h,rb);
	}
}


static u16 SpiRamStringLen(u32 pos){
	SpiRamSeqReadStart((u8)(pos>>16),(u16)(pos&0xFFFF));
	u16 len=0;
	while(SpiRamSeqReadU8()!=0 && len<4096)
		len++;
	SpiRamSeqReadEnd();
	return len;
}


static void SpiRamWriteStringEntryFlash(u32 pos, const char *s){
	SpiRamSeqWriteStart((u8)(pos>>16),(u16)(pos&0xFFFF));
	u8 i;
	for(i=0; i<32; i++){
		char c=pgm_read_byte(&s[i]);
		SpiRamSeqWriteU8(c);
		if(!c)
			break;
	}
	for(;	i<32;	i++)
		SpiRamSeqWriteU8('\0');
	SpiRamSeqWriteEnd();
}


static void SpiRamWriteStringEntry(u32 pos, char prefix, char *s){
	SpiRamSeqWriteStart((u8)(pos>>16),(u16)(pos&0xFFFF));
	if(prefix)
		SpiRamSeqWriteU8(prefix);
	u8 i;
	for(i=0; i<32; i++){
		char c=*s++;
		SpiRamSeqWriteU8(c);
		if(!c)
			break;
	}
	for(; i<32; i++)
		SpiRamSeqWriteU8('\0');
	SpiRamSeqWriteEnd();
}


static u8 SpiRamPrintString(u8 x, u8 y, u32 pos, u8 invert, u8 fill){
	SpiRamSeqReadStart((u8)(pos>>16),(u16)(pos&0xFFFF));
	u8 ret=255;
	while(1){
		char c = SpiRamSeqReadU8();
		if(ret==255)
			ret = (c=='/')?1:0;
		if(c=='\0'){
			while(fill){
				SetTile(x++,y,0);
				fill--;
			}
			break;
		}
		if(invert)
			c+=64;
		if(fill)
			fill--;
		UMPrintChar(x++,y,c);
	}
	SpiRamSeqReadEnd();
	return ret;
}


static u8 IsRootDir(){
	u32 base = (u32)(detected_ram-512)+1;
	u8 c = SpiRamReadU8((u8)(base>>16),(u16)(base&0xFFFF));
	return (c==0)?1:0;
}


void PreviousDir(){
	u32 base = (u32)(detected_ram-512);
	u16 slen = SpiRamStringLen(base);
	u32 last_slash = 0;
	SpiRamSeqReadStart((u8)(base>>16),(u16)(base&0xFFFF));
	for(u16 i=0;i<slen-1;i++){
		if(SpiRamSeqReadU8()=='/')
			last_slash=i;
	}
	SpiRamSeqReadEnd();
	if(last_slash==0)
		last_slash = 1;
	base += (u32)last_slash;
	SpiRamWriteU8((u8)(base>>16),(u16)(base&0xFFFF),0);
}


void NextDir(char *s){
	u32 base = (u32)(detected_ram-512);
	if(!s){
		SpiRamWriteStringEntryFlash(base, PSTR("/"));
		return;
	}
	base += (u32)SpiRamStringLen(base);
	u8 isroot = IsRootDir();
	SpiRamSeqWriteStart((u8)(base>>16),(u16)(base&0xFFFF));
	if(!isroot)
		SpiRamSeqWriteU8('/');
	while(*s){
		SpiRamSeqWriteU8(*s++);
	}
	SpiRamSeqWriteEnd();
}


void SpiRamCopyStringNoBuffer(u32 dst, u32 src, u8 max){
	while(max--){
		char c = SpiRamReadU8((u8)(src>>16), (u16)(src&0xFFFF));
		SpiRamWriteU8((u8)(dst>>16), (u16)(dst&0xFFFF), c);
		if(!c)
			return;
		src++;
		dst++;
	}
	dst--;
	SpiRamWriteU8((u8)(dst>>16), (u16)(dst&0xFFFF), '\0');
}


u8 LoadDirData(u8 entry, u8 root){
    (void)root;
    total_files = 0;
    u8 *as8=(u8*)accum_span;

    SpiRamReadInto(0,0,as8,64);
    u32 base = (u32)(detected_ram-64);
    SpiRamWriteFrom((u8)(base>>16),(u16)(base&0xFFFF),as8,64);

    base = (u32)(entry*32UL);
    SpiRamReadInto((u8)(base>>16),(u16)(base&0xFFFF),as8,32);
    base = (u32)(detected_ram-512);
    SpiRamReadInto((u8)(base>>16),(u16)(base&0xFFFF),as8,256);
    u8 at_root=(as8[0]=='/' && as8[1]==0);

    FRESULT res;
    FILINFO fno; DIR dir;
    res = pf_opendir(&dir, (const char*)as8);
    if(res==FR_OK){
        while(1){
            res = pf_readdir(&dir, &fno);
            if(res!=FR_OK || fno.fname[0]==0)
                break;

            if((fno.fattrib & AM_DIR)){
                SpiRamWriteStringEntry((u32)(total_files*32), '/', fno.fname);
                total_files++;
            }else{
                u8 valid=0,is_sap=0;
                for(u8 i=0; i<10; i++){
                    if(fno.fname[i]==0)
                        break;
                    if(fno.fname[i] == '.'){
                        if((fno.fname[i+1]=='V')&&(fno.fname[i+2]=='G')&&(fno.fname[i+3]=='M')){valid=1;break;}
                        if((fno.fname[i+1]=='S')&&(fno.fname[i+2]=='A')&&(fno.fname[i+3]=='P')){valid=1;is_sap=1;break;}
                    }
                }
                if(valid){
                    /* At root, a same-named prebuilt SAP is represented by the
                       virtual row appended below.  Avoid showing it twice. */
                    if(at_root && is_sap && FindPrebuilt(fno.fname,0,0,0))
                        continue;
                    SpiRamWriteStringEntry((u32)(total_files*32), 0, fno.fname);
                    total_files++;
                }
            }
        }

        /* Mirror UzeSID: append all build-time cached SAP names to the root
           listing, making them selectable even without source files on SD. */
#if UZEPOKEY_PREBUILT_COUNT > 0
        if(at_root){
            for(u16 n=0;n<(u16)UZEPOKEY_PREBUILT_COUNT;n++){
                CopyPrebuiltName(n,(char*)as8);
                SpiRamWriteStringEntry((u32)(total_files*32),0,(char*)as8);
                total_files++;
            }
        }
#endif
        dirty_sectors = 1+((total_files*64)/512);
        return 0;
    }
    dirty_sectors = 1+((total_files*64)/512);
    return res;
}


u8 ButtonHit(u8 x, u8 y, u8 w, u8 h){
	if(sprites[0].x < (x<<3) || sprites[0].x > (x<<3)+(w<<3) || sprites[0].y < (y<<3) || sprites[0].y > (y<<3)+(h<<3))
		return 0;
	return 1;
}


#define Wait200ns() asm volatile("lpm\n\tlpm\n\t")
static void InputDeviceHandler(){
	u8 i;
	joypad1_status_lo = joypad2_status_lo = joypad1_status_hi = joypad2_status_hi = 0;

	JOYPAD_OUT_PORT |= _BV(JOYPAD_LATCH_PIN);
	for(i=0; i<9; i++)
		Wait200ns();
	JOYPAD_OUT_PORT &= ~(_BV(JOYPAD_LATCH_PIN));

	for(i=0; i<16; i++){
		joypad1_status_lo >>= 1; joypad2_status_lo >>= 1;
		JOYPAD_OUT_PORT &= ~(_BV(JOYPAD_CLOCK_PIN));
		if((JOYPAD_IN_PORT&(1<<JOYPAD_DATA1_PIN)) == 0)
			joypad1_status_lo |= (1<<15);
		if((JOYPAD_IN_PORT&(1<<JOYPAD_DATA2_PIN)) == 0)
			joypad2_status_lo |= (1<<15);
		JOYPAD_OUT_PORT |= _BV(JOYPAD_CLOCK_PIN);
		for(u8 j=0; j<34; j++)
			Wait200ns();
	}

	if(joypad1_status_lo == (BTN_START+BTN_SELECT+BTN_Y+BTN_B) || joypad2_status_lo == (BTN_START+BTN_SELECT+BTN_Y+BTN_B))
		SoftReset();

	for(i=0; i<9; i++)
		Wait200ns();

	for(i=0; i<16; i++){
		joypad1_status_hi <<= 1;
		joypad2_status_hi <<= 1;
		JOYPAD_OUT_PORT &= ~(_BV(JOYPAD_CLOCK_PIN));
		if((JOYPAD_IN_PORT&(1<<JOYPAD_DATA1_PIN)) == 0)
			joypad1_status_hi |= 1;
		if((JOYPAD_IN_PORT&(1<<JOYPAD_DATA2_PIN)) == 0)
			joypad2_status_hi |= 1;
		JOYPAD_OUT_PORT |= _BV(JOYPAD_CLOCK_PIN);
		for(u8 j=0; j<34; j++)
			Wait200ns();
	}
}


void UpdateCursor(u8 ylimit){
	InputDeviceHandler();
	oldpad = pad;
	pad = ReadJoypad(0);
	u8 speed = (pad & BTN_SR) ? 1 : 2;

	if(pad & BTN_LEFT){
		sprites[0].x = (sprites[0].x<speed) ? 0:(sprites[0].x-speed);
	}else if(pad & BTN_RIGHT){
		u16 m=(SCREEN_TILES_H*TILE_WIDTH)-9;
		sprites[0].x = (sprites[0].x+speed>m) ? m:(sprites[0].x+speed);
	}
	if(pad & BTN_UP){
		sprites[0].y = (sprites[0].y<speed) ? 0:(sprites[0].y-speed);
	}else if(pad & BTN_DOWN){
		u16 m=(u16)ylimit-8u+3u;
		u16 next=(u16)sprites[0].y+8u+(u16)speed;
		sprites[0].y = (next>m) ? (u8)(ylimit-8u+3u):(u8)(sprites[0].y+speed);
	}

	for(u8 i=0; i<2; i++){
		u16 p = ReadJoypad(i);
		if(!(p & MOUSE_SIGNATURE))
			continue;
		u8 xsign,ysign;
		u16 dx,dy;
		if(i==0){
			dx = (joypad1_status_hi & 0x007F);
			dy = (joypad1_status_hi>>8)&0x7F;
			xsign=(joypad1_status_hi>>15)&1;
			ysign=(joypad1_status_hi>>7)&1;
		}else{
			dx = (joypad2_status_hi & 0x007F);
			dy = (joypad2_status_hi>>8)&0x7F;
			xsign = (joypad2_status_hi>>15)&1;
			ysign = (joypad2_status_hi>>7)&1;
		}
		if(xsign){
			s16 nx=(s16)sprites[0].x - (s16)dx; sprites[0].x = (nx<0)?0:(u8)nx;
		}else{
			u16 nx=(u16)sprites[0].x + dx;
			u16 lim=(SCREEN_TILES_H*TILE_WIDTH)-8;
			sprites[0].x = (nx>lim) ? lim:(u8)nx;
		}
		if(ysign){
			s16 ny=(s16)sprites[0].y - (s16)dy;
			sprites[0].y = (ny<0)?0:(u8)ny;
		}else{
			u16 ny=(u16)sprites[0].y + dy;
			u16 lim=ylimit-4;
			sprites[0].y = (ny>lim) ? (u8)lim:(u8)ny;
		}
	}
}


static void UpdateCurrentTitleFromLoadedVGM(void){
    char *title = (char *)(void *)accum_span;
    u32 base = detected_ram - 128UL;

    if(!VgmGd3ReadField(pokey_spi_read8, VGM_BASE_ADDR, vgmC.size,
                       VGM_GD3_TRACK_EN, title, PLAYER_TITLE_BYTES)){
        SpiRamReadInto((u8)(base >> 16), (u16)base, (u8 *)title, 32);
        title[31] = 0;
    }
    song_title_len = (u8)strlen(title);
    SpiRamWriteFrom((u8)(base >> 16), (u16)base,
                    (u8 *)title, (u16)song_title_len + 1U);
    song_title_scroll = song_title_tick = 0;
    song_title_hold = PLAYER_TITLE_HOLD;
}

static void PrintSongTitle(u8 x, u8 y, u8 len){
    u32 base = detected_ram - 128UL;

    for(u8 i = 0; i < len; i++){
        u8 index = PlayerTitleIndex(song_title_len, song_title_scroll, i, len);
        if(index == PLAYER_TITLE_BLANK) SetTile(x + i, y, 0);
        else UMPrintChar(x + i, y, (char)pokey_spi_read8(base + index));
    }
}


void FileSelectWindow(){
	SilenceBuffer();
	ClearVram();
	SetRenderingParameters(33, SCREEN_TILES_V*TILE_HEIGHT);

	u8 layer = 1, loaded_dir = 0, notroot = 0;
	u16 foff = 0;
	u8 lastclick = 255, last_line = 255;

	while(1){
		WaitVsync(1);
		UpdateCursor(SCREEN_TILES_V*TILE_HEIGHT);
#if PLAYER_NETWORK
        if((pad & BTN_SR) && !(oldpad & BTN_SR)){
            PlayerBrowseNetwork();
            goto FILE_SELECT_END;
        }
#endif
		u8 line = (u8)(sprites[0].y/8);
		u8 click=0;
		if(lastclick<20)
			lastclick++;
		if( (pad & (BTN_Y|BTN_SL|BTN_SR|BTN_MOUSE_LEFT)) && !(oldpad & (BTN_Y|BTN_SL|BTN_SR|BTN_MOUSE_LEFT)) )
			click=1;

		if(layer == 1){
			u8 *as8=(u8*)accum_span;
			DrawWindow(4,2,22,SCREEN_TILES_V-3,PSTR("Select File"),PSTR("Cancel"),NULL);
#if PLAYER_NETWORK
            PlayerTextFlash(19,2,PSTR("R:NET"));
#endif
			u8 fline=0;
			if(line<4)
				fline = (foff)?foff+1:0;
			else if(line>3 && line<4+10 && (foff+(line-4))<total_files)
				fline = (u8)(foff+(line-3));
			else
				fline = (u8)(((foff+10)>total_files)?total_files:foff+10);
			PrintInt(16,SCREEN_TILES_V-1,fline,1);
			PrintInt(25,SCREEN_TILES_V-1,total_files,1);
			UMPrint(18,SCREEN_TILES_V-1,PSTR("of"));
			SetTile(26,2,TILE_WIN_SCRU);
			SetTile(26,SCREEN_TILES_V-1,TILE_WIN_SCRD);
			if(!loaded_dir){
				LoadDirData(0,0);
				loaded_dir=1;
				notroot = !IsRootDir();
				UMPrint(0,0,PSTR("Dir: "));
				SpiRamPrintString(5,0,(u32)(detected_ram-512),0,SCREEN_TILES_H-6);
			}
			UMPrint(5,3,notroot?PSTR(".."):PSTR("."));

			for(u16 i=0; i<10; i++){
				if(foff+i >= total_files)
					break;
				SpiRamPrintString(5,4+i,((foff+i)*32),0,0);
				if(line == (i+4)){
					for(u8 k=5;k<26;k++)
						vram[(line*VRAM_TILES_H)+k] += 64;
				}
			}

			if(last_line != line){
				last_line = line;
				if(line>3 && line<4+10 && (foff+(line-4))<total_files){
					u32 fbase = (u32)((foff+(line-4))*32);
					SpiRamReadInto((u8)(fbase>>16),(u16)(fbase&0xFFFF),as8,32);
					if(as8[0]!='/'){
						FRESULT res = pf_open((const char*)as8);
						if(!res){
							WORD br;
							pf_lseek(0);
							pf_read(as8,0x40,&br);
							while(rcv_spi()!=0xFF);
							UMPrint(0,1,PSTR("Title:"));
							UMPrintRam(7,1,(char*)as8);
						}else{
							if(FindPrebuilt((const char*)as8,0,0,0))
								UMPrint(0,1,PSTR("(CACHED SAP)"));
							else
								UMPrint(0,1,PSTR("(File)"));
						}
					}else{
						UMPrint(0,1,PSTR("(Directory)"));
						for(u8 i=11; i<27; i++)
							SetTile(i,1,0);
					}
				}else{
					for(u8 i=0; i<27; i++)
						SetTile(i,1,0);
				}
			}

			if(click){
				if(ButtonHit(4, SCREEN_TILES_V-1, 6, 1))
					goto FILE_SELECT_END;
				else if(ButtonHit(26,2,1,1)){
					if(foff<10)
						foff = 0;
					else
						foff -= 10;
				}else if(ButtonHit(26,SCREEN_TILES_V-1,1,1)){
					if(foff+10 <= total_files)
						foff += 10;
				}else if(ButtonHit(5,4,20,10)){
					if(foff+(line-4) < total_files){
						SpiRamCopyStringNoBuffer(0, (u32)((foff+(line-4))*32), 32);
						char c = SpiRamReadU8(0,0);
						if(c=='/'){
							loaded_dir=0;
							SpiRamReadInto(0,1,as8,64);
							NextDir((char*)as8);
						}else{
							SpiRamCopyStringNoBuffer(detected_ram - 128UL, 0, 32);
                            FRESULT fr = load_selected();
							if(fr == FR_OK && start_vgm(1) == 0){
                                UpdateCurrentTitleFromLoadedVGM();
								g_ff_mul = 1; play_state = PS_LOADED | PS_PLAYING;
							}else{
								g_pokey_vgm.paused = 1; SpiRamWriteU8(0,0,0); ClearVram(); loaded_dir=0;
							}
							goto FILE_SELECT_END;
						}
					}
				}else if(ButtonHit(5,3,20,1)){
					if(notroot){
						PreviousDir();
						loaded_dir=0;
					}
				}
			}
		}else{
			break;
		}
	}
FILE_SELECT_END:
	/* Cancelling the browser preserves the current title. */
	play_state &= ~PS_DRAWN;
	PrintSongTitle((CONT_BAR_X/8),(CONT_BAR_Y/8)+2,SONG_TITLE_VISIBLE_CHARS);
	if(sprites[0].y>20)
		sprites[0].y=18;
	WaitVsync(1);
}


void PlayerInterface(){
	UpdateCursor(24);

	u8 btn,newclick = 0;
	if(sprites[0].y >= (CONT_BAR_Y+CONT_BTN_H) || sprites[0].x < CONT_BAR_X || sprites[0].x >= CONT_BAR_X+CONT_BAR_W)
		btn=255;
	else
		btn = (u8)((sprites[0].x-CONT_BAR_X)/CONT_BTN_W);

	static u8 lastbtn=255;
	if( (pad & (BTN_Y|BTN_MOUSE_LEFT)) && !(oldpad & (BTN_Y|BTN_MOUSE_LEFT)) ){
		lastbtn = btn;
		newclick = 1;
	}

	if(lastbtn != 255){
		u8 moff = 2+(lastbtn*2);
		u8 xoff = (u8)((CONT_BAR_X/8)+(lastbtn*(CONT_BTN_W/8)));
		if((pad & BTN_Y)){
			SetTile(xoff+0,(CONT_BAR_Y/8)+0,pgm_read_byte(&pressed_map[moff++]));
			SetTile(xoff+1,(CONT_BAR_Y/8)+0,pgm_read_byte(&pressed_map[moff]));
			moff += (CONT_BAR_W/TILE_WIDTH)-1;
			SetTile(xoff+0,(CONT_BAR_Y/8)+1,pgm_read_byte(&pressed_map[moff++]));
			SetTile(xoff+1,(CONT_BAR_Y/8)+1,pgm_read_byte(&pressed_map[moff]));
		}else{
			SetTile(xoff+0,(CONT_BAR_Y/8)+0,pgm_read_byte(&buttons_map[moff++]));
			SetTile(xoff+1,(CONT_BAR_Y/8)+0,pgm_read_byte(&buttons_map[moff]));
			moff += (CONT_BAR_W/TILE_WIDTH)-1;
			SetTile(xoff+0,(CONT_BAR_Y/8)+1,pgm_read_byte(&buttons_map[moff++]));
			SetTile(xoff+1,(CONT_BAR_Y/8)+1,pgm_read_byte(&buttons_map[moff]));
			lastbtn = 255;
		}
	}

	g_ff_mul = 1;
	if(newclick){
		if(play_state & PS_LOADED){
			if(btn == 2){
				if(play_state & PS_PAUSE)
					play_state ^= PS_PAUSE;
				else
					play_state = PS_LOADED|PS_PAUSE;
				pokey_vgm_pause( (play_state & PS_PAUSE) ? 1:0 );
			}else if(btn == 3){
				play_state = PS_LOADED|PS_DRAWN|PS_PLAYING;
				pokey_vgm_pause(0);
			}else if(btn == 4){
				play_state = PS_LOADED|PS_DRAWN|PS_PLAYING;
			}
		}
		if(btn == 6){
			WaitVsync(1);
			FileSelectWindow();
			pad = oldpad = 0b0000111111111111;
			WaitVsync(1);
			play_state &= ~PS_DRAWN;
		}else if(btn == 8){
			if(masterVolume)
				masterVolume--;
		}else if(btn == 9){
			if(++masterVolume > 64)
				masterVolume = 64;
		}
	}
	if(lastbtn != 255){
		if(lastbtn == 4){
			g_ff_mul = 2;
		}
	}
}


void update_pokey(){
	PlayerInterface();
	if(!(play_state & PS_DRAWN)){
		ClearVram();
		DrawMap(5,0,(const char*)buttons_map);
		PrintSongTitle((CONT_BAR_X/8),(CONT_BAR_Y/8)+2,SONG_TITLE_VISIBLE_CHARS);
		play_state |= PS_DRAWN;
    }else if(PlayerTitleAdvance(song_title_len, SONG_TITLE_VISIBLE_CHARS,
            &song_title_scroll, &song_title_hold, &song_title_tick)){
        PrintSongTitle(CONT_BAR_X/8, CONT_BAR_Y/8+2, SONG_TITLE_VISIBLE_CHARS);
    }

	if( (play_state & PS_PAUSE) || !(play_state & PS_PLAYING) ){
		SilenceBuffer();
		goto DRAW_TIMER;
	}

	if(++ptime_frame >= 60){
		ptime_frame=0;
		if(++ptime_sec > 59){
			ptime_sec=0;
			if(++ptime_min>99)
				ptime_min=99;
		}
	}

	u16 base = mix_bank ? 0u : 262u;

	pokey_vgm_set_ff_mul(g_ff_mul);
	pokey_vgm_mix_frame(&mix_buf[base]);

DRAW_TIMER:
	UMPrint(PTIME_X,PTIME_Y,PSTR("  :  :  "));
	PrintByte(PTIME_X+8,PTIME_Y,ptime_frame<<1,1);
	PrintByte(PTIME_X+5,PTIME_Y,ptime_sec,1);
	PrintByte(PTIME_X+2,PTIME_Y,ptime_min,0);
	UMPrintChar(PTIME_X+3,PTIME_Y,':');
	UMPrintChar(PTIME_X+6,PTIME_Y,':');
	SetRenderingParameters(33, 24);
}


int main(){
	SetFontTilesIndex(0);
	SetTileTable((const char*)tile_data);
	SetSpritesTileTable((const char*)tile_data);
	ClearVram();
	Intro();
	DrawWindow(1, 1, 28,10,NULL,NULL,NULL);
	WaitVsync(1);

	FRESULT res;
	u8 i;
	for(i=0; i<10 ; i++){
		res = pf_mount(&fs);
		if(!res){
			UMPrint(3,cony++,PSTR("Mounted SD Card"));
			i = 0;
			break;
		}
	}
	if(i){
		PrintByte(20,cony,res,0);
		UMPrint(3,cony++,PSTR("ERROR: SD Mount:"));
		goto MAIN_FAIL;
	}

	u8 bank_count = SpiRamInitGetSize();

	if(!bank_count){
		UMPrint(3,cony++,PSTR("ERROR: No SPI RAM detected"));
		goto MAIN_FAIL;
	}else{
		detected_ram = (u32)(bank_count*(64UL*1024UL));
		u8 moff = 21;
		if(bank_count > 1)
			moff++;
		if(bank_count > 15)
			moff++;

		PrintLong(moff,cony,(u32)detected_ram/1024UL);
		UMPrintChar(moff+1,cony,'K');
		UMPrint(3,cony++,PSTR("SPI RAM Detected:"));
		WaitVsync(60);
	}

	SpiRamWriteStringEntryFlash(0, PSTR("Select File ^"));
	NextDir(NULL);
	SpiRamPrintString(4,0,(u32)(detected_ram-512),0,4);
	SetRenderingParameters(33,16);

	sprites[0].tileIndex = TILE_CURSOR;
	sprites[0].flags = sprites[0].x = sprites[0].y = 0;

	while(1){
		WaitVsync(1);
		update_pokey();
	}
MAIN_FAIL:
	WaitVsync(240);
	SoftReset();
	return 0;
}

#if PLAYER_NETWORK
static void PlayerPrepareNetwork(void){}
static u8 PlayerStartNetworkFile(u32 size){setup_loaded_vgm(size); if(start_vgm(1)) return 0; SpiRamCopyStringNoBuffer(detected_ram-128UL,0,32); UpdateCurrentTitleFromLoadedVGM(); play_state=PS_LOADED|PS_PLAYING; return 1;}
static void PlayerRestoreBundledFile(void){CopyPrebuiltName(0,(char*)accum_span); SpiRamWriteFrom(0,0,accum_span,32); SpiRamCopyStringNoBuffer(detected_ram-128UL,0,32); if(load_selected()==FR_OK) PlayerStartNetworkFile(vgmC.size);}
#endif
