#!/bin/sh
# Copyright (C) 2026 John KNIPPER <code@jkn.me>
# Licensed under the AROS Public License (APL) Version 1.1.
set -eu
here=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
arch="$here/../../../../../arch/aarch64-apple"
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
# rescue.c finds the stubs first when it does not sit beside the real headers.
cp "$arch/kernel/rescue.c" "$arch/kernel/rescue.h" "$work"
cc -std=gnu11 -D__AROSEXEC_SMP__ -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined \
    -fno-sanitize-recover=all -I"$work" -I"$here/stub" -I"$arch/include" \
    "$here/test.c" -o "$work/test"
"$work/test"
