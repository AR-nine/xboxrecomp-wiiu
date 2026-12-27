# Verification of the initial publication candidate

All runtime checks below use independently authored synthetic inputs. No production XBE, commercial source, soundtrack or game assets were involved.

## Cemu 2.6, Windows, GNU PowerPC 16.2.0 / devkitPPC + wut

Clean configuration and Ninja build of the newly assembled repository using the built-in minimal upstream runtime snapshot succeeded.

| Contract | Passed | Failed |
| --- | ---: | ---: |
| CafeOS core / MEM2 | 25 | 0 |
| NT / VFS | 75 | 0 |
| Runtime subset | 95 | 0 |
| Connected device subset | 156 | 0 |
| ABI services | 65 | 0 |
| XBE loader | 116 | 0 |
| Vector / FP | 43 | 0 |
| GX2 / AX adapter (shader_loaded=1) | 17 | 0 |
| Portable generated C / thread register isolation | 15 | 0 |
| **Total** | **607** | **0** |

The portable codegen fixture was generated with the patched local upstream checkout (2/2 translated functions, 0 failures), compiled as C through devkitPPC and converted into RPX. The resulting Cemu contract ran successfully. The patch was also reverse-checked against that extracted upstream snapshot; no live remote revision is pinned.

The Windows build driver successfully linked the independent default-main fixture without an external main(), using:
 
    .\build_port.ps1 -UseDefaultMain -SkipCompilerProbe

ELF, RPX and WUHB artifacts were produced; the smoke application was verified at build/link level. The local sandbox required writable compiler temporary paths and, for clean configuration, the documented compiler-probe workaround. All generated sources, fixture images, binaries and raw reports are excluded from version control.

These are checks of the supported contracts, not end-to-end compatibility testing. The packaged original GLSL/GSH loaded in the adapter contract, but visual rendering of the complete 3D scene and dual-screen gameplay was not separately revalidated in this repository. Physical Wii U hardware, commercial software, full NV2A/APU fidelity and a complete Xbox kernel are unverified; XR_FULL_KERNEL remains FALSE.
