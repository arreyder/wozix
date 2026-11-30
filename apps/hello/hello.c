/* HELLO in C, built by both cc65 (apple2enh, ProDOS system program) and
 * LLVM-MOS (apple2, ProDOS system program). Writes the test mailbox. */
#include <stdint.h>
#include <string.h>

#if defined(__CC65__)
#include <conio.h>
#define TOOL "CC65"
#define TOOL_ID 2
static void out(const char *s) { cputs(s); }
static void nl(void) { cputs("\r\n"); }
#else
#include <stdio.h>
#define TOOL "LLVM-MOS"
#define TOOL_ID 3
static void out(const char *s) { fputs(s, stdout); }
static void nl(void) { putchar('\n'); }
#endif

#define MBOX ((volatile uint8_t *)0x0300)
#define KBD (*(volatile uint8_t *)0xC000)
#define KBDSTRB (*(volatile uint8_t *)0xC010)

int main(void)
{
    static const char tag[] = "HELLO";
    uint8_t i;

    out("HELLO FROM C");
    nl();
    out("APPLE2-LAB TOOLCHAIN: " TOOL);
    nl();

    MBOX[0] = 'A'; MBOX[1] = '2'; MBOX[2] = 'L'; MBOX[3] = 'B';
    MBOX[5] = 0;
    MBOX[6] = 0;
    MBOX[7] = TOOL_ID;
    for (i = 0; i < sizeof(tag) - 1; i++)
        MBOX[8 + i] = (uint8_t)tag[i];
    MBOX[4] = 2;

    KBDSTRB = 0;
    while (!(KBD & 0x80))
        ;
    KBDSTRB = 0;
    return 0;
}
