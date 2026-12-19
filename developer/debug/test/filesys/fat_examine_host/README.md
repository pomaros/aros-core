# FAT examine component check

`run.py --out /ABS/FRESH-OUTPUT` compiles the production `ACTION_EXAMINE_OBJECT`,
`_FH`, `_OBJECT64`, `_FH64`, `_NEXT` and `_NEXT64` packet cases of
`rom/filesys/fat/packet.c` with `fat_object_key()`, `fill_fib_common()`,
`FillFIB()` and `FillFIBFromDirEntry()` of `direntry.c`, under address and
undefined-behavior sanitizers. The FileInfoBlock, its flags, `ST_*`,
`ACTION_*`, the errors and the FAT attributes are taken from their headers.
Directory access, names and date conversion are modeled on a table of
entries.

EXAMINE_OBJECT and EXAMINE_FH describe the object of a lock: its size, the
date of its directory entry, its type and protection, an object key of
`((directory cluster << 32) | entry index) + 2` with `FIBEXTF_OBJECTKEY`, and
key 1 with the volume date for the root. EXAMINE_NEXT reads the next
directory entry and nothing else: it takes no lock, not even on an entry
that is open exclusively, and reports the size and date of the entry. It
gives the same object key as EXAMINE_OBJECT for the same object and leaves
the entry index in `fib_DiskKey`. The cases cover files, directories,
read-only and archived entries, a short name without a long one, a name cut
at 106 characters, `fib_Size64` and `fib_NumBlocks64` (rounded up to whole
clusters), `fib_Size` 0 from the 64-bit calls when the size does not fit,
end of directory with the cursor kept, other failures and the release of
every directory handle.

Sixteen semantic negative controls must each fail their intended
assertion: a key that collides with the root, a wrong root key, a missing
key flag, a key taken from the byte position, a narrowed `fib_Size64`,
block counts rounded down, the 64-bit size rule dropped from EXAMINE_OBJECT
or EXAMINE_NEXT, the entry size or date lost, a directory reported as a
file, a deletable read-only file, a wrong name limit, a lost cursor, a lost
end-of-directory error and a leaked directory handle.

EXAMINE_NEXT no longer looks for an open GlobalLock, so the checks of the
lock it reused (shared and exclusive owners, parent and entry matching,
ownership and the lock it must not free) have no subject and are not part
of this fixture.

This HOST check does not establish Native packet ABI, mounted filesystem or
concurrency behavior. Native qualification must enumerate all entries around a
file retained open for writing, verify names, types and sizes, close the file,
clean up the fixture and observe normal process exit. Merely finding the open
file is insufficient: entries following it must remain visible.
