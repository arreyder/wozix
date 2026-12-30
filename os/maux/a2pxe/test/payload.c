/* payload.c -- A2-935: what a2pxed's test payload does when the loader jumps to it: say so on
 * the 80-column screen (the loader leaves it as it set it), leave marks in page 2, stop. */
#define IO(a) (*(volatile unsigned char *)(a))

/* 26 characters, row 10, written as the 80-column screen wants them: even columns in aux
 * memory (PAGE2 with 80STORE), odd ones in main. The slot digit and the "!!" come last, so a
 * test that waits for them has seen all of it */
static const char msg[] = "PAYLOAD RAN, BOOT SLOT 0!!";

void payload_main(void)
{
    unsigned char i;

    IO(0x0201) = 0xA5;                  /* the test reads these from the memory dump */
    IO(0x0202) = 0x5A;
    for (i = 0; i < 26; i += 2) {
        char a = msg[i], b = msg[i + 1];

        if (i == 22)
            b = (char)('0' + (IO(0x0200) >> 4));
        IO(0xC055) = 0;
        *(volatile unsigned char *)(0x0528 + (i >> 1)) = (unsigned char)(a | 0x80);
        IO(0xC054) = 0;
        *(volatile unsigned char *)(0x0528 + (i >> 1)) = (unsigned char)(b | 0x80);
    }
    for (;;)
        ;
}
