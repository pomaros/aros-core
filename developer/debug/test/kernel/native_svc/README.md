# Native AArch64 service extension

Run in a disposable two-CPU VM using the AArch64 runtime. Compile with the
matching Developer and tools directories.

```sh
"$LLVM/bin/clang" --target=aarch64-unknown-aros --sysroot="$SDK" -B"$TOOLS" \
    -O2 -mcmodel=large -fno-pic -fno-pie -mno-outline-atomics \
    -mgeneral-regs-only -nix native_svc.c -o NativeSvc
```

Expect exit 0 and `NATIVE SVC PASS`. The process checks the default rejection
of SVC 0x4c54 before and after registration, a callback that declines the
service after changing its temporary register copy, and a claimed service.
The callback accepts only the instruction in this program. Run one copy.
