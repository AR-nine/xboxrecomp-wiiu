# Upstream code generator patch

The two-file patch introduces the opt-in `--cafeos-tls` mode in `tools.recomp`. It is intentionally separate from the vendored minimal runtime source subset. The input checkout was an extracted local xboxrecomp snapshot attributed to https://github.com/xenophobentx/xboxrecomp; its exact Git revision is unavailable, so no particular remote commit or latest branch is guaranteed to apply cleanly. See `PATCH-SNAPSHOT.txt` for normalized source fingerprints. The patch was reverse-checked against the locally modified snapshot; then the two-function synthetic fixture ran through the modified generator successfully.

In a separate compatible upstream checkout, run:

```sh
git apply --check /path/to/xboxrecomp-wiiu/tools/recomp-cafeos/upstream.patch
git apply /path/to/xboxrecomp-wiiu/tools/recomp-cafeos/upstream.patch
```

If the check fails, inspect the actual upstream changes and rebase the patch. Do not force-apply the patch to an unknown version. If `git apply --reverse --check` succeeds instead, the changes already exist. No checkout is automatically downloaded or modified by this repository's build.

The wrapper `recomp_cafeos.py` expects an already patched generator and invokes it using the current Python interpreter; it adds the flag without redirecting or altering the source generator. For reproducibility use absolute input/output paths. The mode requires positive `--split` plus explicit `--gen-dir` and selects source-level thread-context lvalues, not binary TLS export symbols. See the root README for the original fixture. The full upstream generator and desktop runtime are not vendored here. Upstream MIT license and copyright are retained in the runtime vendor directory.

### Optional MXCSR addition

After applying upstream.patch, apply mxcsr.patch to the same compatible
checkout. The second patch changes the lifter and translator mode selection;
desktop output is unchanged. Check applicability with:

```sh
git apply --check /path/to/xboxrecomp-wiiu/tools/recomp-cafeos/mxcsr.patch
git apply /path/to/xboxrecomp-wiiu/tools/recomp-cafeos/mxcsr.patch
python /path/to/xboxrecomp-wiiu/tools/recomp-cafeos/test_mxcsr_codegen.py .
```

MXCSR-SNAPSHOT.txt records the before/after normalized fingerprints for
this second patch. The synthetic generated-C contract additionally
exercises both MXCSR instructions on independent guest threads in Cemu.

### Checked memory access addition

After upstream.patch and mxcsr.patch, apply memory-access.patch to the
same compatible checkout. It is source-level lowering for CafeOS only:
dynamic address loads/stores call the checked bus rather than using C
lvalues, and REP MOVS/STOS no longer pass unknown-length raw pointers to
memcpy/memset. The desktop generator is unchanged. Check/apply:

    git apply --check /path/to/xboxrecomp-wiiu/tools/recomp-cafeos/memory-access.patch
    git apply /path/to/xboxrecomp-wiiu/tools/recomp-cafeos/memory-access.patch
    python /path/to/xboxrecomp-wiiu/tools/recomp-cafeos/test_memory_codegen.py .

The patch was reverse-checked against the modified local snapshot.
Regenerate the original independent fixture with make_fixture.py (now
three functions) before building the portable contract. Old generated C
cannot acquire the new scalar or REP behavior merely by relinking.
The seven lexical-lowering tests, three MXCSR tests and 20/20 generated
Cemu contract checks passed. The pass is designed for the emitted
statement syntax; it rejects unsupported assignment expressions rather
than silently translating those expressions incorrectly.

### WBINVD addition

After the previous patches, apply wbinvd.patch to the compatible checkout
(CRLF snapshots may require --ignore-space-change for git apply).

    git apply --check /path/to/xboxrecomp-wiiu/tools/recomp-cafeos/wbinvd.patch
    git apply /path/to/xboxrecomp-wiiu/tools/recomp-cafeos/wbinvd.patch
    python /path/to/xboxrecomp-wiiu/tools/recomp-cafeos/test_wbinvd_codegen.py .

The CafeOS lifter emits a GCC sequentially consistent atomic fence, not a
privileged cache invalidation. WBINVD preserves x86 EFLAGS; desktop lowering
remains unchanged. The independent generated fixture includes opcode 0F 09.
Regenerate C sources after applying the patch.

### CLI/STI addition

Apply cli-sti.patch after wbinvd.patch and run test_cli_sti_codegen.py
against the upstream checkout. CafeOS lowering changes guest EFLAGS.IF
and calls the runtime after a compiler fence; desktop lowering is unchanged.
STI is an immediate cooperative delivery boundary (no one-instruction x86
interrupt shadow). Regenerate all affected C sources before relinking.

### Cached CafeOS CPU context

Apply cached-context.patch after memory-access.patch (and the other CafeOS
patches). Run test_cached_context_codegen.py against the patched upstream.
The split CafeOS chunks opt in to XR_RECOMP_CACHED_CONTEXT and insert
XR_RECOMP_CONTEXT() at every translated function entry. The cached pointer
is local to the current call; no global or CPU-affinity-based register cache
is used. Stubs, dispatch and desktop output keep their prior ABI. Regenerate
CafeOS sources after applying the patch. The original generated fixture
passed in Cemu with the new prologue.

### Block-local flag elimination

Apply `dead-flags.patch` after `cached-context.patch` from the root of the
external xboxrecomp checkout. The standalone test runs against that checkout.

```sh
patches=/path/to/xboxrecomp-wiiu/tools/recomp-cafeos
git apply --check "$patches/dead-flags.patch"
git apply "$patches/dead-flags.patch"
python -B "$patches/test_dead_flags_codegen.py" .
```

For an unpacked Windows source tree with CRLF line endings, pass
`--ignore-space-change` to both git apply commands.

Regenerate the split CafeOS sources, including the portable ABI fixture.
The fixture checks carry propagation through SUB and ADC on two threads.
A memory-source ADD also exercises the single-read MMIO contract. The branch
sweep uses native GCC or Clang, or devkitPPC G++ for compile-time checks
when no native compiler is available.

The lifter scans each block backwards with CF, PF, ZF, SF and OF live on
exit. It removes a shared snapshot only if all flags written by the
instruction are overwritten before a reader. INC and DEC preserve CF.
ADC and SBB consume CF even when their own flags are dead. Calls, control
transfers, unknown instructions and shifts with a possibly zero effective
count retain the incoming state. Dead comparisons still issue guest reads.
Binary ADD and SUB reuse the captured memory source. Memory destinations
use the truncated ALU result for flags without reading back a device register.

Only a known current frame can suppress a repeated EBP publication.
ESP already aliases the guest register. Calls, memory operations and
block boundaries end frame reuse. Desktop generation and code annotated
with `--patches` or `--mem-order` keep the previous lowering.
Set `Lifter.eliminate_dead_flags = False` on the instance to compare output.
