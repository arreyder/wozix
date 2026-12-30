#!/usr/bin/env python3
"""A2-876 host tests: what the SDK does to fds 0-2 (sdk/maux/llvm-mos/rw.c),
around a host build of msh. Input: bit 7 cleared, CR becomes LF. Output:
LF becomes CR, bit 7 set."""
import os
import signal
import subprocess
import sys
import threading

# a ^C from getty (A2-896) reaches every process of the session; the shell
# catches it, as msh does, and this wrapper must not die of it. A handler,
# not SIG_IGN: the host msh and its jobs are started with the default.
signal.signal(signal.SIGINT, lambda *args: None)
shell = subprocess.Popen([os.environ['A2_MSH_HOST']] + sys.argv[1:],
                         stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                         stderr=subprocess.STDOUT, bufsize=0)


def feed():
    while True:
        data = os.read(0, 128)
        if not data:
            break
        data = bytes(10 if c & 0x7F == 13 else c & 0x7F for c in data)
        try:
            shell.stdin.write(data)
        except BrokenPipeError:
            break
    shell.stdin.close()


threading.Thread(target=feed, daemon=True).start()
while True:
    data = os.read(shell.stdout.fileno(), 128)
    if not data:
        break
    os.write(1, bytes((13 if c == 10 else c) | 0x80 for c in data))
os._exit(shell.wait())
