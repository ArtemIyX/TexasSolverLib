# F1 50K qualification measurement implementation plan

Date: 2026-10-31. Status: proposed for review; implementation and execution are not authorized by this document.

Only this plan was written. No source, configuration, qualification evidence, or gate was changed. No build, test, solver, or profiler was run. The final request to save the plan permits this document despite the earlier prohibition on file changes. The project-log skill excludes planning, so this proposal does not add a completion entry to `PLURIBUS_LOG.md`.

## 1. Evidence and investigation target

Read first:

- [50K qualification and stopped attempt](f1_50k_checkpoint_qualification.md).
- [10K history, accepted profile, and resume requirements](f1_10k_checkpoint_qualification.md).
- `tmp/pb12_diagnostic_f1_50k_20261030_gate1/{plan.json,preparation_evidence.json,monitor.jsonl,training.conf,training.log.diagnostics.17933583839881238.jsonl}`.
- `AGENTS.md`, `CODEX_TOKEN_EFFICIENT_WORKFLOW.md`, and project skills `texas-guide`, `project-navigation`, `cpp-documentation` with its coverage/writing references, and `update-project-log`.

The preserved 50K attempt is an early-stop failure, not a completed 50K performance measurement. It completed six checkpoint observations and five publication-to-publication cycles:

| Cycle | Duration, seconds | Endpoint live bytes |
|---|---:|---:|
| 1 | 58.6071239 | 95,219,697 |
| 2 | 66.0394304 | 143,844,948 |
| 3 | 26.4831174 | 161,110,818 |
| 4 | 67.0138412 | 206,790,582 |
| 5 | 80.9583310 | 251,849,651 |

The first two complete two-cycle cohort P99 values were 66.0394304 and 67.0138412 seconds. Cycle 5 established a strictly higher lower bound for the third cohort while live bytes also increased. The monitor correctly stopped the trainer. There is no final report or exported policy and no checkpoint-only resume result for this attempt.

The journal already distinguishes checkpoint writes: six writes took 42.0400 to 52.4807 ms; recorded checkpoint lengths were 504 bytes initially and 576 bytes thereafter. Batch 6 recorded 43.3237467 s worker activity, 32.1430504 s admission, 1.4603720 s merge, 0.4995241 s aggregate commit, and 80.9621709 s since the preceding batch diagnostic. Catalog, row, and page read counters for that batch total 33.5238914 s. Catalog compaction recorded 2.4852195 s, 157,388,670 read bytes, and 154,279,758 written bytes.

These are hypotheses, not additive independent phases. Reads can occur inside traversal/admission; commits and compaction can nest in larger operations. The elapsed-since-previous-batch field uses cumulative trainer wall time and can include the preceding checkpoint and callback interval. A checkpoint-cycle duration includes the next batch's work and checkpoint publication. Neither is a pure traversal timer.

The attempt's monitor end event reported 16.92 GiB peak working set, 2.68 GiB peak sampled private commit, 26.71 GiB minimum available physical memory, and 1.8401x maximum sampled disk space amplification. The preparation evidence identifies `build/Debug/texas_multiway_train.exe` and a 15,369,522,466-byte bucket artifact. A large resident working set with much smaller private commit can include file-backed residency; establish the mapping with measurements rather than calling it a leak.

Primary question: why does batch-to-checkpoint wall time grow, and how much is CPU work, blocking reads, admission/index work, compaction, durability, or observer overhead? A small checkpoint manifest does not imply that the persistent training store is cheap to update.

## 2. Fixed contracts and run bounds

Preserve the exact F1 model and training controls: six players, 12/12/12 buckets, seed 1, one fixed worker, 1,000 trajectories per batch, checkpoint interval 1, ExternalCompactInt32, synchronous durability, existing placement, 5,000,000 public-state and row caps, 100,000,000 sparse-value cap, 64 MiB catalog cache, 256 MiB row/page cache, and existing WAL/segment/compaction settings. Retain the 16 GiB disk preflight requirement and 64 MiB configured reserve. Preserve input identities, flags, and deterministic trajectory ordering.

Keep the monitor authoritative, including all existing preflight, integrity, completeness, manifest-availability, disk-observation deadline, process-identity, and resource checks:

- Working set <= 40 GiB; private commit <= 48 GiB; available physical memory >= 3 GiB. Do not substitute the trainer config's looser internal limits for these monitor limits.
- Keep the existing disk helper exactly as implemented. Its space-ratio gate is 3x with the existing confirmed bounded-compaction temporary exception of at most 128 MiB. Report excursions and the exception evidence; do not broaden that exception.
- Keep `Get-Pb12DiagnosticP99Stop` unchanged. Two-cycle nearest-rank P99 is the maximum. It examines consecutive sequences of three cohorts and can stop on the first cycle of the third cohort when its lower bound already exceeds the previous cohorts and live bytes increase.
- Missing telemetry remains a failed/incomplete observation. A new collector must not turn a gate failure into a pass or postpone its evaluation.

