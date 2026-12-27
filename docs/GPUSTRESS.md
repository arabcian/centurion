# centurion-gpustress — specification

Health → Curve stability → **GPU test**: a vendor-neutral Vulkan tool that checks whether a GPU core
curve (undervolt / overclock) or a VRAM clock offset is stable, by doing work whose correct result is
known and counting every wrong bit. It sits next to the existing Memory test (`gui/src/memtest.*`,
`gui/src/memtestbox.*`) and follows the same shape.

Extensions: [GPUSTRESS_VULKAN_PLAN_2026-12-25_TR.md](GPUSTRESS_VULKAN_PLAN_2026-12-25_TR.md). Its phase 1 (A1, A2, A3, K1) is
implemented and described here; the later phases are a proposal.

## 0. Ground rules for the implementer

- **Clean-room.** Write this from this document only. Do not read, copy or translate the source of any
  existing GPU memory tester or GPU stress tool. If something here is unclear, choose and document the
  choice in the code; do not go and look at how another tool does it.
- License: `GPL-3.0-or-later` like the rest of the workspace. Every new dependency must be
  GPLv3-compatible (MIT, Apache-2.0, BSD, zlib). Planned: `ash` (MIT OR Apache-2.0), `naga`
  (MIT OR Apache-2.0, build-dependency only), `serde_json`, `libc` (already used).
- Runs **as the user**, never via pkexec. No root, no sysfs writes. It does not touch clocks or curves;
  it only loads the GPU while the user's curve is in effect.
- Match the repo: small, plain code; no abstractions for one use; comments state *why*.

## 1. Layout

- New crate `crates/centurion-gpustress` (own crate so the helpers do not link Vulkan), one binary
  `centurion-gpustress`. Add it to the workspace members and to `packaging/install-files.sh`
  plus the Arch / Fedora / Gentoo packaging next to `centurion-cooltest`.
- Vulkan is loaded at run time (`ash::Entry::load()`), so building needs no Vulkan SDK and a machine
  without `libvulkan.so.1` gets a clean `init_failed` instead of a link error.
- Shaders are WGSL files in `crates/centurion-gpustress/shaders/`, compiled to SPIR-V in `build.rs`
  with `naga` and embedded with `include_bytes!(concat!(env!("OUT_DIR"), …))`. No external shader
  compiler, offline/vendored distro builds keep working, and the shader source is what is shipped.
  Only 32-bit integer and f32 operations; no extensions beyond Vulkan 1.1 core.
- GUI: `gui/src/gpustress.{h,cpp}` (logic, no widgets, unit-tested in `gui/tests/gpustress_test.cpp`)
  and `gui/src/gpustressbox.{h,cpp}` (the box on the Curve stability page), wired like `MemTestBox`.

## 2. Command line

```
centurion-gpustress list
centurion-gpustress vram --device <pci> --percent <10..95> --seconds <s>
centurion-gpustress core --device <pci> --seconds <s> [--load mix|classic|exact|droop|step]
centurion-gpustress wait --device <pci>
```

- `--load` chooses the work of the core test: `mix` (§5d, the default) or one load alone: `classic` (§5), `exact` (§5a),
  `droop` (§5b), `step` (§5c). The GUI and the Intel undervolt search do not pass it, so they run the mix. `vram` does not take it.

- `<pci>` is the PCI address as in sysfs, e.g. `0000:01:00.0`. Devices are matched through
  `VK_EXT_pci_bus_info`; when a driver lacks it, by `vendorID`/`deviceID` against
  `/sys/bus/pci/devices/<pci>/{vendor,device}`, and only if that match is unique.
  Laptops have two GPUs (iGPU + dGPU): never pick "the first device" implicitly.
- `list` prints one JSON array: `[{"pci","name","vendor_id","device_id","type":"discrete|integrated|other","vram_mib","driver"}]`.
  CPU implementations (llvmpipe / lavapipe) are listed with `"type":"cpu"` so tests can use them; the GUI hides them.
- `--seconds` is the test time after start-up. The tool ends itself at the deadline (finishing the
  current pass is not required; no new submission after it, and those in flight are waited for and counted).
- SIGTERM / SIGINT: submit nothing more, finish what is in flight (well under a second), print the `end` line with `"status":"stopped"`.

## 2a. `wait`: how long a program waits for the GPU

