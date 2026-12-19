#!/usr/bin/env python3
"""Deterministic DOS-order catalog, sparse file and corruption checks."""
import subprocess,sys,tempfile
from pathlib import Path
exe=Path(sys.argv[1]).resolve()
def run(*a,ok=True):
 r=subprocess.run([exe,*map(str,a)],capture_output=True)
 assert (r.returncode==0)==ok,(a,r.stdout,r.stderr)
 return r.stdout
with tempfile.TemporaryDirectory() as d:
 p=Path(d); image=bytearray(143360)
 def sec(t,s): return (t*16+s)*256
 v=sec(17,0);image[v+1:v+3]=bytes([17,15]);image[v+0x34:v+0x38]=bytes([35,16,0,1])
 c=sec(17,15);e=c+11
 image[e:e+3]=bytes([18,0,0]);image[e+3:e+33]=b'HELLO'.ljust(30,b' ');image[e+33:e+35]=bytes([3,0])
 t=sec(18,0);image[t+12:t+18]=bytes([18,1,0,0,18,2])
 image[sec(18,1):sec(18,1)+256]=bytes(range(256))
 image[sec(18,2):sec(18,2)+256]=b'Z'*256
 f=p/'disk.do';f.write_bytes(image)
 assert b'HELLO' in run('-l',f)
 out=p/'copy';run('-x',f,'hello',out)
 assert out.read_bytes()==bytes(range(256))+bytes(256)+b'Z'*256
 run('-x',f,'HELLO',out,ok=False)
 assert out.read_bytes()==bytes(range(256))+bytes(256)+b'Z'*256
 # Binary header carries a load address and little-endian payload length.
 image[e+2]=4; image[sec(18,1):sec(18,1)+7]=b"\x00\x20\x03\x00ABC"
 f.write_bytes(image)
 binary=p/'binary';run('-x',f,'HELLO',binary);assert binary.read_bytes()==b'ABC'
 image[e+2]=0
 image[c+1:c+3]=bytes([17,15]);f.write_bytes(image)
 run('-l',f,ok=False)
 image[c+1:c+3]=b'\0\0'; image[t+1:t+3]=bytes([18,0]);f.write_bytes(image)
 bad=p/'bad';run('-x',f,'HELLO',bad,ok=False);assert not bad.exists()
 print('dos33cp: PASS (catalog, sparse sectors, exclusive output, cycles)')
