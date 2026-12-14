#!/usr/bin/env python3
"""Run the real client with a local X11 mock and a pipe-connected child."""
import socket,struct,subprocess,sys,time
from pathlib import Path
root=Path(__file__).resolve().parents[2]
def exact(sock,n):
 b=b''
 while len(b)<n:
  c=sock.recv(n-len(b))
  if not c: raise EOFError()
  b+=c
 return b
def u16(b,p,v): struct.pack_into('<H',b,p,v)
def u32(b,p,v): struct.pack_into('<I',b,p,v)
listener=socket.socket()
for port in range(16000,17000):
 try: listener.bind(('127.0.0.1',port)); break
 except OSError: pass
else: raise SystemExit('no local test port')
listener.listen(1);listener.settimeout(10)
proc=subprocess.Popen([root/'build/a2xterm-host','-d',f'127.0.0.1:{port-6000}','-e','read x; echo got$x'],stdout=subprocess.PIPE,stderr=subprocess.PIPE)
try:
 conn,_=listener.accept();conn.settimeout(15)
 assert exact(conn,12)[0]==ord('l')
 rep=bytearray(96);rep[0]=1;rep[2]=11;u16(rep,6,22)
 u32(rep,8,11);u32(rep,12,0x400000);u32(rep,16,0x3fffff)
 u16(rep,26,65535);rep[28]=1;rep[29]=1;rep[34]=8;rep[35]=63
 rep[40]=24;rep[41]=32;rep[42]=32
 u32(rep,48,0x123);u32(rep,56,0xffffff)
 u16(rep,68,1024);u16(rep,70,768);rep[86]=24
 conn.sendall(rep)
 seen=[]; texts=[]; after=False; sent=False; later_texts=0
 while True:
  try: h=exact(conn,4)
  except EOFError: break
  size=struct.unpack_from('<H',h,2)[0]*4
  assert size>=4 and size<=4096
  q=h+exact(conn,size-4);op=q[0];seen.append(op)
  if op==1:
   assert struct.unpack_from('<HH',q,16)==(720,408)
  if op==70:
   # A2-1013: clear rectangles now cover only the dirty span
   # (whole cells, 9 px each); the first frame still clears full rows.
   w,h=struct.unpack_from('<HH',q,16)
   assert h==17 and 9<=w<=720 and w%9==0,(w,h)
   if seen.count(70)==1: assert w==720
  if op==101:
   first,count=q[4],q[5]
   r=bytearray(32);r[0]=1;r[1]=2;u32(r,4,count*2)
   for code in range(first,first+count):
    symbol={38:ord('x'),36:0xff0d}.get(code,0)
    r.extend(struct.pack('<II',symbol,ord('X') if code==38 else 0))
   conn.sendall(r)
  elif op==47:
   r=bytearray(60);r[0]=1;u32(r,4,7)
   u16(r,12,9);u16(r,28,9);u16(r,52,14);u16(r,54,3);conn.sendall(r)
  elif op==76:
   t=q[16:16+q[1]];texts.append(t)
   if sent: later_texts+=1
   if len(texts)==25:
    sent=True
    for code in (38,36):
     e=bytearray(32);e[0]=2;e[1]=code;conn.sendall(e)
   if b'gotx' in t: after=True
  if after: break
 conn.close()
 rc=proc.wait(timeout=10)
 assert rc==0,(rc,proc.stderr.read())
 assert all(op in seen for op in (1,45,47,101,55,56,8,70,76)),seen
 assert any(b'gotx' in t for t in texts),texts
 assert later_texts <= 3, ('unexpected full redraw',later_texts)
 print('a2xterm mock: PASS (queries, window, key through child, redraw, EOF)')
finally:
 listener.close()
 if proc.poll() is None: proc.kill();proc.wait()
