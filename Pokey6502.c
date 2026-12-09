#include "Pokey6502.h"
#include <string.h>
#include <spiram.h>

#ifndef UZEPOKEY_ENABLE_ILLEGAL_OPS
#define UZEPOKEY_ENABLE_ILLEGAL_OPS 0
#endif
#define UZESID_ENABLE_ILLEGAL_OPS UZEPOKEY_ENABLE_ILLEGAL_OPS

#define CPU_SPI_BASE 0UL
/* A 32-byte, two-way set-associative cache keeps the same 512-byte data
 * footprint as the old two-page cache, but avoids transferring an entire
 * 256-byte page for scattered table accesses.  Trace profiling of the bundled
 * songs reduced SPI traffic by about 90 percent. */
#define CPU_CACHE_BLOCK_SHIFT 5u
#define CPU_CACHE_BLOCK_SIZE  (1u << CPU_CACHE_BLOCK_SHIFT)
#define CPU_CACHE_BLOCKS      16u
#define CPU_CACHE_SETS        8u
#define CPU_CACHE_WAY_STRIDE  CPU_CACHE_SETS
#define CPU_BLOCKS_PER_PAGE   (CPU_PAGE_SIZE / CPU_CACHE_BLOCK_SIZE)
#define CPU_PAGE_SIZE         256u
#define CPU_SRAM_PAGE_ZP      0u
#define CPU_SRAM_PAGE_STACK   1u

static u8 zp_ram[256];
static u8 st_ram[256];
/* Shared with database sector I/O after pre-emulation has finished.  The
 * 6502 cache and SD writer are never active at the same time, so this avoids a
 * second 512-byte SRAM allocation. */
extern u8 *g_uzepokey_workbuf;
#define cache_data ((u8 (*)[CPU_CACHE_BLOCK_SIZE])g_uzepokey_workbuf)
static u16 cache_tag[CPU_CACHE_BLOCKS];
static u16 cache_valid_mask;
static u16 cache_dirty_mask;
static u8 cache_victim_bits;
static u8 cache_last_slot;
/* Untouched Atari RAM pages read as zero until materialized. A page is
 * physically initialized only when the emulated CPU first writes it. */
static u8 cpu_page_materialized[32];

static inline u8 cpu_page_is_materialized(u8 page){
	return (u8)(cpu_page_materialized[page >> 3] & (u8)(1u << (page & 7u)));
}

static inline void cpu_page_mark_materialized(u8 page){
	cpu_page_materialized[page >> 3] |= (u8)(1u << (page & 7u));
}

static inline u8 cpu_default_page_value(u8 page){
	(void)page;
	return 0x00u;
}

static void cpu_spiram_block_read(u16 block, u8 *dst){
	u16 addr = (u16)(block << CPU_CACHE_BLOCK_SHIFT);
	SpiRamReadInto(0, addr, dst, CPU_CACHE_BLOCK_SIZE);
}

static void cpu_spiram_block_write(u16 block, const u8 *src){
	u16 addr = (u16)(block << CPU_CACHE_BLOCK_SHIFT);
	SpiRamWriteFrom(0, addr, (void *)src, CPU_CACHE_BLOCK_SIZE);
}

static void cpu_cache_flush_slot(u8 slot){
	u16 bit = (u16)1u << slot;
	if((cache_valid_mask & bit) && (cache_dirty_mask & bit)){
		cpu_spiram_block_write(cache_tag[slot], cache_data[slot]);
		cache_dirty_mask &= (u16)~bit;
	}
}

static void cpu_materialize_page(u8 page, u8 *scratch){
	u8 i;
	u8 value = cpu_default_page_value(page);
	u16 first_block = (u16)page << (8u - CPU_CACHE_BLOCK_SHIFT);
	memset(scratch, value, CPU_CACHE_BLOCK_SIZE);
	for(i = 0; i < CPU_BLOCKS_PER_PAGE; i++)
		cpu_spiram_block_write((u16)(first_block + i), scratch);
	cpu_page_mark_materialized(page);
}

static void cpu_cache_reset(void){
	cache_valid_mask = 0;
	cache_dirty_mask = 0;
	cache_victim_bits = 0;
	cache_last_slot = 0;
}

static u8 *cpu_cache_get_block(u16 adr, u8 for_write){
	u16 block = adr >> CPU_CACHE_BLOCK_SHIFT;
	u8 slot = cache_last_slot;
	u16 bit = (u16)1u << slot;
	u8 page;

	/* Sequential opcode and operand reads overwhelmingly stay in the same
	 * 32-byte block.  Check the most recently used slot before calculating and
	 * probing the two-way set. */
	if(!((cache_valid_mask & bit) && cache_tag[slot] == block)){
		u8 set = (u8)(block & (CPU_CACHE_SETS - 1u));
		u8 slot0 = set;
		u8 slot1 = (u8)(set + CPU_CACHE_WAY_STRIDE);
		u16 bit0 = (u16)1u << slot0;
		u16 bit1 = (u16)1u << slot1;

		if((cache_valid_mask & bit0) && cache_tag[slot0] == block){
			slot = slot0;
			bit = bit0;
		}else if((cache_valid_mask & bit1) && cache_tag[slot1] == block){
			slot = slot1;
			bit = bit1;
		}else{
			if(!(cache_valid_mask & bit0)){
				slot = slot0;
				bit = bit0;
			}else if(!(cache_valid_mask & bit1)){
				slot = slot1;
				bit = bit1;
			}else if(cache_victim_bits & (u8)(1u << set)){
				slot = slot1;
				bit = bit1;
				cache_victim_bits &= (u8)~(1u << set);
			}else{
				slot = slot0;
				bit = bit0;
				cache_victim_bits |= (u8)(1u << set);
			}
			cpu_cache_flush_slot(slot);
			page = (u8)(adr >> 8);
			if(for_write && !cpu_page_is_materialized(page))
				cpu_materialize_page(page, cache_data[slot]);
			if(cpu_page_is_materialized(page))
				cpu_spiram_block_read(block, cache_data[slot]);
			else
				memset(cache_data[slot], cpu_default_page_value(page), CPU_CACHE_BLOCK_SIZE);
			cache_tag[slot] = block;
			cache_valid_mask |= bit;
			cache_dirty_mask &= (u16)~bit;
		}
		cache_last_slot = slot;
	}
	if(for_write){
		page = (u8)(adr >> 8);
		if(!cpu_page_is_materialized(page))
			cpu_materialize_page(page, cache_data[slot]);
		cache_dirty_mask |= bit;
	}
	return cache_data[slot];
}

u8 CPUPeekByte(u16 adr){
	u8 page = (u8)(adr >> 8);
	if(page == CPU_SRAM_PAGE_ZP) return zp_ram[(u8)adr];
	if(page == CPU_SRAM_PAGE_STACK) return st_ram[(u8)adr];
	return cpu_cache_get_block(adr, 0)[(u8)(adr & (CPU_CACHE_BLOCK_SIZE - 1u))];
}

void CPUPokeByte(u16 adr, u8 byte){
	u8 page = (u8)(adr >> 8);
	if(page == CPU_SRAM_PAGE_ZP){ zp_ram[(u8)adr] = byte; return; }
	if(page == CPU_SRAM_PAGE_STACK){ st_ram[(u8)adr] = byte; return; }
	cpu_cache_get_block(adr, 1)[(u8)(adr & (CPU_CACHE_BLOCK_SIZE - 1u))] = byte;
}

void CPUPokeBlock(u16 adr, const u8 *src, u16 len){
	while(len--)
		CPUPokeByte(adr++, *src++);
}

static void emu_mem_zero(u8 *dst, u16 len){
	while(len--)
		*dst++ = 0;
}

