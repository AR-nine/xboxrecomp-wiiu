# CafeOS runtime core

A 64 MiB MEM2 guest RAM model with checked LE accesses, a partial NT/VFS layer, explicit register/ABI services, XBE section and thunk loading, a subset of NV2A register and pushbuffer handling, tested PCM and ADPCM helpers, and an optional default entry. This is not a complete Xbox kernel or APU emulator. The interrupt-pending flag is not IRQ delivery. `xr_default_main` requires an external descriptor. File, timing and thread helpers use CafeOS/wut. The native `__thread` ABI is deliberately avoided; read the root README and header contracts. Independent tests live in `tests/` and are built with `XR_CAFE_CORE_TEST=ON`. Test XBE/raw data files are made at runtime and excluded from version control. Host/game dependencies are never inferred automatically.

### Kernel data and additional service contracts

The guest RAM range `0x03ff0000`╤В╨Р╨г`0x03ffffff` is reserved for kernel data.
Data imports are bound as guest addresses, never function tokens or native
pointers. The manifest distinguishes defaults for the virtual hardware profile,
externally provisioned values (including keys), and limited object/device exports. No console-specific keys are generated or embedded. Supply authorized
bytes via `xr_kernel_data_supply` before starting any guest threads. The tick
count is refreshed by guest reads/spans, not by asynchronous writes into cached
native pointers. The area is excluded from page and image allocation.

Additional callable subsets cover CP1252/UTF-16 string conversion and Rtl
helpers, typed guest page/pool allocation and queries, duplicate file handles
and selected file information classes, recursive critical sections over
OSMutex, and notification/synchronization timers with relative due times and
optional periods. Timer expiration is evaluated during waits and cooperative DPC safe points;
absolute deadlines, actual MMU
protection and physical device model are not implemented here. File-volume reports host capacity when available, otherwise virtual 8 GiB geometry; device-class query is supported. Unsupported cases return errors rather than
success-only stubs. The virtual hardware profile is not a physical Xbox.

`XR_FULL_KERNEL` remains FALSE.

Cemu 2.6 independent contracts: kernel data 963/963, XBE 137/137,
imports 231/231, services 289/289, CafeOS core 25/25, NT 75/75, vector 43/43.
These are generic subsystem checks, not a full-title execution test.

### Extended independent runtime services

The manifests now register 144 callable ordinals at that milestone and 14 default-available data
exports; external data remains opt-in and the IDE channel is the synchronous VFS subset.
New services implement guest-arena page pins (including nested pins and atomic
range validation), allocation statistics, per-runtime AV saved-data addresses,
DES odd parity, read-only file attribute queries and regular-file deletion via
explicit writable VFS mounts. Page statistics account for the tracked arena;
image/cache pages outside it are not tracked. POSIX ctime is a creation-time
surrogate, and file attributes are a subset. No new title-specific behavior or
console keys are supplied. The diagnostic `xr_import_preflight` RPX reads
`xr-preflight-input.xbe` from SD and writes `xr-import-preflight.txt`. It never
starts guest execution. Cemu 2.6 generic tests: 1763/1763 checks passed (including 43 vector checks).

### Optional kernel data provisioning and object references

The independent default starter checks `<app-root>/keys.bin` on its mounted SD
before loading the guest. Callers may also use `xr_kernel_data_load_keys_vfs`
with an explicit VFS path. The probe optionally reads `xr-preflight-keys.bin`;
`tools/run_import_preflight.ps1 -KeysPath` explicitly provisions this input for
that isolated run. Compare the offline CSV only against the default profile.
No real console key material is printed, generated, bundled or inferred. The key region starts
zeroed but zero/unprovided records remain unavailable. The temporary parser
buffer and guest data region are wiped on completion/shutdown, respectively.
The file is only read; an invalid file is rejected without partial publication.
Do not upload console key material to a repository. `eeprom.bin` is not decoded.

The optional file format is **XRK1**: bytes `XRK1`, a uint32 LE record count
(1╤В╨Р╨г6), then for each record uint16 LE ordinal, uint16 LE byte count and the
provided raw byte payload. No duplicate/unknown/default ordinals, zero-only
payloads, truncated records or trailing bytes. Accepted external records are
321 (16 bytes), 323 (16), 325 (16), 353 (16), 354 (256), and 355 (284), as
specified by `xr_data_exports.inc`. This format is not a raw EEPROM or a claim
of proof of key validity. User-supplied data must be authorized and correct.

Event, file and thread type exports resolve to guest pointer cells with opaque type
identifiers, matching the upstream pointer indirection. Object references
retain the underlying handle object independently of open handles, check type,
and expose bounded guest cells. Event signal state mirrors into the LE header;
file objects have opaque tokens, not a complete Xbox FILE_OBJECT layout.
Pointer and fastcall reference/dereference operations use a monotonic address
space and reject stale cells; one NT context per guest memory is required.
Guest event waiter lists and arbitrary object layouts are not emulated.
Symbolic link names are bounded, case-insensitive drive aliases onto the
fixed D/T/U/Z or native device mount layer. Explicit D/T/U/Z records are
supported subject to the partition constraints below. Links cannot chain,
bypass read-only mounts or create host symlinks. Deleting an explicit record
does not invalidate opened link handles. ExQueryNonVolatileSetting serves
a read-only virtual profile for language, video/audio, timezone bias, misc
and two factory DWORDs (see below); other values return not-found, including
policy/password settings.
EEPROM writeback, registry callbacks, complete device object types and guest SEH
unwinding remain incomplete. `XR_FULL_KERNEL` is still FALSE.

### Guest thread objects and cooperative DPCs

The runtime registers the current CafeOS OSThread on ABI attach and unregisters
it on detach; independent handles and object references retain the thread's
opaque dispatcher state and become signaled on detach. Base-priority queries
and bounded changes (-15..15) map to the host's inverse priority range and
restore the original priority on detach. A full KTHREAD/ETHREAD body, arbitrary active-thread suspension and APC dispatch remain unsupported.

KDPCs are registered in a bounded, 128-entry FIFO with LE guest fields, duplicate
insertion rejection and cancellable queued work. The attached runtime executes
callbacks only through its sealed guest dispatch table at safe points after
yield, delay and wait imports (or an explicit pump). Each callback gets its four
arguments on the guest stack; the interrupted guest register context is restored.
Relative timers may queue a registered DPC with zero system arguments, evaluated
at the same safe points and during timer waits. This is cooperative, not an
OSAlarm/interrupt worker: guest-only IRQL, no physical interrupt pre-emption, arbitrary asynchronous
execution, or guarantee of progress while all guest threads block. Callback
dispatch/stack failure is reported; no unconditional success stubs are installed.

For independently authored homebrew, generate a new XRK1 test-only file:

    python tools/make_dev_keys.py "X:\wiiu\apps\xboxrecomp\keys.bin"

The directory must already exist and the output path is explicit. Six records
(636 bytes) are written: five random nonzero records (321, 323, 325, 353, 354)
and one fixed, public-only synthetic RSA test record (355, 284 bytes).
Its RSA1 layout is 20 bytes of LE header (magic, 264, 2048, 255, 65537),
the 256-byte little-endian modulus from the independent import crypto
contract, and eight zero reserved bytes. The matching synthetic signature
is verified by XcVerifyPKCS1Signature; no private key or real console trust
material is supplied. Existing files are protected unless --force is given.
The file is for exercising the XRK1 parser and homebrew crypto calls, not for
authenticating or booting commercial software. Never commit generated key files.
### Managed guest workers, synchronization, device and VFS subsets

The managed execution boundary uses CafeOS OSThreads through the existing
OSCreateThread/OSJoinThread wrapper, with per-thread MEM2 stack, PCR/KTHREAD,
TLS template and zero-fill, sealed guest dispatch and live thread handles.
PsCreateSystemThreadEx supports two context arguments and initial suspended
creation; KeResumeThread, KeAlertResumeThread and NtResumeThread release that
start barrier. PsTerminateSystemThread unwinds only an owned entry boundary,
returns its exit status through the host wrapper and never continues the guest
routine. An attached root joins all its managed workers before the image or
allocator may be destroyed; pending suspended starts are canceled on root
detach. Active workers must still return or terminate cooperatively: arbitrary
running-thread suspension, forced termination, extra KTHREAD extension/debug
stack, full ETHREAD layout and TLS callbacks are not implemented. The thread ID
output is an opaque handle-derived identifier.

Mutants are recursive dispatcher objects, with owner and previous signal count,
atomic WaitAny/WaitAll, abandoned ownership on registered guest-thread detach,
and LE Ke object headers. Named mutants are not implemented. Pulse affects only
currently eligible waiters; Ke/Nt alertable relative waits and delays consume
registered per-mode alerts and return STATUS_ALERTED. Real APC dispatch,
absolute deadlines and full scheduler/IRQL semantics remain unavailable.

IdexChannelObject (357) is a 512-byte guest structure with the empty circular
DeviceQueue list at offsets 0x28/0x2c, corresponding to the upstream synchronous
host-backed disk model. It is not a physical ATA controller. IoCreateDevice and
IoDeleteDevice manage bounded guest DEVICE_OBJECT headers, zeroed extensions
and a local named-device reservation registry with dedicated page ownership.
No guest driver registration, device-stack traversal, driver StartIo or general IRP allocation/dispatch/completion is claimed. Named local devices can now be referenced by name or pointer and cannot be deleted while references remain. HalReturnToFirmware supports only the guest halt routine; it and
HalInitiateShutdown request virtual runtime shutdown and unwind an owned entry,
without powering off or rebooting the host. Virtual HAL shutdown notification callbacks are now dispatched once on a normal root shutdown; no physical firmware notification is emitted. AV mode/query state and a small synthetic SMBus register profile
are per-runtime state only; no physical encoder or SMC manipulation. PCI
configuration access is restricted to the explicitly bound guest port bus and
does not reach host hardware.

Directory handles support synchronous opens and explicit directory creation (see below), ANSI
case-insensitive wildcard enumeration (one entry per query, cursor shared by
duplicates, restart and retry on short output). NtQueryInformationFile basic
and network-open classes are added. NtQueryVolumeInformationFile supports
virtual device type and characteristics; size queries use statvfs when available. If capacity is unavailable but the opened object still exists, report a synthetic 8 GiB virtual volume with 512-byte sectors and 32 sectors per allocation unit. Read-only D mounts report zero free units. This does not reserve physical SD space; writes remain subject to the underlying filesystem. NtDeviceIoControlFile supports only virtual CD-ROM/media
check-verify on read-only D mounts. NtFsControlFile implements IS_VOLUME_MOUNTED and GET_COMPRESSION (uncompressed virtual filesystem). Other IOCTLs, APC, async, rename and arbitrary
FS controls are rejected. NtSetSystemTime adjusts only a per-runtime virtual
wall clock; KeQuerySystemTime reads it, not the host clock. Relative timers,
TSC, host timestamps and host settings are unaffected.

Cemu 2.6 independent regression: kernel data 963/963, services 289/289,
XBE 137/137, imports 231/231, CafeOS core 25/25, NT 75/75, vector 43/43;
total 1763/1763. The generic import preflight remains read-only and never runs
guest code. Manifest counts describe registered subsets, not full argument
or platform compatibility.
### Cooperative IRQL, interrupt synchronization and diagnostics

KfRaiseIrql/KfLowerIrql use the guest ECX fastcall argument and update the
thread-local PCR byte at FS:0x24. KeRaiseIrqlToDpcLevel returns the prior level.
Invalid transitions are rejected; DPC safe-point pumping is deferred at level
2 or higher and resumes on lowering. DPC callbacks run at level 2. Interrupt
initialization and connect/disconnect use a bounded per-runtime registry,
including shared-vector conflict checks. KeSynchronizeExecution invokes a
sealed guest callback under the runtime interrupt mutex at the registered IRQL
and restores register context and IRQL on return. This is cooperative
synchronization only: no physical Wii U interrupt masking, IRQ source delivery,
or full IRQL-aware scheduling/wait restrictions. HalGetInterruptVector uses
the virtual upstream identity mapping.

DbgPrint accepts bounded cdecl scalar/string formatting (plain d/i/u/x/X/p/c/s
and percent; widths, floating-point and writeback conversions unsupported).
KeBugCheck ends an owned guest entry with its code and requests virtual
shutdown without exiting the host emulator. The virtual PHY is explicitly
offline; initialization accepts the basic reset/no-context form.
ObReferenceObjectByName supports counted ANSI names of locally created
DEVICE_OBJECTs (optional case-insensitive lookup, null type/context only).
References are balanced via existing pointer reference and dereference calls.

Previous default-profile read-only import preflight: 131/147 registered subsets,
16 missing (11 functions and five external data exports). Runtime and
offline CSV agree exactly. The generic Cemu regression passes 1763/1763.
Full SEH/nonlocal unwind, driver IRP dispatch/completion, physical MMU protection and cross-reboot persistence remain unsupported. The bounded SEH, FPU, GPU, XBE section and crypto subsets are described below.
No signature bypass, fabricated key data or success-only upstream stubs
are installed. Guest execution is not part of this diagnostic.
### Section lifecycle, FPU, virtual shutdown and crypto

XeLoadSection/XeUnloadSection only accept exact validated 56-byte header
addresses of the currently published image. Initial eager references equal
one; the reference word at header +0x18 mirrors the locked host counter.
Noncritical data reaching zero references is cleared and restored from
immutable loader-owned backing on the next load, including zero BSS. Shared
page neighbors are not cleared. Executable, IAT and TLS bootstrap sections
remain resident even at zero references because generated native dispatch
and existing TLS depend on them. No arbitrary dynamic native-code loading,
page-level protection or separate image admission is implied.

KeSaveFloatingPointState/KeRestoreFloatingPointState save the modeled double
x87 stack, top, condition, comparison and control state using a bounded
per-thread LIFO shadow. Eight doubles cannot fit in a 32-byte KFLOATING_SAVE.
The guest 32-byte LE record contains control/status and checked owner/serial
metadata, no host pointer. Saves initialize the emulated FP state; restores
check identity, ordering and ownership, then consume the record. No full
80-bit x87, real x86 FXSAVE, cross-thread restore or SSE save is advertised.

HalRegisterShutdownNotification uses 16-byte registration descriptors
(routine, signed priority, circular LIST_ENTRY) and a bounded priority-ordered
registry. Only sealed guest callbacks are accepted. Registration can be
removed; the root snapshots the list once for normal virtual firmware shutdown
or normal default-entry completion. Callbacks receive their registration
address and run outside the registry mutex. Bugcheck does not run callbacks;
physical firmware, arbitrary asynchronous callbacks and forced worker shutdown
are not implemented.

