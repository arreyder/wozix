/* A2-1930: minimal stdio.h shadow so sdk/maux/llvm-mos/ministdio.c compiles
 * on the host with its own struct _FILE (not glibc's). Only for
 * ministdio_host_test; public names are prefixed ms_ to avoid clashing with
 * the host libc. */
#ifndef A21930_HOST_STDIO_H
#define A21930_HOST_STDIO_H
#include <stddef.h>

#define EOF (-1)
typedef struct _FILE FILE;

#define stdin    ms_stdin
#define stdout   ms_stdout
#define stderr   ms_stderr
#define fflush   ms_fflush
#define fputc    ms_fputc
#define putchar  ms_putchar
#define putc     ms_putc
#define fwrite   ms_fwrite
#define fputs    ms_fputs
#define puts     ms_puts
#define fgetc    ms_fgetc
#define getchar  ms_getchar
#define getc     ms_getc
#define ungetc   ms_ungetc
#define fgets    ms_fgets
#define fread    ms_fread
#define feof     ms_feof
#define ferror   ms_ferror
#define clearerr ms_clearerr

extern FILE *stdin, *stdout, *stderr;
int fflush(FILE *f);
int fputc(int c, FILE *f);
int putchar(int c);
int putc(int c, FILE *f);
size_t fwrite(const void *p, size_t s, size_t n, FILE *f);
int fputs(const char *s, FILE *f);
int puts(const char *s);
int fgetc(FILE *f);
int getchar(void);
int getc(FILE *f);
int ungetc(int c, FILE *f);
char *fgets(char *s, int n, FILE *f);
size_t fread(void *p, size_t s, size_t n, FILE *f);
int feof(FILE *f);
int ferror(FILE *f);
void clearerr(FILE *f);
#endif