Representative diagnostic: a fresh-store prefix of the 50K workload, at most eight batches (8,000 attempted trajectories), with an independent 15-minute wall deadline from trainer launch, including startup. Stop earlier on any existing hard gate. Eight batches can provide seven cycles, but the known P99 condition may stop at six checkpoints again. A two- or three-batch run would miss the observed trend. Keep cold batch 1 visible, and compare matched later batches separately.

This is explicitly a nonqualifying measurement prefix. Preserve the original 50K config and qualification scripts. Add a separate diagnostic orchestrator that copies the workload to a fresh directory, records its bounded batch override, and reuses the same hard-stop helpers and checks. The current qualification runner validates supported target/batch pairs; passing an eight-batch plan to it is not supported. Do not label a diagnostic directory `F1-QUAL-50K-12-v1` as if it passed that profile. Record `source_profile_id` plus `measurement_only=true` and the explicit execution bound. Any shortened target needed by trainer startup must be recorded as a diagnostic deviation and checked not to change the prefix schedule.

At a completed checkpoint, the extra batch cap may end training normally. The 15-minute deadline must work even if a batch hangs: terminate only the owned trainer handle, retain the partial journal and trace, and mark `measurement_deadline`, incomplete, nonqualifying. Do not resume a gate-stopped attempt to collect later batches. Do not run export/resume just to fill missing measurements after an early stop.

Use this bounded sequence after approval:

1. Reconstruct a baseline from preserved files without running training.
2. Run A: original Debug binary plus existing gate monitor and low-rate resource collector, maximum eight batches/15 minutes.
3. Run B: matching Debug Tracy binary with phase instrumentation and the same low-rate collector, same bounds and fresh store. Match compiler, optimization, assertions, inputs, seed, and workload. Record that the binary hash differs.
4. Run C only if B shows substantial observer cost or leaves CPU-versus-I/O ambiguity: matched fresh prefix with a 120-second WPR window triggered before batch 5, same overall limits. Limit this follow-up to one run initially.

Initial execution budget: two trainer launches, at most 30 minutes; conditional third launch adds at most 15 minutes. Never run them concurrently. Repeat runs or compare optimized builds only under a separately reviewed follow-up. A one-pair overhead comparison is indicative, not statistically conclusive. Historical Debug timings cannot quantify Tracy overhead in RelWithDebInfo.

## 3. Existing instrumentation and gaps

| Surface | Already available | Missing or misleading if used alone |
|---|---|---|
| `examples/multiway_workflow_main.cpp` | Per-batch JSONL: workflow/invocation batch, aggregate generation/store batch, worker/admission/merge/aggregate-commit deltas, elapsed wall delta, memory, monitor cost, per-component read/cache/compaction/publication counters. Separate checkpoint time/length record. | No complete exclusive phase timeline, per-batch accepted-count delta, cross-tool monotonic anchor, or process I/O byte series. |
| `scripts/run/run_pb12_diagnostic.ps1` and `pb12_diagnostic_*.ps1` | Owned PID/start identity; approximately 250 ms loop; memory checked each iteration, resource events about once per second; async stable disk scans launched at least one second apart when idle; checkpoint observations, generations, cycles, gate decisions. | No CPU-time or disk-rate series. Directory scans and checkpoint-time stable scans can delay observations. Current peak private commit is sampled. A stable scan is not necessarily bound to a checkpoint generation. |
| `multiway_blueprint_training_loop.cpp` | `mw.trainer.batch`, discount/prune zone, named `mw.batch` frame, accepted-trajectory, phase, process CPU and memory plots. | Plots include cumulative values. `mw.process.cpu_ns.delta` is populated with cumulative process CPU since trainer initialization; difference successive points despite the plot name. Batch frame intervals can include checkpoint work. |
| `multiway_batch_runner.cpp`, coordinator, discovery, traversal | Worker active/traversal/scheduler/sort/wait zones, coordinator collect/discovery/admit/delta-merge/dispatch-wait zones, detailed admission/catalog zones. | Worker-active wall time is not scheduled CPU time. Coordinator dispatch-wait overlaps worker execution. Fine-grained zones can be expensive. |
| Checkpoint paths | Wrapper steady-clock checkpoint timer, trainer checkpoint wall counter, generic snapshot/validation/hash/encoding/flush/publication zones. | F1 takes `save_external_checkpoint_atomic`, not the full in-memory snapshot writer. Generic checkpoint zones do not prove external checkpoint phase coverage. |
| External store | Component read ns, run checks, cache hit/miss/eviction, commit and compaction counters/bytes. | Need ordinary write/WAL/index/manifest bytes, logical update denominator, flush time and operation counts, path-attributed physical I/O. Net file growth misses rewrites. |
| Tracy infrastructure | `include/util/tracy.hpp`, dedicated non-installed targets, Tracy 0.14.1 capture/export tools, capture scripts and zone-summary analyzer. | Default training capture launches `run_multiway_ram_1000.ps1` in RelWithDebInfo. It is not a monitored F1 ExternalCompactInt32 qualification launcher. The build helper defaults explicit memory events ON. |