MmClaimGpuInstanceMemory reserves an exclusive high-end page range from the
guest allocator, returning the physical alias, with 128 KiB for MAXULONG.
Subsequent claims within that reservation return a matching tail address;
growth past the initial reservation and conflicting allocations fail.
Ordinary free cannot release those pages. This is reserved RAM, not a physical
NV2A instance-memory mapping. MmPersistContiguousMemory and MmSetAddressProtect
remain absent: the current runtime does not implement soft reboot persistence
or enforcement of page permissions on direct generated-C lvalues.

XcModExp performs actual bounded modular arithmetic (1..64 LE 32-bit limbs,
returns one on success, zero for invalid operands). XcKeyTable and
XcBlockCryptCBC implement DES and EDE3 CBC with standard bit permutations,
cipher selectors 0/1 and operation 0 decrypt / 1 encrypt. The paired key-table
uses portable 128-byte DES or 384-byte EDE3 LE round-key storage; compatibility
with raw externally produced Xbox key-table bytes is not claimed.
XcVerifyPKCS1Signature checks standard SHA-1 EMSA-PKCS1-v1_5 for a 284-byte
2048-bit RSA1 public blob and LE signature integer, with strict padding,
digest and range checks. Only synthetic and standard vectors have been tested;
nonstandard encoding variants are unsupported. No signature bypass, external
key material, or private-key security claim; modular math is not constant-time.

SEH uses bounded monotonic FS:[0] in-stack registrations; cdecl handlers are
validated against sealed dispatch and invoked with a guest record/context.
RtlUnwind supports returning handlers and null TargetIp, updating FS:[0] as
frames are popped. RtlRaiseException supports continue-execution in the
original translated caller; unhandled exceptions terminate an owned entry.
Nonlocal native C control transfers, context replacement, nested/collided
unwinds and complete x86 CONTEXT/FPU layouts are not implemented; unsupported
dispositions and malformed chains return errors, not successful no-ops.

Cemu 2.6: 1763 independent checks passed. The default-profile read-only import
probe binds 131/147 requested subsets; 16 missing = 11 functions (nine IRP
functions and two memory functions) plus five external data exports. Probe
and offline audit agree. The preflight does not execute guest code.

### Bounded IRP manager and page protection (current)

The callable manifest now contains **156 ordinals** and **14** default data
exports. Default-profile import audit: **142/147** registered subsets,
**0 missing functions** and five optional external data exports (323, 325,
353, 354, 355). The independent preflight does not start guest execution.

* The local upstream IRP exports are mostly stubs; this implementation uses
  the published Xbox device/IRP/stack layout and upstream signatures rather
  than copying success-only bodies. It owns up to 64 packets with up to eight
  stack locations each; validates device references and uses sealed guest
  MajorFunction and StartIo callbacks. IofCallDriver uses ECX/EDX, and
  IofCompleteRequest ECX/DL. Completion updates the LE IOSB, signals the
  registered event, and unwinds explicitly registered completion callbacks.
  The public Xbox stack declaration does not establish inline completion
  routine/context offsets, so native drivers register them through
  xr_io_set_completion; arbitrary guest-written completion metadata is not
  supported. Device packet queues are stable by key; cancellation routines,
  APC delivery, arbitrary guest-created IRPs and full driver installation
  remain unsupported. IoMarkIrpMustComplete tracks owned pending packets;
  orderly teardown resolves marked unfinished packets with STATUS_CANCELLED.
  Priority boost is accepted as an ABI argument but does not schedule host
  thread priority.
* Explicitly bound VFS files implement read/write, flush and bounded media
  verification, not physical CD-ROM/ATA access. Unsupported control codes
  and invalid memory ranges fail. Synchronous wrappers own a guest event
  and IOSB and wait for a pending driver outside the manager lock.
* MmSetAddressProtect changes tracked virtual/contiguous allocation pages
  (not pool, stack, GPU or arbitrary image pages) and checks scalar/copy
  RAM access including physical aliases and mirror wrap. Read/write spans
  require both rights; sealed dispatch checks execute permission for code
  addresses. Previously escaped raw pointers, device DMA and direct
  generated-C lvalues are not a full x86 MMU. Unsupported protection flags
  and changes over pinned pages are rejected.
* MmPersistContiguousMemory validates and marks entire owned contiguous
  allocations. Virtual HalQuickReboot (routine 2) requests allocator
  preservation on orderly root shutdown; a newly created allocator in the
  same XrMemory restores the marked runs without zeroing. An incompatible
  arena fails rather than overwriting retained memory. The default starter
  still exits and frees MEM2; automatic relaunch of an image or retention
  across host process exit is not implemented.

The five external data exports remain opt-in; no title-specific asset,
credential, or authenticity bypass is provided.

Cemu 2.6 regression: **1944/1944** checks passed (kernel data 1112,
services 321, imports 231, XBE 137, CafeOS core 25, NT 75, vector 43).
Offline CSV and Cemu preflight both report five missing external exports,
with zero differences.

### Live bring-up telemetry and guest entry boundary

The optional default starter enables a session in `xr-default-main.log`.
Each complete line is serialized across guest/main threads and flushed with
`fflush`. Normal runtime library clients have telemetry disabled by default.
The main-loop heartbeat is emitted approximately once per second, and an
additional final snapshot is emitted before normal teardown. Up to 20 unique
events per category are written immediately; repeated events still contribute
to the counters. Paths and diagnostic strings are bounded and escaped.
No guest data buffers, file contents or key bytes are logged.

* `g_icall_count` and `icall_last` come from the synchronized ICALL ring.
  Inline/direct translated calls are not ICALLs.
* `kernel_calls`, `kernel_returns`, `kernel_last`, and
  `kernel_return_ordinal` distinguish entered from returned thunks, including
  a call that blocks or exits nonlocally. `kernel_eax` is the actual raw
  return register (NTSTATUS only for status-returning APIs);
  `kernel_dispatched=0` means dispatch failed, not a successful status.
* `vfs_last`, `vfs_return_path`, and `vfs_status` show the most recent
  NtCreateFile/NtOpenFile attempt and completion, including validation failures.
* `unimpl_count` and `unimpl_last` count every recomp_unimpl call.
* `nv2a_accepted/rejected` count subset method sink invocations, not rendered
  frames. First rejected method/subchannel/data are preserved. First unknown
  method is tracked separately from a known method with unsupported parameters.
  `pb_accepted/rejected` count completed/failed xr_pb_execute walks.
* `xa2_samples_played` reads the AX adapter's played PCM frame count. It
  is not a count of samples merely submitted or queued.

The managed guest attach binds XrGuestThread in CafeOS slot 10 and CPUContext
in slot 11, rolls back on registration failure, and clears both on detach.
The entry boundary validates its stack span below TLS and initializes EBP to
the pre-entry stack pointer and ESP to the sentinel/argument frame. The
reserved non-executable guest address 0xfffffff0 is never a native function
pointer; normal translated RET must balance ESP and retain the sentinel
word. An explicit indirect return to it is accepted only inside the owned
entry boundary, with the expected ESP and intact sentinel. Corrupt returns
are rejected; ordinary thread termination retains its previous nonlocal
cleanup semantics. No arbitrary jump to the sentinel is allowed.

This is bring-up instrumentation, not an instruction trace or watchdog.
A main-thread/device lock stall can stop the heartbeat, and fflush does not
guarantee physical media persistence or recovery from a host crash. A session
may add some synchronization/I/O overhead. No real title execution was used
for verification.

Cemu 2.6: independent regression **1960/1960**; additionally the synthetic
default-main smoke passed with a live heartbeat, 5 ICALLs, 4 kernel thunks,
2 VFS attempts (success and name-not-found), 2 unimplemented probes,
9 accepted NV2A methods, 1 completed push-buffer walk, 32 played PCM frames,
and normal guest return/exit=0. A separate test observed 20 lines for
25 distinct unimplemented events and recorded both rejected NV2A methods
and the first unsupported method (0x1ffc).

### Kernel initialization compatibility and error telemetry

The NT virtual allocator now models separate MEM_RESERVE/MEM_COMMIT,
combined reserve+commit, MEM_TOP_DOWN, bounded ZeroBits, PAGE protections,
MEM_DECOMMIT/MEM_RELEASE and NtQueryVirtualMemory. Reserved pages deny
access until committed; first commit zeroes backing RAM and repeat commit
preserves data and protection. This is a bounded linear MEM2 arena, not
a full Xbox VAD/MMU; unsupported flags and addresses outside it still fail.
The allocator does not reserve over internal stacks, pools or device runs.

Ordinals 277/291/294 use one stdcall stack pointer to a writable 20-byte
guest critical-section record; packed records and validated RAM aliases
share the same shadow lock. Ordinal 47 reads BOOLEAN from its low byte,
validates the callback, and diagnoses shutdown-snapshot or memory-owner
denials. Ordinal 49 accepts standard root firmware routines as virtual
guest termination; quick reboot preserves eligible allocations, but no
actual image relaunch or host firmware reboot is performed. Unsupported
worker/DPC contexts still fail explicitly.

With telemetry enabled, the first 20 error returns or dispatch failures
have an independent, flushed kernel_error stream. It captures pre-call
ESP, ECX, EDX, up to five stack arguments and arg_valid mask; ordinal 184
also captures the readable initial BaseAddress and RegionSize values
(vm_valid mask). Known raw-return APIs are excluded from NTSTATUS
classification; the raw EAX is always preserved in ordinary telemetry.
These are diagnostic registers, not evidence of a specific failure
cause without a corresponding execution trace.

Cemu 2.6: seven independent regression suites passed 2094/2094 checks,
including error telemetry after a prior successful call. The original
synthetic default-main smoke passed xbe=ok, guest_thread=started and
exit=0. No production-title boot was used to validate these changes.

### Native paths, guest object namespaces, AV profile and MXCSR

- Native device aliases are matched case-insensitively at a component
  boundary: Harddisk0 partition1 maps to U, partitions2�5 to Z, CdRom0
  to read-only D. The original path traversal checks remain in effect.
  Missing T/U/Z mount roots are created on directory open (see below).
  NtOpenFile/NtCreateFile can open existing read/write files or directories, with read/write
  share compatibility within this NT instance; delete sharing, arbitrary
  relative file-directory handles and async remain outside the guest subset.
  Directory and regular-file creation are described below. No host links are created.
- OBJECT_ATTRIBUTES root -2 selects the DOS namespace and -3 selects
  the Win32 named-object namespace. NtOpenDirectoryObject (201) returns
  a real table handle for either namespace; NtOpenSymbolicLinkObject
  (203) resolves existing and built-in DOS drive links. The named-object
  directory is not a filesystem and arbitrary named objects are not
  implemented through it. NtDuplicateObject (197), by contrast, treats
  input HANDLE -2 as the current registered guest thread and returns a
  separately closeable handle.
- AV options match the documented virtual HDTV/NTSC-M/60 Hz profile,
  with 480i/480p/720p/widescreen capability bits (0x57) and optional
  result pointer; no host TV encoder is programmed. The renderer is
  still a subset; these capability bits are not a claim of every mode
  or hardware feature being rendered correctly.
- Normal initial-thread return now drains the owned worker group
  before taking the shutdown callback snapshot. The root remains
  attached while workers finish, so valid late registrations are
  permitted; registration after snapshot or against a different
  memory owner is still denied. Existing suspended-start cancellation
  and no-new-workers-during-drain restriction remain. Worker-requested
  full firmware transitions are still not implemented.
- CPUContext initializes MXCSR to 0x1f80 per attached thread. Opt-in
  CafeOS codegen lowers stmxcsr/ldmxcsr to LE memory and the guest
  MXCSR shadow, not PPC FPSCR. Reserved high bits are diagnosed and
  leave the prior value unchanged; full #GP, rounding, exception,
  DAZ/FTZ and SSE numerical semantics are not implemented.
- MmAllocateContiguousMemoryEx accepts PAGE_READWRITE with one of
  PAGE_NOCACHE/PAGE_WRITECOMBINE as virtual cache hints. Physical limits
  and alignment are still checked, conflicting flags rejected; host
  cache mode is not changed. The first twenty error records now include
  arg5, and NULL returns from allocation exports are logged with
  result_kind=null_pointer (raw EAX zero, not NTSTATUS success).

Independent Cemu 2.6 regression: 2269/2269 across eight suites,
including 16/16 for the original generated two-function MXCSR fixture.
The separate default-main smoke passed xbe=ok, guest_thread=started,
guest_root=returned, guest_workers=drained and exit=0, with nine accepted
NV2A methods, one presented frame and 32 played PCM frames. This is a
synthetic program, not a verified commercial title boot.


### Backup-intent opens and virtual EEPROM factory settings

- NtOpenFile (202) and NtCreateFile (190, FILE_OPEN) accept 0x00800000
  (backup-intent/volume-query hint) and sequential/random-access hints
  (0x00000004/0x00000800). These do not grant additional access or change
  host buffering. Unsupported flags, conflicting directory/synchronous
  bits, delete sharing and unsupported dispositions are still rejected (see
  explicit directory creation below).
- A directory open of a missing configured writable T/U/Z root creates
  that single directory then obtains a real directory handle, including
  via native Harddisk0 names and inferred directory type. FILE_OPEN does
  not create parent/child directories, read-only D roots, or arbitrary paths.
  The normal share and access checks still apply.
- ExQueryNonVolatileSetting (24) supplies two read-only virtual factory
  REG_DWORDs: 0x103 = 0x00400100 (NTSC-M/60 Hz, without AV pack bits),
  0x104 = 1 (North American virtual console). Both use LE guest stores
  and a four-byte result length. These are explicit virtual defaults,
  not retrieved console EEPROM values; unknown indices remain not-found.

Cemu 2.6 independent regression: 2536/2536 (kernel data 1661/1661,
services 348/348, imports 231/231, XBE 137/137, NT 75/75, vector 43/43,
CafeOS core 25/25, portable generated C 16/16). The independent
default-main smoke reached guest_thread=started, guest_workers=drained
and exit=0. No production-title run was part of this validation.


### Image-backed DOS symbolic links

IoCreateSymbolicLink (67, two stdcall arguments) and IoDeleteSymbolicLink
(69, one) read the counted, little-endian ANSI_STRING descriptor and buffer
using read-only RAM access. Writable spans are not required, so image data
and read-only pages are valid inputs. Null, malformed, oversized, embedded
NUL, MMIO, inaccessible and mirror-crossing spans are rejected.

Drive names accept DOS namespace prefixes, case variations and a single
optional trailing separator. Explicit D/T/U/Z mappings have real link
records, can be opened and queried, and are used during path resolution.
D targets only CD, U only partition1/U, Z only cache/Z; T may target the
dedicated T mount or partition1 title data. Targets resolve against the
underlying fixed mounts (not recursively through guest-created links).
A duplicate explicit name returns NAME_COLLISION; deleting it restores
the built-in mount fallback, while existing link handles retain their
original target. No arbitrary guest object namespaces or host symlinks
are introduced and D remains read-only.

