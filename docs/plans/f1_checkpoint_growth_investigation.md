# F1 checkpoint duration growth: investigation and validation plan

This plan began as a read-only review of saved prefixes. The prioritized diagnostic work was completed on 2026-11-01; the current results and remaining limits are recorded below.

## Completed bounded diagnostic (2026-11-01)

- Rebuilt the diagnostic trainer (`5B92F21DA5E184A250CC76A3A8410983ED44B744C1EA4306941780A6FF9B9294`) against input SHA-256 `DE2ABD40B3F775484F59086E15B6884BB70FADA199F30C450A8E56F367EAFDC7`. Command: `python .\scripts\python\run_f1_measurement.py --trainer .\build-f1\examples\RelWithDebInfo\texas_multiway_train.exe --seconds 300 --batch-cap 20 --profile-external-row-lookup-detail --run-id f1_measurement_growth_diag_20261101_212600`.
- Run `tmp/f1_measurement_growth_diag_20261101_212600` completed 12 batches (12,000 scheduled, attempted, and accepted; zero discarded) in 78.97 seconds. The unchanged P99 hard gate stopped it because the third cohort lower bound increased. It did not reach the 20-batch cap or 300-second deadline. The measurement is diagnostic, not a 50K qualification.
- A preliminary run, `tmp/f1_measurement_growth_diag_20261101_211923`, completed 15 batches and also stopped at the existing P99 gate. It is preserved, but excluded from these results because review afterward found phase-clock reads when compaction detail was disabled. Those reads are now gated by the option, and the measurement above uses the rebuilt source.

### Reconstructed layouts and history limits

The new journal records per-batch run counts; compaction events record exact catalog input and output generations. At batches 1, 3, 10, and 12 the catalog/rows/pages run counts were respectively `3/2/1`, `2/4/3`, `3/2/4`, and `2/4/3`. The final `CURRENT` manifests and checkpoint pins agree:

| Component | Final active runs (generation: records) |
| --- | --- |
| Catalog | `1:1`, `32:798200` |
| Rows | `1:9`, `14:272730`, `15:26391`, `16:28984` |
| Pages | `1:7016`, `14:74364`, `15:8982` |

Catalog generations 28, 29, and 30 are still present in the final directory but are not referenced by its final manifest or pin. They are retained remnants, not active runs; the snapshot does not establish the earlier pin state that kept them. Earlier saved 12-batch and 15-batch artifacts also preserve final manifests and pins. Their final active layouts can be reconstructed (the 12-batch layout matches the table above; the 15-batch catalog is `1:1`, `36:1005575`, rows are `1:9`, `18:357121`, `19:26373`, `20:26832`, and pages are `1:7016`, `18:98007`, `19:8479`). The old journals do not preserve per-compaction input generations or intermediate manifests, so their exact historical layouts cannot be recovered from surviving files alone.

### Equal-work lookup composition

The first three and last three completed batches each contain 3,000 accepted trajectories. Counts below are summed over those equal-work windows (`1–3` versus `10–12`):

| Metric | Batches 1–3 | Batches 10–12 |
| --- | ---: | ---: |
| Row lookups | 401,191 | 407,232 |
| Scalar calls / cache hits / misses | 210,267 / 86,062 / 124,205 | 246,478 / 130,771 / 115,707 |
| Bulk keys / cache hits / misses | 190,924 / 136,024 / 54,900 | 160,754 / 118,526 / 42,228 |
| Combined row run checks | 332,280 | 415,343 |
| Scalar index opens / reads | 195,238 / 2,302,654 | 267,895 / 3,878,083 |
| Scalar index reads per open | 11.79 | 14.48 |
| Scalar range skips / data reads | 26,950 / 28,043 | 22,542 / 35,288 |
| Bulk run checks / range skips | 110,092 / 16,769 | 124,906 / 12,860 |
| Bulk index chunks / bytes / key comparisons / entries advanced | 56 / 1,534,592 / 378,418 / 191,772 | 414 / 13,113,696 / 1,863,132 / 1,639,040 |

