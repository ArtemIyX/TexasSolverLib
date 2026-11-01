# Bounded F1 measurement

Use this workflow for a quick, nonqualifying measurement prefix of the F1 ExternalCompactInt32 workload. It preserves the 50K profile's cache and capacity settings and all existing resource, disk, manifest, and P99 stops. The run starts with a new store and never builds or resumes.

## Prerequisites

- Python 3.10 or newer.
- An existing `texas_multiway_train.exe`; the measurement command requires its full path.
- The repository bucket input at `artifacts/f1_sizing_v1/buckets/buckets.bin` and at least 16 GiB free, plus the monitor reserve.

## Run

From the repository root on Windows:

```powershell
& .\scripts\codex_powershell.ps1 python .\scripts\python\run_f1_measurement.py --trainer .\build\Debug\texas_multiway_train.exe --seconds 180
```

For the optional five-minute limit:

```powershell
& .\scripts\codex_powershell.ps1 python .\scripts\python\run_f1_measurement.py --trainer .\build\Debug\texas_multiway_train.exe --seconds 300
```

The maximum is 600 seconds. The default cap is eight batches; use `--batch-cap N` (1 to 49) or `--run-id f1_measurement_name` to change it. The cap stays below the 50-batch, 50K profile target so this workflow cannot silently become a full qualification run. On Linux use `python3 scripts/python/run_f1_measurement.py --trainer ./build/RelWithDebInfo/texas_multiway_train --seconds 180`. The trainer stops at the first deadline, batch cap, existing memory/disk/manifest/P99 hard gate, or failure. The batch cap changes only `--batches`; the configured 50K target, batch size, seed, and deterministic trajectory schedule remain fixed. Deadline termination can interrupt a batch; that batch is not counted as completed. Collector shutdown is bounded and raw partial evidence remains in the output directory.

The run records a manifest, exact arguments and hashes, machine/process identity, process memory/CPU/I/O samples, the existing trainer diagnostic journal, monitor decisions, and logs. Process I/O counts and bytes are not physical-device disk traffic. Stable store size scans run asynchronously at low frequency and share manifest reads for atomic replacement. Transient missing segment files during compaction are retried for up to 25 seconds; persistent telemetry errors still stop the run. The existing memory, disk amplification, manifest, and three-cohort P99 stops are retained by the existing monitor. The short run remains nonqualifying.

## Reanalyze saved evidence

This does not launch training:

```powershell
& .\scripts\codex_powershell.ps1 python .\scripts\python\analyze_f1_measurements.py --run-dir '.\tmp\f1_measurement_YYYYMMDD_HHMMSS'
```

## Comparing negative row caching

The default is enabled. Use one non-Tracy executable for both variants; the runner writes `negative_row_cache_enabled` into each fresh configuration and records it in the manifest. Verify executable and input hashes in every manifest. Configuration hashes differ because the switch and fresh output paths differ; compare the remaining configuration and arguments.

Configure and build the trainer and focused tests from the same checkout:

```powershell
cmake -S . -B build-f1 -DTEXASSOLVER_BUILD_EXAMPLES=ON -DTEXASSOLVER_BUILD_RESEARCH_EXAMPLES=ON -DTEXASSOLVER_BUILD_TESTS=ON -DBUILD_TESTING=ON -DTEXASSOLVER_BUILD_TRACY_DIAGNOSTICS=OFF
cmake --build build-f1 --config RelWithDebInfo --target texas_multiway_train test_multiway_parallel_training test_multiway_external_storage test_multiway_workflow_config test_multiway_blueprint_training --parallel 8
ctest --test-dir build-f1 -C RelWithDebInfo --output-on-failure -R '^(test_multiway_parallel_training|test_multiway_external_storage|test_multiway_workflow_config|test_multiway_blueprint_training)$'
& .\scripts\codex_powershell.ps1 python -m unittest discover -s scripts/python -p test_analyze_f1_measurements.py
& .\scripts\codex_powershell.ps1 python -m unittest discover -s scripts/python -p test_run_f1_measurement.py
```

Proceed only if configuration, build, and focused tests pass. Run sequentially from the repository root on the same machine, with identical power settings and no competing workload. A is disabled and B is enabled. Two ABBA blocks provide repeated observations. Choose new run IDs if any exist; preserve prior evidence. Stop and investigate a failed invocation before continuing.

Alternatively, run the equivalent Python wrapper below. It prints the trainer hash and errors, and stops at the first failed invocation. It uses the fixed run IDs shown in the PowerShell example and refuses to reuse existing output through the measurement runner.