The loader does not enforce all XBE section permissions automatically;
the synthetic XBE contract explicitly marks its string page read-only
after loading to test the read-only ABI.

Cemu 2.6 independent regression: 2674/2674, including XBE 275/275
(+138), kernel data 1661/1661, services 348/348, imports 231/231,
NT 75/75, core 25/25, vector 43/43 and portable codegen 16/16.
The separately linked default-main smoke reached guest_thread=started,
guest_workers=drained and exit=0. No production-title run was performed.


### NtCreateFile directory dispositions and extended telemetry

The guest ordinal 190 accepts FILE_DIRECTORY_FILE with FILE_CREATE and
FILE_OPEN_IF on writable U/T/Z mounts (including native partition names
and registered drive links). It accepts zero/NORMAL/DIRECTORY file attributes
as hints, with no host attribute emulation or allocation-size reservation.
The real directory handle retains the requested read/write access and share
mode; requesting only FILE_LIST_DIRECTORY does not block creation on a
writable mount. FILE_CREATE on an existing name reports NAME_COLLISION;
FILE_OPEN_IF reports FILE_CREATED (2) for a new directory and FILE_OPENED
(1) for an existing directory in the little-endian IO_STATUS_BLOCK.
Errors clear Information and do not return a new handle.

Only the configured writable mount root may be provisioned implicitly.
Explicit creation operates on a single leaf; missing intermediate parent
directories return PATH_NOT_FOUND, even if an emulator mkdir backend would
otherwise create parents recursively. Existing files are not converted into
directories. D remains read-only, including for create-capable dispositions
with read-only handle access. At this stage regular-file creation and
overwrite/supersede were unsupported; the later regular-file update below
adds them. Nonzero AllocationSize pointers remain unsupported.

The bounded kernel-error telemetry captures nine pre-call stack DWORDs
(arg0 through arg8), with a bitmask of readable arguments. NtCreateFile
errors now expose ShareAccess, CreateDisposition and CreateOptions
(`arg_valid=1ff` when all nine are readable). The existing rate limit and
line flushing are retained.

Cemu 2.6 independent regression: 3065/3065, including kernel data
2052/2052 (+391), XBE 275/275, services 348/348, imports 231/231,
NT 75/75, vector 43/43, core 25/25 and portable codegen 16/16.
The independent default-main smoke reached guest_thread=started,
guest_workers=drained and exit=0. No production-title run was performed.


### Xbox free-space query flag and local VFS option hints

The shared NtCreateFile/NtOpenFile option mask recognizes the Xbox
FILE_OPEN_FOR_FREE_SPACE_QUERY (0x00004000). The combination 0x00004021
(directory + synchronous nonalert + free-space query) can create/open a
directory through FILE_OPEN_IF, then query its virtual volume with
NtQueryVolumeInformationFile (218, information class 3).

The following bits are additionally accepted as local VFS compatibility
hints: FILE_WRITE_THROUGH (0x2), FILE_NO_INTERMEDIATE_BUFFERING (0x8),
FILE_CREATE_TREE_CONNECTION (0x80), FILE_NO_EA_KNOWLEDGE (0x200), and
FILE_OPEN_REPARSE_POINT (0x00200000). Existing sequential/random/backup
hints and directory/non-directory/synchronous selectors remain supported.

These hints do not enable actual host write-through or unbuffered IO
(upstream likewise uses buffered IO for unbuffered requests), extended
attributes, remote tree connections or reparse-point handling. They do
not grant privilege or modify the resolved mount/path, share mode or
disposition. Conflicting type/synchronous bits, delete-on-close, unknown
options and unsupported dispositions remain rejected. D remains
read-only, and path traversal protections remain active.

Cemu 2.6 independent regression: 3403/3403, including kernel data
2390/2390 (+338), XBE 275/275, services 348/348, imports 231/231,
NT 75/75, vector 43/43, core 25/25 and portable codegen 16/16.
The 0x4021 directory creation and volume query passed, and the
independent default-main smoke reached guest_thread=started and exit=0.
No production-title run was performed.


### Regular-file NtCreateFile dispositions

Ordinal 190 now also supports ordinary files with all six dispositions.
When no directory/non-directory option is present, an existing object is
classified by its type, and a missing leaf on a create-capable request is
a regular file. Explicit directory requests remain limited to OPEN,
CREATE and OPEN_IF.

- OPEN opens existing content only; CREATE uses exclusive new-file
  creation; OPEN_IF preserves existing content and distinguishes OPENED
  (1) from CREATED (2) in the little-endian IO_STATUS_BLOCK.
- SUPERSEDE, OVERWRITE and OVERWRITE_IF use checked truncation of an
  existing regular file, or exclusive creation where permitted.
  OVERWRITE requires an existing file. The requested compatibility
  convention returns SUPERSEDED (0) for SUPERSEDE and OVERWRITTEN (3)
  for OVERWRITE/OVERWRITE_IF even on a newly created leaf; native NT
  may instead report CREATED for the absent-file cases.
- The mount, parent, file type, handle capacity and share compatibility
  are checked before mutation; erasure is not implemented by deleting
  and recreating the name. D remains read-only, including when a caller
  requests read-only access with a creation-capable disposition.
  Truncation needs guest write access. CREATE/OPEN_IF may return a
  read-only guest handle on a writable mount, without granting guest
  writes. The host may use a private read/write descriptor; guest
  read/write access checks are independent.
- SYSTEM (0x4), HIDDEN (0x2), NORMAL (0x80), ARCHIVE (0x20) are accepted
  for regular-file creation as compatibility attributes, not persisted
  FAT attributes. Nonzero AllocationSize pointers, arbitrary NT attributes
  and a full security-descriptor/delete-sharing implementation remain
  outside this subset. Only trusted mount roots can be provisioned
  automatically; missing intermediate parents are not created.

The contract uses synthetic bytes in a fixture named TitleMeta.xbx; no
production metadata, assets, or title code are required.

Cemu 2.6 independent regression: 4407/4407, including kernel data
3394/3394 (+1004), XBE 275/275, services 348/348, imports 231/231,
NT 75/75, vector 43/43, core 25/25 and portable codegen 16/16.
The synthetic TitleMeta.xbx fixture passed creation/writing and all six
dispositions. The independent default-main smoke reached
guest_thread=started and exit=0. No production-title run was performed.

### Virtual Harddisk0 partition0 and FATX dollar names

The exact, case-insensitive native device name
\Device\Harddisk0\partition0 (with an optional trailing separator) maps to
Z:\partition0.bin. OPEN/OPEN_IF lazily provisions a 4096-byte regular file
under the configured Z mount, without accessing any host disk device.
The initial image has a BRFR marker at byte 0 and the upstream
****PARTINFO**** table at byte 0x800 (LBA 4), with five little-endian
partition entries. It is virtual metadata, not a complete Xbox disk or a
validated retail config sector. Existing image contents are preserved.
Ordinary handle read/write, file information and sharing rules apply.
Directory opens and other creation dispositions on the raw native name
are rejected; it has no child namespace.

The FATX path validator permits $ in a component, including $u/$c/$s.
An untyped OPEN of a missing child now selects a file rather than an
opendir attempt; only writable mount roots are provisioned as directories.
A counted terminal NUL in OBJECT_ATTRIBUTES names is accepted, while
embedded NULs, traversal and forbidden characters remain rejected.
EEPROM index 0x0A (XC_P_CONTROL_GAMES) returns virtual REG_DWORD 0.
This is a fixed development default, not a physical EEPROM read.

Cemu 2.6 independent regression: 4756/4756, including kernel data
3743/3743 (+349). The new fixture checks native OPEN with the recorded
options, persisted writes and the table at LBA 4, missing dollar paths
with and without an explicit file type and T: link, and EEPROM output.
The independent default-main smoke reached guest_thread=started and exit=0.

### Guest CPU affinity and last dispatched guest VA

The default-main owner sets CPU1 affinity before initializing devices.
The initial guest worker and managed PsCreateSystemThreadEx workers use
CPU2 only; generic platform threads still default to AFFINITY_ANY.
The startup log reports the actual owner and initial guest core and mask.
CPU affinity isolates guest CPU-bound loops from owner CPU scheduling;
it is not a guarantee against shared-mutex, device, or I/O stalls.

Every successful guest target resolution (manual or native) atomically
records its x86 VA before invoking it. Heartbeat/final lines include
guest_last_va independently of icall_last, which still covers kernel
thunks and rejected targets. The latest resolved VA is session-global
and reset at telemetry begin; kernel thunks and return sentinels do not
overwrite it. It is not a per-thread PC or a trace of directly translated
C calls, local branches, or individual guest instructions.

Partition0 uses the regular synchronous file path. The expanded
contract verifies explicit-offset and sequential reads/writes, exact
little-endian IO_STATUS_BLOCK bytes, FilePositionInformation after
transfer, short reads, EOF, untouched bytes outside the actual transfer
and persistent data on reopen. No change to the transfer implementation
was necessary.

Cemu 2.6 independent regression: 4885/4885 (kernel data 3871/3871,
services 349/349, and all six other suites). The default-main smoke
executed a 2.3-second non-yielding guest loop at VA 0x11040 on CPU2;
CPU1 advanced 138 frames and wrote two live heartbeats with
guest_last_va=00011040 and icall_last=fe0001fc. It exited normally.
The services suite also checked actual CPU2 affinity of a managed child.

Guest stack protection and post-partition0 trace
------------------------------------------------
Root and managed child x86 stacks now reserve a dedicated guest-page
allocation with immutable 4 KiB PAGE_NOACCESS guards at both ends.
Checked guest memory spans, DMA, file IO and ICALL ESP validation reject
access across the guards (including physical aliases). Guards are software
checks, not host MMU protection of arbitrary generated/native accesses.
Native worker stacks are separate 2 MiB allocations with 64 KiB red-zone
canaries on each end, checked after join, and ICALL entry checks native SP
and 16 KiB headroom. Canaries are diagnostic, not native hardware guards.
NV2A registers the RAM backing directly; actual DMA spans remain checked.

A successful native partition0 open switches telemetry to unfiltered
ICALL/kernel entry/return records, flushed immediately, until session end.
File IO records include buffer, requested length, offset and actual transfer.
This can generate large logs and affect performance; direct C calls and
individual instructions are not traced. Checked spans and bounded transfers
prevent crossing inaccessible pages or writing more than Length, but cannot
infer the size of a caller's individual stack object within a valid page.

Cemu 2.6 independent regression: 4957/4957, including 3940 kernel-data
and 352 services checks. The synthetic default-main smoke read exactly
512 requested bytes from partition0, traced all 26 repeated thunk calls
beyond the old sampling limit, advanced 138 frames in a CPU2 guest spin,
and exited normally. This is not a reproduction of a commercial XBE crash.

GX2 HAL now enforces CPU1 ownership, resource alignment and explicit
cache invalidation/fences, plus immutable WHB context display-list checks.
Default-main logs real GX2 submission counts, context addresses and fault
codes (1=TV, 2=DRC list changed, 3=GPU fence). Independent Cemu 2.6 Vulkan
stress: 25/25 for each shader variant, 362 and 361 frames over six seconds;
no PM4 parser error. The independent XBE also exited normally. See the HAL
README for depth format, timestamp fallback and diagnostic limitations.

Checked CafeOS generated memory accesses
----------------------------------------
The opt-in generator patch memory-access.patch lowers emitted scalar
MEM/SMEM lvalues to typed MEM_READ/MEM_WRITE operations. The bus handles
little-endian RAM, physical aliases and bound NV2A/APU MMIO callbacks;
unsupported device addresses/widths are failures, not host pointers.
REP MOVS/STOS use checked per-element transfers, preserving overlap, DF
and partial progress. Vector helpers, PUSH/POP and statically lowered
MMIO also use the checked scalar path. The guest zero page, out-of-range
addresses, guard/reserved/no-access pages and disallowed writes trap
before native dereference. The existing physical RAM mirror model remains
intentionally permissive for ordinary RAM outside explicit protections;
this is not a complete virtual-memory map or hardware MMU.

A memory fault records VA, size, direction, thread-local last guest VA,
ESP and KTHREAD to the flushed telemetry stream. The nearest translated
ICALL boundary catches it, allowing native callback cleanup; guest entry
returns STATUS_ACCESS_VIOLATION (0xc0000005). Raw RAM spans require both
read and write permission; raw span diagnostics mark write=1 because
they may be modified. Raw pointers cannot represent MMIO, and calls
outside a translated boundary fail fast for raw spans rather than
returning a dangerous NULL. Existing C lvalue MEM macros are retained
for hand-written contracts only. Regenerate old CafeOS C code; relinking
old generated code alone does not convert those lvalues or its old REP
memcpy/memset fast path. Full MCPX APU register emulation is not wired into
default-main; accesses to missing devices or unsupported widths fault.
The NV2A subset exposes aligned supported dword registers; the generic
bus fixture exercises 1/2/4/8-byte dispatch, not full GPU/APU emulation.

Partition0's 4 KiB image already matches upstream: BRFR at 0, PARTINFO
at 0x800, space-padded names and five 32-byte entries beginning at 0x830.
Tests additionally verify reserved bytes. Cemu 2.6 independent regression:
5699/5699 across eight suites, including 10 intentional faults with no
host exception, three-function generated fixture (20/20), actual NV2A
BOOT_0 read 0x02a000a3 following a 512-byte partition0 read, and normal
default-main exit. The production XBE was not regenerated or run.

### XBE per-thread TLS (Xbox negative-index ABI)

The mapped TLS directory describes initialization bytes and zero-fill. Both
initial and managed threads have private guest stack/TLS storage. The first
word of the TLS block points to the private copy of the template (rather than
replacing its first word); KTHREAD+0x28 names that slot. FS:[4] points just
past the block, and the initial image index is -(block_bytes/4), stored LE.
PsCreateSystemThreadEx uses the requested TlsDataSize as the **entire** block
size, including the pointer slot; zero inherits the parent's layout. The
shared image index is not rewritten on worker creation (XAPI may set it).
Non-word-sized or undersized explicit blocks are rejected. TLS callbacks
remain unsupported. The empty-template pointer uses mapped scratch storage
inside the guarded guest stack rather than the upper guard page.

Cemu 2.6: 5876/5876 checks across nine independent suites, including
managed-thread access using a 48-byte TLS block, private template/zero-fill,
negative index, and parent/child last-error isolation. Default-main fixture
with a real worker: tls_child_probe=ok, tls_parent_probe=ok, 37 ICALLs,
34 kernel calls, 9 accepted NV2A commands, 1 presented frame, 32 PCM frames,
normal exit; two unimpl events and an absent-file failure are intentional
telemetry probes. No production-title run was performed for this change.

