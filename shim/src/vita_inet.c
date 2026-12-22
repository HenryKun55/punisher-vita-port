/* inet_pton for the Vita build, in place of the libc's (lib_a-inet_pton.o, which
 * takes IPv4 text to sceNetInetPton).
 *
 * curl asks inet_pton whether a URL's host is an address (Curl_host_is_ipnum)
 * to check a certificate's names against it: in Vita3K "api.github.com" came
 * back as an IPv4 address, and the update check failed with curl 60 ("no
 * alternative certificate subject name matches target ipv4 address"). Here it
 * is plain text parsing, the same on the console and in the emulator. Being
 * defined in the program, the libc's object is not linked. */
#if defined(__vita__)
#include <errno.h>
#include <string.h>
#include <sys/socket.h>

#ifndef AF_INET6
#define AF_INET6 10
#endif

static int pton4(const char *s, unsigned char *out)
{
    unsigned char a[4];
    int parts = 0;
    while (parts < 4) {
        if (*s < '0' || *s > '9')
            return 0;
        unsigned v = 0;
        int digits = 0;
        while (*s >= '0' && *s <= '9') {
            if (digits && v == 0)
                return 0;   /* no leading zeros */
            v = v * 10u + (unsigned)(*s++ - '0');
            if (v > 255u || ++digits > 3)
                return 0;
        }
        a[parts++] = (unsigned char)v;
        if (parts < 4) {
            if (*s++ != '.')
                return 0;
        }
    }
    if (*s)
        return 0;
    memcpy(out, a, 4);
    return 1;
}

static int hexval(char c)
{
    if (c >= '0' && c <= '9')
        return c - '0';
    if (c >= 'a' && c <= 'f')
        return c - 'a' + 10;
    if (c >= 'A' && c <= 'F')
        return c - 'A' + 10;
    return -1;
}

static int pton6(const char *s, unsigned char *out)
{
    unsigned char a[16] = { 0 };
    int n = 0, gap = -1;
    if (s[0] == ':') {
        if (s[1] != ':')
            return 0;
        s++;
    }
    while (*s) {
        if (*s == ':') {
            if (gap >= 0)
                return 0;
            gap = n;
            s++;
            if (!*s)
                break;
            continue;
        }
        /* an IPv4 tail */
        const char *dot = s;
        while (*dot && *dot != ':' && *dot != '.')
            dot++;
        if (*dot == '.') {
            if (n > 12 || !pton4(s, a + n))
                return 0;
            n += 4;
            break;
        }
        unsigned v = 0;
        int digits = 0, h;
        while ((h = hexval(*s)) >= 0) {
            v = (v << 4) | (unsigned)h;
            if (++digits > 4)
                return 0;
            s++;
        }
        if (!digits || n > 14)
            return 0;
        a[n++] = (unsigned char)(v >> 8);
        a[n++] = (unsigned char)v;
        if (*s == ':') {
            s++;
            if (!*s)
                return 0;
            if (*s == ':') {
                if (gap >= 0)
                    return 0;
                gap = n;
                s++;
            }
        } else if (*s) {
            return 0;
        }
    }
    if (gap >= 0) {
        int tail = n - gap;
        if (n == 16)
            return 0;
        memmove(a + 16 - tail, a + gap, (size_t)tail);
        memset(a + gap, 0, (size_t)(16 - n));
    } else if (n != 16) {
        return 0;
    }
    memcpy(out, a, 16);
    return 1;
}

int inet_pton(int af, const char *src, void *dst)
{
    if (af == AF_INET)
        return pton4(src, dst);
    if (af == AF_INET6)
        return pton6(src, dst);
    errno = EAFNOSUPPORT;
    return -1;
}
#endif
