<!-- Copyright (C) 2026 John KNIPPER <code@jkn.me> -->
<!-- Licensed under the AROS Public License (APL) Version 1.1. -->

# Internal mapping components

These components provide independently testable mechanisms for virtual memory.
They are not registered in a platform build and do not export a DOS or POSIX
mapping API. Native fault delivery, filesystem operations, task ownership and
cross-CPU synchronization belong to their platform coordinator.

- `mapping.c` manages reservations, page-state generations, population, range
  retirement and ordered writeback batches under one caller-held mapping lock.
  It never allocates, blocks or performs filesystem I/O. Translation callbacks
  must acknowledge the required CPU quiescence and TLB invalidation before
  returning. Every alias participating in shared writeback must be included by
  the coordinator; the component cannot discover aliases.
  `KrnMappingReserveAt` selects an exact address without displacing any existing
  reservation; first-fit allocation remains available through `KrnMappingReserve`.
  Both use caller-owned unpublished metadata and publish under the mapping lock.
  Exact-address admission finds its immediate neighbours through the AVL address
  index and uses the predecessor for ordered-list insertion. A separate256-bucket
  record-identity index rejects reuse of live metadata without reading unpublished
  destination fields. Splits publish the new record in both indices; retirement
  removes it from both. First-fit placement and list retirement may still scan.
- `pager.c` fills a private, unpublished page in task context outside that lock.
  It supports zero backing and positioned reads on a retained private handle,
  detects short reads before the expected EOF, and zeroes the last page's tail.
  Cancellation does not reclaim callback context or interrupt a blocked read.
  The caller rechecks the request generation before installing returned backing.
- `domain.c` retains execution members, mappings and in-flight I/O separately.
  A creator's departure does not remove another worker's membership. Closing
  admission does not stop CPUs or establish that their memory accesses ended.
  Reclamation also requires withdrawing every external reference.

- `service.c` owns a bounded copied-byte request queue under the same caller-held
  domain lock. Owner-bound generation tokens reject stale request reuse; each
  live request retains a domain member. Cancellation of a running worker waits
  for its completion acknowledgement before releasing retention, and discards
  the reply. Queued/ready requests retire immediately on close. Queue drain
  does not imply domain reclamation or CPU quiescence. Buffers are trusted
  staging storage: domain-handle lookup, user-memory validation, scheduling,
  callback delivery and locking are integration responsibilities. See
  `service.h` for the complete lifetime and buffer contract.

- `user_buffer.c` selects kernel-owned domain identities through generation
  handles and retains anonymous resident pages through the existing mapping
  `in_flight` counts and domain membership. Every range is preflighted before
  copying, and every copy rechecks ledger ownership/permissions/generations plus
  a mandatory platform translation/access callback. Close invalidates copying
  immediately; backing cannot be released until leases drain. Shared/file-backed
  pages and faulting admission are deliberately refused.
- `user_service.c` connects those leases to the copied-byte service queue.
  Domain memory authority and thread request ownership are separate kernel-derived
  identities: sharing an address space does not grant cancellation/collection
  authority over another thread's request. Input
  is staged before submission; output remains pinned until cancellation is
  acknowledged or completion is collected. Ready responses are discarded if
  publication is no longer valid. Workers present captured tokens so record
  reuse cannot redirect stale completions, even when separate queues reuse the
  same queue token. Request-record generations survive retirement and never wrap. No public pointer/handle ABI or
  production exception/scheduler integration is supplied by these components.

The coordinator must register fault waiters before releasing its lock, suspend
and resume them through the scheduler, retain all backing and metadata through
completion, and provide actual filesystem coherence and persistence. Waiting on
an exception stack is not a supported integration. Executable mappings also need
an alias-wide permission policy; these components do not establish it.

Generic AArch64 leaf helpers live in `arch/aarch64-all/kernel/mapping.c` under
the synchronization contract in that directory's `protection.h`. Their callback
traces exercise descriptor mechanics, not real MMU/cache/TLB behavior.

The host regressions and their limits are described in
`developer/debug/test/kernel/user_buffer_host/README.md`,
`developer/debug/test/kernel/service_host/README.md`,
`developer/debug/test/kernel/mapping_host/README.md` and
`developer/debug/test/kernel/aarch64_mapping_host/README.md`.