### Guest stack headroom and MMIO routing

Every root/managed guest stack allocation reserves an additional 4 KiB RW
page above the logical Xbox stack top (FS:[4]). TLS block and signed index
remain relative to that logical top. The lower and upper PAGE_NOACCESS
guards still surround the full allocation, and the requested downward stack
capacity is unchanged. Physical RAM mirrors honor the same protections.
This is bounded slack for startup frames, not permission to overrun buffers.

Fault telemetry now includes top_ret and top_ret_valid, a checked little-endian
read of the word at guest ESP within the active stack. An invalid stack
produces 0/valid=0 without nested memory faults. The word may be a local or
argument rather than a caller address if ESP has moved since function entry.

MMIO classification and binding are explicit: NV2A FD000000-FDFFFFFF, APU
FE800000-FE87FFFF (512 KiB per upstream), AC97 FEC00000-FEC0FFFF, OHCI0
FED00000-FED00FFF, OHCI1 FED08000-FED08FFF, NIC FEF00000-FEF0FFFF.
The AC97/NIC routing windows are conservative apertures; the backend must
validate its actual registers. xr_memory_bind_device attaches an optional
backend to each window. RAM/guest pages only handle the physical mirror
80000000-83FFFFFF and RAM aliases, never MMIO. Default-main still binds only
the NV2A subset: APU, AC97, USB, NIC and any reserved offsets need device
implementation before actual guest accesses can succeed. No zero-return
register stubs or title-specific VA overrides were added. SpinWait already
yields/sleeps; automatic PFIFO DMA scheduling and accurate GPU completion
remain unimplemented.

Independent Cemu 2.6 regression: 5913/5913 across nine suites. The tests
check root and managed child headroom and guard permissions, RAM alias
protection, optional MMIO routing/width/boundary checks, and 13 intentional
faults including an invalid ESP, without host exceptions.

### Live kernel data clock and cache partition count

KeTickCount (156) is initialized in the Kernel Data Region and refreshed
before publishing the XBE, before guest launch, on each default-main loop
and on any checked RAM read overlapping that word (including mirrors).
It uses monotonic OSGetSystemTime milliseconds, truncated to ULONG, with zero
skipped at startup/wrap. Aligned LE atomic publication and resampling on
CAS contention prevent a stale competing update; checked reads copy a
coherent snapshot even for byte/word reads spanning the tick. Raw spans
refresh when requested and see main-loop updates thereafter. KeTimeIncrement
(157) remains 10000 in 100 ns units.

HalDiskCachePartitionCount (40) now reports the upstream retail count 3
(X/Y/Z), not zero. The existing virtual partition table represents these
logical partitions, although the cache mounts still share Z backing.
XboxHardwareInfo is retail flags 0 with revisions A1/B1; XboxKrnlVersion
is 1.0.5849.0. LaunchDataPage and stock HalBootSMCVideoMode legitimately
remain zero, as do reserved fields. Optional keys remain unavailable unless
provisioned; no blanket nonzero initialization is performed.

Independent Cemu 2.6 regression: 5944/5944 across nine suites, including
initial nonzero raw storage, thunk indirection for ordinals 40/156,
monotonic read/explicit update, RAM mirrors, concurrent reader/updater,
and multi-byte LE snapshots.

### Width-aware NV2A register bus and bounded USER DMA

The bound NV2A device accepts 1/2/4-byte transactions (also 8-byte split
transactions) anywhere wholly inside FD000000-FDFFFFFF. Byte lanes and
cross-word accesses use little-endian masks under the PFIFO mutex. W1C
interrupt writes use only the written lanes, not a generic read/merge.
Unmodeled words use private 16 MiB host shadow storage initialized to zero;
this is not extra guest VRAM and has no hardware side effects. PRAMIN has
its own checked LE backing. Both upstream MMIO entry points and CafeOS
use the same bus. Out-of-window accesses still fail checked guest loads.

PMC enable and IRQ aggregation, PFIFO status/control, PTIMER live time
(using OSGetSystemTime and PLL divisors), PFB CSTATUS=64 MiB, PGRAPH IRQ/FIFO
and synchronous idle status, PRAMDAC PLL/FP controls, and a nominal 60 Hz
525-line PCRTC raster/vblank latch are modeled. PFIFO CACHE1_STATUS is
FD003214 and DMA_STATE is FD003228. PLL values are nominal, not sensed
video settings; no physical guest IRQ injection or accurate display timing.

USER DMA_PUT aliases the selected channel's PFIFO PUT (GET aliases GET).
A synchronous kick is gated by push/pull/engine enables and uses the
CACHE1_DMA_INSTANCE PRAMIN descriptor, checked linear RAM target/class,
base/limit and aligned offsets. Branch targets inside a DMA object are
relative to its base; the existing explicit walker retains absolute
branches. The bounded executor advances GET only on success; invalid
addresses or unsupported methods latch PFIFO DMA error/IRQ and leave GET
unchanged. The fixed-function subset still cannot do general object/context
switches, tiled/PCI/AGP DMA, partial packet continuation, full PFIFO scheduling,
GPU IRQ injection, or a full PGRAPH/shader implementation. The bus mutex
serializes doorbells; explicit executor entry still requires owner serialization.

Cemu 2.6 independent regression: 6072/6072 across ten suites, including
PRAMDAC byte and cross-word accesses, CACHE1_STATUS/DMA_STATE, timer,
physical bounds, W1C, DMA descriptor and relative jump. Default-main
fixture now submits its synthetic render commands through USER DMA_PUT
instead of a direct walker call; no production title assets were used.

### PFB flush trigger and virtual NV2A PCI configuration

PFB WBC (FD100410) retains written bits except NV_PFB_WBC_FLUSH
(bit 16), which completes synchronously. Partial and unaligned accesses
use the same masked register handlers. PMC/PFIFO/PGRAPH/PCRTC interrupt
registers use W1C; PMC aggregate source bits may reassert while the
underlying source is pending (display/graphics polling is independent of
their interrupt enables), and PCRTC may latch a new VBlank.

HalReadWritePCISpace (46) supports six stdcall arguments and a per-XrNt
256-byte PCI configuration image for bus 1/device 0/function 0 when
no explicit virtual port bus is bound. Vendor/device ID 02A010DE is
read-only, bytes 04..FF persist across calls (including 4C); accesses
are checked against guest buffer permissions and configuration bounds.
An explicitly bound port bus remains authoritative; unsupported devices
are rejected. Configuration writes do not implement AGP address
translation, BAR relocation or real hardware effects. The upstream
export is VOID; the runtime keeps its diagnostic NTSTATUS in EAX.

The optional wbinvd.patch lowers privileged guest WBINVD in CafeOS mode
to a sequentially consistent host memory fence (not a physical cache
flush); regenerate translated sources to obtain it.


### MmMapIoSpace device aliases

The kernel ABI distinguishes MmClaimGpuInstanceMemory (168, two arguments,
RAM reservation), MmMapIoSpace (177, three arguments) and MmUnmapIoSpace
(183, two arguments). The GPU instance-memory reservation is unchanged;
its 0x83xxxxxx pointer is a RAM mirror, never an MMIO mapping.

MmMapIoSpace allocates up to 64 active VA-only aliases from the disjoint
0x90000000..0x9FFFFFFF aperture. Each tracks the precise physical byte
range and read/write permission, preserving the physical page offset.
PAGE_READONLY and PAGE_READWRITE are supported with optional NOCACHE or
WRITECOMBINE hints. Mappings must lie wholly within one known device
window; APU is 512 KiB and each OHCI register bank is 4 KiB, so holes or
cross-device ranges are rejected. Devices without a bound backend still
reject accesses. No guest physical RAM is allocated for these aliases.

Checked scalar loads/stores and xr_memory_read/write (1/2/4/8-byte LE
transactions for MMIO) route aliases to the same backend as direct
physical MMIO. RAM-only copies, DMA, kernel bulk transfers, and raw host
spans reject aliases. Exact-base/size unmap invalidates the mapping;
allocator destruction resets the aliases. The table mutex serializes
mapping lookup and mutation, while an already resolved device transaction
may finish in flight. This is a software address translation, not a
host MMU or emulation of otherwise-unimplemented devices.

Independent Cemu 2.6 regression: 6140/6140 in ten suites. NV2A tests use
ordinal 177 and 183, byte/word access, PFB WBC trigger clearing through
the mapped address, USER DMA_PUT and checked GET progression. ABI tests
exercise MEM macros via mapped APU/AC97/OHCI/NIC probe backends, exact
unmap, bounds, protection and alias capacity. No production game tested.


### Physical USER DMA bootstrap and bring-up telemetry

The synchronous USER doorbell reports submit, completion, inactive channel,
missing sink, disabled engines, latched errors, and packet rejection. With
an absent DMA descriptor, or an identity/clearly absolute linear RAM
descriptor, USER PUT can start a bounded physical-address walk. PUT normally
is the exclusive end. For the first USER kick with GET=0,
if PUT is exactly the start of a tracked committed data allocation covered
by the linear DMA descriptor (or the descriptor is absent), synchronize
GET=PUT without executing words or incrementing packet counters. Otherwise
the tracked allocation containing PUT-1 provides the initial GET. The
physical mode is retained for subsequent submissions until the descriptor,
channel controls or explicit zero GET change. PRAMIN DMA slots are decoded
as four little-endian words; the inclusive limit may exceed installed RAM,
but the physical walk remains confined to the tracked allocation.
The allocator pins the range during execution; free memory, guest stacks,
GPU instance memory, invalid offsets and crossing allocation boundaries
are rejected. An explicitly configured non-identity descriptor retains
object-relative offsets when unambiguous. This is a compatibility subset,
not a hardware FIFO scheduler or arbitrary start-address inference.

Unprogrammed FIFO push/pull controls may permit initial physical USER
submission; explicit disables still block and the subsequent enable
retries the pending doorbell. The PMC/PGRAPH engine gates and DMA error
latch are always respected. GET (including the USER alias) only advances
to PUT on successful execution. Invalid address, unknown method, malformed
packet or budget exhaustion leaves GET unchanged and sets the DMA error.
The 65536-word bound remains; no automatic ring wrap, AGP DMA, context
switching or partial packet continuation is provided.

Telemetry emits flushed, first-20-distinct doorbell states, PFB WBC writes
and spin-wait addresses, plus existing method and walker counters.
Object-mode rejection additionally reports the instance and raw PRAMIN
words (`inst_w0` through `inst_w3`), with `inst_valid` for slot bounds.
Explicit invalid submissions before the walker count as rejected PBs;
blocked/inactive submits are logged but not falsely recorded as executed.
The unknown-method line names the actual rejected method/data.
RECOMP_SPIN_WAIT logs its VA even when sleeping is disabled.

Independent Cemu 2.6 regression: 6169/6169 across ten suites. The physical
DMA contract tests zero GET, explicit disable/resume, identity linear
descriptor, absolute jumps, inactive channel, unowned or out-of-range
addresses, pinning, and first unsupported method. The independent
default-main XBE presented one frame from an 18-word physical USER stream:
GET=PUT=00027048, pb_accepted=1, nv2a_accepted=9, no rejected PBs,
guest_done=1, exit=0. No production title was tested.

The PRAMIN bootstrap contract covers instance 0x11c, a mirrored frame,
an inclusive 0xffffffff limit, empty initial PUT, subsequent command
execution, and rejection of a non-RAM target. The earlier Cemu counts
above describe the previous revision; run the updated runtime suite to
validate these new contracts on CafeOS.

### Guest-memory dispatcher events

The guest Ke event ABI uses a 16-byte little-endian DISPATCHER_HEADER:
Type at +0 (0 = notification/manual reset, 1 = synchronization/auto reset),
Size at +2 (4 DWORDs, or 16 bytes in the upstream bridge), SignalState at +4,
and the empty self-linked WaitListHead at +8/+12. KeInitializeEvent (108)
initializes the header; static image events are accepted without registration.
KePulseEvent (123), KeResetEvent (138) and KeSetEvent (145) return the previous
LONG state (0/1). Clear/read-state are equivalent direct header operations,
not new imports at unrelated Xbox ordinals. Telemetry labels successful
event states as return_kind=long and still records invalid-argument failures.

Guest waits (158/159) read the LE header, consume only synchronization
events, and grant WaitAll without partial consumption. The existing NT
mutex protects dispatcher decisions and CafeOS events wake native waiters;
memory-backed waits also recheck the header periodically for inline writes.
Guest static events do not occupy permanent object-table slots. NT handle
events and referenced guest event bodies share their state; IRP signaling
accepts guest headers while preserving the existing native registry API.
The guest WaitListHead is initialized, but the actual waiter queue is owned
by the host runtime; guest KWAIT_BLOCK links, priority boosts and the
Wait=TRUE atomic signal-and-wait/IRQL handoff are not emulated.

The independent XBE contract tests preinitialized notification and
synchronization events in a writable image section, both size encodings,
return values, pulse/reset/read, WaitAny/WaitAll, duplicate alias rejection,
invalid pointers, native wakeup and handle references. No commercial XBE
is required for these contracts.

Verified in Cemu 2.6: 6412/6412 checks across 11 independent suites,
including 481/481 XBE checks. All 11 titles exited with coreinit.exit(0).


### PCRTC VBlank polling and PMC interrupt summary

The nominal 60 Hz clock derives from OSGetSystemTime via xr_monotonic_ns.
PCRTC latches bit 0 of FD600100 once per complete 1/60-second period,
coalescing elapsed frames. PMC/PCRTC reads and the display-owner loop
(xr_nv2a_tick, synchronized with guest MMIO by the same bus mutex) refresh
the latch. A W1C write of 1 to FD600100 clears the source; a read in the
same frame must not regenerate it. The next frame latches it again.

PMC FD000100 exposes PCRTC pending as 0x01000000 and PGRAPH pending as
0x00001000 even with their local IRQ masks disabled. The modeled IRQ level
still respects source masks and the existing PMC master gate; PFIFO
summary behavior is unchanged. PMC W1C does not acknowledge a live child
source. The 525-line raster remains an approximation; this is polling
support, not injection of hardware IRQs, actual display timings, or a
physical VBlank signal from GX2.

Independent runtime contracts check both physical and mapped PMC reads,
masked PGRAPH/PCRTC pending, master/local IRQ masks, child W1C, no relatch
within the same frame, subsequent polling and background tick relatch.

Verified Cemu 2.6: 6437/6437 checks, 11/11 suites; NV2A runtime 233/233.
PMC VBlank pending/ack/next: 01000000 / 00000000 / 01000000.

