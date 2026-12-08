/* bank59_abi.h -- shared Bank-59 ABI addresses (A2-561), C mirror of
 * bank59_abi.inc and the reservations in bank59.ld. The ca65 trampoline and
 * the Bank-59 C image must agree on these constants. */
#ifndef MAUX_BANK59_ABI_H
#define MAUX_BANK59_ABI_H

#define BANK59_ENTRY_ADDR    0x0200u   /* pinned downcall vector */
#define BANK59_P1TPL_ADDR    0x0208u   /* 48 B  page-1 code template (A2-568) */
#define BANK59_ZPSAVE_ADDR   0xB7D0u   /* 32 B  $00-$1F save area */
#define BANK59_MBOX_ADDR     0xB7F0u   /* 16 B  copy of Main $BF10-$BF1F */
#define BANK59_IMAGE_END_MAX 0xB7D0u   /* .text/.data/.bss must end by here */
#define BANK59_STACK_BASE    0xB800u   /* 2 KiB C software stack */
#define BANK59_STACK_TOP     0xBFFFu

#endif /* MAUX_BANK59_ABI_H */
