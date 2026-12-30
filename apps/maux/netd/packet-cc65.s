; cc65 fastcall arguments use A/X. Application data starts after the
; fixed message header so the pipe adapter can send a packet in one write.
.import net_reset, net_input, net_tick, net_address, _packet
.importzp net_packet_ptr
.export _packet_init, _packet_input, _packet_tick

.segment "CODE"
_packet_init:
        sta net_address+3
        lda #<(_packet+2)
        sta net_packet_ptr
        lda #>(_packet+2)
        sta net_packet_ptr+1
        jmp net_reset

_packet_input:
        jsr net_input
        jmp packet_length

_packet_tick:
        jsr net_tick

packet_length:
        txa
        pha
        tya
        tax
        pla
        rts
