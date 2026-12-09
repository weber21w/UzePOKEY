#ifndef UZEPOKEY_HOST_SPIRAM_H
#define UZEPOKEY_HOST_SPIRAM_H
#include <uzebox.h>
u8 SpiRamInitGetSize(void);
u8 SpiRamReadU8(u8 bank,u16 address);
void SpiRamWriteU8(u8 bank,u16 address,u8 value);
void SpiRamReadInto(u8 bank,u16 address,void *dst,u16 length);
void SpiRamWriteFrom(u8 bank,u16 address,const void *src,u16 length);
void SpiRamSeqWriteStart(u8 bank,u16 address);
void SpiRamSeqWriteU8(u8 value);
void SpiRamSeqWriteEnd(void);
void SpiRamSeqReadStart(u8 bank,u16 address);
u8 SpiRamSeqReadU8(void);
void SpiRamSeqReadEnd(void);
#endif
