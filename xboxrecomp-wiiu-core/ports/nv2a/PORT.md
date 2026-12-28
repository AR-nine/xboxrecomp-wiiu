# CafeOS NV2A register core provenance

Derived from the user's local `xboxrecomp/src/nv2a/` checkout. Source notices
and LGPL v2+ notices in the upstream NV2A files are retained; see upstream
`LICENSE`, `LICENSES` and `NOTICE`. No game assets or game-specific execution
code are included in this port.

Original SHA-256 values:

| file | SHA-256 |
| --- | --- |
| nv2a_core.c | 43A1D43ED63A4046AAF94B7F908F9B436B63A0A13CE60EED84D1968D9EC8CABD |
| nv2a_state.h | 6D96DAD83152F27B6C4A499413B86D5311F86ACA2F18EC6D91B080BB077BBBBF |
| qemu_shim.h | AD9E4E2AE5F925EE0D306882A3FB8CE2446C83AC90578285DFEF13AF16E92D99 |
| nv2a_regs.h | C999725F7FAD35881B31BA35E63F65E38975FDEA1FB6777A01C98703B683055D |

Changes: remove D3D11 method translator calls, native CafeOS thread/condition
and timer shim, endian-safe PCI/DMA, checked RAMIN descriptors and DMA spans,
width-aware LE bus, explicit optional method/DMA sink and lifetime.
Unmodeled register words now have zero-initialized private shadow storage.
Single-channel linear DMA descriptors drive the bounded fixed-function
executor subset through USER PUT; this is not a full PFIFO scheduler. The
upstream `nv2a_pb_exec.c` is not ported here. No complete GPU/PGRAPH emulation
or guest IRQ injection is claimed.

PFB WBC (0x410) now stores non-trigger bits and clears NV_PFB_WBC_FLUSH
on every write; no asynchronous calibration/flush is modeled. W1C lane
tests cover the four requested IRQ blocks, including PMC aggregation.


USER DMA physical bootstrap uses a pinned guest allocation and absolute
branches if an absent/identity or clearly absolute linear RAM descriptor
permits it. Unprogrammed FIFO controls may allow the initial USER kick,
but explicit disables and error latches are retained. GET never advances
on a rejected walk; the bounded object-relative path is preserved.
