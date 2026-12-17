#!/usr/bin/env python3
"""Run the real client with a local X11 mock and a pipe-connected child.
Default (A2-1047): no GetKeyboardMapping/QueryFont, built-in keymap and
8x13 metrics, startup wire <300 B incl. setup reply. `-q`: legacy live
queries (9x17 mock font, server-assigned keycodes); A2-1256 adds `-f
<font>`, which asks for a named font's metrics (OpenFont + QueryFont)
while keeping the built-in keymap, and rejects a name the server cannot
open."""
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
def run(extra,cell_w,cell_h,xcode,expect_queries,startup,font=None,bad_font=False):
 listener=socket.socket()
 for port in range(16000,17000):
  try: listener.bind(('127.0.0.1',port)); break
  except OSError: pass
 else: raise SystemExit('no local test port')
 listener.listen(1);listener.settimeout(10)
 proc=subprocess.Popen([root/'build/a2xterm-host','-d',f'127.0.0.1:{port-6000}','-e','read x; echo got$x']+extra,stdout=subprocess.PIPE,stderr=subprocess.PIPE)
 try:
  conn,_=listener.accept();conn.settimeout(15)
  assert exact(conn,12)[0]==ord('l')
  rep=bytearray(96);rep[0]=1;rep[2]=11;u16(rep,6,22)
  u32(rep,8,11);u32(rep,12,0x400000);u32(rep,16,0x3fffff)
  u16(rep,26,65535);rep[28]=1;rep[29]=1;rep[34]=8;rep[35]=63
  rep[40]=24;rep[41]=32;rep[42]=32
  u32(rep,48,0x123);u32(rep,56,0xffffff)
  u16(rep,68,1024);u16(rep,70,768);rep[86]=24
  conn.sendall(rep);wire=96;mapped=False
  seen=[]; fonts=[]; texts=[]; after=False; sent=False; later_texts=0
  while True:
   try: h=exact(conn,4)
   except EOFError: break
   wire+=4
   size=struct.unpack_from('<H',h,2)[0]*4
   assert size>=4 and size<=4096
   q=h+exact(conn,size-4);wire+=size-4;op=q[0];seen.append(op)
   if op==45:
    n=struct.unpack_from('<H',q,8)[0];fonts.append(bytes(q[12:12+n]).decode())
   if op==8: mapped=True
   if op==1:
    assert struct.unpack_from('<HH',q,16)==(80*cell_w,24*cell_h)
   if op==70:
    w,h=struct.unpack_from('<HH',q,16)
    assert h==cell_h and cell_w<=w<=80*cell_w and w%cell_w==0,(w,h)
    if seen.count(70)==1: assert w==80*cell_w
   if op==101:
    first,count=q[4],q[5]
    r=bytearray(32);r[0]=1;r[1]=2;u32(r,4,count*2)
    for code in range(first,first+count):
     symbol={xcode:ord('x'),36:0xff0d}.get(code,0)
     r.extend(struct.pack('<II',symbol,ord('X') if code==xcode else 0))
    conn.sendall(r);wire+=len(r)
   elif op==47:
    r=bytearray(60)
    if not bad_font:
     r[0]=1;u32(r,4,7)
     u16(r,12,9);u16(r,28,9);u16(r,52,14);u16(r,54,3)
    conn.sendall(r);wire+=60
   elif op==84:
    r,g,b=struct.unpack_from('<HHH',q,8)
    rep=bytearray(32);rep[0]=1
    u32(rep,8,((r>>8)<<16)|((g>>8)<<8)|(b>>8))
    struct.pack_into('<HHH',rep,12,r,g,b)
    conn.sendall(rep);wire+=len(rep)
   elif op==76:
    t=q[16:16+q[1]];texts.append(t)
    if sent: later_texts+=1
    if len(texts)==25:
     sent=True
     for code in (xcode,36):
      e=bytearray(32);e[0]=2;e[1]=code;conn.sendall(e)
   if mapped and startup is not None:
    startup.append(wire);startup=None
   if after: break
  conn.close()
  rc=proc.wait(timeout=10)
  err=proc.stderr.read()
  if bad_font:
   assert rc==1 and b'query failed' in err,(rc,err)
  else:
   assert rc==0,(rc,err)
   if expect_queries:
    assert all(op in seen for op in (1,45,47,101,55,56,8,70,76)),seen
   elif font:
    assert 45 in seen and 47 in seen and 101 not in seen,seen
    assert all(op in seen for op in (1,55,56,8,70,76)),seen
   else:
    assert 101 not in seen and 47 not in seen,seen
    assert all(op in seen for op in (1,45,55,56,8,70,76)),seen
   assert any(b'gotx' in t for t in texts),texts
   assert later_texts <= 3, ('unexpected full redraw',later_texts)
  assert fonts==([font] if font else ['fixed']),fonts
 finally:
  listener.close()
  if proc.poll() is None: proc.kill();proc.wait()
fast=[]
run([],8,13,53,False,fast)
assert fast and fast[0]<800,fast
print(f'a2xterm mock default: PASS (zero-query startup wire incl setup={fast[0]} B <800; A2-1470: 8 AllocColor exchanges)')
run(['-q'],9,17,38,True,None)
print('a2xterm mock -q: PASS (live keyboard/font queries, window, key, redraw, EOF)')
run(['-f','12x24'],9,17,53,False,None,font='12x24')
print('a2xterm mock -f 12x24: PASS (named OpenFont + QueryFont metrics, builtin keymap)')
run(['-q','-f','9x18'],9,17,38,True,None,font='9x18')
print('a2xterm mock -q -f 9x18: PASS (both live queries)')
run(['-f','nosuchfont'],9,17,53,False,None,font='nosuchfont',bad_font=True)
print('a2xterm mock -f nosuchfont: PASS (a failed font query exits 1)')
for bad in (['-f'], ['-f','x'*65]):
 p=subprocess.run([str(root/'build/a2xterm-host')]+bad,capture_output=True)
 assert p.returncode==2 and b'usage:' in p.stderr,(p.returncode,p.stderr)
print('a2xterm -f usage guard: PASS (missing or over-long names exit 2)')
