/* a2bench.h -- A2-944: the A2BENCH control protocol and what a2bench.bin leaves alone.
 *
 * a2bench.bin is a payload for a2pxe.po (tools/a2pxed.py serves it; its first bytes are at $4000,
 * a2pxed's default load address, and copy the rest to BN_BASE, high in the window, so that
 * $0800-BN_BASE-1 is the test programs'). It brings the //e up as a bench instrument with no
 * keyboard: it listens for commands on the Uthernet II (the W5100 socket 0 that a2pxe left open,
 * the port the loader sends from) and on the Super Serial Card in slot 2, at once, and answers on
 * the transport the command came on. tools/a2benchctl.py is the host side.
 *
 * FRAMING: a2pxe.h's: one datagram (UDP) or one run of bytes (serial) is
 *
 *     'A' '2'  type  0  seq u16  len u16  body[len]  crc16 u16        (little-endian)
 *
 * with CRC-16/CCITT-FALSE over everything before it, len at most BN_BODY_MAX. On the serial line a
 * frame that is not complete half a second after its last byte is dropped, and the receiver looks
 * for the next 'A' '2'. The host numbers its requests (seq); the answer has the same seq. A request
 * that arrives again with the seq, type and CRC of the last one is **answered again from the cache,
 * not run again** (the CRC tells a repeat from a different request that reuses the seq): a lost answer is asked for by repeating the request, and a RUN happens once.
 *
 * THE SERIAL LINE also takes a console: a run of bytes that is no frame (no "A2" in it) and is text
 * is a line of one command, executed when the line has been quiet for the half second a half frame
 * waits. `help`, `status`, `info`, `boot N` (1-8) and `reboot` (A2-1301); every answer is one line
 * ending CR LF. The 6551 is polled at 9600 8N1 with no interrupt enabled (command $01: DTR on, RTS
 * low, RX and TX interrupts off - the old $0B left the receiver interrupt armed). `units` (a STATUS
 * of every unit) is not here: with the SmartPort call kept live the resident window has less than a
 * hundred bytes to spare, and the boot the console exists for takes the unit number the host knows.
 *
 * REQUESTS and ANSWERS (body layouts; "space" 0 is main memory, 1 is auxiliary memory)
 *   BC_PING   $20  up to 64 bytes                         BR_PONG  $21  the same bytes
 *   BC_INFO   $22  empty                                  BR_INFO  $23  BN_INFO_LEN bytes, below
 *   BC_PEEK   $24  space u8, addr u16, len u16 (<= 255)   BR_DATA  $25  space, addr, len, crc16 of
 *                                                                        the data, then the data
 *   BC_POKE   $26  space u8, flags u8 (bit 0: unsafe),    BR_ACK   $27  space, addr, len, crc16 of
 *                  addr u16, data (<= 255)                               what memory then holds
 *   BC_RUN    $28  flags u8, addr u16, a u8, x u8, y u8   BR_RUN   $29  a, x, y, p (the registers on
 *                                                                        return), output length u16,
 *                                                                        bytes lost u16, the first
 *                                                                        BN_RUN_INLINE bytes of output
 *   BC_OUTPUT $2A  offset u16, len u16 (<= 255)           BR_OUT   $2B  offset, len, crc16, data
 *   (a peek reads anything but $C000-$C0FF, where a read has side effects; a poke writes $0200 up
 *   to the resident part, and page 0-1 and I/O only with flags bit 0; the resident part never)
 *   BC_CHAIN  $2C  kind u8, arg u16                       BR_ACK   $27  kind, arg (then it goes)
 *   BC_REBOOT $2E  empty                                  BR_ACK   $27  (then it goes)
 *   BC_BOOT   $30  unit u8 (1-8)                          BR_ACK   $27  unit (then it goes)
 *   any             BR_ERROR $3F  code u8, text
 *
 * BOOT: reads block 0 of unit N of the SmartPort in slot 5 through the card's firmware entry (the
 * same call a2flash makes) into $0800, answers, and enters it at $0801 with X = slot * 16 and the
 * same in $2B and $43, as the //e's firmware enters a boot block (a2boot's stage 1, or ProDOS: the
 * card's current unit is N, so what it loads next comes from there). $03E0-$03E2 hold the A2-1294
 * handoff ($42 $59 and the unit) before the jump; a failed read writes neither. Nothing is written
 * anywhere the card keeps its boot unit, so a power-up or a Control-Reset boots unit 1 again. A
 * unit that will not read (or a slot 5 with no SmartPort firmware) is refused: BE_RANGE, BE_NOSMART
 * or BE_SPFAIL, and a2bench goes on.
 *
 * RUN: the program is called with JSR, with A, X, Y as given and interrupts off; its RTS returns to
 * a2bench (the stack, the zero page it uses ($60-$9F), the soft switches (main RAM, ROM) and the
 * reset vector are put back). While it runs the output vector CSW ($36/$37) is a2bench's: what it
 * prints through COUT ($FDED) is captured (up to BN_OUT_MAX bytes, the rest counted as lost) and
 * returned. The exit code is A. A program that does not return can only be stopped by a reset: Ctrl-
 * Reset (or the reset line) re-enters a2bench's loop ($03F2 points at it, the power-up byte is set),
 * and the resident part, which lives where nothing but a wild program writes, is still there.
 *
 * CHAIN: kind 1 boots slot arg (1-7): the screen is reset to 40 columns and ROM as the firmware
 * leaves it, and the slot's boot ROM at $Cn00 is entered with X = slot * 16 (the A2Pico's boot of
 * Drive 1); kind 2 enters the code at arg (a2nbd.bin streamed there with POKE) as a2pxe enters a
 * payload: W5100 socket 0 back to the server it was opened to, X = the boot slot * 16, the 80-column
 * screen as it is. REBOOT is kind 1 with the slot a2pxe booted from.
 *
 * ERRORS: code BE_*, then a text. A malformed request gets BE_BADREQ; a command it does not know,
 * BE_UNKNOWN. Frames with a bad CRC or length are not answered at all (the host asks again).
 */