Not a stability test: `centurion-calibrate` measures the row *NVIDIA GPU IRQ CPU affinity* with it. The process opens the device
and prints `{"ev":"ready"}`. For every line on stdin it sends short pieces of work (about 0.5 ms each) one after another for 0.3 s and prints
`{"ev":"wait","us":U,"waits":N}`: the mean time from sending to being back, less the time the GPU worked by its own timestamps, as the
median over blocks of 16. What is left is the submission, the interrupt and the wake-up. The end of stdin ends it (exit code 0); an
error is one line `{"ev":"error","msg":"…"}`, then code 2 (the GPU failed) or 3 (no device, no timestamps).

## 3. Output (stdout, one JSON object per line, flushed per line)

- A phase event carries phase=active or phase=setup. GUI telemetry excludes initial and repeated setup and the first five seconds after an active transition. Old helpers without phase events have no such verified measurement window.
- Core end includes coverage_complete and per-load host_s (host-measured submission time) separately from gpu_s. Missing coverage cannot produce pass.
- Classic sizes the full checked submission including its comparison and also times the reference; after an overrun it starts remeasurement with fewer iterations.


```
{"ev":"start","mode":"vram","pci":"…","name":"…","driver":"…","bytes":N,"chunks":K}
{"ev":"progress","t":12.0,"passes":40,"bytes_checked":N,"errors":0}       ← at most once per second
{"ev":"error","t":…,"pass":P,"pattern":"addr|walk1|walk0|solid|random|core|exact|exact_cpu|droop|droop_cpu|step|step_cpu","word":W,"expected":X,"actual":Y}
{"ev":"end","status":"pass|fail|stopped|device_lost|init_failed","t":…,"passes":P,"errors":E,"msg":"…","gpu_busy_pct":99.1,"submit_ms_max":104.2,"timing":"gpu","timing_invalid":0}
```

- Fields are only ever added. `start` of the core test also has `"load":"mix|classic|exact|droop|step"` and `"suite":N`.
- `suite` says how much a core test tries: 3 = the mix of §5d, 2 = its first version with only 30 % classic, 1 = not all loads (one load alone, or a mix whose
  droop load found no room for its table). Tools from before the field ran `classic` alone. It goes up when a later mix tries more.
- `start` of the core test has `droop_table_mib`, and `skipped` (`[{"load":"droop","reason":"out_of_memory"}]`) when a load was left out.
- `submit_max_in` in `end` of the core test says what the longest submission was: `{"load":"droop","phase":"test"}`; the phases are
  `test`, `calibration`, `reference` (classic) and `table` (droop). An `error` line found outside `test` has `"phase":"setup"`; its `pass`
  is the one that would have come next.
- A load in `loads` that found errors has `first_error_t` (seconds as `t`) and `first_error_gpu_s` (GPU seconds of that load until then).
- `end` of the core test has `"loads":{"droop":{"passes":P,"errors":E,"gpu_s":S,"submit_ms_max":M},…}`, one entry per load; the errors of its
  calibration runs included. `M` leaves those runs out, so an overall `submit_ms_max` above every `M` was one of them.
- `gpu_busy_pct` (GPU timestamps only) and `submit_ms_max` in `end`: see §3a. `timing` says which clock measured (`gpu` or
  `host`), `timing_invalid` how many submissions could not be timed. They are a measurement, not part of the verdict.
- `end` of a run that a Vulkan error ended has `vk_result` and `reason`: `device_lost`, `timeout` (status `device_lost`, but the driver
  reported no loss) or `vulkan_error`; `too_slow` when even the smallest piece of work takes over 250 ms (`init_failed`).
- `start` of `vram` has `budget_known`: whether the driver told how much memory is free (§4).

- `expected` / `actual` are 32-bit values as `"0x%08x"` strings. For `core` mode `expected` is the
  reference run's value (see §5), not a mathematically known value.
  For the loads with known results, `exact`, `droop` and `step` lines have the integer unit's value as `expected` and the f32 result as `actual`;
  `…_cpu` lines have the end state the CPU computed and the one the GPU reported.
- At most 16 `error` lines per pass and 200 per run; `errors` in `progress` / `end` is the full count.
- Diagnostics go to stderr, never stdout.
- Exit code: 0 pass, 1 errors found, 2 device lost, 3 init failure or bad arguments, 4 stopped.
  `status` and the exit code always agree.

