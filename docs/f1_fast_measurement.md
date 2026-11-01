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

## Give an AI the results

Provide `handoff.zip` and `summary.md` from the printed results directory. The zip contains provenance, summaries, per-batch/resource CSVs, journal, monitor, and stdout/stderr. It excludes the store, bucket artifact, policy/checkpoint payloads, and large traces. Keep the full local directory as raw evidence.

## Interpret the result

Read stop class/reason, elapsed time, completed batch count, and accepted work first. A short prefix may contain only a few batches and cannot establish a 50K trend or qualification. Batch one is cold-start work. Existing journal elapsed time is since the prior batch callback, not an exclusive traversal interval. Worker, admission, merge, storage counters can overlap. Small-sample percentiles are descriptive and do not establish population P99. Disk amplification is reported only by stable store-space observations; process I/O is not physical disk traffic.

With the ordinary binary, batch/checkpoint JSONL counters, storage generation, worker/admission/merge/commit and read/compaction counters, checkpoint duration, and existing hard gates are available. Startup phase, accepted/attempted/discarded per-batch journal counts, exact batch start/end, exclusive phase attribution, detailed ExternalCompactInt32 checkpoint phases, and monotonic clock correlation require a separate rebuild with new C++ instrumentation. The measurement command never builds. The Python monitor uses native Windows process APIs or Linux `/proc` counters; Linux private commit uses `VmData` as its process-level committed-memory proxy.

## Optional Tracy capture

Tracy mode requires matching RelWithDebInfo trainer, `tracy-capture`, and `tracy-csvexport` binaries from the vendored Tracy 0.14.1 source. Rebuild `tracy-capture` with the command below so its successful connection marker is flushed immediately for the orchestrator. It captures the F1 ExternalCompactInt32 workload. It does not substitute the RAM training profile. Tracy sampling, callstacks, and allocation events are disabled. The capture starts before the trainer and allows up to 60 seconds for startup and connection. This wait is inside the absolute trainer deadline. The trace stays local, and capture shutdown is bounded to about 30 seconds after trainer exit. The AI handoff contains a compact inclusive/exclusive zone CSV, not the binary trace.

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
