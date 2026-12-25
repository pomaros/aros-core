/*
    Copyright (C) 2026 John KNIPPER <code@jkn.me>
    Distributed under the AROS Public License 1.1.

    File names between DOS and programs that keep their text in UTF-8.
    See __names.c.
*/

#ifndef POSIXC_NAMES_H
#define POSIXC_NAMES_H

#include <stddef.h>

/* Whether every byte of text is ASCII: such text needs no conversion. */
int __names_ascii(const char *text);

/* UTF-8 to DOS, in place: the result is never longer. */
void __names_to_dos(char *path);

/* DOS to UTF-8. Writes at most size bytes with the final NUL, whole
   characters only, and returns the length the whole result has. */
size_t __names_from_dos(const char *path, char *out, size_t size);

#endif /* !POSIXC_NAMES_H */
