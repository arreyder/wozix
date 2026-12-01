; Standalone transport boundary prototype. No monitor, kernel, SSC or CRT.
; Linker places the packet core's state and five zero-page bytes.
.setcpu "6502"
NATIVE_TCP = 1
FAST_INET_SUM = 1
TCP_STREAM = 1
NET_STANDALONE = 1

.export net_reset, net_input, net_tick, net_address
.exportzp net_packet_ptr

.zeropage
net_packet_ptr: .res 2
ip_ptr = net_packet_ptr
ip_sumlo: .res 1
ip_sumhi: .res 1
ip_limit: .res 1

        .include "ipv4.inc"
        .include "tcp.inc"
        .include "tcp-replay.inc"
.ifdef NET_SERVICE
        .include "service-client.inc"
.else
        .include "stream-bench.inc"
.endif

.segment "DATA"
net_address: .byte 10,77,0,2
ip_address = net_address
tcp_replay_first: .res TCP_MSS
tcp_replay_second: .res TCP_MSS

.segment "CODE"
; Reset only during idle exclusive ownership.
net_reset:
        jmp tcp_init

; RAW IPv4 packet in caller's writable 576-byte workspace. A/X = input
; length (low/high). Return A = disposition, X/Y = output length (0 if
; no packet), output bytes overwrite input. The pointer is preserved.
net_input:
        cpx #2
        bcc @valid
        bne @invalid
        cmp #65
        bcs @invalid
@valid: jsr ipv4_packet::ipv4_datagram
        jmp result
@invalid:
        lda #IP_LENGTH
        bne result

; Advance by A deciseconds. Same workspace and outputs as net_input.
net_tick:
        ldx #0
        stx ip_length_hi
        jsr tcp_elapsed
result:
        tax
        bne @quiet
        ldx ip_length
        ldy ip_length_hi
        rts
@quiet: ldx #0
        ldy #0
        rts
