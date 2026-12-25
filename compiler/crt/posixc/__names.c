/*
    Copyright (C) 2026 John KNIPPER <code@jkn.me>
    Distributed under the AROS Public License 1.1.

    File names between DOS and programs that keep their text in UTF-8.

    DOS names are in the system's character set, ISO-8859-1. Ported programs
    (Unix paths, or __posixc_names_utf8()) expect UTF-8 from readdir() and
    pass UTF-8 to open(). A name with a character ISO-8859-1 lacks has no DOS
    form and keeps its UTF-8 bytes on both sides. So does a name whose
    ISO-8859-1 bytes would read as UTF-8: otherwise it would come back as
    another name. AFS+ follows the same rule for the names it stores.

    Every component of a path is taken by itself.
*/

#include "__names.h"

/* The character at *text, *text moved behind it, or -1 for bytes that are
   not UTF-8 (which also covers the surrogates and overlong forms). */
static long utf8_next(const unsigned char **text, const unsigned char *end)
{
    const unsigned char *p = *text;
    unsigned long c = *p++, least;
    int more;

    if (c < 0x80) { *text = p; return c; }
    if (c >= 0xc2 && c < 0xe0) { more = 1; c &= 0x1f; least = 0x80; }
    else if (c >= 0xe0 && c < 0xf0) { more = 2; c &= 0x0f; least = 0x800; }
    else if (c >= 0xf0 && c < 0xf5) { more = 3; c &= 0x07; least = 0x10000; }
    else return -1;
    while (more--)
    {
        if (p == end || (*p & 0xc0) != 0x80)
            return -1;
        c = c << 6 | (*p++ & 0x3f);
    }
    if (c < least || c > 0x10ffff || (c >= 0xd800 && c < 0xe000))
        return -1;
    *text = p;
    return c;
}

static int is_utf8(const unsigned char *text, const unsigned char *end)
{
    while (text < end)
        if (utf8_next(&text, end) < 0)
            return 0;
    return 1;
}

static const unsigned char *component_end(const unsigned char *text)
{
    while (*text && *text != '/' && *text != ':')
        text++;
    return text;
}

int __names_ascii(const char *text)
{
    while (*text)
        if ((unsigned char)*text++ >= 0x80)
            return 0;
    return 1;
}

/* Whether the UTF-8 component has a DOS form that reads back as itself:
   its ISO-8859-1 bytes must not be UTF-8. They are checked without being
   written, as utf8_next() would see them. */
static int has_dos_form(const unsigned char *text, const unsigned char *end)
{
    int more = 0, broken = 0;
    unsigned char low = 0x80, high = 0xbf;

    while (text < end)
    {
        long c = utf8_next(&text, end);

        if (c < 0 || c > 0xff)
            return 0;
        if (broken)
            continue;
        if (more)
        {
            if (c < low || c > high)
                broken = 1;
            low = 0x80;
            high = 0xbf;
            more--;
        }
        else if (c >= 0x80)
        {
            if (c >= 0xc2 && c < 0xe0) more = 1;
            else if (c >= 0xe0 && c < 0xf0) more = 2;
            else if (c >= 0xf0 && c < 0xf5) more = 3;
            else broken = 1;
            if (c == 0xe0) low = 0xa0;
            if (c == 0xed) high = 0x9f;
            if (c == 0xf0) low = 0x90;
            if (c == 0xf4) high = 0x8f;
        }
    }
    return broken || more;
}

void __names_to_dos(char *path)
{
    const unsigned char *in = (const unsigned char *)path;
    unsigned char *out = (unsigned char *)path;

    for (;;)
    {
        const unsigned char *end = component_end(in);

        if (has_dos_form(in, end))
            while (in < end)
                *out++ = (unsigned char)utf8_next(&in, end);
        else
            while (in < end)
                *out++ = *in++;
        *out++ = *in;
        if (!*in++)
            return;
    }
}

size_t __names_from_dos(const char *path, char *out, size_t size)
{
    const unsigned char *in = (const unsigned char *)path;
    size_t length = 0, written = 0;

    for (;;)
    {
        const unsigned char *end = component_end(in);
        int utf8 = is_utf8(in, end);

        while (in < end)
        {
            unsigned char buf[4];
            size_t n = 1, i;

            if (utf8)
            {
                const unsigned char *next = in;

                utf8_next(&next, end);
                for (n = 0; in < next; )
                    buf[n++] = *in++;
            }
            else if ((buf[0] = *in++) >= 0x80)
            {
                buf[1] = 0x80 | (buf[0] & 0x3f);
                buf[0] = 0xc0 | buf[0] >> 6;
                n = 2;
            }
            if (written == length && length + n < size)
            {
                for (i = 0; i < n; i++)
                    out[length + i] = buf[i];
                written += n;
            }
            length += n;
        }
        if (!*in)
            break;
        if (written == length && length + 1 < size)
            out[written++] = *in;
        length++;
        in++;
    }
    if (size)
        out[written] = '\0';
    return length;
}