Relevant implementation locations:

- `src/solver/multiway/blueprint/multiway_blueprint_training_loop.cpp` and `multiway_blueprint_checkpoint.cpp`.
- `src/solver/multiway/engine/multiway_batch_runner.cpp`, `multiway_coordinator_admission.cpp`, `multiway_coordinator_merge.cpp`.
- `src/solver/multiway/engine/multiway_external_{checkpoint,transaction,record_store,compaction,page_cache,row_index,training_storage}.cpp`.
- `scripts/run/run_multiway_tracy_training_capture.ps1`, `run_tracy_capture_daemon.ps1`, `scripts/build_multiway_tracy.ps1`, and `scripts/analyze/analyze_multiway_tracy_zones.ps1`.

## 4. Step-by-step implementation work

### Step 1: define provenance and output ownership

Create a reviewed schema before adding timers. Proposed artifacts under a fresh `tmp/f1_measurement_<id>/`:

- `measurement_manifest.json`: run/capture IDs, source profile, config and binary paths/hashes, bucket hash/model identity, source revision and patch identity, compiler/configuration/Tracy version/options, OS/CPU/core count/RAM/storage device/filesystem, power policy, exact command arguments, bounds, collector versions, clock anchors, cache/warmup conditions, and stop reason.
- Existing trainer journal, monitor events, stdout/stderr, checkpoint/store files, unchanged in meaning.
- `phase_events.jsonl`, `resources.csv`, `disk_counters.blg`, `space_samples.jsonl`, trace files and collector logs.
- Offline `batches.csv`, `phases.csv`, `checkpoints.csv`, `summary.json`, and a short report with throughput, phase stacks, memory/space/rate timelines.

Include profiler/collector PIDs as well as trainer PID and creation time. Place traces on another physical device where available; a second directory on the same device does not isolate I/O. Record the device mapping and collector bytes separately. Budget 4 GiB additional profiler output per run beyond the unchanged 16 GiB workload preflight; cap collector growth and record incomplete capture if exhausted. Do not delete or reuse preserved attempts. Hash large inputs before timing and record the hash-induced cache warming; do not clear system caches or change antivirus settings.

### Step 2: add a small, optional event stream

Extend boundary diagnostics in `examples/multiway_workflow_main.cpp` and the trainer/batch runner only where existing counters cannot provide the measurement. Add a diagnostic opt-in; disabled mode must preserve current behavior and artifact formats. Use fixed-size records and preallocated thread-local buffers for timing metadata. Flush structured text only outside traversal/update/merge inner loops. No per-trajectory JSON or strings, heap allocation, logging, virtual callbacks, or new hash lookup inside hot loops.

Each event needs: schema version, run ID, monotonic timestamp/frequency, UTC anchor reference, process/thread identity, event sequence, workflow batch, invocation batch, phase ID, start/end or duration, accepted/attempted/discarded cumulative counts, storage generation and committed batch when known, checkpoint ordinal, and parent phase ID. For events preceding publication, mark generation pending; link the committed generation at publication rather than guessing it.

Record run initialization, artifact load/validation, session setup, each batch begin/end, training completion, checkpoint begin/end, export, report finalization and shutdown. Emit failure/partial status where possible. A kill can leave an unmatched begin record; retain it as a censored observation, never as zero duration.

### Step 3: define phase boundaries and prevent double counting

Use `steady_clock` nanoseconds for durations. Record wall intervals at their actual entry/exit, including exception paths with scoped cleanup. Capture current-thread CPU time at coarse phase boundaries where practical; external process CPU is the independent cross-check.

