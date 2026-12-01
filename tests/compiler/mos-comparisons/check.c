extern void observe(void);
unsigned char failures;

int check(int value)
{
    if (PREDICATE) {
        ++failures;
        observe();
    }
    return value;
}
