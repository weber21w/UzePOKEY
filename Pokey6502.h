#ifndef UZEPOKEY_6502_H
#define UZEPOKEY_6502_H

#include <uzebox.h>

typedef u32 cycle_t;

void CPUExecute(u16 startadr, u8 a, u8 x, u8 y, cycle_t max_cycles);
void MemoryInit(void);
void MemoryClear(void);
u8 CPUPeekByte(u16 adr);
void CPUPokeByte(u16 adr, u8 byte);
void CPUPokeBlock(u16 adr, const u8 *src, u16 len);

/* Implemented by Sap.c. */
u8 UzePokeySapHwRead(u16 adr);
void UzePokeySapHwWrite(u16 adr, u8 value);

extern u8 *g_uzepokey_workbuf;

#endif