### PFIFO DMA idle status

The synchronous PFIFO subset derives CACHE1_STATUS (FD003214) and
RUNOUT_STATUS (FD002400) low-water marks from DMA GET == PUT. CACHE1_DMA_PUSH
(FD003220) preserves ACCESS and other control bits but masks guest-written
STATE (bit 4); reads report it only while DMA work is outstanding. Blocked
or rejected work remains pending rather than fabricating completion.
Once a valid kick drains the stream, the three guest byte reads are
10 / 10 / 01 with ACCESS enabled. This is a conservative synchronous
approximation, not cycle-accurate emulation of hardware FIFO occupancy.

Cemu 2.6: 6455/6455 checks across 11 independent suites, including
251/251 NV2A runtime checks (initial idle, 32-bit and 8-bit DMA_PUSH writes,
read-only status, blocked work and successful drain).

### RAMHT bindings and Kelvin setup state

SET_OBJECT resolves the configured RAMHT base/size in PRAMIN, checks the
valid bit, active channel and unique handle, and reads the instance class.
All eight subchannels retain bindings; the supported class IDs are
97, 62, 39, 43, 5F and 30 (hex). Only one Kelvin rendering context and
Surfaces 2D setup are implemented; binding other classes does not implement
their rendering engines. Context DMA handles are resolved and checked
against linear VRAM descriptors, including semaphore/report (1A4/1A8).
USER reference (50 -> channel USER+48) and bounded RAM semaphore reads
and releases are supported. Unsatisfied semaphore acquire rejects rather
than blocking or forging completion; a release is synchronous with method
execution, not a GX2 hardware fence. Notify only accepts the zero form
without implementing async notification. Reserved method slots are not
silently accepted, including 18C and the unverified 1FC reference alias.

Known setup registers retain their values (surface, clip, blend,
stencil, cull, fog, viewport, matrix, texture, combiner and related state).
The fixed-function subset still uses its existing checked clear/draw/flip
paths. Unsupported non-neutral deferred render state and nonidentity DMA
contexts prevent rendering rather than silently producing wrong draws;
programmable shaders, arbitrary 2D blits and full context switching remain
unimplemented. Unknown methods stop the walk without advancing GET.
The contract uses a synthetic 160-dword physical stream, not title data.

Cemu 2.6: 6670/6670 checks across 11 independent suites, including
466/466 NV2A runtime checks and 156/156 connected renderer/audio checks.
The synthetic 160-word setup completed with 80 accepted methods,
zero rejected, and DMA GET=PUT=00200280. Negative tests cover wrong channel,
ambiguous/invalid handles, wrong object class, out-of-range semaphores
and rejected methods preserving the last completed GET. No commercial XBE
was executed for this verification.

### Additional subchannel classes and linear transfers

SET_OBJECT now also binds 9F/19/12/42/72/89/8A/44/52/93 (hex), in
addition to 97/62/39/43/5F/30. Resolution still validates RAMHT and
graphics engine; binding is not a claim that the entire class is emulated.
The verified beta1 class is 12, beta4 is 72; 42 is binding-only. The
89 class is scaled image from memory and 8A is image from CPU. Their
setup is partial; scalable blits and inline data upload are not executed.
ROP, clip and beta setup retain the submitted state. ImageBlit 5F/9F
executes linear unscaled SRCCOPY with a bound 62 surface and valid source
and destination DMA descriptors. Other operation modes and active
color-key/clip contexts are rejected, not silently ignored.

NV039 uses the real method map (Nouveau cl0039.h): offsets 30C/310,
pitches 314/318, line length/count 31C/320, format 324 and trigger 328.
Linear byte copies require format 0101, at most 2047 rows, valid input,
output and notifier DMA objects with correct directions and permissions.
Every row is validated up front, including signed pitches; overlap uses
a snapshot, bounded to 8 MiB of scratch. The notifier is written at
DMA_NOTIFY+10 only after copy success (PTIMER timestamp, zero status);
notify mode 1 latches PGRAPH BUFFER_NOTIFY. This is a synchronous
RAM-only implementation, not a GX2 fence or physical interrupt injection.
Nonunit element formats, tiled DMA and other unimplemented operations
remain rejected. Method logs now include class=, FFFF for unresolved
handles. A valid unknown class reports unknown=1; missing descriptors
remain unknown=0. Known method logs deduplicate by class/subchannel/method.

Cemu 2.6: 7129/7129 checks across 11 independent suites, including 925/925
NV2A runtime and 156/156 connected renderer/audio. Synthetic contracts
bind 16 classes on each of eight subchannels, copy three pitched rows
and verify untouched gaps, completion notifier/interrupt, negative pitch,
overlap, bounds, direction and protection failures, and both ImageBlit
classes. All suites exited normally. No commercial XBE was executed.

Register references:
- https://linux.googlesource.com/linux/kernel/git/tip/tip/+/refs/heads/perf/urgent/drivers/gpu/drm/nouveau/include/nvhw/class/cl0039.h
- https://envytools.readthedocs.io/en/latest/hw/graph/2d/ctxobj.html
- https://envytools.readthedocs.io/en/latest/hw/graph/intro.html

### DMA setup vs. DMA execution (bring-up)

Binding a valid DMA object records its descriptor even when the target is
tiled, AGP, or outside installed RAM. Access remains checked at use time:
M2MF, semaphore and the renderer must reject unsupported targets and
out-of-range addresses rather than crossing a RAM mirror. The first 20
bindings and subsequent failures include handle, instance, class, engine,
target, base and limit in nv2a_dma_bind telemetry. Verified Cemu 2.6:
7135/7135 checks (931/931 NV2A); nonresident and AGP bindings succeed but
unsupported transfers fail without a fabricated completion.

### Kelvin XF context and PCI RAM DMA

The fixed-function transform context retains projection, model-view, inverse,
composite, texture and texgen matrices, eye position, fog plane, and viewport
rows in the upstream XF layout. Nonzero state outside the current rendering
subset is retained but gates drawing instead of silently rendering incorrectly.
PCI-target DMA descriptors (target 2) can access bounded guest unified RAM;
this does not emulate arbitrary host PCI or AGP transfers. Cemu 2.6 regression:
7143/7143 checks, including 939 NV2A checks and all 11 suites.

### Kelvin 0x16BC bring-up

Retain the observed boolean edge-state method 0x16BC. Non-boolean values
are rejected without overwriting state; zero gates the filled-triangle
renderer, which does not currently implement edge masks. Identification
as an edge flag is provisional; the local upstream does not document
this register. Cemu 2.6 regression: 7146/7146 checks (942 NV2A), 11/11 suites.

### Kelvin bring-up iteration 1

Validate and retain boolean Z compression request 0x1D80. Logical GX2 depth is uncompressed; no native compressed readback is implemented. Confirm existing Z/color clear values and clear rectangle storage.
Cemu 2.6: 7153/7153 checks, all eleven suites.

### Kelvin bring-up iteration 2

Implement 0xB00 and 0xB80 upload windows and XF load/start controls with row advancement and bounds. Programmable execution remains rejected; composite rows feed the logical fixed renderer. Tests cover state preservation and overflow.
Cemu 2.6: 7159/7159 checks, all eleven suites.

### Kelvin bring-up iteration 3

Support NV04 class 0x44 pattern format, shape, selection, two colors and two bitmap words. Layout cross-checked with upstream NV044 color0 and Nouveau class definitions. Non-SRCCOPY execution remains explicitly unsupported.
Cemu 2.6: 7164/7164 checks, all eleven suites.

### Kelvin bring-up iteration 4

Decode Kelvin SET_VERTEX_DATA2F/2S/4UB/4S/4F into current attributes with low-byte-first normalized colors. Reject immediate-mode emission and nonwhite constants without diffuse arrays rather than incorrectly drawing white.
Cemu 2.6: 7169/7169 checks, all eleven suites.

### Kelvin bring-up iteration 5

Validate fixed/program selection and range bit 0x1E94 and preserve the full register. The connected test now permits mode setup but proves programmable draw execution is rejected without a new presented frame.
Cemu 2.6: 7174/7174 checks, all eleven suites.

### Kelvin bring-up iteration 6

Retain Kelvin LINE_WIDTH (0x380), validated from NV20TCL class map. Validate smooth/flat and point/line/fill modes, deferring nonfilled or flat rendering while allowing the supported neutral smooth filled mode. Line execution remains unsupported.
Cemu 2.6: 7178/7178 checks, all eleven suites.

### Second-buffer bring-up iteration 1

Match upstream stencil read/write mask, stencil reference and alpha reference low-byte semantics. Accept full 32-bit method words and retain raw state; stencil drawing remains unsupported.
Cemu 2.6: 7183/7183 checks, all eleven suites.

### Second-buffer bring-up iteration 2

Recognize NV097_SET_SWATH_WIDTH 0x09F8 as a raster scheduling hint; retain a bounded selector without pretending to emulate physical NV2A tiling. Register identification cross-checked against xemu issue 702; selector range is conservative.
Cemu 2.6: 7186/7186 checks, all eleven suites.

### Second-buffer bring-up iteration 3

Recognize NV20 polygon stipple enable and exactly 32 bitmap words (0x147C, 0x1480..0x14FC). The bitmap is inert when disabled; enabled stipple defers rendering. Tests verify every word and invalid boolean rejection.
Cemu 2.6: 7221/7221 checks, all eleven suites.

### Second-buffer bring-up iteration 4

Recognize NV20 two-sided lighting enable 0x17C4 as boolean. Enabled state is deferred by the nonlighting backend; disabling restores neutral state. Tests verify preservation on invalid input.
Cemu 2.6: 7224/7224 checks, all eleven suites.

### Second-buffer bring-up iteration 5

Recognize 0x1D84 NV097_SET_OCCLUDE_ZSTENCIL_EN as a boolean setup method, with rendering deferred when enabled. The current backend does not claim native occlusion or stencil execution.
Cemu 2.6: 7227/7227 checks, all eleven suites.

### Second-buffer bring-up iteration 6

Supersede the provisional boolean restriction for 0x1D84. The two-bit selector retains observed values 0, 1 and 3 (xemu issue 711) and accepts 2 without losing state. Values outside the two-bit mask are rejected. Nonzero modes remain deferred.
Cemu 2.6: 7229/7229 checks, all eleven suites.

### Second-buffer bring-up iteration 7

Support Z24S8 stencil clear using bounded per-surface logical planes; forward only depth to GX2. Stencil rasterization and packed guest readback remain unsupported. Contract checks cover combined depth/stencil clear and edge samples.
Cemu 2.6: 7232/7232 checks, all eleven suites.

### Second-buffer bring-up iteration 8

Cooperative GPU IRQ servicing during blocking guest waits, preserving interrupted registers and IRQL and dispatching the connected vector-3 ISR with its original context. ISR acknowledges hardware and signals guest objects; no forced wait completion or asynchronous codegen preemption.
Cemu 2.6: 7240/7240 checks, all eleven suites.

Final eight-iteration result: 7240/7240 contract checks; eight DMA streams completed, 700 accepted methods, zero rejected methods. Ordinal 159 completed; guarded guest write to 0xF2DD6000 halted bring-up before a presented frame. No asynchronous guest preemption or packed stencil readback is claimed.

### WC bring-up iteration 1

Map the 64 MiB WC/tiled aperture 0xF0000000 to the same RAM and permission table as the contiguous alias. Allocation queries, pinning and protection recognize both aliases; no native tiling/cache timing is claimed.
Cemu 2.6: 7252/7252 checks, all eleven suites.

### WC bring-up iteration 2

Bind both MCPX OHCI windows, implement reset, interrupt masks/W1C, monotonic USB frame counter and HCCA writeback with checked guest RAM, and disconnected root ports. IRQs can be serviced at wait safe points; no USB attachment or TD execution claimed.
Cemu 2.6: 7267/7267 checks, all eleven suites.

### WC bring-up iteration 3

MCPX APU front-end registers, byte lanes, W1C, live sample clock, PIO capacity and checked FEMEMDATA DMA. DSP upload storage only; voice methods rejected explicitly.
Cemu 2.6: 7278/7278 checks, all eleven suites.

### WC bring-up iteration 4

Allow MEM_NOZERO with reserve/commit, including commit-only with null base. Keep zeroing newly committed RAM to avoid stale contents; reject hint-only requests.
Cemu 2.6: 7293/7293 checks, all eleven suites.

### WC bring-up iteration 5

Natural XBE root exit now drains the dynamic worker group without rejecting new descendants. Explicit shutdown still closes the group and cancels suspended starts. Added child-to-grandchild regression.
Cemu 2.6: 7296/7296 checks, all eleven suites.

### WC bring-up iteration 6

ObReferenceObjectByHandle accepts NtCurrentThread and the actual imported type-address or legacy type marker; wrong types remain rejected. Accept USB interrupt IRQL 1 within the upstream vector-as-IRQL model.
Cemu 2.6: 7301/7301 checks, all eleven suites.

### WC bring-up iteration 7

Correct XDK pseudo-root -3 for DOS-device paths, keep legacy -2 with explicit drive syntax, retain named-object root -2. Test lowercase U root and dollar path through -3.
Cemu 2.6: 7313/7313 checks, all eleven suites.

### WC bring-up iteration 8

Port upstream VP configuration methods, SGE and SSL guest DMA tables, voice descriptor masked writes and HRTF coefficient storage. Log undocumented 0x2A0-0x2B0 setup register effects as unmodeled, retain their values only. Voice playback methods remain explicit failures.
Cemu 2.6: 7320/7320 checks, all eleven suites.

### AC97 bring-up iteration 1

AC97 mixer and DMA bus-master registers, checked PCM playback, physical-alias KDPC initialization and release of guest-owned recursive critical sections on worker exit.
Cemu 2.6: 7349/7349 checks, all eleven suites.

### AC97 bring-up iteration 2

KeInitializeInterrupt consumes byte KIRQL and BOOLEAN, MCPX digital AC97 DMA mapped at 0x170 as well as 0x140, digital control storage and status-driven vector 6 PCM completion delivery.
Cemu 2.6: 7354/7354 checks, all eleven suites.

### AC97 bring-up iteration 3

Correct MCPX digital DMA interrupt summary bit 0x10 (not ICH4 bit 26). Permit only zero reset of upstream-undocumented VP register 0x350, with telemetry and strict rejection of nonzero writes.
Cemu 2.6: 7357/7357 checks, all eleven suites.

### AC97 bring-up iteration 4

Use upstream VP reserved-word reset semantics throughout the 0x300-0x3FF voice configuration block, preserve strict defined-method dispatch and nonzero unknown-method traps; bounded telemetry.
Cemu 2.6: 7360/7360 checks, all eleven suites.