## 3a. Submissions

- **Queue.** Up to three submissions are in flight (`DEPTH`), so the GPU finds the next one waiting while the host reads
  a result. Each has its own command buffer, fence, timestamps and region of the result buffers; parameters are push
  constants. The host touches a region only after that submission's fence. They finish in the order they were sent.
- **Ordering.** Each command buffer starts with a shader write → shader read/write barrier: it covers everything
  submitted to the queue before, so a later submission sees complete data.
- **No timestamps.** Then one submission at a time: the host cannot tell when a waiting one began. A time of zero, an end before
  the start or an unreadable query is no measurement; it never makes the next submission bigger.
- **Occupancy.** A timestamp at the start (written once all earlier work has ended) and one at the end of every submission.
  `gpu_busy_pct` = time inside submissions / time from the first start to the last end; `submit_ms_max` = the longest
  one. Start-up (first calibration and reference) is left out, the recalibration every 60 s is in. It shows gaps between
  submissions, **not** how well the shader units are used inside one.
- **Hung GPU.** A fence not signalled within 10 s is `device_lost` with `reason` `timeout`. That is the tool's own limit; the drivers'
  are separate and differ by driver and kernel version (amdgpu: 2 s for every queue on current kernels, 60 s for
  compute and 10 s for the rest on 6.14; Intel xe: 5 s, and 640 ms to give way to another job), so each submission stays under 250 ms.
- **Atomics.** naga 22 gives `atomicAdd` memory semantics that Vulkan forbids (VUID-StandaloneSpirv-MemorySemantics-10871); `build.rs`
  makes them relaxed. A unit test reads the built modules.
- **What the barriers are checked by.** Unit tests count them at every change of stage and at the start of a submission. The
  validation layer in Ubuntu 24.04 did not report a barrier taken out on purpose, so its silence proves nothing.

## 4. VRAM mode

**Allocation.** Pick the `DEVICE_LOCAL` heap of the device. Free = heap budget minus heap usage from
`VK_EXT_memory_budget` when present, else three quarters of the heap size (said on stderr); target = `percent` of it, but never more
than that minus 256 MiB (the desktop is using that GPU too), and no more allocations than the driver allows. Allocate in chunks of
`min(256 MiB, maxStorageBufferRange, maxMemoryAllocationSize)`; one `VkBuffer` + memory per chunk.
On `VK_ERROR_OUT_OF_DEVICE_MEMORY` stop allocating and test what was obtained; under 64 MiB is
`init_failed` ("could not allocate enough VRAM"). Report the real size in `start`.

**Passes.** One pass = one pattern over all chunks: a *write* dispatch fills every 32-bit word, a
barrier (`SHADER_WRITE` → `SHADER_READ`), then a *check* dispatch recomputes the expected value of
each word, compares, `atomicAdd`s a mismatch counter and stores the first 16 mismatches
(word index as two 32-bit halves, expected, actual) into a small host-visible result buffer. The value of a word depends
only on `(pattern, global word index, pass seed)` — stateless, so the check needs no copy of the data.
Global word index = chunk index × words per chunk + word offset (so neighbouring chunks differ).

Patterns, cycled in this order; `seed` = pass number:
1. `addr`   — `index ^ hash(seed)`: catches address-line faults (two addresses landing on one cell).
2. `walk1`  — `1u << ((index + seed) % 32)`: one set bit walking across bit lanes.
3. `walk0`  — the complement of `walk1`.
4. `solid`  — alternate passes of `0x00000000` and `0xffffffff` written, checked, then the inverse
   written and checked within the same pass (two write/check rounds; catches bits stuck or slow to flip).
5. `random` — `hash(index, seed)` with a 32-bit integer mixing function (e.g. a PCG-style or
   murmur-finaliser-style hash; pick one, write it in both WGSL and Rust).

**Submission size.** One dispatch covers a slice of a chunk, 8 MiB up to the whole chunk; one `vkQueueSubmit` covers as many as
should take 75 ms. The first submission is 8 MiB, one at a time. Fill and verify speeds are measured separately: down at once, up
by halves, and a submission holds at most twice what has fitted before. One over 250 ms starts this over (what was already in flight no longer counts for the size); three in a row of the
smallest size end the test. At most 512 dispatches, 16 passes (each with a result region of its own) and, per
pass, fewer than 2^32 checked words, which its 32-bit counter can hold. A barrier separates each write stage from the check after it
and the other way round; everything is written before anything is checked. Each invocation handles a fixed small number of consecutive words
(e.g. 4 × `u32` per invocation, workgroup size 256); dispatch counts are within `maxComputeWorkGroupCount`.

