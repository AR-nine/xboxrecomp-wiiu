# CafeOS runtime core

A 64 MiB MEM2 guest RAM model with checked LE accesses, a partial NT/VFS layer, explicit register/ABI services, XBE section and thunk loading, a subset of NV2A register and pushbuffer handling, tested PCM and ADPCM helpers, and an optional default entry. This is not a complete Xbox kernel or APU emulator. The interrupt-pending flag is not IRQ delivery. `xr_default_main` requires an external descriptor. File, timing and thread helpers use CafeOS/wut. The native `__thread` ABI is deliberately avoided; read the root README and header contracts. Independent tests live in `tests/` and are built with `XR_CAFE_CORE_TEST=ON`. Test XBE/raw data files are made at runtime and excluded from version control. Host/game dependencies are never inferred automatically.

### Kernel data and additional service contracts

The guest RAM range `0x03ff0000`тАУ`0x03ffffff` is reserved for kernel data.
Data imports are bound as guest addresses, never function tokens or native
pointers. The manifest distinguishes defaults for the virtual hardware profile,
externally provisioned values (including keys), and unavailable object/device
exports. No console-specific keys are generated or embedded. Supply authorized
bytes via `xr_kernel_data_supply` before starting any guest threads. The tick
count is refreshed by guest reads/spans, not by asynchronous writes into cached
native pointers. The area is excluded from page and image allocation.

Additional callable subsets cover CP1252/UTF-16 string conversion and Rtl
helpers, typed guest page/pool allocation and queries, duplicate file handles
and selected file information classes, recursive critical sections over
OSMutex, and notification/synchronization timers with relative due times and
optional periods. Timer expiration is evaluated during waits and cooperative DPC safe points;
absolute deadlines, alertable waits, guest thread creation, actual MMU
protection and physical device model are not implemented here. File-volume
`statvfs` did not succeed in the isolated Cemu SD environment and its ordinal
is deliberately not registered. Unsupported cases return errors rather than
success-only stubs. The virtual hardware profile is not a physical Xbox.

`XR_FULL_KERNEL` remains FALSE.

Cemu 2.6 independent contracts: kernel data 602/602, XBE 121/121,
imports 134/134, services 158/158, CafeOS core 25/25, NT 75/75, vector 43/43.
These are generic subsystem checks, not a full-title execution test.

### Extended independent runtime services

The manifests now register 92 callable ordinals and 13 default-available data
exports; external data remains opt-in and the unsupported IDE channel export is unresolved.
New services implement guest-arena page pins (including nested pins and atomic
range validation), allocation statistics, per-runtime AV saved-data addresses,
DES odd parity, read-only file attribute queries and regular-file deletion via
explicit writable VFS mounts. Page statistics account for the tracked arena;
image/cache pages outside it are not tracked. POSIX ctime is a creation-time
surrogate, and file attributes are a subset. No new title-specific behavior or
console keys are supplied. The diagnostic `xr_import_preflight` RPX reads
`xr-preflight-input.xbe` from SD and writes `xr-import-preflight.txt`. It never
starts guest execution. Cemu 2.6 generic tests: 1158/1158 checks passed (including 43 vector checks).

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
EEPROM writeback, registry callbacks, device object types and guest SEH
unwinding remain incomplete. `XR_FULL_KERNEL` is still FALSE.

### Guest thread objects and cooperative DPCs

The runtime registers the current CafeOS OSThread on ABI attach and unregisters
it on detach; independent handles and object references retain the thread's
opaque dispatcher state and become signaled on detach. Base-priority queries
and bounded changes (-15..15) map to the host's inverse priority range and
restore the original priority on detach. A full KTHREAD/ETHREAD body, guest
thread creation/termination, suspend/resume, APC and alertable waits are not
implemented by this layer.

KDPCs are registered in a bounded, 128-entry FIFO with LE guest fields, duplicate
insertion rejection and cancellable queued work. The attached runtime executes
callbacks only through its sealed guest dispatch table at safe points after
yield, delay and wait imports (or an explicit pump). Each callback gets its four
arguments on the guest stack; the interrupted guest register context is restored.
Relative timers may queue a registered DPC with zero system arguments, evaluated
at the same safe points and during timer waits. This is cooperative, not an
OSAlarm/interrupt worker: no real IRQL, pre-emption, arbitrary asynchronous
execution, or guarantee of progress while all guest threads block. Callback
dispatch/stack failure is reported; no unconditional success stubs are installed.

For independently authored homebrew, generate a new XRK1 test-only file:

    python tools/make_dev_keys.py "X:\wiiu\apps\xboxrecomp\keys.bin"

The directory must already exist and the output path is explicit. Five random,
nonzero records are written (321, 323, 325, 353, 354; 348 bytes), no real console
secrets or RSA public key. Existing files are protected unless --force is given.
The file is for exercising the XRK1 parser and homebrew crypto calls, not for
authenticating or booting commercial software. Never commit generated key files.