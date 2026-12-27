# CafeOS runtime core

A 64 MiB MEM2 guest RAM model with checked LE accesses, a partial NT/VFS layer, explicit register/ABI services, XBE section and thunk loading, a subset of NV2A register and pushbuffer handling, tested PCM and ADPCM helpers, and an optional default entry. This is not a complete Xbox kernel or APU emulator. The interrupt-pending flag is not IRQ delivery. `xr_default_main` requires an external descriptor. File, timing and thread helpers use CafeOS/wut. The native `__thread` ABI is deliberately avoided; read the root README and header contracts. Independent tests live in `tests/` and are built with `XR_CAFE_CORE_TEST=ON`. Test XBE/raw data files are made at runtime and excluded from version control. Host/game dependencies are never inferred automatically.

### Kernel data and additional service contracts

The guest RAM range `0x03ff0000`тАУ`0x03ffffff` is reserved for kernel data.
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

Cemu 2.6 independent contracts: kernel data 945/945, XBE 121/121,
imports 134/134, services 261/261, CafeOS core 25/25, NT 75/75, vector 43/43.
These are generic subsystem checks, not a full-title execution test.

### Extended independent runtime services

The manifests now register 132 callable ordinals and 14 default-available data
exports; external data remains opt-in and the IDE channel is the synchronous VFS subset.
New services implement guest-arena page pins (including nested pins and atomic
range validation), allocation statistics, per-runtime AV saved-data addresses,
DES odd parity, read-only file attribute queries and regular-file deletion via
explicit writable VFS mounts. Page statistics account for the tracked arena;
image/cache pages outside it are not tracked. POSIX ctime is a creation-time
surrogate, and file attributes are a subset. No new title-specific behavior or
console keys are supplied. The diagnostic `xr_import_preflight` RPX reads
`xr-preflight-input.xbe` from SD and writes `xr-import-preflight.txt`. It never
starts guest execution. Cemu 2.6 generic tests: 1604/1604 checks passed (including 43 vector checks).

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
(1тАУ6), then for each record uint16 LE ordinal, uint16 LE byte count and the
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
Symbolic link names are bounded, case-insensitive non-reserved drive aliases
onto fixed D/T/U/Z or CD mount paths. They cannot replace built-in drives,
chain aliases, bypass read-only mounts or create host symlinks. Deleting the
name does not invalidate opened link handles. ExQueryNonVolatileSetting serves
a read-only virtual profile for language, video/audio, timezone bias and misc;
other values return not-found, including policy/region/password settings.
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

The directory must already exist and the output path is explicit. Five random,
nonzero records are written (321, 323, 325, 353, 354; 348 bytes), no real console
secrets or RSA public key. Existing files are protected unless --force is given.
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
without powering off or rebooting the host. No shutdown notification callbacks
are emulated. AV mode/query state and a small synthetic SMBus register profile
are per-runtime state only; no physical encoder or SMC manipulation. PCI
configuration access is restricted to the explicitly bound guest port bus and
does not reach host hardware.

Directory handles support existing synchronous read-only opens, ANSI
case-insensitive wildcard enumeration (one entry per query, cursor shared by
duplicates, restart and retry on short output). NtQueryInformationFile basic
and network-open classes are added. NtQueryVolumeInformationFile supports
virtual device type and characteristics; size queries use statvfs when available. If capacity is unavailable but the opened object still exists, report a synthetic 8 GiB virtual volume with 512-byte sectors and 32 sectors per allocation unit. Read-only D mounts report zero free units. This does not reserve physical SD space; writes remain subject to the underlying filesystem. NtDeviceIoControlFile supports only virtual CD-ROM/media
check-verify on read-only D mounts. NtFsControlFile implements IS_VOLUME_MOUNTED and GET_COMPRESSION (uncompressed virtual filesystem). Other IOCTLs, APC, async, rename and arbitrary
FS controls are rejected. NtSetSystemTime adjusts only a per-runtime virtual
wall clock; KeQuerySystemTime reads it, not the host clock. Relative timers,
TSC, host timestamps and host settings are unaffected.

Cemu 2.6 independent regression: kernel data 945/945, services 261/261,
XBE 121/121, imports 134/134, CafeOS core 25/25, NT 75/75, vector 43/43;
total 1604/1604. The generic import preflight remains read-only and never runs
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

Default-profile read-only import preflight: 119/147 registered subsets,
28 missing (23 functions and five external data exports). Runtime and
offline CSV agree exactly. The generic Cemu regression passes 1604/1604.
Full SEH/unwind, driver IRP dispatch/completion, shutdown notification,
FPU save/restore, MMU protection/persistence, GPU reservation, dynamic XBE
section lifecycle and remaining crypto functions are still unregistered.
No signature bypass, fabricated key data or success-only upstream stubs
are installed. Guest execution is not part of this diagnostic.