## 5. Core mode

Goal: keep the shader cores at full clock with long dependent arithmetic and detect any wrong result.

- Output buffer: `invocations × 4` words, `invocations` = 1 Mi (fills any current GPU). Workgroup 256.
- Each invocation runs a loop of `n` iterations over four independent accumulators (ILP), mixing
  f32 FMA and integer ops, e.g. per iteration and per accumulator:
  `f = fma(f, a, b)` with `a` in [0.90, 0.999] and small `b` derived from the invocation id, so values
  stay finite and never reach denormals; `u = (u * 0x9E3779B1u) ^ (u >> 15) ^ bitcast<u32>(f)`.
  At the end write the four `u` values. Exact formula is the implementer's choice; requirements are:
  bounded (no inf/NaN/denormal), every step depends on the previous one, both f32 and integer units used.
- **Reference.** A deterministic shader on correct hardware gives the same bits every time with the
  same pipeline and inputs. So: run the dispatch twice at start; if the two agree, that result is the
  reference. If they disagree, the GPU is already unstable: count the differing words as errors and
  retry up to 3 times to get two agreeing runs; if none agree, `end` with `fail`.
  Every later run is compared word by word with the reference (on the GPU, same counter / first-16
  scheme as §4). Seed changes every 60 s (new reference pair) so a fault tied to one data set is not missed.
- **Calibration.** Start with `n = 1024`, time one dispatch, scale `n` so one dispatch takes ~100 ms;
  50–250 ms is accepted. At most 8 rounds; only an `n` that was timed is used, and none under 250 ms ends the test. Recalibrate when the seed changes (clocks may have settled).

- **Submission.** One submission is a run and its comparison with the reference.

## 5a. Core mode, `--load exact`

Goal: find wrong results without a reference run, so also a fault that repeats the same way every time.

- **Step.** From a 32-bit state: `a = s & 0xfff`, `b = (s >> 12) & 0xfff`, `c = s >> 19`, then `r = u32(f32(a) * f32(b) + f32(c))`.
  The largest value is `4095² + 8191 = 2^24`, so product and sum are whole numbers an f32 holds exactly. Vulkan requires
  correctly rounded f32 add, multiply and conversions, so every conforming GPU gets the same `r`, fused or not.
  Next state: `x = (s ^ r) * 0x9E3779B1; s = x ^ (x >> 15)`, so each step depends on the last.
- **Two chains.** `s` steps with the f32 result, `t` with the same value from the integer unit, both from
  `hash(word ^ hash(seed))`. They are compared at every step; the first step that differs is reported, and one word counts once.
  Because each chain feeds itself, a wrong bit in the mixing shows as well.
- **CPU samples.** Each pass, 16 invocations (64 words), one per 65 536 and at a place that moves with the seed, also write their end
  states, and the host computes the same with integers only. This finds what hits both chains alike, and a sample
  that never arrived. It covers 64 of 4 Mi words, so it is a check of the method more than of every core.
- **Limit.** A compiler that merged the chains would still give right results, so neither check could tell. Every lane of the f32 chain
  therefore has a start value that depends on a push constant, and a test disturbs each lane alone. Which units of a real GPU do the
  work is not measured.
- 1 Mi invocations × 4 words, calibrated as in §5; the calibration's runs are checked too. The seed is the pass number: new data every pass, no reference.
- Not covered: rounding (every result is exact), f16 / f64, and anything the workload does not load. It is a check of
  correctness, not a power virus: much of its arithmetic is integer.

## 5b. Core mode, `--load droop`

Goal: a sudden rise of current, which makes the voltage sag. An undervolt has the least room for that, and a steady load never does it.

- **Shape.** `cycles` times: `burst` steps of §5a, `workgroupBarrier`, `reads` dependent reads of a table meant to be bigger than the caches,
  `workgroupBarrier`. The barriers make a whole workgroup stop and start together. Workgroups are not in step with each other.
- **Sweep.** Each pass has one pair of burst (16, 32 … 8192 steps) and reads (1, 2, 4, 8); 40 passes try them all, in an order that
  jumps. Which period hurts differs from card to card and is **not** known here: the tool claims no resonance.
