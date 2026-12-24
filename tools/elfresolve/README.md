# elfresolve

`elfresolve [-s] INPUT OUTPUT` prepares an AArch64 AROS program for a fast
start. AROS programs are relocatable files, so LoadSeg() applies every
relocation at every start. elfresolve applies those that do not depend on the
load address and, with `-s`, removes the symbols no relocation needs.

Zed, 719 MB: 2.6 of 9.4 million relocations are gone, the file is 438 MB,
LoadSeg() takes 0.63 s instead of 1.25 s and debug.library keeps 213 MB less.

Run it last, after debug information has been stripped, and keep the input:
without symbols, crash reports show section offsets, which are looked up in it.
The loaded program is the same byte for byte; the test in
`developer/debug/test/tools/elfresolve_host` proves it, also for the programs
given to its `run.py`.

    cc -O2 -o elfresolve elfresolve.c
