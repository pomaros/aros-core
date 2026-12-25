/*
    Copyright (C) 2026 John KNIPPER <code@jkn.me>.
    Licensed under the AROS Public License (APL), Version 1.1.

    AROS-specific function __posixc_names_utf8()
*/

#include "__posixc_intbase.h"
#include "__cwd_runtime.h"

/*****************************************************************************

    NAME */
#include <unistd.h>

        void __posixc_names_utf8(

/*  SYNOPSIS */
        void)

/*  FUNCTION
        Tells the C library that the calling program keeps file names in
        UTF-8.

    INPUTS
        None.

    RESULT
        None.

    NOTES
        DOS names are in ISO-8859-1, the character set of the system. From
        this call on, readdir(), getcwd(), readlink() and realpath() return
        them in UTF-8, and every function that takes a path takes UTF-8. A
        name with a character ISO-8859-1 lacks is in UTF-8 on both sides.

        A program with Unix paths does not need the call: its names are
        always in UTF-8. It is for a program with DOS paths ("DATA:file")
        whose text is UTF-8, such as one written in Rust. It holds for the
        whole program, its threads included, and cannot be undone.

        A path that is not valid UTF-8 is still taken as it is, so names
        from dos.library work too.

    EXAMPLE

    BUGS

    SEE ALSO
        readdir(), getcwd(), readlink()

    INTERNALS

******************************************************************************/
{
    __cwd_runtime_names_utf8_set();
} /* __posixc_names_utf8 */