- **Table.** A power of two of words, up to 256 MiB, at most a quarter of the free memory and at least 16 MiB (which some last-level caches can hold: `droop_table_mib` says the size). `T[i] = (i * A + C) mod size`
  with `A % 4 == 1` and `C` odd is one cycle through every word, so reads never fall into a short loop. Written anew every 60 s.
- **Check.** As §5a: the f32 chain follows the table, the integer chain computes the same words, and the CPU computes 64 of them.
  A wrong word in the table therefore shows here too.
- **Length.** One step and one stall (with 1 and 8 reads) are timed; the cycles of each pair are worked out for ~100 ms. A burst
  that would not fit beside its stall is cut, a stall over half of that gets fewer reads, and a pass over 250 ms halves the target of the
  next ones until the next calibration.

## 5c. Core mode, `--load step`

Goal: the clock and voltage changes between idle and load, and partial load.

- The work of §5a in pieces of 10–100 % of a calibrated run, each after the GPU was idle for 1–200 ms. Sizes and pauses come
  from a fixed hash: the same every time. One submission at a time.
- The pauses are intended: they are left out of `gpu_busy_pct`, and `step` alone reports none.

## 5d. Core mode, `--load mix`

- Every minute (or the whole test, when shorter) has the turns classic 30 %, droop 10 %, exact 10 %, classic 30 %, droop 10 %, step 10 %, so a
  test of 5 s has them all. Every load is made ready before the time starts, then again when its last calibration is 60 s old.
- **Why classic has 60 %.** On the one unstable curve measured so far (RTX 5080 Laptop, 10 min each) `classic` found every error; droop,
  exact and step found none in 238, 59 and 34 s of GPU time. The first version gave classic 30 % after 12 s of droop and needed 41 s to the first
  error, classic alone 10 s. It is one card and one curve: the shares change when others show something else.
- **Every load at least once.** The first four passes are one of each load, whatever the time says, so a pass never hides a load that did not
  run. A test of a second or two therefore takes a little longer than asked. Should a load still have no pass, the end is `incomplete_coverage`, not `pass`.
- **Overruns.** A pass over 250 ms makes its load wait for what is in flight and size its work again, one run at a time (droop: see §5b). When not
  even the smallest run fits, the test ends as `too_slow`. Preparing stops at SIGTERM and at the end of the test time.
- Only a droop table without room is left out of the mix (suite 1, `skipped`); any other failure to set up a load ends the test.
- Loads follow each other without a pause, except before `step` pieces and a new calibration.

## 6. Failure handling

- `VK_ERROR_DEVICE_LOST` from any call: print `end` with `device_lost`, exit 2. Do not try to
  recreate the device. (A lost device under a curve is itself a failed test.)
- Allocation / pipeline / instance failure before the first pass: `init_failed`, exit 3, `msg` says what.
- No panics on the expected failure paths; `panic = "abort"` is set workspace-wide.

## 7. GUI (`gpustress.{h,cpp}`, `gpustressbox.{h,cpp}`)

Mirror `memtest.h`:

- `struct Plan { QStringList args; QString error; }` and `plan(mode, pci, percent, seconds)`.
- Device choice: from `centurion-gpustress list`, hide `cpu` type, preselect the discrete GPU.
  Do not offer the test while the dGPU is unusable (the condition the curve guard already uses).
- `struct Run` fed line by line (`feed`): errors, passes, last status, device-lost flag.
- `verdict(run, exitCode, crashed, cancelled, gpuFaults)` → Pass / Fail / Incomplete:
  - Fail: any error, `device_lost`, or `gpuFaults > 0`.
  - Incomplete: cancelled by the user, crashed, or no `end` line.
  - Pass: `end` status `pass` and exit 0.
  An error found is a failure however the run ended (same rule as the memory test).
- `gpuFaults`: `CurvePage::onFault` forwards events to the box as it does for `MemTestBox`; during a
  run count only the errors of the tested GPU's own driver, by the `vendor_id` of `list`: `xid` (except the follow-ups 45
  and 154, as elsewhere) for NVIDIA (0x10DE), `amdgpu` for AMD (0x1002), `igpu` (i915 / xe, also a discrete Intel card)
  for Intel (0x8086), nothing for another vendor. An event that names another PCI address
  does not count; one without an address does.