void MemoryInit() { cpu_cache_reset(); MemoryClear(); }
void MemoryClear(){
	emu_mem_zero(zp_ram, sizeof(zp_ram));
	emu_mem_zero(st_ram, sizeof(st_ram));
	emu_mem_zero(cpu_page_materialized, sizeof(cpu_page_materialized));
	cpu_cache_reset();
}


#define CPUEMU_PFLAG_N 0x80
#define CPUEMU_PFLAG_V 0x40
#define CPUEMU_PFLAG_B 0x10
#define CPUEMU_PFLAG_D 0x08
#define CPUEMU_PFLAG_I 0x04
#define CPUEMU_PFLAG_Z 0x02
#define CPUEMU_PFLAG_C 0x01

static __attribute__((noinline)) void cpu_do_adc_op(u8 *ra, u8 byte, u8 *n_flag, u8 *z_flag, u8 *pflags){
	u8 a = *ra;
	u8 p = *pflags;
	if (p & CPUEMU_PFLAG_D) {
		u16 tmp, tmp2;
		tmp = (u16)(a & 0x0f) + (u16)(byte & 0x0f) + (u16)(p & CPUEMU_PFLAG_C);
		if (tmp > 9u) tmp = (u16)(tmp + 6u);
		tmp2 = (u16)(tmp & 0x0f) + (u16)(a & 0xf0) + (u16)(byte & 0xf0);
		if (tmp > 0x0fu) tmp2 = (u16)(tmp2 + 0x10u);
		*z_flag = (u8)(a + byte + (u8)(p & CPUEMU_PFLAG_C));
		*n_flag = (u8)tmp2;
		if((!( (a ^ byte) & 0x80u)) && (((a ^ (u8)tmp2) & 0x80u) != 0u)) p |= CPUEMU_PFLAG_V; else p &= (u8)~CPUEMU_PFLAG_V;
		if ((tmp2 & 0x1f0u) > 0x90u) tmp2 = (u16)(tmp2 + 0x60u);
		if (tmp2 & 0xf00u) p |= CPUEMU_PFLAG_C; else p &= (u8)~CPUEMU_PFLAG_C;
		*ra = (u8)tmp2;
	} else {
		u16 tmp = (u16)a + (u16)byte + (u16)(p & CPUEMU_PFLAG_C);
		if (tmp > 0xffu) p |= CPUEMU_PFLAG_C; else p &= (u8)~CPUEMU_PFLAG_C;
		if((!( (a ^ byte) & 0x80u)) && (((a ^ (u8)tmp) & 0x80u) != 0u)) p |= CPUEMU_PFLAG_V; else p &= (u8)~CPUEMU_PFLAG_V;
		*ra = (u8)tmp;
		*n_flag = (u8)tmp;
		*z_flag = (u8)tmp;
	}
	*pflags = p;
}

static __attribute__((noinline)) void cpu_do_sbc_op(u8 *ra, u8 byte, u8 *n_flag, u8 *z_flag, u8 *pflags){
	u8 a = *ra;
	u8 p = *pflags;
	u16 tmp = (u16)a - (u16)byte - ((p & CPUEMU_PFLAG_C) ? 0u : 1u);
	if((((a ^ (u8)tmp) & 0x80u) != 0u) && (((a ^ byte) & 0x80u) != 0u)) p |= CPUEMU_PFLAG_V; else p &= (u8)~CPUEMU_PFLAG_V;
	if (p & CPUEMU_PFLAG_D) {
		u16 tmp2 = (u16)(a & 0x0f) - (u16)(byte & 0x0f) - ((p & CPUEMU_PFLAG_C) ? 0u : 1u);
		if (tmp2 & 0x10u)
			tmp2 = (u16)(((tmp2 - 6u) & 0x0fu) | ((u16)(a & 0xf0) - (u16)(byte & 0xf0) - 0x10u));
		else
			tmp2 = (u16)((tmp2 & 0x0fu) | ((u16)(a & 0xf0) - (u16)(byte & 0xf0)));
		if (tmp2 & 0x100u) tmp2 = (u16)(tmp2 - 0x60u);
		*ra = (u8)tmp2;
	} else {
		*ra = (u8)tmp;
	}
	if (tmp < 0x100u) p |= CPUEMU_PFLAG_C; else p &= (u8)~CPUEMU_PFLAG_C;
	*n_flag = (u8)tmp;
	*z_flag = (u8)tmp;
	*pflags = p;
}

// Atari SAP memory mapping is supplied by Sap.c.
static inline u8 cpu_mem_read(u16 adr, cycle_t now){
    (void)now;
    if((adr & 0xff00u) == 0xd200u ||
       (adr & 0xff00u) == 0xd000u ||
       (adr & 0xff00u) == 0xd400u)
        return UzePokeySapHwRead(adr);
    return CPUPeekByte(adr);
}

static inline void cpu_mem_write(u16 adr, u8 byte, cycle_t now, u8 rmw){
    (void)now; (void)rmw;
    if((adr & 0xff00u) == 0xd200u ||
       (adr & 0xff00u) == 0xd000u ||
       (adr & 0xff00u) == 0xd400u){
        UzePokeySapHwWrite(adr, byte);
        return;
    }
    CPUPokeByte(adr, byte);
}

/*
 *  CPU emulation loop
 */