| Phase family | Required split |
|---|---|
| Startup | Bucket load/map, validation, store open/create/recovery, worker/scratch creation. |
| Dispatch and traversal | Coordinator preparation, dispatch, worker wait, worker traversal (chance/opponent/traverser/leaf work already has nested zones), worker sort/dedup, coordinator wait/collect. |
| Discovery/admission | Discovery prepare/merge/parent order, public-state admission, row admission, catalog/storage commit. |
| Merge and trainer work | Delta merge/update, continuation updates if executed, discount/prune, coverage/strategy/snapshot work if executed, trainer bookkeeping. |
| External store | Lookup/read, cache work, WAL/segment/index output, compaction, component publication and aggregate manifest publication; record component IDs. |
| Checkpoint | Wrapper logging flush, resource/identity checks, checkpoint lease wait, generation/component metadata reads and validation, serialization/checksum, temporary-file write, durability flush, atomic publication, cleanup. |
| Completion | Final policy export/validation/hash, final report, shutdown. Missing completion phases after a gate stop must remain missing. |
| Observation | Progress callback, journal serialization/flush, process memory checks, monitor loops and disk scans, collector CPU/I/O. |

Instrument the actual external manifest writer in `multiway_external_checkpoint.cpp` and its called publication/durability helpers. Do not assume the zones in `multiway_training_checkpoint_artifact.cpp` cover it. Keep artifact bytes and serialized layouts unchanged. The wrapper checkpoint timer starts before `texas::logging::flush()`; retain it as the inclusive measure and show nested cost separately.

For totals, report one non-overlapping wall partition per batch on the critical timeline plus nested operation totals. Use interval union for overlapping worker intervals. Do not add dispatch-wait to the worker traversal it waits for, or add read/compaction counters to their enclosing admission/worker phases. Sum CPU time across threads separately from wall time. Publish an explicit unaccounted wall residual; if above 5% of batch wall time, inspect missing boundaries or observer time before attributing the bottleneck.

### Step 4: expose Tracy correlation and control trace volume

Reuse existing static zone names and named batch frames. Add coarse external-checkpoint zones for Step 3, plus a batch/checkpoint boundary message or numeric zone value carrying batch, checkpoint ordinal, storage generation and accepted trajectories. Emit these only at boundaries. A global plot alone can be ambiguous with overlapping thread zones; retain the event stream join keys.

Start the collector before the trainer and verify connection before the measured window because on-demand mode drops disconnected events. Keep sampling, callstacks, locks and explicit allocation events OFF for the initial phase trace. Existing fine-grained traversal/admission zones may still produce very large traces. Add an opt-in coarse diagnostic trace selection if necessary, leaving full instrumentation available; preflight event volume on a later authorized one-batch smoke run before committing to eight batches. Record any trace truncation, disconnected spans, dropped events and collector backlog.

Use Tracy's thread timelines to distinguish running work, waits and phase nesting. Manual zones measure elapsed time, including blocking. For scheduled CPU, context switches and read/flush waits, use a bounded WPR CPU/disk/file-I/O capture if available; do not claim zones alone measure CPU utilization. If Tracy sampling is later enabled, record its configured frequency, symbol availability and measured overhead. Do not switch it on in the initial capture by accident.

### Step 5: collect process and system memory/CPU

Add proposed `scripts/run/collect_f1_resources.ps1`, launched against the exact trainer process handle/PID/start identity. Prefer inexpensive native calls over repeated WMI process enumeration. At 1 Hz collect:

- Current and OS lifetime peak working set; current private committed bytes; OS peak pagefile/private-commit measure where supported, with its API definition recorded.
- Available physical memory, system committed bytes and commit limit, hard-fault/page-input indicators.
- Process kernel/user CPU time, I/O read/write/other operation and transfer counters; thread count and handle count.
- Collector and capture-process CPU, working set/private bytes and I/O, separately.

Use `GetProcessMemoryInfo`/`PROCESS_MEMORY_COUNTERS_EX`, `GetProcessTimes`, and `GetProcessIoCounters` or verified equivalent counters. Treat unavailable counters as unavailable, not zero. Retain the existing 250 ms gate loop and 1 Hz resource log. Add cheap memory samples at every phase and checkpoint boundary, or reuse existing native snapshots where available; avoid recursively invoking the fixed-order cold/steady/final snapshot API per batch.

Compute CPU core equivalents as delta(user+kernel seconds)/delta(wall seconds). Report host-normalized utilization separately by dividing by logical processor count. One busy training core can show low host utilization. Report private peak as sampled maximum unless a supported OS high-water measure is available; 1 Hz sampling cannot guarantee detection of short private-memory peaks. Working-set lifetime peak may include startup, so also report interval sample maxima. No heap allocation trace is needed to measure process memory.

### Step 6: measure disk rates, footprint, and write amplification

Keep the existing stable manifest-aware scans and their gate behavior. Reuse their results rather than introducing a second recursive scan every second. Record scan start/end, scan CPU/wall time, before/after manifest identity, and trainer generation. At each checkpoint require the stable sample's generation to equal the journaled checkpoint generation before assigning that sample to it. Otherwise record a mismatch and a missing checkpoint-aligned measurement. Never hold publication-blocking handles: preserve ReadWrite/Delete sharing for live files.

