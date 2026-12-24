/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    File names between SFTP and DOS. SFTP clients send and expect UTF-8.
    Most AROS file systems hold ISO-8859-1, the character set of the
    system; some (AFS+) hold UTF-8 and refuse anything else. So the volume
    decides which form a name takes (aros_sftp_message_names()), and a name
    read from a directory that is valid UTF-8 is taken for what it is: as
    ISO-8859-1 it would be a letter followed by control characters or signs.
    A name with characters ISO-8859-1 lacks keeps its UTF-8 bytes anywhere.
*/
#include <stdlib.h>
#include <string.h>

#include "libssh_names_aros.h"

/* macOS may send an accented letter as the letter and a combining mark. */
static const struct {
    unsigned short mark;
    const char *letters;
    const char *composed;
} compositions[] = {
    {0x300, "AEIOUaeiou",   "\xc0\xc8\xcc\xd2\xd9\xe0\xe8\xec\xf2\xf9"},
    {0x301, "AEIOUYaeiouy", "\xc1\xc9\xcd\xd3\xda\xdd\xe1\xe9\xed\xf3\xfa\xfd"},
    {0x302, "AEIOUaeiou",   "\xc2\xca\xce\xd4\xdb\xe2\xea\xee\xf4\xfb"},
    {0x303, "ANOano",       "\xc3\xd1\xd5\xe3\xf1\xf5"},
    {0x308, "AEIOUaeiouy",  "\xc4\xcb\xcf\xd6\xdc\xe4\xeb\xef\xf6\xfc\xff"},
    {0x30a, "Aa",           "\xc5\xe5"},
    {0x327, "Cc",           "\xc7\xe7"},
};

static int compose(unsigned char *letter, unsigned long mark)
{
    unsigned i;
    const char *found;

    for (i = 0; i < sizeof(compositions) / sizeof(compositions[0]); i++) {
        if (compositions[i].mark != mark || *letter == 0)
            continue;
        found = strchr(compositions[i].letters, *letter);
        if (found == NULL)
            return 0;
        *letter = compositions[i].composed[found - compositions[i].letters];
        return 1;
    }
    return 0;
}

/* One character of valid UTF-8, 0 at the end, -1 if the bytes are not. */
static long next_char(const unsigned char **at)
{
    const unsigned char *p = *at;
    long value, least;
    int more;

    if (*p < 0x80) {
        value = *p;
        if (value != 0)
            *at = p + 1;
        return value;
    }
    if (*p >= 0xc2 && *p < 0xe0) {
        value = *p & 0x1f; more = 1; least = 0x80;
    } else if (*p >= 0xe0 && *p < 0xf0) {
        value = *p & 0x0f; more = 2; least = 0x800;
    } else if (*p >= 0xf0 && *p < 0xf5) {
        value = *p & 0x07; more = 3; least = 0x10000;
    } else {
        return -1;
    }
    while (more-- > 0) {
        if ((*++p & 0xc0) != 0x80)
            return -1;
        value = value << 6 | (*p & 0x3f);
    }
    if (value < least || value > 0x10ffff || (value >= 0xd800 && value < 0xe000))
        return -1;
    *at = p + 1;
    return value;
}

/* The ISO-8859-1 form of a UTF-8 name in out, which is as long as the name.
 * 0 if there is none. */
static int to_latin1(const char *name, unsigned char *out)
{
    const unsigned char *at = (const unsigned char *)name;
    unsigned char *end = out;
    long value;

    while ((value = next_char(&at)) > 0) {
        if (value <= 0xff)
            *end++ = (unsigned char)value;
        else if (end == out || !compose(end - 1, value))
            return 0;
    }
    *end = 0;
    return value == 0;
}

char *aros_name_latin1(const char *name)
{
    size_t size = strlen(name) + 1;
    char *result = malloc(size);

    if (result != NULL && !to_latin1(name, (unsigned char *)result))
        memcpy(result, name, size);
    return result;
}

char *aros_name_to_wire(const char *name)
{
    const unsigned char *at = (const unsigned char *)name;
    size_t size = strlen(name) + 1;
    char *result = malloc(2 * size);
    unsigned char *end = (unsigned char *)result;
    long value;

    if (result == NULL)
        return NULL;
    while ((value = next_char(&at)) > 0)
        ;
    if (value == 0) {
        memcpy(result, name, size);
        return result;
    }
    for (at = (const unsigned char *)name; *at != 0; at++) {
        if (*at < 0x80) {
            *end++ = *at;
        } else {
            *end++ = 0xc0 | *at >> 6;
            *end++ = 0x80 | (*at & 0x3f);
        }
    }
    *end = 0;
    return result;
}