Scalar detail shows a shift from runs with 16,385–262,144 records to runs above 262,144. In batches 10–12, the above-262,144 bin accounts for 72,695 scalar index opens and 1,386,849 reads (19.08 reads/open); the 16,385–262,144 bin accounts for 137,320 opens and 2,249,967 reads (16.39 reads/open). The first three batches had no searches in the largest bin. Bulk misses fell from 54,900 to 42,228, while bulk index advancement rose from 191,772 to 1,639,040 entries. All 42,228 uncached bulk searches in batches 10–12 missed; bulk performed no data reads. Scalar and bulk query counts are separate and sum to the row lookup total.

### Catalog compaction lineage and costs

Seven events were captured with no event-history loss. Batch 1 compacted `11,12,13,14 → 15`, then `8,9,10,15 → 16`, then `7,16 → 17`; each later event reused its prior output. Batch 3 compacted `6,17,18,19 → 20`; batch 6 compacted `20,21,22,23 → 24`; batch 9 compacted `24,25,26,27 → 28`; batch 12 compacted `28,29,30,31 → 32`.

| Batch | Input records | Accounted read bytes | Output bytes | Select / preflight / merge-write / publish-reclaim |
| ---: | ---: | ---: | ---: | --- |
| 3 | 220,627 | 89,353,935 | 87,588,919 | 0.63 / 7.44 / 368.22 / 103.13 ms |
| 12 | 798,200 | 323,271,000 | 316,885,400 | 0.64 / 25.14 / 1,333.23 / 347.63 ms |

Batch 12 has 3.62 times the batch 3 input records and accounted bytes. Each event's input and output record counts are equal, so these compactions found no duplicate keys to remove. Accounted read bytes equal input data plus two index passes: the merge pass and disk-amplification preflight pass. They do not represent physical device traffic. The merge-write and publish/reclaim phase timings are diagnostic scopes; they overlap broader compaction, merge, and storage timers and must not be added to those totals.

### Timing interpretation and candidate decision

For the same equal-work windows, scalar index-search time increased from 2.49 to 4.51 seconds; index-open time from 1.69 to 2.26 seconds; data-open/read time from 0.32 to 0.44 seconds; and inclusive row `read_ns` from 5.33 to 8.33 seconds. These are instrumented diagnostic timings. The inclusive row read scope contains lower-level work, the lookup-inclusive timer was disabled, and coordinator dispatch/wait overlaps worker activity. Do not add these scopes as exclusive wall time or compare them directly with uninstrumented runs.

The evidence supports a bounded prototype candidate for catalog tiered compaction: the prior output is selected at every recorded later compaction, and input bytes and merge-write time grow with accumulated records. A separate large-run scalar index-search candidate is also supported by the new size-bin read counts. Neither change is implemented here. Validate one candidate at a time for deterministic newest-wins behavior, checkpoint reopen compatibility, rollback, disk accounting, fan-in and all existing hard gates; then use a fixed-work, non-Tracy, profile-off ABBA comparison and a separate detailed run to check the predicted work reduction. The measured work supports prototyping, not a production speedup claim or a choice between the two designs.

## Preserved evidence and initial analysis

This is a read-only investigation except for this requested plan. No build, test, solver job, benchmark, hard-gate change, artifact deletion, or source/configuration change was made. The saved prefixes are nonqualifying and do not establish a 50K trend. References below are relative to the repository root.