### AC97 bring-up iteration 5

Port VP voice-list insertion, link preservation, active state, CBO reset and envelope initialization from upstream. Voice sample mixing remains unmodeled and separately logged; invalid handles, addresses and links are rejected.
Cemu 2.6: 7366/7366 checks, all eleven suites.

### AC97 bring-up iteration 6

VOICE_PAUSE sets or clears PAUSED in the validated voice descriptor using the upstream bit-18 action; no audio rendering is claimed.
Cemu 2.6: 7369/7369 checks, all eleven suites.

### AC97 bring-up iteration 7

Log repeated APU reads at logarithmic thresholds without modifying guest values, so a DSP initialization stall can be distinguished from an unsupported method or VFS failure.
Cemu 2.6: 7370/7370 checks, all eleven suites.

### DSP bring-up iteration 1

Preserve NV1BA0_PIO_FREE as synchronous FIFO capacity 0x80; track time-based 1500 Hz VP/GP and 187.5 Hz EP scheduled periods independently of UI, log DSP reset/control writes and per-thread guest targets. DSP execution is not fabricated.
Cemu 2.6: 7375/7375 checks, all eleven suites.

### DSP bring-up iteration 2

Resolve GP scratch through GPSADDR/SGE; validate command 2/3 and load 24-bit state into GP X memory, then acknowledge the doorbell. DSP execution remains unmodeled.
Cemu 2.6: 7388/7388 checks, all eleven suites.

### DSP bring-up iteration 3

Handle Kelvin VTXBUF_VALIDATE 0x1710 zero command as an ordering boundary: the subset reads vertex RAM anew per draw and has no persistent vertex cache. Reject nonzero payload.
Cemu 2.6: 7390/7390 checks, all eleven suites.

### DSP bring-up iteration 4

Support Kelvin QUADS (BEGIN_END 8) by converting checked vertex/index groups of four to two triangles for the existing GX2 backend. Added a real inline quad draw contract.
Cemu 2.6: 7393/7393 checks, all eleven suites.

### DSP bring-up iteration 5

Expose deferred methods, nonidentity DMA binding, constant diffuse and vertex/render state at END rejection. Preserve all strict validation rather than bypass unsupported rendering.
Cemu 2.6: 7393/7393 checks, all eleven suites.

### Renderer bring-up iteration 1

CPU vertex program interpreter using upstream, bounded screen-space output, FLOAT2 expansion, GX2 scissor and channel masks, BC3 test with synthetic texture and program. Strict validation remains for unsupported render states.
Cemu 2.6: 7400/7400 checks, all eleven suites.

### Renderer bring-up iteration 2

Preserve inactive texture stage, wrap border, non-MSAA, disabled depth occlusion, and program-mode viewport-scale registers without false draw rejection. Keep active unsupported paths gated; synthetic program contract covers inactive state.
Cemu 2.6: 7400/7400 checks, all eleven suites.

### Renderer bring-up iteration 3

Use GX2 rectangle draw for partial color/depth clears; keep full clears native. Count presented guest geometry separately and log precise adapter rejection codes. Connected contract exercises clipped clear and counts five submitted guest draws.
Cemu 2.6: 7400/7400 checks, all eleven suites.

### Renderer bring-up iteration 4

Recognize D-only final combiner output, validate general stage SUM=AB, log rejected combiner words and correct clear channel order. Connected test uses synthetic BC3 program-mode vertices and exact combiner state.
Cemu 2.6: 7400/7400 checks, all eleven suites.

### Renderer bring-up iteration 5

Bounded owner-thread diagnostic copy to a linear GX2 surface, fenced and sampled for RGB variation and sentinel replacement. No game assets are recorded. Probe only up to four draws; reports unavailable readback distinctly.
Cemu 2.6: 7401/7401 checks, all eleven suites.

### Renderer bring-up iteration 6

Offline MCPX NIC implements byte/halfword/word MMIO, MDIO and W1C, with no external network or descriptor DMA. Guard redundant void RtlLeaveCriticalSection without unlocking another owner; record guard separately. Bounded 64-frame/64 MiB FIFO preserves GPU ownership and reports pressure; VFS tracks 256 distinct paths.
Cemu 2.6: 7430/7430 checks, all eleven suites.

### Renderer bring-up iteration 7

Immediate file IO completes real referenced events after IOSB; opaque APC context supported when no routine is specified. Explicit APC routine remains unsupported. Fixed-size memory statistics output follows upstream; synthetic offline factory MAC is REG_BINARY. Bound partition0 detailed trace to 8192 ICALLs; unique VFS paths/heartbeats retained.
Cemu 2.6: 7487/7487 checks, all eleven suites.

### Renderer bring-up iteration 8

Accept NV2A texture address modes 1/2/3 for U and V only; the adapter queues and applies independent GX2 wrap/mirror/clamp-edge sampler modes. Border color is unused for these modes; true border addressing remains explicitly unsupported. Synthetic BC3 programmed quad and adapter stress exercise clamp/mirror.
Cemu 2.6: 7487/7487 checks, all eleven suites.

### Renderer bring-up iteration 9

Kelvin OCCLUDE_ZSTENCIL_EN can be retained without forcing early testing when the native GX2 comparison has read-only depth and stencil disabled. No relaxation for writable depth or stencil. The connected program-mode BC3 quad exercises the read-only depth state.
Cemu 2.6: 7487/7487 checks, all eleven suites.

### Renderer bring-up iteration 10

PVIDEO register map matches upstream: BUFFER at 0x8700, BASE at 0x8900/04, LIMIT at 0x8908/0c. Validated double-buffer YUY2 snapshot, fixed-point nearest sampling, W1C and GX2 owner-thread video queue. Synthetic limited-range BT.601 color test exercises two banks, pitch, IRQ and STOP. Color-keyed overlays and full VP audio stream processing remain outside this subset.
Cemu 2.6: 7529/7529 checks, all eleven suites.

### Renderer bring-up iteration 11

Limited persistent S16 mono/stereo SSL DMA path mixes bounded 32-frame slices into AX; updates DMA cursor and hardware notifier only after accepted PCM. APU interrupt level 1 is aggregated with the existing cooperative IRQ pump. Rejects unsupported or invalid descriptors; no fabricated XMEDIAPACKET status or DSP effects. Contract checks failed sink, PCM copy, completion and interrupt ACK.
Cemu 2.6: 7574/7574 checks, all eleven suites.

### Renderer bring-up iteration 12

Kelvin linear YUY2/UYVY uploads use validated pitch, BT.601 RGBA8 snapshots, and texel-coordinate normalization. First texture-format diagnostic and presented YUV draw count. HAL VPAD/KPAD reads are serialized and rate limited to 4 ms with independent A/Start latch; guest OHCI/XInput delivery is not implemented. Generated C already uses -O2 without LTO.
Cemu 2.6: 7598/7598 checks, all eleven suites.

### Renderer bring-up iteration 13

Single port XID with bounded general ED/TD control and periodic scheduling, USB descriptors, little-endian 20-byte Wii U input packets and root-hub/WDH interrupt handling. Linear texture A8/X8 diagnostics preserve meaningful alpha and enforce opacity only when safe. No isochronous USB or hardware rumble bridge.
Cemu 2.6: 7670/7670 checks, all eleven suites.

### Renderer bring-up iteration 14

OHCI physical DMA is translated through the RAM mirror, allowing resident low-page XID reports while CPU virtual NULL remains protected. Fixed image and kernel DMA spans below the page arena can be pinned if writable; dynamic page pin checks unchanged. Log actual TD condition codes on failure.
Cemu 2.6: 7670/7670 checks, all eleven suites.

### Renderer bring-up iteration 15

Guest EFLAGS.IF gates cooperative IRQ and DPC delivery; CLI defers pending levels, STI and POPFD re-evaluate them without executing privileged host instructions. CafeOS lifter and Python tests are provided in tools/recomp-cafeos.
Cemu 2.6: 7679/7679 checks, all eleven suites.

### Checked scalar RAM and cached CafeOS context

Aligned 8/16/32/64-bit scalar accesses to the primary RAM, physical and WC
apertures take a checked little-endian fast path. The current page protection
byte is read atomically for every transaction, without a cached permission
or MMIO mutex. Unaligned, cross-page, mirrored, MMIO, kernel-data and invalid
accesses retain the original checked bus path, including low-VA NULL faults.
The devkitPPC disassembly contains lhbrx/lwbrx/sthbrx/stwbrx. The optional
CafeOS generated-context prologue binds CPUContext once per translated
function; nested callbacks still use the same live register storage. This
avoids repeating a host TLS lookup for each guest register access. Legacy
callers and desktop generated code retain their original ABI. Bounded ICALL
telemetry now skips the logging mutex after its unique-address budget is
exhausted; partition0 full trace correctly re-arms logging. Counts and
heartbeats remain available.

An opt-in scope profiler (`xr_profile.h`) samples the first four invocations
and then one in 64; scope times are inclusive elapsed monotonic durations,
not exclusive CPU costs. It is not required in the shipped generated code.
Cemu 2.6: 7716/7716 checks across all eleven suites, including 37 additional
scalar endian, alias, read-only/NOACCESS and cross-page checks. The original
portable fixture was regenerated with the cached-context prologue.

The optimized game bring-up exposed a previously unobserved P8 texture draw.
The Kelvin subset now decodes palette base/length and validates the palette
and index RAM ranges; the GX2 adapter snapshots the palette and Morton-ordered
indices and expands them to Morton-ordered BGRA8. Invalid palette entries use
the upstream diagnostic magenta value. A synthetic P8 draw reached GX2 in the
connected contract. Cemu 2.6: 7721/7721 checks, all eleven suites.

### VP bring-up iteration 67

Upstream VOICE_OFF (0128) clears ACTIVE, stops stream service and delivers the bank notifier; idle voices trap the FE one at a time. VOICE_RELEASE initializes envelope counters and advances release time (no full DSP envelope mixer). Unknown aligned configuration methods 0100..0fff retain a diagnostic shadow; invalid known commands still fail. Tests cover state, IRQ, idle trap and readback.
Cemu 2.6: 7736/7736 checks across 11 suites.

### VP bring-up iteration 68

Release counters now pause while locked/paused; idle scan avoids walking lists without a pending stop. Additional release tests confirm register state, lock freeze, notifier and invalid handle. VM reserve failure telemetry distinguishes free physical ranges from uncommitted reservations without changing status.
Cemu 2.6: 7749/7749 checks across 11 suites.

### Indexed inline draw and flat shading

Indexed inline vertex streams now retain explicit indices with bounds checks. Triangle fan is triangulated; strips retain ordering and repeated indices. Programmable flat shading expands primitives with first/last provoking color and preserves strip winding. Vertex program failures identify the precise failing operation in telemetry. Cemu 2.6: 7755/7755 checks across 11 suites.


#### Cemu menu-stage verification (iteration 69)

The previous live report rejected the vertex-program batch at BEGIN_END
(primitive 6, 1280 inline words, 256 synthesized sequential indices).
Triangle strips were already routed to GX2; the programmable flat-color
restriction was removed without skipping the vertex program. Explicit
inline indices are now independently validated, and fans are triangulated.
The contract executes indexed inline strips with repeated indices and fans,
including varying flat colors and both provoking-vertex conventions.

| Heartbeat (ms) | Last VFS path | Presented | NV2A accepted | NV2A rejected | PB accepted |
|---:|---|---:|---:|---:|---:|
| 60429 | D:/tracks/_femain.rws | 321 | 208752 | 0 | 649 |
| 61445 | D:/tracks/_FEMain.xmv | 323 | 218034 | 0 | 653 |
| 74551 | D:/tracks/_FEMain.xmv | 336 | 277925 | 0 | 681 |

At the final heartbeat, 1790 draws were presented; no GX2 rejects, drops,
render errors, unsupported NV2A methods, pushbuffer rejects, memory faults,
or unimplemented instructions were reported. 59 VFS calls, 2280938 ICALLs,
97513 kernel calls, and 13056 AX samples. Cemu reported an audio-device
enumeration warning and the earlier nonfatal 2 MiB guest VM reserve failure
still occurred; neither blocked this run. Framebuffer readback is not
available under this Cemu profile, and the fully interactive menu has not
been visually verified. The menu background movie was reached.

A local-only input fixture issued normal XID A/Start reports after the
title movie opened; the fixture was removed from HAL sources and the
normal RPX/WUHB was rebuilt and restored to the isolated SD card. No game
content or code was changed. The run recorded in last_run.log is the input
fixture run, not a separate visual test of the restored normal artifact.
Cemu 2.6 contract regression: 7755/7755 checks, 11/11 suites (6720d48).
The report and artifacts remain local.


### NV097 blend state and non-indexed profile UI draws

All five ordinary NV097 equations (ADD, SUB, REV_SUB, MIN, MAX) and factors
ZERO/ONE, 0300..0308 and 8001..8004 are translated to GX2, with separate alpha
lane conversion, ARGB blend constant, and unscaled MIN/MAX. Invalid equation
8009 is rejected; signed equations F005/F006 are not emulated as unsigned.
The command queue snapshots blend state per draw, rather than applying the
previous hardcoded alpha blend. Non-indexed inline strips and fans use the
existing checked sequential-index generation; a 76-vertex / 380-word strip
with REV_SUB and destination ONE is exercised by the connected contract.
Cemu 2.6 regression: 7817/7817 checks, 11/11 suites.


#### Profile UI verification in Cemu (runs 70 and 71)

The real guest emitted the exact previously rejected batch:
    telemetry=nv2a_blend_draw eq=800b sf=0302 df=0001 prim=6 vertices=76

Both game runs passed this draw and continued presenting. Run 71 used normal
XID Start/A pulses to attempt a test-name entry/confirmation, with no guest
code or game-content edits. It did not create any new file in the isolated
UDATA/4541005b directory (only the three existing metadata/image files).
Profile-save completion and visual correctness remain unverified; no new
VFS failure or GPU/memory/codegen blocker was observed in these runs.

| Run | Last heartbeat ms | Presented | Draws presented | NV2A accepted | PB accepted | VFS calls |
|---|---:|---:|---:|---:|---:|---:|
| 70 | 160725 | 400 | 3877 | 705895 | 815 | 63 |
| 71 | 179685 | 406 | 4615 | 810281 | 827 | 63 |

Both: zero NV2A rejects, unsupported methods, PB rejects, GX2 rejects,
drops, render errors, guest memory faults, or unimplemented instructions.
Run 71: 4883248 ICALLs, 214098 kernel calls, 13056 AX samples, last VFS
path u:/ with STATUS_SUCCESS. The older 2 MiB VM reserve failure and
Cemu XAudio device enumeration warning persist; the directory scan's
STATUS_NO_MORE_FILES is expected. Framebuffer readback remains unavailable
in this Cemu profile.

