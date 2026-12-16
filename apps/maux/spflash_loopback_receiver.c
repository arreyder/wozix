/* spflash_loopback_receiver -- HOST-ONLY test peer for spflash_core.h.
 *
 * Not a target program: it runs the exact guest core (frame parse, guard,
 * chunk/full reassembly, block writes) over a POSIX UDP socket on
 * loopback, writing blocks to a plain file at (first+written)*512.
 * scripts/test-spflash-loopback.py drives it with scripts/spflash-send.py
 * framing, including injected drops and CRC damage.
 *
 *   spflash_loopback_receiver PORT OUTFILE ROOT_UNIT UNIT_BLOCKS
 *   root_unit <0 (e.g. -1) = unknown: every START is refused (fail closed)
 */
#include <arpa/inet.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#include "spflash_core.h"

static unsigned char txbuf[SP_FRAME_MAX];
static unsigned char rxbuf[SP_FRAME_MAX];

int main(int argc, char **argv)
{
    struct spflash_session ses;
    struct sockaddr_in me, from;
    socklen_t flen;
    FILE *out;
    int fd, root_unit;
    unsigned long cap;
    unsigned short port;

    if (argc != 5) {
        fprintf(stderr, "usage: %s PORT OUTFILE ROOT_UNIT UNIT_BLOCKS\n", argv[0]);
        return 2;
    }
    port = (unsigned short)atoi(argv[1]);
    root_unit = atoi(argv[3]);
    cap = strtoul(argv[4], 0, 10);
    out = fopen(argv[2], "w+b");
    if (!out) { perror("fopen"); return 2; }
    fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0) { perror("socket"); return 2; }
    memset(&me, 0, sizeof me);
    me.sin_family = AF_INET;
    me.sin_addr.s_addr = htonl(0x7F000001UL);
    me.sin_port = htons(port);
    if (bind(fd, (struct sockaddr *)&me, sizeof me) != 0) { perror("bind"); return 2; }
    printf("READY %u\n", port);
    fflush(stdout);
    spflash_session_init(&ses);

    for (;;) {
        struct spflash_frame fr;
        unsigned rn = 0;
        int n, pr, err = 0;

        flen = sizeof from;
        n = (int)recvfrom(fd, rxbuf, sizeof rxbuf, 0, (struct sockaddr *)&from, &flen);
        if (n <= 0)
            continue;
        pr = spflash_parse(rxbuf, (unsigned)n, spflash_check_crc(&ses), &fr);
        if (pr == -2) {
            unsigned short hseq = sp_rd16(rxbuf + 4);
            rn = spflash_reply_error(hseq, SP_E_CRC, 0, ses.expected, txbuf, sizeof txbuf);
        } else if (pr != 0) {
            continue;
        } else if (fr.kind == 'S') {
            int e = spflash_start(&ses, fr.body, fr.len, root_unit, cap, 1,
                                  txbuf, sizeof txbuf);
            if (e) {
                rn = spflash_reply_error(fr.seq, (unsigned char)e, 0,
                                         ses.expected, txbuf, sizeof txbuf);
                spflash_session_init(&ses);
            } else {
                rn = sp_rd16(txbuf + 6) + SP_OVERHEAD;
            }
        } else if (fr.kind == 'D' && (ses.flags & SP_FL_CHUNK)) {
            int v = spflash_data_chunk(&ses, fr.seq, fr.body, fr.len,
                                       txbuf, sizeof txbuf, &err);
            if (v == SP_DATA_ACCEPT || v == SP_CHUNK_BLOCK_READY) {
                rn = spflash_reply_ack(fr.seq, 0, 0, txbuf, sizeof txbuf);
                if (v == SP_CHUNK_BLOCK_READY) {
                    if (fseek(out, (long)(ses.first_block + ses.written) * SP_BLOCK,
                              SEEK_SET) != 0 ||
                        fwrite(ses.blockbuf, 1, SP_BLOCK, out) != SP_BLOCK)
                        spflash_chunk_write_failed(&ses, 0xEE);
                    else
                        spflash_chunk_block_done(&ses);
                    fflush(out);
                }
            } else if (v == SP_DATA_DUPLICATE) {
                rn = spflash_reply_ack(fr.seq, 0, 0, txbuf, sizeof txbuf);
            } else if (v == SP_DATA_SEQ) {
                rn = sp_rd16(txbuf + 6) + SP_OVERHEAD;
            } else {
                rn = spflash_reply_error(fr.seq, (unsigned char)err, ses.sticky_detail,
                                         ses.expected, txbuf, sizeof txbuf);
            }
        } else if (fr.kind == 'D') {
            int v = spflash_data(&ses, fr.seq, fr.body, fr.len, txbuf, sizeof txbuf, &err);
            if (v == SP_DATA_ACCEPT) {
                rn = spflash_reply_ack(fr.seq, 0, 0, txbuf, sizeof txbuf);
                if (fseek(out, (long)(ses.first_block + ses.written) * SP_BLOCK,
                          SEEK_SET) != 0 ||
                    fwrite(fr.body, 1, fr.len, out) != fr.len)
                    spflash_write_failed(&ses, 0xEE);
                else
                    spflash_wrote(&ses);
                fflush(out);
            } else if (v == SP_DATA_DUPLICATE) {
                rn = spflash_reply_ack(fr.seq, 0, 0, txbuf, sizeof txbuf);
            } else if (v == SP_DATA_SEQ) {
                rn = sp_rd16(txbuf + 6) + SP_OVERHEAD;
            } else {
                rn = spflash_reply_error(fr.seq, (unsigned char)err, ses.sticky_detail,
                                         ses.expected, txbuf, sizeof txbuf);
            }
        } else if (fr.kind == 'F') {
            int e = spflash_finish(&ses, txbuf, sizeof txbuf);
            if (e) {
                rn = spflash_reply_error(fr.seq, (unsigned char)e, ses.sticky_detail,
                                         ses.expected, txbuf, sizeof txbuf);
            } else {
                rn = sp_rd16(txbuf + 6) + SP_OVERHEAD;
            }
        }
        if (rn)
            (void)sendto(fd, txbuf, rn, 0, (struct sockaddr *)&from, flen);
        if (ses.state == SP_ST_DONE)
            break;
    }
    fclose(out);
    close(fd);
    return 0;
}