```powershell
python .\scripts\python\run_f1_cache_comparison.py
```

```powershell
$trainer = (Resolve-Path .\build-f1\examples\RelWithDebInfo\texas_multiway_train.exe).Path
Get-FileHash -Algorithm SHA256 $trainer
foreach ($run in @(@('A1','off'), @('B1','on'), @('B2','on'), @('A2','off'), @('A3','off'), @('B3','on'), @('B4','on'), @('A4','off'))) {
    & .\scripts\codex_powershell.ps1 python .\scripts\python\run_f1_measurement.py --trainer $trainer --seconds 300 --batch-cap 20 --negative-row-cache $run[1] --run-id "f1_measurement_cache_$($run[0])"
    if ($LASTEXITCODE -ne 0) { throw "Measurement $($run[0]) failed: $LASTEXITCODE" }
}
```
These are ordinary, non-Tracy runs. Compare matching completed batch prefixes and stop reasons, work counts, cache counters, and elapsed times, including cold batch one separately. A deadline or hard gate can truncate a run; do not treat unequal prefixes as equivalent. The input hash step can warm the OS cache, and fresh stores do not guarantee a cold OS cache. Record environmental differences. Use Tracy separately for diagnosis, not as a substitute for the non-Tracy comparison.

For a separate diagnostic run, add `--profile-external-row-lookups`. This opts into a steady-clock timing sample around every external row-index store lookup, including cache hits and misses. The timer runs under the store lock, includes cache/filter/index/run/read work, excludes mutex wait, and overlaps lower-level read timers. It can materially perturb lookup-heavy timings, so leave it off for primary non-Tracy comparisons. The default is off and the manifest records the setting, scope, and overhead. `--profile-search-stages` is a separate per-decision clock option and can also materially perturb timings. Enable either option only for bounded diagnosis, with fresh run IDs.

For detailed attribution of row lookup growth, use the separate `--profile-external-row-lookup-detail` option. It separates scalar lookup calls, cache outcomes, and searched runs from bulk lookup calls, keys, cache outcomes, sequential index comparisons/advances, chunk reads, and data reads. Scalar binary-search opens and reads are grouped into fixed run-size bins (at most 1,024; 1,025–16,384; 16,385–262,144; above 262,144 records). Bulk counters use the same bins. It also records up to 16 catalog compaction events between batch snapshots, including input generations, input/output records, accounted input/output bytes, previous-output reuse, and selection, preflight, merge/write, and publish/reclaim timings. A generation list longer than 16 is marked truncated and retains a generation hash. Compaction phase timings are sequential diagnostic scopes; they are not part of an exclusive wall-time partition. Existing scalar index/data stage timings remain overlapping with lookup, read, and storage totals. The option is off by default, and the manifest records its scope and overhead. Enabled mode adds row lookup counter updates, two steady-clock reads per timed scalar index/data operation, and four phase intervals per catalog compaction. Keep `--profile-external-row-lookups` and `--profile-search-stages` off for this bounded diagnostic.

Scalar top-level search hits/misses count query keys; scalar size-bin hits/misses count individual run searches, so a miss can precede a later hit for the same key. Scalar bin `run_searches` equals index opens. Bulk bin `run_searches` counts in-range runs considered; bulk index reads count 4,096-key chunks, not scalar binary-search reads. Interpret each counter within its lookup scope.

Build once, then use the same rebuilt non-Tracy executable for both timing-disabled and timing-enabled measurements. The configure, build, focused CTest, and Python test commands above cover the trainer, external-storage and workflow configuration tests, plus the measurement runner and analyzer. Run the measurements sequentially from the repository root on the same machine and power settings, with no competing workload:

The equivalent Python wrapper is `python .\scripts\python\run_f1_rowdetail_comparison.py`. If the default run IDs exist, pass a fresh stem with `--stem NAME`.

```powershell
$trainer = (Resolve-Path .\build-f1\examples\RelWithDebInfo\texas_multiway_train.exe).Path
Get-FileHash -Algorithm SHA256 $trainer
foreach ($run in @(@('A1','off'), @('B1','on'), @('B2','on'), @('A2','off'), @('A3','off'), @('B3','on'), @('B4','on'), @('A4','off'))) {
    $profile = @()
    if ($run[1] -eq 'on') { $profile += '--profile-external-row-lookup-detail' }
    & .\scripts\codex_powershell.ps1 python .\scripts\python\run_f1_measurement.py --trainer $trainer --seconds 300 --batch-cap 20 --negative-row-cache on --run-id "f1_measurement_rowdetail_$($run[0])" @profile
    if ($LASTEXITCODE -ne 0) { throw "Measurement $($run[0]) failed: $LASTEXITCODE" }
}
```