Collect device-level PDH/PerfMon counters at 1 Hz for the physical device hosting the store: read/write bytes/sec, reads/writes/sec, average read/write latency and current queue length. Include available logical volume free bytes at 5-second intervals and all existing disk checks. Separate bucket input, store catalog/rows/pages/WAL/index/manifests, checkpoint files, logs and trace output. Record logical file length versus allocated-on-disk size; obtain allocated sizes at checkpoints/finalization where supported, without adding full-file content hashing during training.

Add bounded store-level byte counters at existing I/O boundaries: logical mutation bytes admitted/updated (define canonical encoded record/page bytes), ordinary bytes written, WAL/index/manifest bytes, compaction bytes read/written, checkpoint serialization/write bytes, flush calls/time, file opens and reads/requested bytes. Use per-thread counters and boundary aggregation. Count successful writes and partial/retried writes explicitly. Existing compaction counters are useful but do not cover all ordinary output.

Publish these distinct quantities with numerator/denominator bytes and interval:

1. Space amplification: existing `store_bytes/live_bytes`, retaining its exact gate semantics. Report temporary bytes separately and whether already included in store bytes. Do not count temporaries twice.
2. Logical store write amplification: total store write bytes including WAL/index/metadata/compaction divided by logical mutation bytes for the same batch interval. Rewrites can dominate even when net live growth is small. A zero denominator is N/A.
3. Checkpoint artifact amplification: checkpoint-path write bytes including temporary output/retries divided by the successful serialized checkpoint length. Attribute flush/rename metadata separately when physical byte attribution is unavailable.
4. Checkpoint-inclusive persistence cost: all application persistence bytes during the batch-plus-checkpoint interval divided by logical mutation bytes. Keep storage commits performed before the checkpoint API visible.
5. Device write bytes per batch and per accepted trajectory from device counters/ETW. These include caching, filesystem metadata and potentially other processes. Process I/O transfer counters are application requests, not proof of physical disk traffic. Hardware NAND write amplification needs device telemetry and is out of scope.

For physical attribution, use WPR/WPA Disk Usage and File I/O by process, path, thread and time. Cached writes can be issued later by System; report that limitation and use the store paths/time window, not trainer PID alone. Include a 10-second post-exit drain window within the collector budget, reporting it separately from trainer wall throughput. Event loss or tracing to the measured device weakens physical-byte conclusions and must be reported.

### Step 7: implement offline joins and summaries

Add proposed `scripts/python/analyze_f1_measurements.py`, invoked through `scripts/codex_powershell.ps1`. It must accept preserved partial attempts without requiring `report.json`. Parse only newline-complete journal records, identify truncation/gaps, reject negative deltas or mixed run IDs, and output machine-readable tables before writing interpretation.

Clock contract: emit paired UTC and monotonic anchors at launch, phase-window start, checkpoints, and shutdown. On Windows record QPC frequency/epoch or the exact mapping to `steady_clock`; do not assume raw counts are nanoseconds. Use anchors to align resource samples, Tracy and ETW. Record uncertainty, drift and scheduling delay. File last-write times remain the existing gate clock, but must not be substituted for monotonic phase timing.

Join on `(run_id, PID creation time, workflow_batch, invocation_batch, storage_generation, store_committed_batch, checkpoint_ordinal)`, plus thread/phase sequence where needed. These counters are not interchangeable: preserved workflow batch 6 corresponds to generation/store batch 14. Components can publish before the aggregate commit and must not be treated as successful checkpoints. Checkpoint observation time differs from file publication time. Classify unmatched events rather than attaching them to the nearest batch without evidence.

Required throughput definitions:

- Training throughput: accepted-trajectory delta divided by elapsed wall from first batch entry through last completed batch exit, including intervening checkpoints, excluding startup and completion export.
- Checkpoint-inclusive prefix throughput: accepted delta divided by first batch entry through the corresponding last checkpoint completion.
- End-to-end throughput for a normal completed diagnostic: accepted trajectories divided by trainer launch-to-exit wall, with startup/export/report costs listed. For a killed run report launch-to-stop completed-trajectory throughput separately; do not count partial trajectories as accepted or call it a completed-run result.
- Per-batch compute throughput: batch accepted delta / batch begin-to-end wall. Per-batch persistence throughput: the same delta / batch begin-to-checkpoint end wall. Existing publication-cycle proxy: next batch's accepted delta / successive checkpoint file timestamp interval, only with contiguous verified batch/checkpoint mapping. The first checkpoint has no preceding cycle.
- Aggregate rate uses total accepted / total time, not the arithmetic mean of batch rates. Also report attempted/discarded deltas and any uncommitted work separately.

