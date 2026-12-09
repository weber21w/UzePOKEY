#!/usr/bin/env python3
import argparse, os, shutil, struct
from pathlib import Path
HEADER_SIZE=512
MAX_PROGRAM=61440
DEP_OFF=HEADER_SIZE+MAX_PROGRAM
DEP_LEN_OFF=0x195

def main():
    ap=argparse.ArgumentParser();ap.add_argument('uze',type=Path);ap.add_argument('dependency',type=Path);a=ap.parse_args()
    with a.dependency.open('rb') as f:
        if f.read(4)!=b'UPKC':raise SystemExit('ERROR: dependency is not UPKC')
    dep_size=a.dependency.stat().st_size
    with a.uze.open('rb') as src:
        hdr=bytearray(src.read(HEADER_SIZE))
        if hdr[:6]!=b'UZEBOX':raise SystemExit('ERROR: invalid UZE')
        prog=struct.unpack_from('<I',hdr,8)[0]
        if not 1<=prog<=MAX_PROGRAM:raise SystemExit(f'ERROR: invalid program size {prog}')
        struct.pack_into('<I',hdr,DEP_LEN_OFF,dep_size)
        tmp=a.uze.with_suffix(a.uze.suffix+'.tmp')
        with tmp.open('wb') as dst:
            dst.write(hdr);dst.write(src.read(prog));dst.write(b'\xff'*(DEP_OFF-(HEADER_SIZE+prog)))
            with a.dependency.open('rb') as d:shutil.copyfileobj(d,dst,1024*1024)
        os.replace(tmp,a.uze)
    print(f'Packed UzePOKEY cache: {dep_size} bytes at {DEP_OFF}')
if __name__=='__main__':main()