The disabled runs omit the detail option; the enabled runs add it. Both use the same cache setting, binary, seed, schedule, batch size, hard gates, and fresh stores. If any run ID already exists, replace the entire `rowdetail` ID stem with a new unused stem and preserve the existing evidence. Record and compare executable and input hashes in all manifests. Match completed batch prefixes by batch number and confirm attempted, accepted, discarded, and storage-generation work counts before comparing durations. Compare cold batch one separately. For block one (A1/B1/B2/A2) and block two (A3/B3/B4/A4), compute each batch's median duration across the two disabled runs and across the two enabled runs, then report enabled/disabled ratios for their shared completed prefix and the median ratio across batches. Treat these as descriptive overhead estimates. Do not compare unequal prefixes as equivalent, infer overhead from only one pair, or treat a P99-stopped measurement as a qualification. If an enabled run stops at a different gate or produces different work counts, report that separately rather than correcting or bypassing the gate.

After building and running the focused tests above, collect a bounded lookup diagnostic with a unique run ID and fresh output directory:

```powershell
& .\scripts\codex_powershell.ps1 python .\scripts\python\run_f1_measurement.py --trainer .\build-f1\examples\RelWithDebInfo\texas_multiway_train.exe --seconds 300 --batch-cap 20 --profile-external-row-lookups --run-id f1_measurement_lookup_diag_YYYYMMDD_HHMMSS
```

Replace the timestamp with a new value for every invocation. The existing P99, memory, disk, and manifest hard stops remain active. Do not change those gates for diagnosis.

Compare the diagnostic's work counts, per-component lookup counts/cache/run-check splits, lookup time, compaction counters, store size, and checkpoint cycles against the same first 12 completed batches in the saved ordinary runs `tmp/f1_measurement_cache_A1`, `B1`, `B2`, `A2`, `A3`, `B3`, `B4`, and `A4`. Keep the existing run's negative-cache state paired with its metadata. The lookup-clock run adds per-lookup overhead, so use its lookup breakdown to explain where work goes and compare counts and growth patterns; do not treat its elapsed times as a direct performance comparison with the unprofiled baseline. Any timing change still needs a new bounded ordinary, non-Tracy run with lookup profiling disabled.

For the next checkpoint-growth investigation, collect scalar/bulk lookup composition and catalog compaction lineage with the detailed option. This command preserves the standard cache/capacity settings and all hard stops:

```powershell
& .\scripts\codex_powershell.ps1 python .\scripts\python\run_f1_measurement.py --trainer .\build-f1\examples\RelWithDebInfo\texas_multiway_train.exe --seconds 300 --batch-cap 20 --profile-external-row-lookup-detail --run-id f1_measurement_growth_diag_YYYYMMDD_HHMMSS
```

Use a fresh timestamp and output directory. Keep lookup-inclusive and search-stage clocks disabled. The analyzer writes the batch counters and bounded event records to `batches.csv`, `summary.json`, and `summary.md`; the full local run directory remains raw evidence. This option adds instrumentation, so its elapsed times are diagnostic and are not directly comparable to uninstrumented runs.

## Give an AI the results

Provide `handoff.zip` and `summary.md` from the printed results directory. The zip contains provenance, summaries, per-batch/resource CSVs, journal, monitor, and stdout/stderr. It excludes the store, bucket artifact, policy/checkpoint payloads, and large traces. Keep the full local directory as raw evidence.

## Interpret the result

Read stop class/reason, elapsed time, completed batch count, and scheduled/attempted/accepted/discarded work first. A short prefix may contain only a few batches and cannot establish a 50K trend or qualification. Batch one is cold-start work. Existing batch elapsed time is since the prior batch callback and covers the batch runner's dispatch, wait, collection, admission, merge, and finalize work; it can include checkpoint/callback time and is not an exclusive traversal interval. The diagnostic coordinator timings divide that sequence into prepare, dispatch/wait, collect, validation, admission, merge, and finalize, with small glue gaps. Dispatch/wait overlaps worker activity, and coordinator admission/merge durations overlap their internal storage, compaction, and commit counters. Worker totals sum across workers. Admission includes preflight, writes, compaction, and commit. Merge can include compaction and commit; aggregate commit overlaps compaction. These timers and counters must not be added together as exclusive wall time. Small-sample percentiles are descriptive and do not establish population P99. Disk amplification is reported only by stable store-space observations; process I/O is not physical disk traffic.

