#!/usr/bin/env python3
"""Validate a UzePOKEY LIDX/USDC database and its UZPD streams."""
from __future__ import annotations
import hashlib, struct, sys, zlib
from pathlib import Path

LIDX = struct.Struct('<4sBBHIIIIIIIIII16s')

def align_up(v: int, a: int) -> int:
    return (v + a - 1) & ~(a - 1)

def crc_zeroed(data: bytes | bytearray, off: int) -> int:
    b=bytearray(data); b[off:off+4]=b'\0'*4
    return zlib.crc32(b)&0xffffffff

def sap_songs(path: Path) -> int:
    data=path.read_bytes(); marker=data.find(b'\xff\xff')
    if marker < 0 or not data.startswith(b'SAP'):
        raise ValueError(f'{path}: invalid SAP')
    text=data[:marker].decode('latin1','replace').replace('\r','\n')
    for line in text.splitlines():
        if line.startswith('SONGS '): return max(1,int(line[6:].strip()))
    return 1

def main(argv=None) -> int:
    args=sys.argv[1:] if argv is None else argv
    tool=Path(__file__).resolve().parent
    db_path=Path(args[0]).resolve() if args else tool/'ASMA_writable.bin'
    blob=db_path.read_bytes()
    if len(blob)<LIDX.size: raise ValueError('database too short')
    fields=LIDX.unpack_from(blob,0)
    if fields[0]!=b'LIDX' or fields[1]!=1: raise ValueError('invalid LIDX')
    usdc_base=align_up(fields[9]+fields[10],512)
    h=bytearray(blob[usdc_base:usdc_base+64])
    if len(h)!=64 or h[:4]!=b'USDC': raise ValueError('missing USDC')
    if crc_zeroed(h,48)!=struct.unpack_from('<I',h,48)[0]: raise ValueError('USDC header CRC mismatch')
    block_shift=h[5]; entry_size=struct.unpack_from('<H',h,6)[0]
    dir_count,dir_off,data_off=struct.unpack_from('<I',h,16)[0],struct.unpack_from('<I',h,20)[0],struct.unpack_from('<I',h,28)[0]
    if entry_size!=128: raise ValueError(f'unsupported entry size {entry_size}')
    block_size=1<<block_shift; live=0; keys=set()
    for i in range(dir_count):
        off=usdc_base+dir_off+i*entry_size; e=bytearray(blob[off:off+entry_size])
        if len(e)!=entry_size or e[0]!=1: continue
        if e[1]!=1: raise ValueError(f'entry {i}: unsupported type')
        if crc_zeroed(e,124)!=struct.unpack_from('<I',e,124)[0]: raise ValueError(f'entry {i}: CRC mismatch')
        size=struct.unpack_from('<I',e,20)[0]; subtune=struct.unpack_from('<H',e,28)[0]; first=struct.unpack_from('<I',e,36)[0]
        so=usdc_base+data_off+first*block_size; st=blob[so:so+size]
        if len(st)!=size or st[:4]!=b'UZPD' or st[4]!=3: raise ValueError(f'entry {i}: invalid UZPD')
        if st[6]!=subtune or 56+struct.unpack_from('<I',st,20)[0]!=size: raise ValueError(f'entry {i}: metadata mismatch')
        if st[7]&1: raise ValueError(f'entry {i}: truncated stream')
        key=(bytes(e[4:20]),subtune)
        if key in keys: raise ValueError(f'entry {i}: duplicate key')
        keys.add(key); live+=1
    declared=struct.unpack_from('<I',h,44)[0]
    if live!=declared: raise ValueError(f'live entry count {live} != header {declared}')
    samples=sorted((tool/'saps').glob('*.sap'))
    for sap in samples:
        digest=hashlib.md5(sap.read_bytes()).digest(); songs=sap_songs(sap)
        missing=[n for n in range(songs) if (digest,n) not in keys]
        if missing: raise ValueError(f'{sap.name}: missing subtunes {missing}')
    print(f'{db_path}: valid LIDX/USDC, {live} UZPD stream(s), {len(samples)} sample SAP file(s)')
    return 0
if __name__=='__main__':
    try: raise SystemExit(main())
    except (OSError,ValueError) as e:
        print(f'validation failed: {e}',file=sys.stderr); raise SystemExit(1)