- Deadline: the tool ends itself; if it is still running `seconds + 120` s after start, kill it and
  record Incomplete (same idea as `STUCK_GRACE_S`).
- Results: `$XDG_STATE_HOME/centurion/gpustress.json`, JSON array, newest 50, each with mode, pci,
  device name, size, seconds, passes, errors, verdict, and the GPU curve state in effect at start
  (taken the same way Curve stability attributes states from `oc-journal.jsonl`); also `test_load`, `suite`, `test_loads` (`loads` of `end`),
  `submissions` (the timing fields of `end`) and `reason` when the tool gave them.
- The undervolt planner and the profile list take a pass with `suite` under 3, or none, as weaker evidence: any pass of today's test is named
  instead, the planner says so and asks for a new test of the curve in use. A failure counts the same whichever test found it. One that is only a
  `timeout` counts too (an unstable curve can hang the GPU), but the planner says that something else may have caused it.
- Suggested defaults: VRAM 80 %, 10 min; Core 10 min. Text tells the user to run VRAM after a memory
  offset change and Core after a core curve change, to save their work first, and that a pass is evidence, not proof.

## 8. Tests

- Rust unit tests: pattern functions and the hash (the Rust copies used for documentation/tests must
  match the WGSL — test known input/output pairs in both by running the shader on lavapipe, below).
- Rust integration test (`tests/lavapipe.rs`): if a `cpu`-type device is listed (Mesa lavapipe), run
  `vram --percent 10 --seconds 3` and `core --seconds 3` and assert `status == "pass"`; skip with a
  message when no such device exists.