- Procedure and counter definitions: [f1_fast_measurement.md](../f1_fast_measurement.md). Eight matched `tmp/f1_measurement_rowdetail_new_{A1,B1,B2,A2,A3,B3,B4,A4}` runs have the same recorded trainer SHA-256 (`B84322103F634C24CC99346A9B96CD5F3D160CB37C3C684D3A1AD0612C6D1972`) and input SHA-256 (`DE2ABD40B3F775484F59086E15B6884BB70FADA199F30C450A8E56F367EAFDC7`). A has detail off; B has detail on. All report the P99 hard gate; B2 and A4 completed 15 batches, the others 12. First 12 match in scheduled, attempted, accepted, discarded, generation, committed batch, catalog compaction counts/bytes, row lookups and run checks. Each batch has 1,000 accepted and no discarded trajectories. The cache-comparison baselines and earlier `tmp/f1_measurement_lookup_diag_20261101_170808` are separate runs; they are not the same executable comparison as the new detail experiment.
- Four B-run means, batches 1–3 versus 10–12: all row-store lookups 133,730 → 135,744; all row run checks 110,760 → 138,448; scalar detail calls 70,089 → 82,159; scalar index opens 65,079 → 89,298; index reads 767,551 → 1,292,694; range skips 8,983 → 7,514; data reads 9,348 → 11,763. Search 0.836 → 1.513 s, index open 0.551 → 0.743 s, data read 0.031 → 0.048 s, and broader row miss-path `rows_read_ns` 1.766 → 2.774 s. Index reads per open are 11.79 → 14.48. Overall row cache misses fall 59,702 → 52,645 and negative cache hits fall 51,007 → 39,599. Scalar detail calls and broader lookups are different scopes; their counts must not be substituted for one another.
- Catalog batch 3: one compaction accounts for 89,353,935 read bytes, 0.450–0.485 s across the eight runs. Batch 12: one compaction accounts for 323,271,000 bytes, 1.678–2.279 s. This is 3.62 times the accounted read bytes. Accounted bytes are calculated, not physical device I/O. Batch-end row run counts are four and catalog counts two at both batch 3 and 12; this does not capture intermediate layouts or individual compaction inputs.
- The earlier lookup-clock diagnostic has matching row lookup and run-check means in these windows; its inclusive lookup timer is 1.876 → 2.921 s. It adds instrumentation, so its elapsed time is not comparable to uninstrumented runs. In the separate cache comparison, batch 3/12 row run checks are 287,801/274,550 with negative cache off versus 157,016/154,320 on. This establishes less probing in those paired counts with caching enabled, not a causal timing estimate for this later experiment.
- Matched ABBA timing did not resolve a reliable positive detail-instrumentation overhead. Checkpoint cycle, batch callback, worker, admission, merge, lookup, compaction, and storage timings overlap; do not sum them or attribute the entire checkpoint-cycle change to these counters. The saved data does not isolate checkpoint publication subphases or physical disk traffic.

## Mechanism and limits