Cemu 2.6: 7817/7817 contract checks, 11/11 suites (b6335eb).
Test input fixture was removed after each build, the original HAL input
source restored byte-for-byte, and the normal RPX/WUHB rebuilt and copied
back to the isolated SD. last_run.log contains run 71 with test input.
User's primary Cemu profile and saves were not modified.

### Save-game ABI and font/mesh draw compatibility

The save-game requests in the bring-up trace used CreateOptions 0x22 and
OpenOptions 0x4021, both already in the allowed mask. Xbox's 0x4000 is the
free-space-query hint; backup intent is 0x800000. NtCreateFile now validates
an optional nonnegative LE64 AllocationSize (a reservation hint, not an EOF
change; no FAT preallocation, matching upstream). NtOpenFile accepts DELETE
access and FILE_SHARE_DELETE separately from READ/WRITE, enforces sharing
conflicts, and denies mutating access to the CD mount. A synthetic save-game
fixture verifies creation, write, nontruncating reopen, DELETE-only directory
open and share conflict with the reported call shapes.

Kelvin now expands A8, L8, A8Y8, A4R4G4B4, A1R5G5B5 and R5G6B5 and their
linear twins to RGBA8 via the upstream texel decoder, preserving alpha,
linear pitch and Morton order. Linear UVs are normalized as for existing
linear textures; the existing GX2 alpha test retains the actual compare/ref.
FLOAT2/3 fixed transforms expand positions to homogeneous FLOAT4 before
perspective division, preserving accompanying attributes. Connected GX2
contracts exercise programmable FLOAT3, normals, diffuse and UV, indexed
inline geometry, alpha-test and the above font formats plus BC1/BC2. This is
not a complete RenderWare fixed-function lighting or shader implementation.

Reject telemetry is emitted at the method boundary for 0x17FC BEGIN/END,
including early context failures, with full state irrespective of trace mode.
The first rejected method also bypasses the unique-event limit. The connected
contract verifies the flushed END rejection record with tracing disabled.
Framebuffer readback is unavailable in the contract Cemu profile; actual
keyboard glyph appearance, successful profile save and menu transition need
interactive verification. Primary user saves are not modified by fixtures.

Cemu 2.6 regression 73: **7979/7979 checks**, 11/11 suites; zero unexpected Cemu errors. Save-game fixture and trace-disabled draw rejection record verified.

### Dynamic textures, volume capacity and cooperative CS polling

The fresh profile trace had zero NV2A/PB rejects, but the main game stalled
at 404 presented frames with approximately 246k kernel calls/s near
RtlEnter/LeaveCriticalSection and KeDelayExecutionThread. The tested changes
are runtime-wide, not title patches. A per-host-thread streak of 1000 outer
critical-section releases without a producer flip or blocking wait now
sleeps for 100 us **after** releasing the native mutex and registry lock;
no sleep occurs while another guest CS is held. Contention, real blocking
waits, and producer flips reset the streak. `runtime_progress` reports
`cs_poll_yields` and the texture cache counters; the first eight yields
also log the relevant guest address.

The previous GX2 adapter did not actually cache by guest address: it
snapshotted and uploaded on every draw. The new bounded, frame-local cache
compares guest offset, layout and sampler state, then a 16-sample fingerprint
and exact snapshot bytes. A sparse change at an unsampled byte still forces
a new upload. Old uploads remain valid until a GPU fence or bounded cache
eviction; no reuse across frames. Guest clip/viewport and color masks are
reset after every draw. The adapter contract draws four times at one texture
offset, changing an interior unsampled byte between draws; it verifies two
uploads, two hits, one refresh, four draws presented and no render errors.

NtQueryVolumeInformationFile supports classes 3 (24-byte size information)
and 7 (32-byte full size information) in Xbox LE format with 512-byte sectors
and 32 sectors per allocation unit. Real statvfs totals/free space are
respected; 8 GiB virtual capacity is used only when geometry is unavailable
or empty, never to override known zero free space. The isolated U: test
reports 524288 free blocks of 16 KiB. Directory FileStandardInformation now
sets Directory correctly; FileAllocationInformation (19) handles shrink
without growing EOF when reserving above EOF, as upstream POSIX does.
The file-info diagnostic records class/status/size separately from the
common error quota. The primary profile's existing SaveMeta.xbx is zero
bytes and NtReadFile returns STATUS_END_OF_FILE; this was observed, not
modified or repaired. A fresh profile attempt is still needed to establish
actual save completion. Existing file disposition/delete-on-close and the
full fixed-function renderer are not claimed by this patch.

Cemu 2.6 regression 75: 8061/8061 checks, 11/11 suites, zero unexpected
Cemu errors. Tests cover texture updates, volume classes and free blocks,
standard directory info, save metadata allocation/EOF, 1000-release CS
threshold, reset on Present/blocking wait, and nested lock safety.

Normal game smoke run 75 (isolated Cemu, 15 s): final heartbeat 11224 ms, presented=164, NV2A accepted=93802 rejected=0, PB accepted=334 rejected=0, unimpl=0, VFS calls=54, last D:/ovid/englis30.xmv. Runtime progress: texture uploads=205, hits=0, refreshes=0, CS yields=0. This run did not reach profile or menu; those require live verification.

### Large Kelvin batches and block-compressed mip chains

The programmable and fixed-function vertex expansion buffers now grow on demand
up to 65,536 vertices instead of being restricted by the 65,536-DWORD inline
packet storage. Flat-shaded expansion remains bounded by the 16-bit vertex
index space; larger expansions still require splitting. The GX2 adapter uses
all packed BC1/BC2/BC3 mip levels, checks the entire source range, and sets
independent MIN/MAG/mip filters and the encoded LOD clamp/bias. Multi-level
textures currently use separate immutable snapshots rather than level-zero
cache aliasing. W-buffer and partial fixed-function matrix draw rejections now
identify their reason. These restrictions are not bypassed.

Cemu regression 91: 8146/8146 checks; 11/11 suites; zero unexpected Cemu errors.
The connected test renders synthetic 1545- and 65536-index FLOAT3 strips with a
four-level BC1 texture and a 128x128 clip on the display surface. This is not a
render-to-texture test. Offscreen pass dependencies and general four-stage
register combiners are still unsupported; the car-selection trace requests
W-buffer depth through CONTROL0 bit 16, independently of mesh size.

Isolated game run 91 (154.140 s): 437 presented frames, 7756 guest draws
presented, 1,978,547 accepted methods, 901 successful pushbuffers, one rejected
END method (0x17FC), 5407 subsequent rejected pushbuffer submissions, no unknown
methods, no unimplemented instructions, no HAL rejects, no dropped frames or
GX2 render errors. VFS calls/returns 188/188; all 40 recorded D: opens succeeded.
The automated path loaded _femain.rws and _FEMain.xmv but did not reach the car
selection mesh. The first rejected draw was again the four-stage 320x240 quad
(shader 0x8421, RC_CTL 0x11102, final 0x110c0b00 / 0x1c80). No fake single-stage
substitution or ignoring render-to-texture dependencies was introduced.

### Same-frame pitched render-to-texture (first supported path)

GX2 owner-thread offscreen color/depth allocation, binding, clearing, restore,
and fenced borrowed texture views are now supported. The adapter recognizes a
fully cleared smaller pitched RGBA32 target with exact guest address, dimensions
and pitch; it retains an initial guest-byte snapshot and only samples the GX2
output from a later matching linear A8R8G8B8 texture if those bytes are unchanged.
Resources are scoped to the queued frame and bounded to eight targets. Partial
aliasing, swizzled render targets, arbitrary load/preserve operations, CPU
readback/writeback and cross-frame target dependencies remain unsupported.

The upstream NV097 register definitions identify CONTROL0 bit 16 (0x10000) as
Z_PERSPECTIVE_ENABLE, bit 12 as Z_FORMAT. The observed 0x00100001 does not set
bit 16; it remains on the ordinary Z path. No unverified W formula is inserted.
Cemu regression 92: 8153/8153 checks, 11/11 suites, zero unexpected Cemu errors.
The connected test enables depth with CONTROL0=0x00100001; adapter tests execute
128x128 and 320x240 clear/draw/sample passes on real GX2 resources. These tests
verify submission and pass counters, not a pixel-exact readback or W depth order.

### Acknowledgments & Upstream Foundations

- **xboxrecomp**: upstream recompiler, kernel and NV2A runtime interfaces,
  portable vertex/combiner helpers and register model foundations.
- **devkitPro / wut**: Wii U toolchain, CafeOS headers, GX2 and WHB APIs.
- **xemu**: open Xbox hardware-emulation research and NV2A register references
  reflected in the upstream sources.
- **Cemu**: Wii U emulator used for contract and integration regression runs.
  Results are specific to the tested emulator build and are not hardware certification.

Game run 92 (144.020 s): 442 frames, 8232 guest draws presented, 2,133,062
accepted methods, 914 completed PBs, one rejected END, no unknown methods,
no unimplemented instructions, no dropped frames or GX2 errors. The same
four-texture pass still stops at END; the game did not exercise the new
single-texture RTT path (offscreen passes/samples both 0).

Regression 93: 8154/8154 checks, 11/11 suites, no unexpected Cemu errors.
Known same-frame RTT CPU/GPU byte conflicts and overlapping writes now fail
explicitly (texture failure reason 5), instead of falling back to a stale RAM
snapshot. MSAA targets remain unsupported. Draw rejection diagnostics include
color/zeta addresses, surface format/pitch, and every active combiner stage's
ICW/OCW/factors plus final constants. This is information needed for a real
four-stage shader; it does not implement that shader.

### Pitched RGB565 render-to-texture

The same-frame RTT pool now also accepts NV097 pitched R5G6B5 (color field 3),
with two bytes per pixel, RGB-only or RGBA clears and a native GX2 R5_G6_B5
color buffer. A matching linear texture format 0x11 borrows that surface with
opaque alpha. The exact offset, dimensions, pitch, guest byte snapshot and
format must match; known mismatches are rejected. The 320x240 RGB565 clear,
draw and sample contract uses pitch 640 (0x280); it checks submission and pass
counts, not framebuffer pixels. Cemu 2.6 regression 94: 8157/8157 checks,
11/11 suites, no unexpected Cemu errors. Multi-stage combiners are still gated.

Game run 94 (146.117 s): 434 frames, 7619 draws presented, 1,948,743 accepted
methods, 895 completed PBs, one rejected END; no GX2 errors. The four-stage
pass was still gated at that point; RTT counters remained zero.

### Four independent 2D textures and first compiled RC variant

The offline GLSL generator implements the upstream combiner register math
with simultaneous stage inputs, RGB/alpha outputs, signed mappings, dot,
mux, scale, final E/F and V1+R0. The first baked CafeGLSL GX2 GSH has four
independent sampler/UV streams, per-draw factor uniforms and a structural key
from kelvin_four.json; arbitrary new keys are NOT yet compiled at runtime.
Both inline and indexed input attributes survive the CPU vertex-program path.
The four-stage path currently accepts single-level linear RGB565 or BGRA8
textures, with exact offsets, bounds, pitch and address-mode validation.
Dither on RGB565 uses a 4x4 ordered Bayer approximation in the new shader,
not a bit-exact model of the NV2A dithering pattern. Fog input and non-2D
texture modes remain rejected. RTT remains same-frame and full-clear based.
Cemu 2.6 regression 95: 8160/8160 checks, 11/11 suites, no unexpected Cemu
errors. The adapter contract submits a synthetic 52-word quad with the
recorded combiner words to a 320x240 RGB565 surface and samples it in the
same frame. Submission/pass counters are verified, not pixel-perfect readback.

Game run 95 (150.434 s): 443 frames, 8408 draws presented, 2,187,062
accepted methods, 922 PBs, 4265 rejected PB attempts, one rejected END.
The first four-stage command passed; the next composite to 640x480 used
RGB565 stages 0..2 and BC3 stage 3, final CW0 0x0000000c, alpha ICW
0x00000000/0xdbd41010 and alpha OCW 0/0xc0. In that run both RTT counters
were still zero, so passing the command alone did not prove rendering.

### Second combiner variant and actual dependent passes

The same generator baked a second structural program (kelvin_composite.json).
Both variants use a cached GX2 shader pair, dynamic factors and four UVs.
Single-mip BC1/2/3 use the swizzled format dimensions and normalized UVs;
linear images use pitch and texel coordinates. A verified full opaque ordered
rectangle can establish a smaller target without a preceding clear. Full-size
clears also record an RTT owner; if that address is the presented surface,
a synchronized GPU copy of the active view is sampled from a separate
texture. This copy has the view's physical resolution, not an independent
native-resolution 640x480 framebuffer. CPU writeback and cross-frame
persistence are not implemented. Known unmapped GPU-source dependencies
are rejected instead of substituting stale guest bytes. Added separate
four_submitted/four_presented telemetry. Connected PFIFO contract now
executes both complete 52-dword quads, an uploaded four-UV vertex program,
packed pitch 0x0a000280, full-overwrite RGB565, a view snapshot, and a
BC3 composite. The adapter contract also checks the CPU reference formula.
Regression 96 (Cemu 2.6): 8187/8187 checks, 11/11 suites, zero unexpected
Cemu errors. Actual GPU pass counts are checked; pixel-exact readback is not.


Game run 96 (217.955 s): 470 presented frames, 9909 presented draws,
3,241,636 accepted NV2A methods, 1058 accepted PBs, zero NV2A/PB rejects,
zero unimplemented instructions. However GX2 rejected/dropped 34 frames
(detail 0x5254); four_submitted/four_presented and RTT counters were still
zero in the live run. The PFIFO passing did not establish visual correctness.
Last observed file: D:\tracks\US\C3_V1\E_djrace.xwb (success).

### Partial color-target initialization

For the smaller linear tightly pitched four-stage target, retain the full
opaque overwrite fast path. When a draw is partial or uses blending, channel
masks, alpha test or culling, seed the new render target from the captured
color bytes using an ordinary textured GX2 draw, then execute the real draw.
The RGB565 seed expands exact packed channels to RGBA8 before rasterization;
BGRA8 is rearranged to RGBA8. No depth initialization or cross-frame GPU
persistence is inferred. The connected test now draws a partial quad into
RGB565 and samples it in the subsequent four-stage pass.
Regression 97 (Cemu 2.6): 8187/8187 checks, 11/11 suites, zero unexpected
Cemu errors; the partial-overwrite connected test passes.

