/*
    Copyright (C) 2026 John KNIPPER <code@jkn.me>
    Distributed under the AROS Public License 1.1.

    Host test of posixc's file name conversion (__names.c). Run:
    cc -Wall -Wextra -fsanitize=address,undefined -I../../../../../compiler/crt/posixc \
        test.c ../../../../../compiler/crt/posixc/__names.c -o test && ./test
*/
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "__names.h"

static int failed;
static void check(int ok, const char *what) { if (!ok) { printf("FAIL %s\n", what); failed++; } }

static void pair(const char *utf8, const char *dos)
{
    char buf[256];
    strcpy(buf, utf8);
    __names_to_dos(buf);
    check(!strcmp(buf, dos), utf8);
    check(__names_from_dos(dos, buf, sizeof(buf)) == strlen(utf8) && !strcmp(buf, utf8), utf8);
}

int main(void)
{
    char a[64], b[256], c[256];
    int i, n, excepted = 0;

    pair("DATA:plain/file", "DATA:plain/file");
    pair("\xc3\xa9t\xc3\xa9", "\xe9t\xe9");
    pair("DATA:\xc3\xa9/\xe2\x82\xac/x\xc3\xa7", "DATA:\xe9/\xe2\x82\xac/x\xe7");
    pair("\xe2\x82\xac\xc3\xa9", "\xe2\x82\xac\xc3\xa9");         /* euro and e-acute: all stays */
    pair("\xc3\x83\xc2\xa9", "\xc3\x83\xc2\xa9");                 /* its DOS bytes would be UTF-8 */
    pair("", "");
    /* a name in ISO-8859-1 from a DOS program is left alone */
    strcpy(b, "\xe9t\xe9"); __names_to_dos(b); check(!strcmp(b, "\xe9t\xe9"), "latin1 in");
    /* a short buffer gets whole characters */
    check(__names_from_dos("a\xe9\xe9", b, 5) == 5 && !strcmp(b, "a\xc3\xa9"), "short");
    check(__names_from_dos("\xe9", b, 0) == 2, "no buffer");
    /* Whatever bytes DOS holds, the name a program is given finds them again.
       The one exception is a name written as UTF-8 although it has a DOS form:
       it reads as that form's name, and the DOS form is what is opened. */
    srand(1);
    for (i = 0; i < 2000000; i++)
    {
        static const unsigned char some[] = { 'a', '/', ':', 0x80, 0x9f, 0xa0, 0xa9, 0xbf, 0xc2, 0xc3,
            0xe0, 0xe2, 0xed, 0xef, 0xf0, 0xf4, 0xf5, 0xff, 0x8f, 0x90 };
        size_t need;
        for (n = 0; n < 1 + i % 7; n++)
            a[n] = i & 1 ? (char)some[rand() % sizeof(some)] : (char)(1 + rand() % 255);
        a[n] = 0;
        need = __names_from_dos(a, b, sizeof(b));
        check(need == strlen(b), "length");
        strcpy(c, b);
        __names_to_dos(c);
        if (strcmp(a, c))
        {
            char d[256];
            __names_from_dos(c, d, sizeof(d));
            if (!strcmp(b, d) && strlen(c) < strlen(a)) { excepted++; continue; }
        }
        if (strcmp(a, c)) { check(0, "round trip"); break; }
    }
    printf("%s, %d names of 2000000 were UTF-8 with a DOS form\n", failed ? "FAILED" : "PASS", excepted);
    return failed != 0;
}