void CPUExecute(u16 startadr, u8 init_ra, u8 init_rx, u8 init_ry, cycle_t max_cycles){
    // 6510 registers
    u8 a = init_ra, x = init_rx, y = init_ry;
    u8 n_flag = 0, z_flag = 0;
    u8 sp = 0xff, pflags = 0;

    // Program counter
    register u16 pc;

    // Temporary address storage
    u16 adr;

    /* Register-write capture does not model VIC/CIA/SID timing; every mapped
     * handler currently ignores the cycle timestamp.  Counting every 6510
     * cycle with a 32-bit AVR increment was therefore pure overhead.  Keep a
     * cheap instruction watchdog instead so malformed tunes still terminate. */
    const cycle_t current_cycle = 0;
    u16 instruction_blocks = (u16)((max_cycles + 255u) >> 8);
    u8 instruction_low = 0;

#define RA a
#define RX x
#define RY y
#define RSP sp
#define RPC pc
#define N_FLAG n_flag
#define Z_FLAG z_flag
#define PFLAGS pflags
#define ADR adr

#define read_byte(adr)     cpu_mem_read(adr, current_cycle)
#define read_zp(adr) \
    zp_ram[(u8)(adr)]

#define write_byte(adr, byte)     cpu_mem_write(adr, byte, current_cycle, 0)
#define write_byte_rmw(adr, byte)     cpu_mem_write(adr, byte, current_cycle, 1)
#define write_zp(adr, byte) \
    zp_ram[(u8)(adr)] = (byte)

#define read_idle(adr)
#define read_idle_zp(adr)
#define read_idle_stack(sp)

#define read_opcode \
    read_byte(pc)
#define read_idle_opcode

#define push_byte(byte) \
{ \
    if (sp == 0) \
        quit = 1; \
    st_ram[sp--] = (byte); \
}
#define pop_byte \
    (sp == 0xff ? (quit = 1, 0) : st_ram[++sp])

#define jump(adr) \
    pc = (u16)(adr)
#define inc_pc \
    pc++

#define next_cycle do { } while(0)




/*
 *  Status register flag bits
 */

#define PFLAG_N 0x80
#define PFLAG_V 0x40
#define PFLAG_B 0x10
#define PFLAG_D 0x08
#define PFLAG_I 0x04
#define PFLAG_Z 0x02
#define PFLAG_C 0x01


/*
 *  Opcode flag bits
 */

#define OPFLAG_IRQ_DISABLED 0x100
#define OPFLAG_IRQ_ENABLED 0x200
#define OPFLAG_INT_DELAYED 0x400


/*
 *  Address calculation macros
 */

// Read zero page operand address
#define read_adr_zero \
    ADR = read_opcode; inc_pc; next_cycle

// Read zero page x-indexed operand address
#define read_adr_zero_x \
    ADR = read_opcode; inc_pc; next_cycle; \
    read_idle_zp(ADR); next_cycle; \
    ADR = (ADR + RX) & 0xff

// Read zero page y-indexed operand address
#define read_adr_zero_y \
    ADR = read_opcode; inc_pc; next_cycle; \
    read_idle_zp(ADR); next_cycle; \
    ADR = (ADR + RY) & 0xff

// Read absolute operand address
#define read_adr_abs \
    ADR = read_opcode; inc_pc; next_cycle; \
    ADR |= read_opcode << 8; inc_pc; next_cycle

// Read absolute x-indexed operand address (no extra cycle for page crossing)
#define read_adr_abs_x \
{ \
    ADR = read_opcode; inc_pc; next_cycle; \
    unsigned int tmp = ADR + RX; \
    ADR = tmp + (read_opcode << 8); inc_pc; next_cycle; \
    if (tmp >= 0x100) { \
        read_idle((ADR - 0x100) & 0xffff); \
    } else { \
        read_idle(ADR); \
    } \
    next_cycle; \
}

// Read absolute y-indexed operand address (no extra cycle for page crossing)
#define read_adr_abs_y \
{ \
    ADR = read_opcode; inc_pc; next_cycle; \
    unsigned int tmp = ADR + RY; \
    ADR = tmp + (read_opcode << 8); inc_pc; next_cycle; \
    if (tmp >= 0x100) { \
        read_idle((ADR - 0x100) & 0xffff); \
    } else { \
        read_idle(ADR); \
    } \
    next_cycle; \
}

// Read indexed indirect operand address (no extra cycle for page crossing)
#define read_adr_ind_x \
{ \
    unsigned int tmp = read_opcode; inc_pc; next_cycle; \
    read_idle_zp(tmp); next_cycle; \
    tmp += RX; \
    ADR = read_zp(tmp & 0xff); next_cycle; \
    ADR |= read_zp((tmp + 1) & 0xff) << 8; next_cycle; \
}

// Read indirect indexed operand address (no extra cycle for page crossing)
#define read_adr_ind_y \
{ \
    unsigned int tmp = read_opcode; inc_pc; next_cycle; \
    unsigned int tmp2 = read_zp(tmp) + RY; next_cycle; \
    ADR = tmp2 + (read_zp((tmp + 1) & 0xff) << 8); next_cycle; \
    if (tmp2 >= 0x100) { \
        read_idle((ADR - 0x100) & 0xffff); \
    } else { \
        read_idle(ADR); \
    } \
    next_cycle; \
}


/*
 *  Operand fetch macros
 */

// Read immediate operand
#define read_byte_imm(to) \
    to = read_opcode; inc_pc; next_cycle

// Read zero page operand
#define read_byte_zero(to) \
    read_adr_zero; \
    to = read_zp(ADR); next_cycle

// Read zero page x-indexed operand
#define read_byte_zero_x(to) \
    read_adr_zero_x; \
    to = read_zp(ADR); next_cycle

// Read zero page y-indexed operand
#define read_byte_zero_y(to) \
    read_adr_zero_y; \
    to = read_zp(ADR); next_cycle

// Read absolute operand
#define read_byte_abs(to) \
    read_adr_abs; \
    to = read_byte(ADR); next_cycle;

// Read absolute x-indexed operand (extra cycle for page crossing)
#define read_byte_abs_x(to) \
{ \
    ADR = read_opcode; inc_pc; next_cycle; \
    unsigned int tmp = ADR + RX; \
    ADR = tmp + (read_opcode << 8); inc_pc; next_cycle; \
    if (tmp >= 0x100) { \
        /* Page crossed */ \
        read_idle((ADR - 0x100) & 0xffff); next_cycle; \
    } \
    to = read_byte(ADR); next_cycle; \
}

// Read absolute y-indexed operand (extra cycle for page crossing)
#define read_byte_abs_y(to) \
{ \
    ADR = read_opcode; inc_pc; next_cycle; \
    unsigned int tmp = ADR + RY; \
    ADR = tmp + (read_opcode << 8); inc_pc; next_cycle; \
    if (tmp >= 0x100) { \
        /* Page crossed */ \
        read_idle((ADR - 0x100) & 0xffff); next_cycle; \
    } \
    to = read_byte(ADR); next_cycle; \
}

// Read indexed indirect operand (no extra cycle for page crossing)
#define read_byte_ind_x(to) \
    read_adr_ind_x; \
    to = read_byte(ADR); next_cycle;

// Read indirect indexed operand (extra cycle for page crossing)
#define read_byte_ind_y(to) \
{ \
    unsigned int tmp = read_opcode; inc_pc; next_cycle; \
    unsigned int tmp2 = read_zp(tmp) + RY; next_cycle; \
    ADR = tmp2 + (read_zp((tmp + 1) & 0xff) << 8); next_cycle; \
    if (tmp2 >= 0x100) { \
        /* Page crossed */ \
        read_idle((ADR - 0x100) & 0xffff); next_cycle; \
    } \
    to = read_byte(ADR); next_cycle; \
}


/*
 *  Other macros
 */

// Set N and Z flags
#define set_nz(val) \
    N_FLAG = Z_FLAG = val

// Pop status flags
#define pop_flags \
    N_FLAG = PFLAGS = pop_byte & 0xcf; next_cycle; \
    Z_FLAG = !(PFLAGS & PFLAG_Z)

// Push status flags
#define push_flags(b_flag) \
    (N_FLAG & 0x80) ? (PFLAGS |= PFLAG_N) : (PFLAGS &= ~PFLAG_N); \
    Z_FLAG ? (PFLAGS &= ~PFLAG_Z) : (PFLAGS |= PFLAG_Z); \
    push_byte(PFLAGS | 0x20 | b_flag); next_cycle

// ADC operation
#define do_adc(byte) \
    cpu_do_adc_op(&RA, (u8)(byte), &N_FLAG, &Z_FLAG, &PFLAGS); \
    break

// SBC operation
#define do_sbc(byte) \
{ \
    cpu_do_sbc_op(&RA, (u8)(byte), &N_FLAG, &Z_FLAG, &PFLAGS); \
    break; \
}

// CMP operation
#define do_cmp \
    unsigned int tmp = RA - t; \
    set_nz(tmp); \
    (tmp < 0x100) ? (PFLAGS |= PFLAG_C) : (PFLAGS &= ~PFLAG_C); \
    break

// CPX operation
#define do_cpx \
    unsigned int tmp = RX - t; \
    set_nz(tmp); \
    (tmp < 0x100) ? (PFLAGS |= PFLAG_C) : (PFLAGS &= ~PFLAG_C); \
    break

// CPY operation
#define do_cpy \
    unsigned int tmp = RY - t; \
    set_nz(tmp); \
    (tmp < 0x100) ? (PFLAGS |= PFLAG_C) : (PFLAGS &= ~PFLAG_C); \
    break

// BIT operation
#define do_bit \
    Z_FLAG = RA & t; \
    N_FLAG = t; \
    (t & 0x40) ? (PFLAGS |= PFLAG_V) : (PFLAGS &= ~PFLAG_V); \
    break

// ASL operation
#define do_asl(write_cmd) \
    (t & 0x80) ? (PFLAGS |= PFLAG_C) : (PFLAGS &= ~PFLAG_C); \
    next_cycle; write_cmd(ADR, set_nz(t << 1)); next_cycle; \
    break

// LSR operation
#define do_lsr(write_cmd) \
    (t & 0x01) ? (PFLAGS |= PFLAG_C) : (PFLAGS &= ~PFLAG_C); \
    next_cycle; write_cmd(ADR, set_nz(t >> 1)); next_cycle; \
    break

// ROL operation
#define do_rol(write_cmd) \
    next_cycle; write_cmd(ADR, set_nz((t << 1) | (PFLAGS & PFLAG_C))); next_cycle; \
    (t & 0x80) ? (PFLAGS |= PFLAG_C) : (PFLAGS &= ~PFLAG_C); \
    break

// ROR operation
#define do_ror(write_cmd) \
    next_cycle; write_cmd(ADR, set_nz((PFLAGS & PFLAG_C) ? (t >> 1) | 0x80 : (t >> 1))); next_cycle; \
    (t & 0x01) ? (PFLAGS |= PFLAG_C) : (PFLAGS &= ~PFLAG_C); \
    break

// Branch operation
#define branch(flag) \
{ \
    s8 tmp = read_opcode; inc_pc; next_cycle; \
    if (flag) { \
        /* Branch taken */ \
        ADR = RPC + (s8)tmp; \
        if ((ADR ^ RPC) & 0xff00) { \
            /* Page crossed */ \
            read_idle_opcode; next_cycle; \
            if (tmp & 0x80) { \
                read_idle(ADR + 0x100); next_cycle; \
            } else { \
                read_idle(ADR - 0x100); next_cycle; \
            } \
            jump(ADR); \
        } else { \
            /* No page crossed */ \
            opcode |= OPFLAG_INT_DELAYED; \
            read_idle_opcode; next_cycle; \
            jump(ADR); \
        } \
    } \
    break; \
}

// SLO operation
#define do_slo(write_cmd) \
    (t & 0x80) ? (PFLAGS |= PFLAG_C) : (PFLAGS &= ~PFLAG_C); \
    next_cycle; write_cmd(ADR, t <<= 1); next_cycle; \
    set_nz(RA |= t); \
    break

// RLA operation
#define do_rla(write_cmd) \
    unsigned int t2 = (t << 1) | (PFLAGS & PFLAG_C); \
    next_cycle; write_cmd(ADR, t2); next_cycle; \
    (t & 0x80) ? (PFLAGS |= PFLAG_C) : (PFLAGS &= ~PFLAG_C); \
    set_nz(RA &= t2); \
    break

// SRE operation
#define do_sre(write_cmd) \
    (t & 0x01) ? (PFLAGS |= PFLAG_C) : (PFLAGS &= ~PFLAG_C); \
    next_cycle; write_cmd(ADR, t >>= 1); next_cycle; \
    set_nz(RA ^= t); \
    break

// RRA operation
#define do_rra(write_cmd) \
    unsigned int t2 = (PFLAGS & PFLAG_C) ? (t >> 1) | 0x80 : (t >> 1); \
    next_cycle; write_cmd(ADR, t2); next_cycle; \
    (t & 0x01) ? (PFLAGS |= PFLAG_C) : (PFLAGS &= ~PFLAG_C); \
    do_adc(t2);

// DCP operation
#define do_dcp(write_cmd) \
    t = (t - 1) & 0xff; \
    next_cycle; write_cmd(ADR, t); next_cycle; \
    t = RA - t; \
    set_nz(t); \
    (t < 0x100) ? (PFLAGS |= PFLAG_C) : (PFLAGS &= ~PFLAG_C); \
    break

// ISB operation
#define do_isb(write_cmd) \
    t = (t + 1) & 0xff; \
    next_cycle; write_cmd(ADR, t); next_cycle; \
    do_sbc(t);

    // Jump to specified start address
    jump(startadr);

    // Main loop: execute opcodes until stack under-/overflow, RTI, illegal opcode, or max_cycles reached
    u8 quit = 0;
    while (!quit) {
        if(++instruction_low == 0u){
            if(instruction_blocks == 0u || --instruction_blocks == 0u)
                break;
        }

        // Fetch opcode
        u8 opcode = read_opcode; inc_pc; next_cycle;

        // Execute opcode
        switch (opcode) {
/*
 *  Routines for documented opcodes
 */

// Load group
case 0xa9:    // LDA #imm
    read_byte_imm(RA);
    set_nz(RA);
    break;

case 0xa5:    // LDA zero
    read_byte_zero(RA);
    set_nz(RA);
    break;

case 0xb5:    // LDA zero,X
    read_byte_zero_x(RA);
    set_nz(RA);
    break;

case 0xad:    // LDA abs
    read_byte_abs(RA);
    set_nz(RA);
    break;

case 0xbd:    // LDA abs,X
    read_byte_abs_x(RA);
    set_nz(RA);
    break;

case 0xb9:    // LDA abs,Y
    read_byte_abs_y(RA);
    set_nz(RA);
    break;

case 0xa1:    // LDA (ind,X)
    read_byte_ind_x(RA);
    set_nz(RA);
    break;

case 0xb1:    // LDA (ind),Y
    read_byte_ind_y(RA);
    set_nz(RA);
    break;

case 0xa2:    // LDX #imm
    read_byte_imm(RX);
    set_nz(RX);
    break;

case 0xa6:    // LDX zero
    read_byte_zero(RX);
    set_nz(RX);
    break;

case 0xb6:    // LDX zero,Y
    read_byte_zero_y(RX);
    set_nz(RX);
    break;

case 0xae:    // LDX abs
    read_byte_abs(RX);
    set_nz(RX);
    break;

case 0xbe:    // LDX abs,Y
    read_byte_abs_y(RX);
    set_nz(RX);
    break;

case 0xa0:    // LDY #imm
    read_byte_imm(RY);
    set_nz(RY);
    break;

case 0xa4:    // LDY zero
    read_byte_zero(RY);
    set_nz(RY);
    break;

case 0xb4:    // LDY zero,X
    read_byte_zero_x(RY);
    set_nz(RY);
    break;

case 0xac:    // LDY abs
    read_byte_abs(RY);
    set_nz(RY);
    break;

case 0xbc:    // LDY abs,X
    read_byte_abs_x(RY);
    set_nz(RY);
    break;


// Store group
case 0x85:    // STA zero
    read_adr_zero;
    write_zp(ADR, RA); next_cycle;
    break;

case 0x95:    // STA zero,X
    read_adr_zero_x;
    write_zp(ADR, RA); next_cycle;
    break;

case 0x8d:    // STA abs
    read_adr_abs;
    write_byte(ADR, RA); next_cycle;
    break;

case 0x9d:    // STA abs,X
    read_adr_abs_x;
    write_byte(ADR, RA); next_cycle;
    break;

case 0x99:    // STA abs,Y
    read_adr_abs_y;
    write_byte(ADR, RA); next_cycle;
    break;

case 0x81:    // STA (ind,X)
    read_adr_ind_x;
    write_byte(ADR, RA); next_cycle;
    break;

case 0x91:    // STA (ind),Y
    read_adr_ind_y;
    write_byte(ADR, RA); next_cycle;
    break;

case 0x86:    // STX zero
    read_adr_zero;
    write_zp(ADR, RX); next_cycle;
    break;

case 0x96:    // STX zero,Y
    read_adr_zero_y;
    write_zp(ADR, RX); next_cycle;
    break;

case 0x8e:    // STX abs
    read_adr_abs;
    write_byte(ADR, RX); next_cycle;
    break;

case 0x84:    // STY zero
    read_adr_zero;
    write_zp(ADR, RY); next_cycle;
    break;

case 0x94:    // STY zero,X
    read_adr_zero_x;
    write_zp(ADR, RY); next_cycle;
    break;

case 0x8c:    // STY abs
    read_adr_abs;
    write_byte(ADR, RY); next_cycle;
    break;


// Transfer group
case 0xaa:    // TAX
    set_nz(RX = RA);
    read_idle_opcode; next_cycle;
    break;

case 0x8a:    // TXA
    set_nz(RA = RX);
    read_idle_opcode; next_cycle;
    break;

case 0xa8:    // TAY
    set_nz(RY = RA);
    read_idle_opcode; next_cycle;
    break;

case 0x98:    // TYA
    set_nz(RA = RY);
    read_idle_opcode; next_cycle;
    break;

case 0xba:    // TSX
    set_nz(RX = RSP);
    read_idle_opcode; next_cycle;
    break;

case 0x9a:    // TXS
    RSP = RX;
    read_idle_opcode; next_cycle;
    break;


// Arithmetic group
case 0x69: {// ADC #imm
    u8 t;
    read_byte_imm(t);
    do_adc(t);
}
case 0x65: {// ADC zero
    u8 t;
    read_byte_zero(t);
    do_adc(t);
}
case 0x75: {// ADC zero,X
    u8 t;
    read_byte_zero_x(t);
    do_adc(t);
}
case 0x6d: {// ADC abs
    u8 t;
    read_byte_abs(t);
    do_adc(t);
}
case 0x7d: {// ADC abs,X
    u8 t;
    read_byte_abs_x(t);
    do_adc(t);
}
case 0x79: {// ADC abs,Y
    u8 t;
    read_byte_abs_y(t);
    do_adc(t);
}
case 0x61: {// ADC (ind,X)
    u8 t;
    read_byte_ind_x(t);
    do_adc(t);
}
case 0x71: {// ADC (ind),Y
    u8 t;
    read_byte_ind_y(t);
    do_adc(t);
}
case 0xe9:    // SBC #imm
#if UZESID_ENABLE_ILLEGAL_OPS
case 0xeb:    // Undocumented opcode
#endif
{
    u8 t;
    read_byte_imm(t);
    do_sbc(t);
}
case 0xe5: {// SBC zero
    u8 t;
    read_byte_zero(t);
    do_sbc(t);
}
case 0xf5: {// SBC zero,X
    u8 t;
    read_byte_zero_x(t);
    do_sbc(t);
}
case 0xed: {// SBC abs
    u8 t;
    read_byte_abs(t);
    do_sbc(t);
}
case 0xfd: {// SBC abs,X
    u8 t;
    read_byte_abs_x(t);
    do_sbc(t);
}
case 0xf9: {// SBC abs,Y
    u8 t;
    read_byte_abs_y(t);
    do_sbc(t);
}
case 0xe1: {// SBC (ind,X)
    u8 t;
    read_byte_ind_x(t);
    do_sbc(t);
}
case 0xf1: {// SBC (ind),Y
    u8 t;
    read_byte_ind_y(t);
    do_sbc(t);
}


// Increment/decrement group
case 0xe8:    // INX
    set_nz(++RX);
    read_idle_opcode; next_cycle;
    break;

case 0xca:    // DEX
    set_nz(--RX);
    read_idle_opcode; next_cycle;
    break;

case 0xc8:    // INY
    set_nz(++RY);
    read_idle_opcode; next_cycle;
    break;

case 0x88:    // DEY
    set_nz(--RY);
    read_idle_opcode; next_cycle;
    break;

case 0xe6: {// INC zero
    unsigned int t;
    read_byte_zero(t);
    next_cycle; write_zp(ADR, set_nz(t + 1)); next_cycle;
    break;
}
case 0xf6: {// INC zero,X
    unsigned int t;
    read_byte_zero_x(t);
    next_cycle; write_zp(ADR, set_nz(t + 1)); next_cycle;
    break;
}
case 0xee: {// INC abs
    unsigned int t;
    read_byte_abs(t);
    next_cycle; write_byte_rmw(ADR, set_nz(t + 1)); next_cycle;
    break;
}
case 0xfe: {// INC abs,X
    read_adr_abs_x;
    unsigned int t = read_byte(ADR); next_cycle;
    next_cycle; write_byte_rmw(ADR, set_nz(t + 1)); next_cycle;
    break;
}
case 0xc6: {// DEC zero
    unsigned int t;
    read_byte_zero(t);
    next_cycle; write_zp(ADR, set_nz(t - 1)); next_cycle;
    break;
}
case 0xd6: {// DEC zero,X
    unsigned int t;
    read_byte_zero_x(t);
    next_cycle; write_zp(ADR, set_nz(t - 1)); next_cycle;
    break;
}
case 0xce: {// DEC abs
    unsigned int t;
    read_byte_abs(t);
    next_cycle; write_byte_rmw(ADR, set_nz(t - 1)); next_cycle;
    break;
}
case 0xde: {// DEC abs,X
    read_adr_abs_x;
    unsigned int t = read_byte(ADR); next_cycle;
    next_cycle; write_byte_rmw(ADR, set_nz(t - 1)); next_cycle;
    break;
}


// Logic group
case 0x29: {// AND #imm
    u8 t;
    read_byte_imm(t);
    set_nz(RA &= t);
    break;
}
case 0x25: {// AND zero
    u8 t;
    read_byte_zero(t);
    set_nz(RA &= t);
    break;
}
case 0x35: {// AND zero,X
    u8 t;
    read_byte_zero_x(t);
    set_nz(RA &= t);
    break;
}
case 0x2d: {// AND abs
    u8 t;
    read_byte_abs(t);
    set_nz(RA &= t);
    break;
}
case 0x3d: {// AND abs,X
    u8 t;
    read_byte_abs_x(t);
    set_nz(RA &= t);
    break;
}
case 0x39: {// AND abs,Y
    u8 t;
    read_byte_abs_y(t);
    set_nz(RA &= t);
    break;
}
case 0x21: {// AND (ind,X)
    u8 t;
    read_byte_ind_x(t);
    set_nz(RA &= t);
    break;
}
case 0x31: {// AND (ind),Y
    u8 t;
    read_byte_ind_y(t);
    set_nz(RA &= t);
    break;
}
case 0x09: {// ORA #imm
    u8 t;
    read_byte_imm(t);
    set_nz(RA |= t);
    break;
}
case 0x05: {// ORA zero
    u8 t;
    read_byte_zero(t);
    set_nz(RA |= t);
    break;
}
case 0x15: {// ORA zero,X
    u8 t;
    read_byte_zero_x(t);
    set_nz(RA |= t);
    break;
}
case 0x0d: {// ORA abs
    u8 t;
    read_byte_abs(t);
    set_nz(RA |= t);
    break;
}
case 0x1d: {// ORA abs,X
    u8 t;
    read_byte_abs_x(t);
    set_nz(RA |= t);
    break;
}
case 0x19: {// ORA abs,Y
    u8 t;
    read_byte_abs_y(t);
    set_nz(RA |= t);
    break;
}
case 0x01: {// ORA (ind,X)
    u8 t;
    read_byte_ind_x(t);
    set_nz(RA |= t);
    break;
}
case 0x11: {// ORA (ind),Y
    u8 t;
    read_byte_ind_y(t);
    set_nz(RA |= t);
    break;
}
case 0x49: {// EOR #imm
    u8 t;
    read_byte_imm(t);
    set_nz(RA ^= t);
    break;
}
case 0x45: {// EOR zero
    u8 t;
    read_byte_zero(t);
    set_nz(RA ^= t);
    break;
}
case 0x55: {// EOR zero,X
    u8 t;
    read_byte_zero_x(t);
    set_nz(RA ^= t);
    break;
}
case 0x4d: {// EOR abs
    u8 t;
    read_byte_abs(t);
    set_nz(RA ^= t);
    break;
}
case 0x5d: {// EOR abs,X
    u8 t;
    read_byte_abs_x(t);
    set_nz(RA ^= t);
    break;
}
case 0x59: {// EOR abs,Y
    u8 t;
    read_byte_abs_y(t);
    set_nz(RA ^= t);
    break;
}
case 0x41: {// EOR (ind,X)
    u8 t;
    read_byte_ind_x(t);
    set_nz(RA ^= t);
    break;
}
case 0x51: {// EOR (ind),Y
    u8 t;
    read_byte_ind_y(t);
    set_nz(RA ^= t);
    break;
}


// Compare group
case 0xc9: {// CMP #imm
    u8 t;
    read_byte_imm(t);
    do_cmp;
}
case 0xc5: {// CMP zero
    u8 t;
    read_byte_zero(t);
    do_cmp;
}
case 0xd5: {// CMP zero,X
    u8 t;
    read_byte_zero_x(t);
    do_cmp;
}
case 0xcd: {// CMP abs
    u8 t;
    read_byte_abs(t);
    do_cmp;
}
case 0xdd: {// CMP abs,X
    u8 t;
    read_byte_abs_x(t);
    do_cmp;
}
case 0xd9: {// CMP abs,Y
    u8 t;
    read_byte_abs_y(t);
    do_cmp;
}
case 0xc1: {// CMP (ind,X)
    u8 t;
    read_byte_ind_x(t);
    do_cmp;
}
case 0xd1: {// CMP (ind),Y
    u8 t;
    read_byte_ind_y(t);
    do_cmp;
}
case 0xe0: {// CPX #imm
    u8 t;
    read_byte_imm(t);
    do_cpx;
}
case 0xe4: {// CPX zero
    u8 t;
    read_byte_zero(t);
    do_cpx;
}
case 0xec: {// CPX abs
    u8 t;
    read_byte_abs(t);
    do_cpx;
}
case 0xc0: {// CPY #imm
    u8 t;
    read_byte_imm(t);
    do_cpy;
}
case 0xc4: {// CPY zero
    u8 t;
    read_byte_zero(t);
    do_cpy;
}
case 0xcc: {// CPY abs
    u8 t;
    read_byte_abs(t);
    do_cpy;
}


// Bit-test group
case 0x24: {// BIT zero
    u8 t;
    read_byte_zero(t);
    do_bit;
}
case 0x2c: {// BIT abs
    u8 t;
    read_byte_abs(t);
    do_bit;
}


// Shift/rotate group
case 0x0a:    // ASL A
    (RA & 0x80) ? (PFLAGS |= PFLAG_C) : (PFLAGS &= ~PFLAG_C);
    set_nz(RA <<= 1);
    read_idle_opcode; next_cycle;
    break;

case 0x06: {// ASL zero
    unsigned int t;
    read_byte_zero(t);
    do_asl(write_zp);
}
case 0x16: {// ASL zero,X
    unsigned int t;
    read_byte_zero_x(t);
    do_asl(write_zp);
}
case 0x0e: {// ASL abs
    unsigned int t;
    read_byte_abs(t);
    do_asl(write_byte_rmw);
}
case 0x1e: {// ASL abs,X
    read_adr_abs_x;
    unsigned int t = read_byte(ADR); next_cycle;
    do_asl(write_byte_rmw);
}
case 0x4a:    // LSR A
    (RA & 0x01) ? (PFLAGS |= PFLAG_C) : (PFLAGS &= ~PFLAG_C);
    set_nz(RA >>= 1);
    read_idle_opcode; next_cycle;
    break;

case 0x46: {// LSR zero
    unsigned int t;
    read_byte_zero(t);
    do_lsr(write_zp);
}
case 0x56: {// LSR zero,X
    unsigned int t;
    read_byte_zero_x(t);
    do_lsr(write_zp);
}
case 0x4e: {// LSR abs
    unsigned int t;
    read_byte_abs(t);
    do_lsr(write_byte_rmw);
}
case 0x5e: {// LSR abs,X
    read_adr_abs_x;
    unsigned int t = read_byte(ADR); next_cycle;
    do_lsr(write_byte_rmw);
}
case 0x2a: {// ROL A
    u8 t = RA;
    set_nz(RA = (RA << 1) | (PFLAGS & PFLAG_C));
    (t & 0x80) ? (PFLAGS |= PFLAG_C) : (PFLAGS &= ~PFLAG_C);
    read_idle_opcode; next_cycle;
    break;
}
case 0x26: {// ROL zero
    unsigned int t;
    read_byte_zero(t);
    do_rol(write_zp);
}
case 0x36: {// ROL zero,X
    unsigned int t;
    read_byte_zero_x(t);
    do_rol(write_zp);
}
case 0x2e: {// ROL abs
    unsigned int t;
    read_byte_abs(t);
    do_rol(write_byte_rmw);
}
case 0x3e: {// ROL abs,X
    read_adr_abs_x;
    unsigned int t = read_byte(ADR); next_cycle;
    do_rol(write_byte_rmw);
}
case 0x6a: {// ROR A
    u8 t = RA;
    set_nz(RA = ((PFLAGS & PFLAG_C) ? ((RA >> 1) | 0x80) : (RA >> 1)));
    (t & 0x01) ? (PFLAGS |= PFLAG_C) : (PFLAGS &= ~PFLAG_C);
    read_idle_opcode; next_cycle;
    break;
}
case 0x66: {// ROR zero
    unsigned int t;
    read_byte_zero(t);
    do_ror(write_zp);
}
case 0x76: {// ROR zero,X
    unsigned int t;
    read_byte_zero_x(t);
    do_ror(write_zp);
}
case 0x6e:    {// ROR abs
    unsigned int t;
    read_byte_abs(t);
    do_ror(write_byte_rmw);
}
case 0x7e:    {// ROR abs,X
    read_adr_abs_x;
    unsigned int t = read_byte(ADR); next_cycle;
    do_ror(write_byte_rmw);
}


// Stack group
case 0x48:    // PHA
    read_idle_opcode; next_cycle;
    push_byte(RA); next_cycle;
    break;

case 0x68:    // PLA
    read_idle_opcode; next_cycle;
    read_idle_stack(RSP); next_cycle;
    set_nz(RA = pop_byte); next_cycle;
    break;

case 0x08:    // PHP
    read_idle_opcode; next_cycle;
    push_flags(PFLAG_B);
    break;

case 0x28: {// PLP
    read_idle_opcode; next_cycle;
    read_idle_stack(RSP); next_cycle;
    u8 old_pflags = PFLAGS;
    pop_flags;
    if (!(old_pflags & PFLAG_I) && (PFLAGS & PFLAG_I))
        opcode |= OPFLAG_IRQ_DISABLED;
    else if ((old_pflags & PFLAG_I) && !(PFLAGS & PFLAG_I))
        opcode |= OPFLAG_IRQ_ENABLED;
    break;
}


// Jump/branch group
case 0x4c:    // JMP abs
    read_adr_abs;
    jump(ADR);
    break;

case 0x6c: {// JMP (ind)
    read_adr_abs;
    u8 t = read_byte(ADR); next_cycle;
    jump(t | (read_byte(((ADR + 1) & 0xff) | (ADR & 0xff00)) << 8)); next_cycle;
    break;
}
case 0x20: {// JSR abs
    u8 t = read_opcode; inc_pc; next_cycle;
    read_idle_stack(RSP); next_cycle;
    push_byte(RPC >> 8); next_cycle;
    push_byte(RPC); next_cycle;
    jump(t | (read_opcode << 8)); next_cycle;
    break;
}
case 0x60: {// RTS
    read_idle_opcode; next_cycle;
    read_idle_stack(RSP); next_cycle;
    u8 t = pop_byte; next_cycle;
    jump(t | (pop_byte << 8)); inc_pc; next_cycle;
    read_idle_opcode; next_cycle;
    break;
}
case 0x40: {// RTI
    quit = 1;
    break;
}
case 0x00: {// BRK
    read_idle_opcode; inc_pc; next_cycle;
    push_byte(RPC >> 8); next_cycle;
    push_byte(RPC); next_cycle;
    push_flags(PFLAG_B);
    PFLAGS |= PFLAG_I;
    u8 t = read_byte(0xfffe); next_cycle;
    jump(t | (read_byte(0xffff) << 8 )); next_cycle;
    break;
}
case 0xb0:    // BCS rel
    branch(PFLAGS & PFLAG_C);

case 0x90:    // BCC rel
    branch(!(PFLAGS & PFLAG_C));

case 0xf0:    // BEQ rel
    branch(!Z_FLAG);

case 0xd0:    // BNE rel
    branch(Z_FLAG);

case 0x70:    // BVS rel
    branch(PFLAGS & PFLAG_V);

case 0x50:    // BVC rel
    branch(!(PFLAGS & PFLAG_V));

case 0x30:    // BMI rel
    branch(N_FLAG & 0x80);

case 0x10:    // BPL rel
    branch(!(N_FLAG & 0x80));


// Flags group
case 0x38:    // SEC
    PFLAGS |= PFLAG_C;
    read_idle_opcode; next_cycle;
    break;

case 0x18:    // CLC
    PFLAGS &= ~PFLAG_C;
    read_idle_opcode; next_cycle;
    break;

case 0xf8:    // SED
    PFLAGS |= PFLAG_D;
    read_idle_opcode; next_cycle;
    break;

case 0xd8:    // CLD
    PFLAGS &= ~PFLAG_D;
    read_idle_opcode; next_cycle;
    break;

case 0x78:    // SEI
    if (!(PFLAGS & PFLAG_I))
        opcode |= OPFLAG_IRQ_DISABLED;
    PFLAGS |= PFLAG_I;
    read_idle_opcode; next_cycle;
    break;

case 0x58:    // CLI
    if (PFLAGS & PFLAG_I)
        opcode |= OPFLAG_IRQ_ENABLED;
    PFLAGS &= ~PFLAG_I;
    read_idle_opcode; next_cycle;
    break;

case 0xb8:    // CLV
    PFLAGS &= ~PFLAG_V;
    read_idle_opcode; next_cycle;
    break;


// NOP group
case 0xea:    // NOP
    read_idle_opcode; next_cycle;
    break;


#if UZESID_ENABLE_ILLEGAL_OPS
/*
 *  Routines for undocumented opcodes
 */

// Load A/X group
case 0xa7:    // LAX zero
    read_byte_zero(RA);
    set_nz(RX = RA);
    break;

case 0xb7:    // LAX zero,Y
    read_byte_zero_y(RA);
    set_nz(RX = RA);
    break;

case 0xaf:    // LAX abs
    read_byte_abs(RA);
    set_nz(RX = RA);
    break;

case 0xbf:    // LAX abs,Y
    read_byte_abs_y(RA);
    set_nz(RX = RA);
    break;

case 0xa3:    // LAX (ind,X)
    read_byte_ind_x(RA);
    set_nz(RX = RA);
    break;

case 0xb3:    // LAX (ind),Y
    read_byte_ind_y(RA);
    set_nz(RX = RA);
    break;


// Store A/X group
case 0x87:    // SAX zero
    read_adr_zero;
    write_zp(ADR, RA & RX); next_cycle;
    break;

case 0x97:    // SAX zero,Y
    read_adr_zero_y;
    write_zp(ADR, RA & RX); next_cycle;
    break;

case 0x8f:    // SAX abs
    read_adr_abs;
    write_byte(ADR, RA & RX); next_cycle;
    break;

case 0x83:    // SAX (ind,X)
    read_adr_ind_x;
    write_byte(ADR, RA & RX); next_cycle;
    break;


// ASL/ORA group
case 0x07: {// SLO zero
    unsigned int t;
    read_byte_zero(t);
    do_slo(write_zp);
}
case 0x17: {// SLO zero,X
    unsigned int t;
    read_byte_zero_x(t);
    do_slo(write_zp);
}
case 0x0f: {// SLO abs
    unsigned int t;
    read_byte_abs(t);
    do_slo(write_byte_rmw);
}
case 0x1f: {// SLO abs,X
    read_adr_abs_x;
    unsigned int t = read_byte(ADR); next_cycle;
    do_slo(write_byte_rmw);
}
case 0x1b: {// SLO abs,Y
    read_adr_abs_y;
    unsigned int t = read_byte(ADR); next_cycle;
    do_slo(write_byte_rmw);
}
case 0x03: {// SLO (ind,X)
    read_adr_ind_x;
    unsigned int t = read_byte(ADR); next_cycle;
    do_slo(write_byte_rmw);
}
case 0x13: {// SLO (ind),Y
    read_adr_ind_y;
    unsigned int t = read_byte(ADR); next_cycle;
    do_slo(write_byte_rmw);
}


// ROL/AND group
case 0x27: {// RLA zero
    unsigned int t;
    read_byte_zero(t);
    do_rla(write_zp);
}
case 0x37: {// RLA zero,X
    unsigned int t;
    read_byte_zero_x(t);
    do_rla(write_zp);
}
case 0x2f: {// RLA abs
    unsigned int t;
    read_byte_abs(t);
    do_rla(write_byte_rmw);
}
case 0x3f: {// RLA abs,X
    read_adr_abs_x;
    unsigned int t = read_byte(ADR); next_cycle;
    do_rla(write_byte_rmw);
}
case 0x3b: {// RLA abs,Y
    read_adr_abs_y;
    unsigned int t = read_byte(ADR); next_cycle;
    do_rla(write_byte_rmw);
}
case 0x23: {// RLA (ind,X)
    read_adr_ind_x;
    unsigned int t = read_byte(ADR); next_cycle;
    do_rla(write_byte_rmw);
}
case 0x33: {// RLA (ind),Y
    read_adr_ind_y;
    unsigned int t = read_byte(ADR); next_cycle;
    do_rla(write_byte_rmw);
}


// LSR/EOR group
case 0x47: {// SRE zero
    unsigned int t;
    read_byte_zero(t);
    do_sre(write_zp);
}
case 0x57: {// SRE zero,X
    unsigned int t;
    read_byte_zero_x(t);
    do_sre(write_zp);
}
case 0x4f: {// SRE abs
    unsigned int t;
    read_byte_abs(t);
    do_sre(write_byte_rmw);
}
case 0x5f: {// SRE abs,X
    read_adr_abs_x;
    unsigned int t = read_byte(ADR); next_cycle;
    do_sre(write_byte_rmw);
}
case 0x5b: {// SRE abs,Y
    read_adr_abs_y;
    unsigned int t = read_byte(ADR); next_cycle;
    do_sre(write_byte_rmw);
}
case 0x43: {// SRE (ind,X)
    read_adr_ind_x;
    unsigned int t = read_byte(ADR); next_cycle;
    do_sre(write_byte_rmw);
}
case 0x53: {// SRE (ind),Y
    read_adr_ind_y;
    unsigned int t = read_byte(ADR); next_cycle;
    do_sre(write_byte_rmw);
}


// ROR/ADC group
case 0x67: {// RRA zero
    unsigned int t;
    read_byte_zero(t);
    do_rra(write_zp);
}
case 0x77: {// RRA zero,X
    unsigned int t;
    read_byte_zero_x(t);
    do_rra(write_zp);
}
case 0x6f: {// RRA abs
    unsigned int t;
    read_byte_abs(t);
    do_rra(write_byte_rmw);
}
case 0x7f: {// RRA abs,X
    read_adr_abs_x;
    unsigned int t = read_byte(ADR); next_cycle;
    do_rra(write_byte_rmw);
}
case 0x7b: {// RRA abs,Y
    read_adr_abs_y;
    unsigned int t = read_byte(ADR); next_cycle;
    do_rra(write_byte_rmw);
}
case 0x63: {// RRA (ind,X)
    read_adr_ind_x;
    unsigned int t = read_byte(ADR); next_cycle;
    do_rra(write_byte_rmw);
}
case 0x73: {// RRA (ind),Y
    read_adr_ind_y;
    unsigned int t = read_byte(ADR); next_cycle;
    do_rra(write_byte_rmw);
}


// DEC/CMP group
case 0xc7: {// DCP zero
    unsigned int t;
    read_byte_zero(t);
    do_dcp(write_zp);
}
case 0xd7: {// DCP zero,X
    unsigned int t;
    read_byte_zero_x(t);
    do_dcp(write_zp);
}
case 0xcf: {// DCP abs
    unsigned int t;
    read_byte_abs(t);
    do_dcp(write_byte_rmw);
}
case 0xdf: {// DCP abs,X
    read_adr_abs_x;
    unsigned int t = read_byte(ADR); next_cycle;
    do_dcp(write_byte_rmw);
}
case 0xdb: {// DCP abs,Y
    read_adr_abs_y;
    unsigned int t = read_byte(ADR); next_cycle;
    do_dcp(write_byte_rmw);
}
case 0xc3: {// DCP (ind,X)
    read_adr_ind_x;
    unsigned int t = read_byte(ADR); next_cycle;
    do_dcp(write_byte_rmw);
}
case 0xd3: {// DCP (ind),Y
    read_adr_ind_y;
    unsigned int t = read_byte(ADR); next_cycle;
    do_dcp(write_byte_rmw);
}


// INC/SBC group
case 0xe7: {// ISB zero
    unsigned int t;
    read_byte_zero(t);
    do_isb(write_zp);
}
case 0xf7: {// ISB zero,X
    unsigned int t;
    read_byte_zero_x(t);
    do_isb(write_zp);
}
case 0xef: {// ISB abs
    unsigned int t;
    read_byte_abs(t);
    do_isb(write_byte_rmw);
}
case 0xff: {// ISB abs,X
    read_adr_abs_x;
    unsigned int t = read_byte(ADR); next_cycle;
    do_isb(write_byte_rmw);
}
case 0xfb: {// ISB abs,Y
    read_adr_abs_y;
    unsigned int t = read_byte(ADR); next_cycle;
    do_isb(write_byte_rmw);
}
case 0xe3: {// ISB (ind,X)
    read_adr_ind_x;
    unsigned int t = read_byte(ADR); next_cycle;
    do_isb(write_byte_rmw);
}
case 0xf3: {// ISB (ind),Y
    read_adr_ind_y;
    unsigned int t = read_byte(ADR); next_cycle;
    do_isb(write_byte_rmw);
}


// Complex functions
case 0x0b:    // ANC #imm
case 0x2b: {
    u8 t;
    read_byte_imm(t);
    set_nz(RA &= t);
    (N_FLAG & 0x80) ? (PFLAGS |= PFLAG_C) : (PFLAGS &= ~PFLAG_C);
    break;
}
case 0x4b: {// ASR #imm
    u8 t;
    read_byte_imm(t);
    RA &= t;
    (RA & 0x01) ? (PFLAGS |= PFLAG_C) : (PFLAGS &= ~PFLAG_C);
    set_nz(RA >>= 1);
    break;
}
case 0x6b: {// ARR #imm
    unsigned int t;
    read_byte_imm(t);
    t &= RA;
    RA = ((PFLAGS & PFLAG_C) ? (t >> 1) | 0x80 : (t >> 1));
    if (PFLAGS & PFLAG_D) {
        N_FLAG = (PFLAGS & PFLAG_C) << 7;
        Z_FLAG = RA;
        ((t ^ RA) & 0x40) ? (PFLAGS |= PFLAG_V) : (PFLAGS &= ~PFLAG_V);
        if ((t & 0x0f) + (t & 0x01) > 5)
            RA = (RA & 0xf0) | ((RA + 6) & 0x0f);
        (((t + (t & 0x10)) & 0x1f0) > 0x50) ? (PFLAGS |= PFLAG_C, RA += 0x60) : (PFLAGS &= ~PFLAG_C);
    } else {
        set_nz(RA);
        (RA & 0x40) ? (PFLAGS |= PFLAG_C) : (PFLAGS &= ~PFLAG_C);
        ((RA & 0x40) ^ ((RA & 0x20) << 1)) ? (PFLAGS |= PFLAG_V) : (PFLAGS &= ~PFLAG_V);
    }
    break;
}
case 0x8b: {// ANE #imm
    u8 t;
    read_byte_imm(t);
    set_nz(RA = (RA | 0xee) & RX & t);
    break;
}
case 0x93: {// SHA (ind),Y
    read_adr_ind_y;
    write_byte(ADR, RA & RX & (((ADR - RY) >> 8) + 1)); next_cycle;
    break;
}
case 0x9b: {// SHS abs,Y
    read_adr_abs_y;
    write_byte(ADR, (RSP = RA & RX) & (((ADR - RY) >> 8) + 1)); next_cycle;
    break;
}
case 0x9c: {// SHY abs,X
    read_adr_abs_x;
    write_byte(ADR, RY & (((ADR - RX) >> 8) + 1)); next_cycle;
    break;
}
case 0x9e: {// SHX abs,Y
    read_adr_abs_y;
    write_byte(ADR, RX & (((ADR - RY) >> 8) + 1)); next_cycle;
    break;
}
case 0x9f: {// SHA abs,Y
    read_adr_abs_y;
    write_byte(ADR, RA & RX & (((ADR - RY) >> 8) + 1)); next_cycle;
    break;
}
case 0xab: {// LXA #imm
    u8 t;
    read_byte_imm(t);
    set_nz(RA = RX = (RA | 0xee) & t);
    break;
}
case 0xbb: {// LAS abs,Y
    u8 t;
    read_byte_abs_y(t);
    set_nz(RA = RX = RSP = t & RSP);
    break;
}
case 0xcb: {// SBX #imm
    unsigned int t;
    read_byte_imm(t);
    set_nz(RX = t = (RA & RX) - t);
    (t < 0x100) ? (PFLAGS |= PFLAG_C) : (PFLAGS &= ~PFLAG_C);
    break;
}


// NOP group
case 0x1a:    // NOP
case 0x3a:
case 0x5a:
case 0x7a:
case 0xda:
case 0xfa:
    read_idle_opcode; next_cycle;
    break;

case 0x80:    // NOP #imm
case 0x82:
case 0x89:
case 0xc2:
case 0xe2:
    read_idle_opcode; inc_pc; next_cycle;
    break;

case 0x04:    // NOP zero
case 0x44:
case 0x64:
    read_adr_zero;
    read_idle_zp(ADR); next_cycle;
    break;

case 0x14:    // NOP zero,X
case 0x34:
case 0x54:
case 0x74:
case 0xd4:
case 0xf4:
    read_adr_zero_x;
    read_idle_zp(ADR); next_cycle;
    break;

case 0x0c:    // NOP abs
    read_adr_abs;
    read_idle(ADR); next_cycle;
    break;

case 0x1c:    // NOP abs,X
case 0x3c:
case 0x5c:
case 0x7c:
case 0xdc:
case 0xfc: {
    u8 t; (void)t;//u8 t;
    read_byte_abs_x(t);
    break;
}


#endif

// Jam group
case 0x02:
case 0x12:
case 0x22:
case 0x32:
case 0x42:
case 0x52:
case 0x62:
case 0x72:
case 0x92:
case 0xb2:
case 0xd2:
    goto illegal_op;
            case 0xf2:
            default:
illegal_op:        quit = 1;
                break;
        }
    }
}