The real-MMU buffer fixture and its platform-access oracle are described in
`developer/debug/test/kernel/user_buffer_qemu/README.md`.

Anonymous virtual reservations use `KrnMappingReserveVirtual`, distinct from
already committed demand-paged mappings. Their RESERVED pages fault without
queueing I/O, and cannot be populated or protected into commitment implicitly.
`KrnMappingCommitRange` atomically enables absent zero-backed pages; it does not
allocate or change existing committed pages. `KrnMappingDecommitPage` requires
pins drained and acknowledged translation removal before returning physical
backing, while preserving the virtual reservation. The coordinator supplies
zero backing through the pager, owns physical allocation/free and transactional
range handling, and must not treat component success as hardware qualification.

## File page-in queue

`file_pager.c` connects the mapping engine, the domain pins and the page
filler. The owner supplies resident slots per backing file and retains its
independent handle through the last I/O retirement. The mapping owner is
the address of its domain pin. All views of one file share the queue.
The coordinator must hold the mapping lock across each transition below,
except during the actual fill and release of temporary storage.

1. `KrnFilePagerFault` either returns the existing mapping decision or
   appends a request and retains its mapping. The caller registers a
   waiter before unlocking. A full queue leaves an absent page unchanged.
   Arrange a retry after retirement. No DOS call runs on the fault stack.
2. A worker takes the oldest pending request. It drops the lock before
   `KrnFilePagerFill`. The DOS adapter in `rom/dos/pager_io.c` opens a
   retained handle from a duplicated lock and uses `ACTION_READ_AT64`
   through the handler port. Only the handler task enters the filesystem.
3. Before acknowledging a write or truncate, the serialized handler must
   report the affected range to `KrnFilePagerChanged`. An overlapping
   read already taken by the worker becomes stale. A size change also
   invalidates any running EOF or tail decision. Queued reads observe
   the current length when taken.
4. `KrnFilePagerFinish` verifies the lease and mapping generation.
   Discard unpublished pages outside the lock. Retire the lease and
   wake waiters even on cancellation. Closing a domain prevents new
   submissions. The worker must still drain existing requests.

The guest probe drives admission explicitly, then starts a separate worker
and checks a real DOS read after the original handle closes. It exercises
one read-only view. Platform exception dispatch, joining the resident cache
across aliases, native mutation callbacks and shared writeback still need
integration before a handler can advertise shared mappings.

## Resident aliases and ordinary writes

`shared_file.c` adds a registry per mount and file identity. The caller
owns that identity, the retained handle and the common mapping lock. Bind
one flat mapping per pin before faults start. Keep its file offsets and
addresses stable. All views must use the registry for faults and release.
The first reader loads a frame. Other readers at that offset wait for
publication or attach the resident frame read-only. Only the last release
returns a physical page to the allocator.

Use the following sequence for a serialized handler write.

1. Prepare an immutable resident copy of the input before entering the
   handler. Under the mapping lock, call `KrnSharedBeginWrite` with that
   copy and resident scratch records. Resolve backing through a stable
   kernel alias. Refuse admission on missing backing or capacity.
2. Admission protects every dirty translation, blocks new writable
   aliases and invalidates pending and running page-ins. A rejected
   protection change cancels admission. The installer must acknowledge
   remote TLB invalidation before it reports success.
3. Drop the lock for filesystem I/O. Before replying, reacquire it and
   call `KrnSharedEndWrite` with the ticket and the actual accepted byte
   count, including zero on complete failure. This merges just those
   bytes, clears a newly exposed file gap and retains pre-existing dirty
   state. Wake waiters even on failure. Never wait for the page-in worker
   on the handler task.

For durable writeback, use `KrnSharedFreezeRange` and `KrnSharedThaw`
under the same lock with I/O outside it. Serialize handler mutations
throughout. Only report durability after the filesystem transaction and
device barrier both succeed. Failed sync leaves dirty pages retryable.
The registry does not implement native DOS interception, writeback I/O,
truncate, dismount recovery or an advertised mapping capability.
