#ifndef LIBSSH_NAMES_AROS_H
#define LIBSSH_NAMES_AROS_H

/* Both return an allocated string, NULL without memory. */
/* The ISO-8859-1 form of a UTF-8 name, or its bytes where it has none */
char *aros_name_latin1(const char *name);
/* The UTF-8 form of a name DOS gave, which may already be UTF-8 */
char *aros_name_to_wire(const char *name);

#endif
