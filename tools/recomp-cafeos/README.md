# Upstream code generator patch

The two-file patch introduces the opt-in `--cafeos-tls` mode in `tools.recomp`. It is intentionally separate from the vendored minimal runtime source subset. The input checkout was an extracted local xboxrecomp snapshot attributed to https://github.com/xenophobentx/xboxrecomp; its exact Git revision is unavailable, so no particular remote commit or latest branch is guaranteed to apply cleanly. See `PATCH-SNAPSHOT.txt` for normalized source fingerprints. The patch was reverse-checked against the locally modified snapshot; then the two-function synthetic fixture ran through the modified generator successfully.

In a separate compatible upstream checkout, run:

```sh
git apply --check /path/to/xboxrecomp-wiiu/tools/recomp-cafeos/upstream.patch
git apply /path/to/xboxrecomp-wiiu/tools/recomp-cafeos/upstream.patch
```

If the check fails, inspect the actual upstream changes and rebase the patch. Do not force-apply the patch to an unknown version. If `git apply --reverse --check` succeeds instead, the changes already exist. No checkout is automatically downloaded or modified by this repository's build.

The wrapper `recomp_cafeos.py` expects an already patched generator and invokes it using the current Python interpreter; it adds the flag without redirecting or altering the source generator. For reproducibility use absolute input/output paths. The mode requires positive `--split` plus explicit `--gen-dir` and selects source-level thread-context lvalues, not binary TLS export symbols. See the root README for the original fixture. The full upstream generator and desktop runtime are not vendored here. Upstream MIT license and copyright are retained in the runtime vendor directory.
