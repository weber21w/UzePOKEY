#ifndef UZEPOKEY_HOST_PFF_H
#define UZEPOKEY_HOST_PFF_H
#include <stdint.h>
typedef uint8_t BYTE;
typedef uint16_t WORD;
typedef uint16_t UINT;
typedef uint32_t DWORD;
typedef uint8_t FRESULT;
typedef struct { uint32_t fsize; } FATFS;
#define FR_OK 0
#define FR_NOT_READY 1
FRESULT pf_mount(FATFS *fs);
FRESULT pf_open(const char *path);
FRESULT pf_read(void *dst,UINT len,UINT *br);
FRESULT pf_write(const void *src,UINT len,UINT *bw);
FRESULT pf_lseek(DWORD pos);
#endif