1. Append writes ordered keys to paired `.idx` (8-byte keys) and `.dat` (key and payload) runs, appends generation metadata and stores each run's minimum and maximum key ([record store](../../src/solver/multiway/engine/multiway_external_record_store.cpp#L342)). The target segment size limits records per chunk ([record store](../../src/solver/multiway/engine/multiway_external_record_store.cpp#L257)).
2. Scalar lookup uses a direct-mapped positive/negative cache, optionally an export-session membership filter, then checks runs newest first. Min/max excludes keys outside the interval; it cannot exclude absent keys inside it. Run checks include range-skipped runs and stop at the newest hit, or count all runs on a miss ([lookup](../../src/solver/multiway/engine/multiway_external_record_store.cpp#L445)). The observed detail membership misses are zero; that is not evidence of a normal per-run membership filter. Range overlap, cache collision, hit/miss composition, and transient run count can all affect probing; the saved aggregates do not apportion them.
3. Each surviving run opens its index and executes lower-bound binary search using a separate seek and 8-byte read per step plus a final candidate read, then opens and reads data only on a match ([index search](../../src/solver/multiway/engine/multiway_external_record_store.cpp#L979)). The new size bins show that searches of runs above 262,144 records used 19.08 index reads per open in batches 10–12, versus 16.39 for the 16,385–262,144 bin. The prior journals could not make this attribution. Key distribution and the precise share of elapsed time caused by index reads remain uncertain; instrumented index-search timers are not ordinary performance comparisons.
4. With disk amplification enabled, compaction is invoked at pre-page and commit boundaries ([training storage](../../src/solver/multiway/engine/multiway_external_training_storage.cpp#L150)). Fan-in is four in the measured configuration. Batch-generated suffix runs are merged until one remains; if total runs exceed fan-in, the newest fan-in are merged, retaining input runs for rollback ([compaction policy](../../src/solver/multiway/engine/multiway_external_compaction.cpp#L11), [selection](../../src/solver/multiway/engine/multiway_external_compaction.cpp#L142)). The new event lineage confirms the prior output is selected again at every recorded later catalog compaction. This demonstrates accumulated-output rewriting in the measured run; it does not establish that a different policy improves total training time or preserves rollback and disk bounds.
5. Compaction reads all selected index/data records, merges by key with newest generation winning, and writes a new index and data run ([merge](../../src/solver/multiway/engine/multiway_external_compaction.cpp#L295)). With the amplification limit active it first scans indexes to count distinct keys and rewinds them ([preflight](../../src/solver/multiway/engine/multiway_external_compaction.cpp#L181)); accounting adds one extra index pass ([accounting](../../src/solver/multiway/engine/multiway_external_compaction.cpp#L400)). Publication also hashes the output and publishes the manifest, and the compaction timer includes this work. The new diagnostic supplies input identities, record counts, and phase timings for its seven catalog events; the previous ABBA journals still lack those details. The batch 3 to 12 accounted-byte increase tracks the record-count increase. Physical device traffic and policy-level effects on total training time remain unknown.

## Prioritized steps

1. **Reconstruct saved layouts without mutation.** Completed for surviving final manifests, pins, batch run counts, and new compaction event lineage. Exact intermediate generation sets from older runs remain unavailable; do not infer them from file names. The new run reports accounted bytes including the extra preflight index pass and compares batches 3 and 12 by input records and bytes.
2. **Resolve lookup composition before choosing a fix.** Completed with optional scalar/bulk counters, four run-size bins, and bulk chunk/comparison/advance counters. A matched on/off ABBA run was not needed for this work-attribution result: the diagnostic timings are explicitly not used as an uninstrumented performance comparison. A future performance claim still requires profile-off ABBA runs.
3. **Resolve compaction cost.** Completed for the new run with bounded per-event generation lineage, record and byte counts, previous-output reuse, and selection/preflight/merge-write/publish-reclaim timings. Key ranges and physical device traffic remain unavailable.
4. **Validate candidates only after attribution.** The size-bin reads justify prototyping a large-run scalar index-search layout. Reused catalog outputs and rising merge-write time justify prototyping a tiered compaction policy. No preferred change is selected because the tradeoffs differ: a search layout changes memory and read behavior; compaction changes fan-in, rollback retention, and lookup run counts. A per-run membership filter remains unsupported without evidence that its build and memory costs beat the measured in-range misses. Persistent open handles or buffering require separate evidence on open/read cost and file lifecycle. Avoid assuming negative-cache changes help: their saved comparison points in the opposite direction for run checks.
5. **For any proposed implementation**, compare fixed-work, equal-prefix, same-machine, non-Tracy ABBA runs against a baseline with all profiling off, then separate bounded instrumentation runs for the predicted counters. Preserve seed, schedule, cache/capacity settings, checkpoint compatibility, deterministic newest-wins results, and all memory, disk, manifest and P99 stops. Stop on the existing gate; never extend the prefix by relaxing it. Report batch one separately, matched checkpoint cycles and distributions, work counts, run layout, stage scopes, compaction bytes, peak memory and disk, and uncertainty. Do not claim a win unless the predicted work and ordinary elapsed time improve consistently without regressions.
6. **Correctness before performance comparison:** once explicitly authorized for implementation and execution, use the focused configure/build/CTest and Python commands in [the existing procedure](../f1_fast_measurement.md#comparing-negative-row-caching). Extend focused external-storage coverage for newest-generation wins, in-range misses, collisions, publication/invalidation, duplicate keys, compaction/rollback, disk bounds, recovery and old checkpoint reopen, as relevant to the actual candidate. Verify deterministic outputs and checkpoint round trips. Add tests only for behavior changed. Follow the existing tests in [test_multiway_external_storage.cpp](../../tests/test_multiway_external_storage.cpp#L221).

For future human-run evidence reanalysis, the documented analyzer command is:

```powershell
& .\scripts\codex_powershell.ps1 python .\scripts\python\analyze_f1_measurements.py --run-dir '.\tmp\f1_measurement_YYYYMMDD_HHMMSS'
```

The completed diagnostic used the user's authorization for the fresh-ID bounded run. Any further measurement or performance comparison should use a fresh ID and the commands in [the measurement procedure](../f1_fast_measurement.md#comparing-negative-row-caching). Do not invent commands for counters that do not exist.