For each phase report sample count, total, mean, median, p90, p95, p99, min/max, inclusive wall, exclusive wall where valid, CPU time if available, and fraction of batch wall. Define nearest-rank percentiles consistently. With six to eight batches, tail percentiles are descriptive maxima or near-maxima, not stable population P99 estimates. The qualification cohort P99 remains its separate unchanged calculation. Show per-batch phase bars and scatter phase time versus live bytes, newly admitted states/rows, run count, cache misses, and compaction volume. Report cold batch and later matched batches separately; do not discard outliers silently.

### Step 8: validate the measurement implementation before any run

After implementation approval, apply `cpp-worker` for C++ changes, `cpp-unit-tests` for focused regression coverage, `cpp-code-review` for fresh C++ review, and `cmake-maintenance` before any CMake edits/configuration work. Use the required project build wrapper only after explicit execution approval. No CMake edits should be necessary merely to enable the existing targets.

Review/validate in this order:

1. Schema and boundary review: durations nonnegative, parent nesting coherent, counts monotonic, partial phases censored, generation joins exact, telemetry opt-in disabled by default.
2. Offline fixture checks using preserved evidence and small synthetic event files: recover all six checkpoints/five cycles and the original P99 stop; handle partial last line, absent final report, generation mismatch, PID reuse, counter reset, missing phase, zero-byte denominators, and overlapping phases.
3. Gate parity checks: existing monitor tests plus focused checks for the diagnostic cap/deadline and collector failure. Prove memory/disk/P99/integrity stops are unchanged and cannot be suppressed by collector errors. Keep original qualification acceptance unchanged.
4. Build appropriate affected targets through the project workflow; inspect the selected paths and build metadata. Confirm the ordinary binary has no active Tracy instrumentation.
5. Authorized one-batch smoke: inspect data volume, timer reconciliation, collector CPU/I/O, trace connection and shutdown, and nonblocking live-file reads. This is a separate prerequisite to the two-run budget, not something executed during planning.
6. Compare deterministic outcomes for matched prefixes where possible: accepted/discarded counts, model identity, committed generation and content/payload fingerprints. Do not compare checkpoint bytes blindly when path/config identities differ. Any unexplained divergence invalidates the comparison.

## 5. Proposed tool commands

These are future commands for review, not an execution transcript. The proposed collectors/orchestrator/analyzer do not exist yet. Resolve paths, privileges, local counter names and installed tool versions before executing. Do not use the ordinary RAM capture wrapper as an F1 run command.

Read-only tool discovery during the implementation preflight:

```powershell
Get-Command wpr.exe, Get-Counter, Export-Counter -ErrorAction SilentlyContinue
wpr.exe -profiles
Get-Counter -ListSet PhysicalDisk
& .\build-tracy-capture\RelWithDebInfo\tracy-capture.exe -V
```

For matched Debug Tracy targets, the future configuration should explicitly set `TEXASSOLVER_BUILD_TRACY_DIAGNOSTICS=ON`, `TEXASSOLVER_TRACY_ON_DEMAND=ON`, and `TEXASSOLVER_TRACY_{SAMPLING,CALLSTACKS,LOCKS,MEMORY}=OFF`. Use the same toolchain/settings as the baseline and build `texas_multiway_train_tracy` in Debug. Do not use `scripts/build_multiway_tracy.ps1 -Configure` unchanged for the low-overhead trace, because it enables allocation events. A separate RelWithDebInfo experiment requires both baseline and Tracy variants and cannot be compared directly to the historical Debug gate as an overhead result.

Proposed orchestrator interface, to implement and review before use:

```powershell
# NOT IMPLEMENTED. Each invocation owns a fresh store and all collector processes.
& .\scripts\run\run_f1_measurement.ps1 -RunId 'f1_measure_A' `
    -SourceConfigPath '.\configs\multiway\f1_checkpoint_qualification_50k_v1.cfg' `
    -TrainerPath '.\build\Debug\texas_multiway_train.exe' `
    -MaximumBatches 8 -MaximumSeconds 900 -ResourceIntervalMilliseconds 1000

& .\scripts\run\run_f1_measurement.ps1 -RunId 'f1_measure_B' `
    -SourceConfigPath '.\configs\multiway\f1_checkpoint_qualification_50k_v1.cfg' `
    -TrainerPath '<verified matching Debug texas_multiway_train_tracy.exe>' `
    -MaximumBatches 8 -MaximumSeconds 900 -ResourceIntervalMilliseconds 1000 `
    -TracyCapturePath '.\build-tracy-capture\RelWithDebInfo\tracy-capture.exe'