#ifndef A2BENCH_H
#define A2BENCH_H

#define BN_VERSION      2
#define BN_BASE         0x8000          /* where the resident part lives: BN_BASE-$BEFF */
#define BN_BODY_MAX     264
#define BN_DATA_MAX     255
#define BN_RUN_INLINE   128
#define BN_OUT_MAX      512

#define BC_PING         0x20
#define BR_PONG         0x21
#define BC_INFO         0x22
#define BR_INFO         0x23
#define BC_PEEK         0x24
#define BR_DATA         0x25
#define BC_POKE         0x26
#define BR_ACK          0x27
#define BC_RUN          0x28
#define BR_RUN          0x29
#define BC_OUTPUT       0x2A
#define BR_OUT          0x2B
#define BC_CHAIN        0x2C
#define BC_REBOOT       0x2E
#define BC_BOOT         0x30
#define BR_ERROR        0x3F

#define BE_BADREQ       1
#define BE_UNKNOWN      2
#define BE_RANGE        3
#define BE_PROTECTED    4
#define BE_NOAUX        5
#define BE_NOSMART      6               /* no SmartPort firmware in slot 5 */
#define BE_SPFAIL       7               /* the unit would not answer, or the block would not read */

#define BN_INFO_LEN     28
/* BR_INFO: version u8, transport u8 (1 UDP, 2 SSC, 3 CoGS TCP), capability bits u8 (1 W5100 up,
 * 2 SSC found, 4 enhanced //e, 8 aux memory, 16 80 columns, 32 A2CoGS probed in slot 6), boot
 * slot u8, W5100 slot u8 (6 when the answer came over CoGS), SSC slot u8, resident
 * base u16, resident last byte u16, free RAM low u16, free RAM high u16, largest data u16, commands
 * u32, bad frames u16, repeats u16, frames u32 (60 Hz, counted while idle) */

#endif
