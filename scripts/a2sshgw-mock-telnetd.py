#!/usr/bin/env python3
"""Loopback mock of the Wozix port-23 telnet service for test-a2sshgw.sh.

Single-socket like the W5100: accepts one connection at a time on 127.0.0.1.
Per connection N it writes <dir>/conn-N.rx (raw bytes received) and appends
events to <dir>/events.log ("N open", "N exit", "N fin", "N close").
On connect it sends IAC WILL ECHO, IAC WILL SGA, IAC DO TTYPE, a
subnegotiation, and a banner holding IAC IAC and a bare LF.  It echoes each
received data line back as "echo:<line>\\n".  On "exit\\r\\n" it closes.
"""
import os
import socket
import sys

IAC, SB, SE, WILL, DO = 255, 250, 240, 251, 253
GREETING = (bytes((IAC, WILL, 1, IAC, WILL, 3, IAC, DO, 24))
            + bytes((IAC, SB, 24, 1, IAC, SE))
            + b"Wozix\xff\xffmock\nlogin: ")


def main():
    d = sys.argv[1]
    srv = socket.socket()
    srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    srv.bind(("127.0.0.1", 0))
    srv.listen(1)
    with open(os.path.join(d, "port.tmp"), "w") as f:
        f.write(str(srv.getsockname()[1]))
    os.rename(os.path.join(d, "port.tmp"), os.path.join(d, "port"))
    ev = open(os.path.join(d, "events.log"), "a", buffering=1)
    n = 0
    while True:
        c, _ = srv.accept()
        n += 1
        ev.write("%d open\n" % n)
        rx = open(os.path.join(d, "conn-%d.rx" % n), "wb", buffering=0)
        c.sendall(GREETING)
        buf = b""
        while True:
            data = c.recv(4096)
            if not data:
                ev.write("%d fin\n" % n)
                break
            rx.write(data)
            buf += data
            while b"\r\n" in buf:
                line, buf = buf.split(b"\r\n", 1)
                # strip telnet replies (3-byte IAC verb opt) from the line
                clean = bytearray()
                i = 0
                while i < len(line):
                    if line[i] == IAC and i + 1 < len(line) and line[i + 1] == IAC:
                        clean.append(IAC)
                        i += 2
                    elif line[i] == IAC:
                        i += 3
                    else:
                        clean.append(line[i])
                        i += 1
                if bytes(clean) == b"exit":
                    ev.write("%d exit\n" % n)
                    try:
                        c.sendall(b"logout\r\n")
                    except OSError:
                        pass
                    break
                c.sendall(b"echo:" + bytes(clean) + b"\n")
            else:
                continue
            break
        c.close()
        rx.close()
        ev.write("%d close\n" % n)


if __name__ == "__main__":
    main()
