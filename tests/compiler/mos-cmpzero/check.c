extern void observe(void);
unsigned char failures;

int check(int ok)
{
    if (!ok) {
        ++failures;
        observe();
    }
    return ok;
}
