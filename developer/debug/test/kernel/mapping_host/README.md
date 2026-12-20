<!-- Copyright (C) 2026 John KNIPPER <code@jkn.me> -->
<!-- Licensed under the AROS Public License (APL) Version 1.1. -->

# Mapping component host checks

These tests compile actual kernel component sources on the development host.
These internal sources are not registered in a platform build or exported as
a DOS/POSIX mapping API. Their callbacks and synthetic page tables do not exercise hardware faults,
native scheduling, remote CPU stop, TLB maintenance, filesystem coherence or
disk persistence. A passing component suite does not admit a DOS/POSIX mapping
API or establish native mmap acceptance.

The portable object engine and pager use separate runners. Run from any working
directory, providing a fresh absolute output directory for each invocation:

```sh
python3 /ABS/AROS/developer/debug/test/kernel/mapping_host/run.py --output /ABS/NEW-ENGINE-OUTPUT
python3 /ABS/AROS/developer/debug/test/kernel/mapping_host/pager.py --output /ABS/NEW-PAGER-OUTPUT
```

The object suite checks fault generations, cancellation after close, draining,
range cuts, population preflight and bounded writeback state. It uses strict
warnings, AddressSanitizer/UndefinedBehaviorSanitizer and compiled negative
controls. The pager suite checks anonymous zero pages, positioned short reads,
EOF tails, malformed allocator/read results, cancellation and ownership, plus
negative controls. Its caller must retain callback context and backing handles
while I/O blocks, then revalidate the request before publishing a returned page.

Exact-address reservations are checked for sorted insertion, independent arenas,
holes, release/reuse, overflow, alignment, permissions and metadata capacity.
Rejected requests preserve destination and existing metadata. Two semantic
controls admit overlapping or out-of-arena reservations and must trigger the
corresponding assertion; these do not exercise physical allocation or MMU state.

Lookup lifetime checks exceed the cache capacity with192 mappings, then release,
reuse and split cached objects. Retired or trimmed ranges must never remain
visible through a cached pointer.

Cache misses use an intrusive AVL index rather than scanning every mapping.
The suite checks sorted insertion, 4,000 deterministic insert/delete mutations,
repeated root replacement, independent address/gap lookup results and index
balance. Prefix/suffix trims, middle splits, refused cuts and complete retirement
are also checked with the lookup cache cleared. Record-identity membership
must include split children, reject their reuse into an address hole, and be
empty after retirement; retired records must then be reusable.

The object runner also runs the domain test for retained execution membership
and mapping/I/O pins. Both runners refuse dirty input unless
`--allow-dirty-diagnostic` is specified; that mode records DIAGNOSTIC_PASS.
Final receipts record the clean source commit and unchanged input hashes.
Negative controls must hit their exact semantic SIGABRT assertion on Darwin.

The domain test can also be invoked separately.
Run this small standalone test from the source root; choose an unused output
path:

```sh
clang -std=c11 -Wall -Wextra -Werror -pedantic \
  -fsanitize=address,undefined -fno-omit-frame-pointer \
  -I rom/kernel/mapping rom/kernel/mapping/domain.c \
  developer/debug/test/kernel/mapping_host/domain_test.c \
  -o /ABS/NEW-DOMAIN-TEST
ASAN_OPTIONS=detect_leaks=0 UBSAN_OPTIONS=halt_on_error=1 /ABS/NEW-DOMAIN-TEST
```

LeakSanitizer is disabled in this Darwin recipe because that runtime does not
support it. AddressSanitizer and UndefinedBehaviorSanitizer stay enabled.

Domain membership is independent of a creating task or a POSIX base open count.
A coordinator joins workers before publishing them and leaves them only after
their accesses and retirement are quiescent. The last member closes admission;
it does not free mappings or stop a CPU. Each in-flight I/O pin prevents its
mapping pin from being released. Explicit stop rejects new fault I/O while
allowing cleanup I/O against retained mappings. Reclamation additionally needs
all external references withdrawn. These are internal component contracts;
native task/DOS integration and its tests are separate work.

Anonymous virtual reservations have an additional combined engine/pager check:

```sh
python3 developer/debug/test/kernel/mapping_host/virtual.py --out /ABS/FRESH
```