With an instrumented ordinary binary, the journal and batches CSV include scheduled, attempted, accepted, and discarded trajectories per completed batch; coordinator phase durations; component lookup and disk-read counts; cache hit splits, run checks, active run counts, and compaction counts, durations, read bytes, and written bytes. The separately enabled row detail profile exports per-run index/data operations, bytes and stage timings. `bucket_lookup` is bucket lookup, not external row-presence lookup; `public_graph_admission` covers worker discovery operations, not the whole coordinator admission phase. The row lookup timer includes cache/filter/index/run/read work under the external store lock, excludes mutex wait, and overlaps lower-level read timers. Checkpoint API duration measures the complete checkpoint call and its internal work. The batch journal's `checkpoint_previous_batch_ns` delta reports the prior callback's post-batch save because saving follows the batch callback. Do not attribute it to that next batch's work. The analyzer's `checkpoint_ns` column retains the same-batch checkpoint event. The final save has no later batch record, so its cumulative time remains in the final report. These counters are separate from the monitor's checkpoint-to-checkpoint cycle, measured between checkpoint file modification times. The monitor keeps the existing P99 gate calculation: each cohort uses the maximum duration and live-store size from a pair of cycles. Detailed checkpoint publication subphases remain unavailable. The measurement command never builds. The Python monitor uses native Windows process APIs or Linux `/proc` counters; Linux private commit uses `VmData` as its process-level committed-memory proxy.

## Optional Tracy capture

Tracy mode requires matching RelWithDebInfo trainer, `tracy-capture`, and `tracy-csvexport` binaries from the vendored Tracy 0.14.1 source. Rebuild `tracy-capture` with the command below so its successful connection marker is flushed immediately for the orchestrator. It captures the F1 ExternalCompactInt32 workload. It does not substitute the RAM training profile. Tracy sampling, callstacks, and allocation events are disabled. The capture starts before the trainer and allows up to 60 seconds for startup and connection. This wait is inside the absolute trainer deadline. Its memory cap is 6% of physical RAM. If Tracy ends early, the report marks its trace partial and the trainer measurement continues. Capture shutdown is bounded to about 30 seconds after trainer exit. The AI handoff contains a compact inclusive/exclusive zone CSV, not the binary trace.

Configure and build the instrumented trainer in a separate directory:

```powershell
cmake -S . -B build-tracy `
  -DTEXASSOLVER_BUILD_EXAMPLES=ON `
  -DTEXASSOLVER_BUILD_RESEARCH_EXAMPLES=ON `
  -DTEXASSOLVER_BUILD_TRACY_DIAGNOSTICS=ON `
  -DTEXASSOLVER_TRACY_ON_DEMAND=ON `
  -DTEXASSOLVER_TRACY_SAMPLING=OFF `
  -DTEXASSOLVER_TRACY_CALLSTACKS=OFF `
  -DTEXASSOLVER_TRACY_MEMORY=OFF
cmake --build build-tracy --config RelWithDebInfo --target texas_multiway_train_tracy --parallel 16
```

Build the matching Tracy capture and zone exporter tools:

```powershell
cmake -S external/tracy/capture -B build-tracy-capture -DNO_ISA_EXTENSIONS=ON -DNO_LTO=ON
cmake --build build-tracy-capture --config RelWithDebInfo --target tracy-capture --parallel 16
cmake -S external/tracy/csvexport -B build-tracy-csvexport -DNO_ISA_EXTENSIONS=ON -DNO_LTO=ON
cmake --build build-tracy-csvexport --config RelWithDebInfo --target tracy-csvexport --parallel 16
```

Run one bounded Tracy measurement:

```powershell
& .\scripts\codex_powershell.ps1 python .\scripts\python\run_f1_measurement.py `
  --trainer .\build-tracy\examples\RelWithDebInfo\texas_multiway_train_tracy.exe `
  --seconds 600 --batch-cap 49 --tracy
```

Tracy zones include traversal, merge, external storage commit and compaction subphases, and external checkpoint manifest preparation, serialization, writes, and publication. Zone time is elapsed time and nested totals overlap. The Tracy build adds profiling overhead; compare its phase breakdowns, not its throughput, with the ordinary binary. The P99 and other existing hard gates remain active and can stop collection before 600 seconds.
