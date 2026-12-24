; The socket driver ABI (A2-982, sock-abi.md). The kernel and a socket driver share this
; page, which every boot clears: a parameter block and the driver's entry.
SK_PB     = $E0E0
SK_BUF    = SK_PB+0             ; the caller's address
SK_BANK   = SK_PB+2             ; the caller's RamWorks bank
SK_LEN    = SK_PB+3             ; 16 bits: bytes asked for; bytes moved on return
SK_LPORT  = SK_PB+5             ; network byte order, 0 = the driver picks one
SK_RADDR  = SK_PB+7
SK_RPORT  = SK_PB+11
SK_PROTO  = SK_PB+13            ; 1 TCP, 2 UDP, 3 IPRAW (ICMP)
SK_HOOK   = $E0FE               ; the entry of the socket driver, 0 = none
SK_MODE   = $E0FA               ; A2-3525 kernel control: 0 normal, 1 no-auto-arm,
                                ; 2 listener arm (STAT), 3 listener disarm (STAT)
; X is a handle: 0-3 a socket, 4-7 a listener (A2-986)
SKOP_STAT  = 0                  ; A = SKS_* bits
SKOP_OPEN  = 1                  ; A = the new socket
SKOP_READ  = 2
SKOP_WRITE = 3
SKOP_CLOSE = 4
SKOP_LISTEN = 5                 ; A = the new listener
SKOP_ACCEPT = 6                 ; X = listener: A = the socket of a connection

SKS_IN    = $01                 ; a read would not wait: data, or the end
SKS_OUT   = $02                 ; a write would not wait
SKS_HUP   = $04                 ; the peer has closed
SKS_ERR   = $08                 ; the connection failed
SKS_CONN  = $10                 ; connected
SKS_TIMEO = $20                 ; ... it failed by timing out

; carry set: A is the maux error byte the system call returns
SKE_IO    = $27
SKE_INVAL = $E1
SKE_AGAIN = $E4
SKE_PIPE  = $E5
SKE_NFILE = $E9
SKE_NOSYS = $E2
