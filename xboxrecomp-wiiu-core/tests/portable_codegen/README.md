# Portable generated-C test

See the root README's `Optional AOT generator mode` section. `make_fixture.py` creates an original two-function XBE and its synthetic analysis files; point the patched generator at those files, never at a commercial image for this contract. Configure `XR_CAFE_CORE_TEST=ON` and `XR_PORTABLE_CODEGEN_DIR` to the generated fixture directory. The resulting `xr_portable_codegen_contract.rpx` checks source-level TLS aliases on two threads, ordinary calls, GPR/FS/SSE/MMX/x87 context, and return stack balance. No game content is used or tracked.

The original two-function fixture also executes STMXCSR/LD-MXCSR in CafeOS mode and verifies the little-endian memory values and per-thread register isolation. Apply the additional mxcsr.patch after upstream.patch.

The fixture also executes WBINVD (0F 09) after MXCSR testing. Apply
wbinvd.patch after memory-access.patch, then regenerate the three-function
fixture. CafeOS translates WBINVD to an atomic thread fence.
