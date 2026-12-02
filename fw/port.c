/* What lwIP needs from the platform: time, random numbers, assert, and the
 * string functions the freestanding build has no libc for. */
#include <stddef.h>
#include "lwip/arch.h"
#include "lwip/sys.h"
#include "board.h"
#include "hw.h"

u32_t sys_now(void) { return millis; }

static uint32_t rnd;

void port_rand_seed(uint32_t s) { rnd ^= s; if (!rnd) rnd = 0x67452301u; }

uint32_t port_rand(void)
{
    rnd ^= millis;
    rnd ^= rnd << 13; rnd ^= rnd >> 17; rnd ^= rnd << 5;
    if (!rnd) rnd = 0x67452301u;
    return rnd;
}

void port_assert(const char *msg)
{
    con_puts("\n*** lwIP assert: "); con_puts(msg); con_puts("  -> reset\n");
    system_reset();
}

size_t strlen(const char *s)
{
    const char *p = s;
    while (*p) p++;
    return (size_t)(p - s);
}

int strncmp(const char *a, const char *b, size_t n)
{
    for (; n; n--, a++, b++) {
        if (*a != *b) return (unsigned char)*a - (unsigned char)*b;
        if (!*a) break;
    }
    return 0;
}

int strcmp(const char *a, const char *b) { return strncmp(a, b, (size_t)-1); }

static int lower(int c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; }

int strncasecmp(const char *a, const char *b, size_t n)
{
    for (; n; n--, a++, b++) {
        if (lower((unsigned char)*a) != lower((unsigned char)*b))
            return lower((unsigned char)*a) - lower((unsigned char)*b);
        if (!*a) break;
    }
    return 0;
}

int strcasecmp(const char *a, const char *b) { return strncasecmp(a, b, (size_t)-1); }

char *strstr(const char *h, const char *n)
{
    size_t l = strlen(n);
    for (; *h; h++) if (!strncmp(h, n, l)) return (char *)h;
    return l ? 0 : (char *)h;
}