Game run 97 (201.686 s): 469 presented frames, 9904 presented draws,
3,147,335 accepted NV2A methods, 1047 accepted PBs, zero NV2A/PB rejects,
zero unimplemented instructions and no MMIO/memory faults. The prior GX2
0x5254 guard is no longer the blocker, but the live data now reaches a
texture dependency rejection (reason 5, format 0x12, 640x480, offsets
0x028c0000 and 0x029ec000). GX2 dropped 33 frames; four_submitted,
four_presented, offscreen_passes and offscreen_samples are still zero in
this particular live run. These counters are nonzero in the synthetic
connected contract. The source must be associated with its real color
surface across the frame, not loaded from stale RAM. No CAR1.bgv open was
observed during this automated run. The last VFS call succeeded on
D:\tracks\US\C3_V1\E_djrace.xwb, 179 VFS calls and 41 unique D: paths.
No unexpected Cemu GPU or access-violation errors; framebuffer readback
was unavailable (readable=0). Do not interpret this as visual certification.

### Native primary color attachments and feedback

A pitched BGRA8 surface matching the configured display dimensions can now
start with geometry or a partial clear. Its first writer captures the guest
color bytes. If sampled later in the same command list, the attachment uses
an independent native-size GX2 color buffer from the frame pool. Its texture
view shares storage after a color/texture invalidate and completion fence.
Switching depth offsets does not change the color key. Sampling the active
target takes a synchronized pre-draw copy shared by all feedback samplers.
The final display image is resolved to the host view after the composite.

The connected PFIFO contract uses synthetic FLOAT3 geometry at 0x028c0000
and 0x029ec000, a 320x240 RGB565 pass at 0x02d70000, and a four-sampler
composite. It covers a page with no initial clear and feedback on sampler 3.
These addresses are test inputs only. Partial overlaps and CPU changes
to a pending target are rejected. GPU contents do not persist across frames.
Depth is local to the pooled target, with no independent zeta alias model.

Cemu 2.6 regression 98 passed 8213/8213 checks across 11 suites, including 451 connected and 56 adapter checks.

Game run 98 reached CAR1.bgv after 488 frames, with 33 texture drops.
The next VSH rejection was a finite negative W at vertex zero of a 1545
index strip. The C3_V1 audio bank open succeeded.

### Attachment extent and alias diagnostics

A scissored full-width clear preserves the configured display height.
The PFIFO contract samples all 480 rows after clearing only 448 rows.
Cemu regression 99 passed 8215/8215 checks across 11 suites.
gx2_alias_failure distinguishes missing owner (1), incompatible dimensions
or layout (2), overlapping destination (3), intervening writer (4),
guest read failure (5), and changed guest bytes (6).

### Guest frame size and mesh clipping

A tightly pitched 640x480 guest display keeps its native dimensions with a 1280x720 host viewport, including 448-line clears. Swizzled 32-bit targets use the encoded dimensions. Preserve signed clip W for hardware clipping and fold the opaque, fog-disabled RGB double-modulate case into vertex color. The connected contract exercises the host/guest size mismatch and a signed-W mesh in a 128x128 target.

### Dual-stage texture mix

The 640×480 → 320×240 RGB565 → display regression includes both guest pages, clipped clears, feedback and a two-UV swizzled RGBA/BC3 mesh pass. The dual shader uses a separate structural key (project2D × 2, spare1 modulation, spare0 mix) and dynamic factors. Its draws do not increment the four-texture counters. Regenerate with generate_combiner.py and kelvin_dual.json using the shared kelvin_four.vert. Cemu passed 8215 checks across 11 suites. In run 100 before this dual-stage addition, 68/68 four-texture draws completed, with 34 offscreen passes and zero dropped frames.

### Immediate mesh input

During BEGIN/END, SET_VERTEX_DATA updates current attributes. Completing position captures all 16 inputs in bounded inline storage for the existing vertex program. END restores the original array descriptors. Mixed immediate/array batches remain unsupported. The connected test emits distinct UVs with 0x18c8 and SET_VERTEX4F before resuming indexed draws. The GX2 rejection report now includes both combiner stages, texture program, mask and blend/test enables.

### Four-stage threshold and texture tint

The threshold variant writes T0, T1, R0 and V1, then consumes the saturated V1+R0 sum. Stage and final factors stay dynamic. The connected test sends 192 words (three immediate register snapshots), four independent border-clamped UVs, full RGBA write mask and the 0x11104 program to a 320x240 RGB565 target before compositing. The tint variant handles a fog-disabled single-texture program with two RGB stages. Border modes support transparent black, opaque black and white. Cemu passed 8217/8217 checks in 11 suites.

### Extended shader base texture

Stage zero uses the Kelvin texture descriptor and the complete texture_span validation shared with single-sampler draws. Extra units retain independent range checks. The connected mesh contract exercises a 512x128 BC3 chain with ten levels through the tint shader.

### Weighted reduction and blended mesh

The connected sequence includes four taps of the 320x240 image into a 160x120 RGB565 target. A separate shader handles RGB double modulation with texture × constant alpha for blended draws. Shader selection compares all active stage input/output words, control and final words. Inactive stages and per-draw constants are excluded.

### Three-tap RGB565 filter

Texture unit counts follow the matched contiguous project2D program. The connected test filters a 160x120 RGB565 target through three UV sets and constant-alpha destination blending. The disabled texture program uses zero-initialized texture registers without reading stale memory. Baked double modulation bypasses the vertex-color fallback.

### Two-source resolve

The final immediate quad samples the native 640x480 attachment via a feedback snapshot and the filtered 160x120 RGB565 image with separate UVs. The connected test now expects two additional display draws across both pages. It verifies queue acceptance, sampled target counts and successful GX2 submission. Pixel readback is unavailable on this Cemu configuration. The texture-only R0 pass uses the existing texture shader.

### Packed vertex normals and capture budget

CMP (type 6, count 1) consumes one little-endian word. Signed 11/11/10 fields are divided by 1023/1023/511 as in xboxrecomp. Both the vertex interpreter and direct adapter use the same decoder. Frame capture is bounded at 32 MiB with a separate 64 MiB pending queue. The connected contract uses 0x1768=0x1816, a DP3 light, sixteen distinct 1024x1024 BC3 maps and a ten-level 512x128 chain in one frame.

### Vehicle reflection pass

The 0x61 program samples the base map and a single-level swizzled RGBA cube. Six individually addressable 2D faces can reuse the current frame's color attachments. Pixel selection follows nv2a_cube_face with per-face filtering (no cross-face filtering). T1.z travels in unused T2.x. The connected test uses DP3 lighting, a packed normal and eight combiner stages. A depth-tested first draw may establish a native display or swizzled attachment without a prior clear.

### Diffuse after reflection

A disabled project stage no longer samples a still-bound cube. The connected test switches from reflection to a single-sampler diffuse program and checks reuse of an unchanged BC mip chain. Every mip byte is compared before borrowing a snapshot. GX2 target rejections include pitch, format, clip, depth, shader and frame bytes.

### Swizzled RGB565 targets

Surface 0x213 uses log2 extents and two bytes per Morton texel. Initial snapshots expand to RGBA for upload, while following 0x05 samples borrow the RGB565 color attachment. The test renders a five-stage reflection material to a 128x128 image immediately below the first cube face and samples the result on the main display.

### Constant-alpha texture pass

Kelvin's T0.rgb with T0.a × C0.a maps to ordinary modulation by white with the stage factor's alpha. The connected test blends the RGB565 feedback sample with a half-opacity constant. Game run 111 progressed to TrD_ENG.xmv without a rejected NV2A method.

### Single-texture constant modulation and scanout
The generated GX2 factor shader multiplies T0 by stage constants, with independent RGB and alpha selectors for C0/C1 and either AB operand order. The connected contract draws both selectors with blending and alpha testing. Direct 640x480 display draws and resolved frames use a centered 4:3 viewport with matching scissors on TV and DRC. Offscreen targets retain native coordinates.

### Programmable vertex fog on doubled diffuse textures
For the one-stage doubled T0 × primary pass with FOG.a interpolation, the vertex path evaluates oFog with the upstream factor function and interpolates it independently of flat color. The GX2 shader mixes against the guest ABGR fog color via the unused secondary varying. Other fog programs remain subject to signature checks.

### Fog and texture alpha
Specular, tint and untextured programs with final word 0x130c0300 now select the interpolated fog factor when enabled. The adapter supplies unity when disabled. The connected regression exercises the T0.a × C0.a fog variant after the constant-alpha draw.

### Fogged constant-color materials
The haze program applies per-draw C0.rgb to texture zero before fog interpolation and takes alpha independently from C1.a. The connected contract uses different nonzero constants for the two inputs.

### Fog with separate texture alpha modulation
The veil shader preserves texture coverage by multiplying T0.a by C1.a independently of the fogged T0.rgb × C0.rgb color. The connected contract switches from constant alpha to texture alpha in one frame.

### Fogged two-stage diffuse highlights
The sunlit GX2 program doubles texture × vertex RGB, multiplies texture and vertex alpha, and adds the second stage constant scaled by that coverage before fog. The connected contract submits the two-stage command sequence with independent stage constants.

### Texture RGB with zero output alpha
A fog enable bit alone no longer blocks baked programs that do not consume FOG. The vertex stage preserves secondary color and flat shading in that case. The connected contract samples RGB565 with final RGB from SPARE0 and zero alpha.

### Signed G8B8 bump environment maps
The 0xc1 program samples signed Morton G8B8 mip levels, applies the stage-one bump matrix to the filtered offsets and samples the second texture at the displaced coordinate. Connected coverage includes three mip levels and a nonidentity matrix. Draw failures now identify additional active sampler descriptors.

### Dual-sampler crossfade and queue pressure
Two independent UV sets feed a SPARE1 alpha-weighted crossfade. The contract binds a swizzled color texture and BC3. If the flip queue reaches its memory or slot limit, the guest producer releases the queue mutex and retries for up to 50 ms. The presenter never waits for itself.

### Persistent bump state
Projective 2D and cube stages ignore the stored bump matrix and luminance parameters. The contract changes from bump to dual 2D sampling without clearing the matrix first, including nonzero methods 0x1b68 and 0x1b70.

### Passthrough lines and P8 frame memory
The streak program consumes all four T0 coordinates without sampling an image, clamps them and interpolates fog. P8 snapshots can reuse a previous frame-local allocation after byte comparison of expanded colors, including palette changes. The per-frame limit is 48 MiB and the pending queue remains capped at 64 MiB. The connected contract covers repeated P8 draws followed by passthrough lines.

### Three-stage P8 and cube reflection
The lacquer variant modulates cube RGB by C0 alpha, doubles the diffuse texture × vertex color and interpolates the two by vertex alpha. Texture alpha survives the final combiner. The connected test exercises a 19-index strip with a 512×256 P8 image and six 128×128 faces.

### Empty primitive sequences
BEGIN followed by END without submitted vertices completes without rendering. Deferred state remains live for subsequent draws. The connected test verifies that no work reaches GX2, reads back the retained state and then submits a populated draw.

### Unlit fixed-function sprites
Unlit quads with explicit texture coordinates use the screen-space composite once and ignore unused light, eye, fog-plane and texgen parameters. The flare shader doubles texture × primary RGB and retains vertex alpha. Connected coverage includes a 24-word DXT1 quad with additive blending.

### Double RGB modulation with single alpha
The modulate2 variant applies SHIFTLEFT_1 to RGB only. Connected coverage submits both windings of a 36-word FLOAT4 quad with a seven-level BC3 texture (NV2A color 0x0f). A bounded depth trace reports positive W, normalized Z and in-viewport vertex counts before clipping.

### Eye-plane clipping for fixed-function batches
The composite transform preserves signed reciprocal W and guards division close to zero. GX2 clips the resulting homogeneous triangles. A connected quad crosses the eye plane. Depth probes use separate quotas by target, normal format, vertex count and fog state.

### Indexed fixed-function flares and bright pass
The connected test exercises four explicit quad indices with FLOAT3, diffuse and UV (24 input words, 28 after projection), DXT1, backface culling and additive blending. The bright2 shader doubles texture RGB with a zero final alpha. Frame lists allow 4096 commands within the existing 48 MiB limit. Budget detail uses bit 31 for command count, otherwise requested bytes. `gx2_mesh` samples target routing for large depth-tested draws.

### Frame-local texture residency
All texture units use one 32-slot frame cache. Each draw pins its active slots until submission. Mip chains are reusable only with matching sampler state, layout and complete snapshot contents. Repeated samplers retain all mip metadata. This bounds live entries and avoids allocating new GX2 images on every material change.

### Opaque scene views
NV097 X8 views (swizzled 0x07, linear 0x1E) select constant one for alpha. RGB565 (0x11) remains a 16-bit layout. For a separate same-size source-over composite, zero-cleared 0x128 A8 storage with RGB-only writes can be viewed as opaque. Other A8 passes retain stored alpha. The connected Cemu contract verifies submission and the bound component selector. GPU pixel readback may be unavailable.

### GX2 submission and lifetime
The renderer batches mesh retirement (16 uploads or a 2 MiB threshold), fences the texture cache once at frame cleanup and uses a GPU cache transition for normal offscreen sampling. Active-target copies remain fenced. A synchronous pushbuffer walk validates GPU-owned alias bytes once per RAM epoch. New submissions, DMA copies, notifier writes and semaphore releases invalidate the comparison cache. Seeded surfaces retain full checks. Cemu regression: 8,258 checks across 11 suites.

### Two-source scene resolve on GX2

For a depth-free, unblended textured quad with the Kelvin resolve program
(0xC9D120C8, 0xD8301010), draw the scene through the clip-space texture
shader and add the filtered contribution only when C0.a is nonzero.
RGB = saturate(2 * scene + 2 * C0.a * bloom). Alpha comes from the scene.
The intermediate UNORM write may change rounding by one code value.
Other states retain the generated shader. The first four successful
submissions emit gx2_resolve with the source, destination and gain.
The connected contract checks both weights and the submitted draw path.
Submission counters alone do not verify the resulting pixels.

### Clip-space Kelvin materials

The 26 Kelvin vertex programs now export the already projected float4
position directly. All variants share the seven-attribute layout
(position, primary, secondary and four UVs) without a MatrixBlock.
The original pixel programs and combiner constants remain in use.
For unblended 32-bit targets without alpha test, the one-texture diffuse
and RGB-only products use the clip-space modulate shader. The diffuse
path doubles primary RGB and preserves texture alpha. The RGB-only
path exports zero alpha. Identity transforms reuse the uploaded buffer.

The connected test checks the layout of each embedded program. In
gx2_frames, clip_diffuse counts captured diffuse commands and
scene_resolves counts successful two-source submissions. Neither counter
measures visible pixels. A full frame queue now permits up to 1500 ms
of backpressure on the producer while the owner presents heavy scenes.