- Fault injection behind a cargo feature `fault-inject` (off in release): after the write dispatch of
  pass 3, `vkCmdFillBuffer` flips one word; the integration test asserts exactly one `error` line with
  the right word index and `status == "fail"`, exit 1. Core mode: perturb one invocation's input for
  one run; assert errors > 0. `exact`, `droop` and `step`, alone and in the mix, counted per load: pass 3 disturbs one word's f32 chain (the shader must find it), pass 5 both
  chains of a sampled word (only the CPU's copy can); assert exactly those two `error` lines.
- `exact`: every `a`, `b` pair with four `c`, fused and not, is exact on the CPU; the shader's samples equal the Rust copy.
- `droop`: the table is one cycle; shader and Rust agree for several shapes; a wrong table word is found; every pair is swept; work fits the target.
- `mix`: shares and turn lengths for each test time; on lavapipe every load runs in a test of 1 s.
- VRAM: work sent before an overrun does not make the next submission bigger.
- Calibration (`rescale`), the occupancy arithmetic and the VRAM batching are pure functions with unit tests.
- CI installs lavapipe and sets `CENTURION_REQUIRE_LAVAPIPE`, so a missing device fails instead of skipping; it also runs `spirv-val`.
- lavapipe is a CPU: it proves the results and the plumbing, and says nothing about a real GPU's occupancy, timing or faults.
- GUI: `gpustress_test.cpp` like `memtest_test.cpp` — plan arguments, line parsing, every verdict
  branch (including "error then cancelled" = Fail and "fault event, zero errors" = Fail), and every vendor × kernel event kind.

## 9. Docs

Add a **GPU test** paragraph to `docs/TECHNICAL.md` next to **Memory test**, and a short user-facing
note in `HANDBOOK.md` where curve testing is described.

### Measurement and history

The legacy loaded summary uses independent valid sample counts for power, temperatures, clocks and limit state. Window power uses all active measurement intervals, including low utilization. Missing readings are not zero. A window is eligible for power comparison only with at least 30 one-second intervals after settling, at least 20 valid readings and at least 80% coverage. For future power profiles use at least 5 seconds of settling and 30 seconds of measurement per candidate. Do not infer physical droop from averaged power.

The GPU journal is checked throughout a test. Any GPU curve record change, including rollback or a change back, or an unreadable journal excludes the run from single-curve evidence. This is conservative when device attribution is uncertain and cannot detect unjournaled external writes. History writes are locked and constrained by both record count and serialized size; an unreadable existing file is never replaced.

### Opt-in FMA profiles (K2/K3)

These experimental loads are selectable in Core's load selector or with `core --load NAME`.
The default Mix, its weights, and its suite number are unchanged.

| Load | Work |
|---|---|
| power-1 / power-2 / power-4 | 1 / 2 / 4 independent vec4 FMA chains, with integer feedback |
| power-mem64 / power-mem256 | Four chains, dependent table access per 64 / 256 FMA steps per lane |
| droop-fma-control | Dense FMA only |
| droop-fma-barrier | Same compute, workgroup barriers and integer table oracle |
| droop-fma | Same compute and barriers, actual masked dependent reads, sticky mismatches |

`--load power` aliases power-4. The three droop-fma profiles accept `--burst 1..8192`
(default 512) and `--reads 1..8` (default 4). All new profiles accept optional
`--rounds N` for equal work shapes; the minimum depends on the profile, and total
steps per lane are capped at 2^20. A fixed dispatch is refused if calibration cannot
establish it safely. Device limits and free memory cap buffers and invocations;
slow submissions shrink automatic rounds or end with incomplete status. Timing
is a soft target, not a guarantee that a driver watchdog cannot fire.

Each output word is compared against an independent reference execution. Table
values are checked against an integer oracle as well, including intermediate
reads. This detects persistent table errors even when both executions see the same
corruption; identical arithmetic errors in both FMA runs may still escape.
Droop controls share the same initial arithmetic and logical shape; the barrier
and read variant also match observation words when healthy. A workgroup barrier
does not synchronize the entire GPU. Equal FMA counts do not prove equal power
or transient voltage behavior.

For comparison run each candidate separately (e.g. 60 seconds), with the same
card, curve, cooling, and workload shape. A valid power window is reported
separately from load-gated telemetry. Compare valid window watts, checked FMA
operations, temperatures and limiting reasons; the tool does not automatically
select a winner or certify an undervolt. Actual board-level droop and K2/K3
acceptance require controlled hardware measurements. Single-profile runs are
suite 1 and are not equivalent to a complete suite-3 pass. The JSON start/end
includes the experiment parameters; per-load completed passes report checked
bytes and FMA operations (excluding calibration/reference and comparisons).


### Additional evidence and telemetry (A4–A7, A9)

- AMD amdgpu and Intel i915/xe use the selected PCI device's sysfs/hwmon attributes only where present and only when runtime status is active and vendor/driver identity matches. Intel energy-counter differences use monotonic sample time, reject resets and long gaps; unknown availability remains missing. This is a best-effort runtime-PM check, not an atomic guarantee against hardware state changes. No external privileged helper or writes.
- NVIDIA uses NVML with memory clock type 2. AMD memory/core frequencies are converted from Hz to MHz. Intel clocks refer to the primary GT; unsupported sensor fields are omitted. `mem_mhz` is the loaded-window memory clock (native clock, not a derived effective data rate), with its own sample count. The separate active-window values are not represented as load-gated samples; this matters for drivers with no utilization sensor.
- VRAM `progress` / `end` may include `gbps` and `traffic` (schema 1: completed logical read/write bytes, actual elapsed seconds, bandwidth in decimal GB/s, optional GPU-timestamp bandwidth only when all timings are valid). This is test payload throughput, not a DRAM hardware counter. The GUI compares only clean unchanged-curve tests, matching PCI, device, driver, exact allocation and requested duration, at least five complete passes and 60 seconds. A reduction of 5% or more is a warning only; cooling, competing workloads and driver scheduling can affect it.
- `end.error_stats` contains per-pattern all reported wrong words, 32 XOR-bit counters, single-bit-word counts and word-index bounds, independent of the first-16 / 200-line example cap. Bounds are conservative when one result region spans multiple 2^32-word ranges; `bounds_exact` marks this limitation. CPU-sampled independent errors use the same summary. A lost or unfinished submission cannot report its unread results.
- The undervolt planner treats weak passes as history, never authorization to lower voltage. A strong pass requires full suite-3 Mix, requested and active duration at least five minutes (two seconds scheduling tolerance), observed kernel log, unchanged curve and fully observed journal, full successful coverage with valid GPU timestamps, at least 40% of requested time in Classic, at least 3.5% in Exact and in Droop, at least 1.5% in Step (it idles for most of its turn on purpose) and at least 70% total measured GPU time. These thresholds are conservative engineering choices, not proof of stability. Among comparable positive evidence, measured Classic time, total GPU time, duration and then recency decide which record is shown. A definitive failure outweighs passes; timeout alone stays inconclusive. An older Classic-only run can still be shown as weak evidence; the other single-load passes remain excluded from the planner. Incomplete trailing journal data does not by itself count as a curve change, but it rules out strong positive evidence.

### VRAM alternatives (V1, V4)

The default `vram` command still uses the original complete five-pattern fill/verify
test. Select an alternative in the VRAM load selector or explicitly on the CLI:

- `--vram-profile invert`: one full address-dependent pseudorandom fill, then each
  sweep checks the expected value and writes its known complement in the same
  dispatch. The next sweep reads that complement before writing back the original.
  Chunk and slice order alternate forward/reverse; invocations within a Vulkan
  workgroup are not globally ordered. The first fill is never repeated between
  sweeps. A mismatch is recorded before repair. Passing requires at least two full
  checked sweeps, including a check of the first inversion. This is a different
  memory workload, not a replacement for the five patterns.
- `--vram-profile combo-power` / `combo-droop`: allocate the checked FMA workload
  (power-4 or droop-fma) first and subtract its reservation from the VRAM budget.
  Allocate and fill the remaining requested VRAM share. Interleave one checked
  compute submission with VRAM batches, no more often than every 250 ms after the
  previous compute slice completes. Drain VRAM submissions before reusing command
  slots; both loads share one queue and distinct buffers. The FMA workload is
  calibrated before the active test and resized on overrun; VRAM keeps the normal
  adaptive batch target. This is **interleaved**, not proof of simultaneous GPU
  execution, power improvement or voltage droop. Passing requires a complete VRAM
  pass and a completed checked compute slice. Insufficient memory or work coverage
  is incomplete, and any reported mismatch is a failure.

JSON start/end includes `vram_profile`; combined start also gives reserved payload
bytes (a conservative estimate), and end reports the checked FMA workload in
`loads` with its own passes, errors and FMA counts. Top-level `passes` are VRAM
sweeps only. Traffic counts both the read and write of a fused sweep, and uses
active wall time (not startup calibration). GPU-timestamp bandwidth counts only
the completed VRAM submissions. A1 queue-depth rules and the 250 ms soft submission
limit still apply. All-sensor power and throughput comparisons require real cards;
the GUI compares only the same non-combined VRAM profile against its history.
Combined results cannot establish a core-only stability pass in the Undervolt planner.

### Additional opt-in coverage

- `vram --vram-profile scattered`: distinct odd affine permutations inside disjoint power-of-two regions of every chunk; the verification sweep also reverses chunk order. Expected values use actual logical addresses. No claim about physical DRAM banks.
- `vram --vram-profile retention --hold-seconds 30` (30–60): fill completely, wait for the fence, hold without touching the test VRAM while a separate checked Power4 load runs, then verify. Total active time must exceed the hold; incomplete coverage is not a pass. The reported hold is monotonic elapsed time, not refresh isolation. Retention traffic is excluded from history throughput comparisons.
- `core --load cache`: 4 KiB workgroup shared memory plus a 1 MiB global storage working set, uniform write/read barriers, rotating independently checked CPU samples. The actual cache level is not guaranteed. `core --load branch`: bounded variable-loop switch versus select/fixed-loop reference, plus independent CPU samples. Neither is part of Mix; shader comparisons count checked observations. Calibration keeps each submission under 250 ms by adding rounds; a device too slow for one round of the full 65 536 invocations (software Vulkan) gets fewer workgroups, at least 16, and the reported `invocations`, `working_set_bytes` and `oracle_samples` say how many.
- Explicit unprivileged CLI stock reference: e.g. `core --device <pci> --seconds 60 --load power-1 --rounds 16 --reference-action capture --reference-file /path/to/new.ref`, then repeat with `verify` and the exact same parameters. Three checked outputs must agree. The file stores exact output words, driver/device UUID and full shader/parameter identity, up to 64 MiB payload; no overwrite. There is no hardware stock verification or automatic curve change. The ordinary core load and root UV helper do not consume reference files. No GUI stock manager yet.
- The GUI's Compare power runs action makes an advisory choice from two comparable clean runs of each candidate with valid power windows. It requires confirmation of external conditions and does not launch tests or select a curve. Automatic sweep orchestration remains open.
- `list` reports f16/int8/f64/cooperative matrix feature support separately from enabled kernels. X1 special arithmetic kernels remain unimplemented; feature reporting is not testing.
