/*
    Copyright (C) 2008-2009, The AROS Development Team. All rights reserved.
*/
#ifndef __EXEC_H
#define __EXEC_H

#include <stdarg.h>

APTR __exec_prepare(const char *filename, int searchpath, char *const argv[], char *const envp[]);
/* The same, but a program that LoadSeg() can be expected to accept is not
   loaded yet: the caller must call __exec_load() before __exec_do(). */
APTR __exec_prepare_later(const char *filename, int searchpath, char *const argv[], char *const envp[]);
/* Loads it: 0, or an error number, after which id is no longer valid. */
int __exec_load(APTR id);
void __exec_do(APTR id);
char *const *__exec_valist2array(const char *arg1, va_list list);
void __exec_cleanup_array();

#endif //__EXEC_H
