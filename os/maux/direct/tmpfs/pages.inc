/* Page IDs are the actual address high bytes. Zero terminates a chain.
 * The kernel serializes all VFS operations, including allocation. */
extern uint8_t __file_pages[];
static uint8_t link[0xbc];
static uint8_t first_free, free_count;

static void init_pages(void)
{
    uint8_t page = (uintptr_t)__file_pages >> 8;
    first_free = page;
    free_count = 0xbc - page;
    while (page < 0xbb) {
        link[page] = page + 1;
        ++page;
    }
    link[page] = 0;
}

static unsigned span(unsigned size)
{
    return (size >> 8) + ((uint8_t)size != 0);
}

/* Caller preflights input and size. Reserve all new pages before writing. */
static bool resize(struct entry *entry, uint16_t size)
{
    unsigned old = span(entry->size), count = span(size);
    uint8_t *tail = &entry->head;

    if (count > old && count - old > free_count)
        return false;
    for (unsigned i = 0; i < old && i < count; ++i)
        tail = &link[*tail];
    if (count < old) {
        while (*tail) {
            uint8_t released = *tail;
            *tail = link[released];
            link[released] = first_free;
            first_free = released;
            ++free_count;
        }
    }
    for (unsigned i = old; i < count; ++i) {
        uint8_t page = first_free;
        first_free = link[page];
        --free_count;
        link[page] = 0;
        *tail = page;
        tail = &link[page];
        zero_bytes((void *)((unsigned)page << 8), 256);
    }
    if (size > entry->size && (uint8_t)entry->size) {
        uint8_t page = entry->head;
        for (unsigned i = 1; i < old; ++i)
            page = link[page];
        unsigned off = (uint8_t)entry->size;
        unsigned n = size - entry->size;
        if (n > 256 - off)
            n = 256 - off;
        zero_bytes((void *)((unsigned)page << 8 | off), n);
    }
    entry->size = size;
    return true;
}

static bool transfer(struct entry *entry, uint16_t offset, uint16_t buffer,
                     unsigned size, bool write)
{
    uint8_t page = entry->head;
    unsigned at = (uint8_t)offset;

    for (unsigned i = offset >> 8; i; --i)
        page = link[page];
    while (size) {
        unsigned n = 256 - at;
        void *bytes = (void *)((unsigned)page << 8 | at);
        if (n > size)
            n = size;
        if (write ? b59_copy_in(0, bytes, buffer, n)
                  : b59_copy_out(0, buffer, bytes, n))
            return false;
        buffer += n;
        size -= n;
        page = link[page];
        at = 0;
    }
    return true;
}
