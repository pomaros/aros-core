#!/bin/sh
# Copyright (C) 2026 John KNIPPER <code@jkn.me>
# Host test of malloc()'s arenas, plain and under the address and thread sanitizers.
set -eu
here=$(cd "$(dirname "$0")" && pwd); root=$here/../../../..
w=$(mktemp -d); trap 'rm -r "$w"' EXIT
mkdir -p "$w/inc/aros" "$w/inc/exec" "$w/inc/proto"
cat > "$w/inc/types.h" <<'T'
#pragma once
#include <stdint.h>
#include <string.h>
typedef void *APTR; typedef uint8_t UBYTE; typedef uint16_t UWORD; typedef uint32_t ULONG; typedef short BOOL; typedef uintptr_t IPTR;
#define TRUE 1
#define FALSE 0
#define AROS_WORSTALIGN 16
#define AN_FreeTwice 0x01000009
void *AllocPooled(void *, unsigned long); void FreePooled(void *, void *, unsigned long);
void Alert(unsigned long); void *FindTask(void *);
struct arenas;
struct __stdc_memctx { APTR pool; ULONG blocks; struct arenas *arenas; };
T
for h in aros/cpu exec/alerts exec/memory proto/exec __stdc_intbase; do echo '#include "types.h"' > "$w/inc/$h.h"; done
cp "$root/compiler/crt/stdc/__arena.c" "$root/compiler/crt/stdc/__arena.h" "$root/compiler/crt/stdc/__memalign.h" "$w/"
for san in "" "-fsanitize=address,undefined" "-fsanitize=thread"; do
    cc -std=gnu11 -O2 -g -Wall -Werror $san -I"$w/inc" -I"$w" "$here/arena-host.c" "$w/__arena.c" -lpthread -o "$w/t"
    echo "${san:-plain}"; "$w/t" 8 ${san:+100000}; "$w/t" 1 ${san:+100000}
    [ -n "$san" ] || { "$w/t" 8 400000 h; "$w/t" 1 400000 h; "$w/t" 4 400000 o; "$w/t" 4 400000 oh; "$w/t" 8 400000 o; "$w/t" 8 400000 oh; }
done