```

The adapter must preserve the runner's targeted-coverage/disk-amplification flags and progress/memory/speed settings, use helpers rather than bypassing stops, attach collectors to its owned process, and never change the original 50K preparation hashes. Start background helpers with `Start-Process -WindowStyle Hidden`. Ensure deadline monitoring is independent of expensive disk scanning or trace finalization.

Underlying bounded Tracy collector example; the orchestrator should start/stop it, record connection times, and retain partial capture at a gate stop:

```powershell
# $traceFile is a fresh absolute path owned by this measurement run.
& .\build-tracy-capture\RelWithDebInfo\tracy-capture.exe `
    -o $traceFile -a 127.0.0.1 -p 8086 -s 900
```

Do not force-overwrite old traces. Collector loss/timeout must never leave an unmonitored trainer running. Reuse the established daemon shutdown approach where it better preserves traces on trainer termination, but retain the independent 15-minute workload cap. `run_multiway_tracy_training_capture.ps1` caps `CaptureSeconds` at 300, so its default interface cannot directly capture the full proposed 900-second prefix.

Example device counters, after `$diskInstance` and fresh `$counterFile` are resolved by the orchestrator:

```powershell
$diskCounters = @(
    "\PhysicalDisk($diskInstance)\Disk Read Bytes/sec",
    "\PhysicalDisk($diskInstance)\Disk Write Bytes/sec",
    "\PhysicalDisk($diskInstance)\Disk Reads/sec",
    "\PhysicalDisk($diskInstance)\Disk Writes/sec",
    "\PhysicalDisk($diskInstance)\Avg. Disk sec/Read",
    "\PhysicalDisk($diskInstance)\Avg. Disk sec/Write",
    "\PhysicalDisk($diskInstance)\Current Disk Queue Length"
)
Get-Counter -Counter $diskCounters -SampleInterval 1 -MaxSamples 910 |
    Export-Counter -Path $counterFile -FileFormat BLG
```

Run that bounded counter pipeline in a separately owned helper. The 910-sample bound includes the optional drain period; stop earlier after trainer exit plus drain. Validate sample statuses and actual timestamps. Device counters include other users of that device. Resolve localized names on non-English Windows instead of silently dropping counters.

Conditional WPR commands from the reviewed installed profile list:

```powershell
wpr.exe -status
# Start only when no unrelated recording would be affected.
wpr.exe -start GeneralProfile -filemode
# Trigger before batch 5, then stop after 120 seconds or earlier on gate/exit.
wpr.exe -stop $etlFile
```

Verify that the selected installed profile includes the required CPU scheduling, disk and file I/O events; otherwise define/review a narrow WPR profile first. Record privilege failures as missing measurement. Do not cancel another recording. Record trace output location/size; use a separate device if available. Analyze with WPA by owned PID/start time, store paths, thread, and batch window. See Microsoft's [WPR command reference](https://learn.microsoft.com/en-us/windows-hardware/test/wpt/wpr-command-line-options) and [resource-based recording guide](https://learn.microsoft.com/en-us/windows-hardware/test/wpt/recording-for-resource-based-analysis).

Offline output commands, once the proposed analyzer is implemented and Tracy CSV has been exported using the bundled tool's verified options:

```powershell
& .\scripts\analyze\analyze_multiway_tracy_zones.ps1 `
    -CsvPath $tracyCsv -NamePrefix 'mw.' -Top 40 -OutputPath $zoneSummary
& .\scripts\codex_powershell.ps1 python `
    scripts/python/analyze_f1_measurements.py --run-directory $measurementDirectory
```

The existing zone analyzer summarizes aggregate totals/counts. It cannot alone produce per-batch distributions or exclusive critical-path time; use event-level records or Tracy timeline inspection for those outputs.

## 6. Sampling and overhead budget

All overhead figures below are initial engineering budgets to validate, not measured claims.

| Measurement | Cadence/window | Expected cost and acceptance target |
|---|---|---|
| Boundary timers and event records | Every batch/phase/checkpoint; buffered flush at safe boundaries | Low for coarse phases; target <1% wall overhead and no inner-loop formatting. |
| Native process CPU/memory/I/O | 1 Hz plus coarse boundary memory samples | Low; target <1% one-core CPU for collector. Record actual missed samples and sample cost. |
| Existing memory gate | Existing ~250 ms loop, ~1 Hz logs | Preserve cadence/semantics; measure actual loop delays. |
| Stable store scans | Existing async cadence and checkpoint scans | Potentially substantial metadata I/O and process/job startup cost; measure rather than assume negligible. No additional recursive periodic scanner. |
| Disk/device counters | 1 Hz; volume free space 5 s | Low expected; aim for all low-rate collection combined <=2% matched wall cost. |
| Tracy coarse zones | Full bounded prefix; on-demand connected | Target <=5% matched wall cost; dense existing zones can exceed this substantially. Record collector memory, event count, trace size and gaps. |
| WPR CPU/disk/file I/O | One 120 s window, conditional | Budget 5-10% initially, potentially higher for dense file events. Report separately from baseline performance. |
| Allocation events, all callstacks, lock tracing | Disabled initially | Potentially high; require separate scoped experiment if later needed. |