RESERVED pages do not queue demand page-in. Commit preflights the whole range,
leaves existing committed pages unchanged and permits zero-backed publication.
Decommit refuses retained I/O/buffer pins and failed translation removal,
retains the VA reservation, advances generation and restores RESERVED state.
Recommit through the actual zero pager wipes the deliberately reused backing.
Five semantic controls detect ignored pins, omitted removal, implicit demand
reload, missing range preflight and skipped zeroing. This is HOST evidence;
range-wide physical rollback, real TLB acknowledgement, allocation and fault
scheduling belong to the production coordinator and its guest qualification.

The virtual reservation suite also checks the D-135 JIT class: it is admitted
only for resident pages of a private anonymous reservation, in its exact
read+write+execute form, and refused for lazy commits, mapping objects and
file-backed pages.

The arena caches eight recent successful mapping lookups under the mapping
lock. Every hit checks the live object's bounds; releasing or completely
cutting an object evicts it before its storage can be retired. Lifetime tests
exercise eviction, reuse, a split hole and retirement through both paths.

Chunked private reservations also support drained interval cuts. The tests
exercise middle splits and prefix/suffix/full cuts, physical-page/generation/
protection preservation, lookup publication, rejected live pages and requests,
and late chunk attachment through a view whose first page is inside a chunk.
Both slices borrow the original chunk table; the caller must keep it alive
until every slice has retired. No data bytes or PTEs move in this operation.
Three mutations remove the drained-page check or corrupt the slice/attachment
offset; each must fail its designated semantic assertion. These component
checks do not implement the native allocation lifetime or a Linux mmap API.

## File queue and DOS worker

Run from the root of the common core with a fresh output directory in
`OUT`. The host check covers an overlapping write, two readers, saturation,
EOF followed by growth, stale completions and close with I/O in flight.

```sh
cc -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined \
    -Irom/kernel/mapping rom/kernel/mapping/file_pager.c \
    rom/kernel/mapping/pager.c rom/kernel/mapping/mapping.c \
    rom/kernel/mapping/domain.c \
    developer/debug/test/kernel/mapping_host/file_pager_test.c \
    -o "$OUT/file_pager_test" && "$OUT/file_pager_test"
```

With the AArch64 AROS compiler driver and a configured SDK, build the
guest probe with the same four mapping sources and the DOS adapter.

```sh
"$CC" --target=aarch64-unknown-aros --sysroot="$SDK" -B"$TOOLS" \
    -O2 -mcmodel=large -fno-pic -fno-pie -Irom/kernel/mapping -Irom/dos \
    rom/kernel/mapping/file_pager.c rom/kernel/mapping/pager.c \
    rom/kernel/mapping/mapping.c rom/kernel/mapping/domain.c \
    rom/dos/pager_io.c developer/debug/test/kernel/mapping_host/file_pager_guest.c \
    -lpthread -o "$OUT/PagerTest"
```

Run `PagerTest AFSPLUS19:alpha0.from-aros` on a disposable volume after
the AFS+ file probe has written the five bytes `hello`. Expect
`PAGER retained read PASS`. Admission is explicit. No exception handler
is installed by this program.

To exercise the retained identity through rename, replacement at the
old path and DOS deletion rules, pass a second argument naming a directory
on the disposable volume. The probe creates a fresh `pager-test` directory
and refuses to reuse it. AFS+ must refuse deletion with
`ERROR_OBJECT_IN_USE` while the ordinary DOS handle is live and accept it
after the last close. The replacement file must survive with different
contents. This does not qualify open-unlinked pager handles.
Expect `PAGER identity PASS` as well.

```sh
PagerTest AFSPLUS19:alpha0.from-aros AFSPLUS19:
```

The host alias check uses three views, a simulated PTE installer, an
independent byte comparison and a short write spanning a page boundary.
It covers pending EOF decisions, stale completion tickets, partial
protection failure and release of the final alias.

```sh
cc -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined \
    -Irom/kernel/mapping rom/kernel/mapping/shared_file.c \
    rom/kernel/mapping/file_pager.c rom/kernel/mapping/pager.c \
    rom/kernel/mapping/mapping.c rom/kernel/mapping/domain.c \
    developer/debug/test/kernel/mapping_host/shared_file_test.c \
    -o "$OUT/shared_file_test" && "$OUT/shared_file_test"
```
