#ifndef LIBSSH_NAMES_AROS_H
#define LIBSSH_NAMES_AROS_H

/* Both return an allocated string, NULL without memory. */
char *aros_name_from_wire(const char *name);
char *aros_name_to_wire(const char *name);

#endif