Measure slowdown as `(B_time/A_time - 1)` for matched completed batches and phase windows, also comparing accepted counts and data sizes. Compare A with preserved evidence only descriptively because historical cache/host conditions differ. Use collector CPU/I/O and internal monitor timers to help explain observer cost. If B crosses P99 sooner, do not weaken the gate; compare only common completed prefixes, mark possible instrumentation perturbation and reduce trace density in a separately authorized attempt. A missing low-overhead control prevents a numeric overhead claim.

Do not perform extra runs automatically to hit an overhead target. Do not stretch sampling intervals of the existing gate monitor. Any later reduction applies only to optional collectors, with lost temporal resolution documented.

## 7. How results identify the next investigation

| Observation in matched batches | Supported interpretation | Next bounded question |
|---|---|---|
| Worker wall and CPU both rise with node/leaf counts; disk wait stays small | More traversal work per trajectory or higher CPU cost per node | Normalize CPU ns per node/leaf and inspect the largest exclusive worker zones. |
| Admission wall/CPU grows with catalog size, run checks or admitted objects | Admission/index/identity work is scaling poorly | Separate states/rows and cache lookup from publication; normalize per admitted item. |
| Read ns rises, CPU falls relative to wall, ETW shows read waits/latency and cache misses | Storage lookup misses or I/O latency likely limits progress | Attribute reads to catalog/rows/pages; distinguish many tiny reads from bandwidth saturation. |
| Read wall/CPU rises but device reads stay low | Cached reads, file open/index search, decoding or CPU overhead | Inspect file-operation count and CPU stacks; do not call it disk saturation. |
| Compaction overlaps slow phases and bytes/flushes spike | Compaction or synchronous durability contributes | Separate compaction CPU, read/write time and flush latency from ordinary updates. |
| Checkpoint-inclusive rate drops while checkpoint-exclusive rate is steady | Checkpoint path or its preceding persistence work contributes | Check external manifest/lease/flush/publication spans and batch commits separately. |
| Checkpoint API remains ~50 ms but batches take tens of seconds | Manifest writing alone cannot explain most of elapsed time | Prioritize traversal/admission/read paths, not checkpoint serialization optimization. |
| Host CPU appears low while one training thread stays busy | Single-worker serial work can be limiting | Report core equivalents and critical thread phases before proposing more workers. |
| Private commit grows with admitted data; working set also tracks bucket/file residency | Separate private model growth from file-backed residency | Compare per-row/state private growth, hard faults, and mapping information if needed. |
| Long gaps align with stable scans or collector I/O and disappear with lighter tracing | Observer perturbation is plausible | Quantify observer time and isolate scan/device contention before a solver change. |
| Large write bytes with modest net store growth | Rewrite/WAL/compaction amplification, not just space growth | Use byte-category denominators and path-attributed I/O to locate amplification. |

Correlations nominate causes; they do not establish a cache-size, compaction, worker-count, or algorithm fix. Any optimization needs a separate one-variable controlled comparison with the same gates and equivalent deterministic work. Do not change durability or checkpoint frequency to make the qualification pass.

## 8. Review and completion criteria

The measurement implementation is ready for a bounded execution review when its diff provides the optional event schema, external checkpoint phase coverage, provenance/clock joins, resource collector, gate-preserving diagnostic orchestrator, offline analyzer, and focused validation evidence. Execution still requires explicit authorization.

The measurement report is complete when it includes:

- Exact input/build/tool identities, launch/capture bounds, gate outcome, stop reason, counts and missing/censored intervals.
- Overall and per-batch accepted trajectories/sec with explicit denominators and cold/startup/checkpoint/completion costs.
- Phase totals and distributions, inclusive/exclusive distinctions, nesting and unaccounted residual.
- Tracy CPU/phase evidence, process CPU core equivalents, and WPR attribution if collected.
- Working-set/private-commit timelines, peak definitions, available-memory minimum, collector memory and sampling limitations.
- Disk rates/latency/queue, free space/footprint, all separately defined amplification ratios and profiler I/O contamination.
- Ranked bottleneck evidence, unresolved alternatives, and one bounded follow-up proposal if necessary.

A diagnostic prefix can identify a bottleneck while failing qualification. The original 50K profile remains unqualified until a separate unchanged 50-batch run and its required checkpoint-only resume satisfy all documented gates. No result here authorizes 50M or a larger workload.
