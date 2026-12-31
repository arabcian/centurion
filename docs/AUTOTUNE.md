# Autotune

Autotune profiles the machine and proposes an Optimizations preset for one of
four goals: **Power saving**, **Gaming**, **Bare throughput**, **Optimal desktop**.
Nothing is written until you press *Apply checked* (or save it into a preset/scene).

## Manual win thresholds

In Optimize → Autotune → **Weights and thresholds…**, set two independent
score margins (0.001–0.200, both default 0.016):

- **Autotune**: minimum gain over the reference for estimated, scored choices.
- **Calibration**: minimum gain for measured decisions, including joint-model
  selection and calibration's automatic no-effect parking. Lowering it makes
  settings automatically parked at a larger margin eligible for measurement
  again; manual parks stay in effect. Existing measurements are not deleted.

These are global decision preferences, not percentage performance gains.
Safety refusals, uncertainty checks, benchmark acquisition (SEARCH_AT = 0.03),
and verification thresholds remain separate. Changes apply on the next
Autotune or calibration run; the report records the thresholds actually used.
Restore Defaults returns both to 0.016.

The same window has *Also choose settings on researched estimates*, see [Settings no benchmark sees](#settings-no-benchmark-sees).

CLI: `centurion-autotune gaming --estimate-margin 0.010 --measured-margin 0.025`;
`centurion-calibrate --list --json --measured-margin 0.025` (also for calibration
runs and `--schedule-boot`). Helper requests accept
`"margins":{"estimate":0.010,"measured":0.025}` for Autotune, and
`"options":{"measured_margin":0.025}` for calibration.

## How a value is chosen

There are two kinds of rules.

**Structural rules** have one right answer for the hardware: amd-pstate active,
V-Cache CCD roles, game affinity / IRQ steering on X3D, amdgpu DPM `auto`,
bringing a parked CCD back, BBR + fq, swap cost model (kernel doc: swappiness
> 100 for in-memory swap), and amd-pstate's per-core **EPP boost** (`cpu.epp_boost`,
patched kernels): on for **Gaming**, **Throughput** and **Desktop** by rule, off for
power saving. The rule is prior knowledge: the measurements (the game loop and frame
times of the CPU suite) take it back only when they put it below the reference with
confidence, as for any other ruled knob (below).

**Scored knobs** are every setting with a real trade-off. Each candidate value
has an effect vector over five objectives relative to the reference
("leave it", or the kernel default):

| objective  | meaning |
|------------|---------|
| latency    | frame-time / input / wake-up smoothness |
| throughput | work per second |
| power      | idle and load power, heat |
| footprint  | RAM held by the setting (reserves, THP bloat, dirty cache) |
| stability  | risk of hangs, resume failures, OOM kills (always a cost) |

`U = Σ weight × effect − 0.10 × deviation`. A candidate is written only if it
beats the reference by 0.016 — otherwise the setting is left alone. (The joint pass over
calibrated knobs uses a modesty of 0.05 and the same margin (0.016), see *Decisions*.) Effects are
ordinal estimates taken from kernel documentation plus this machine's evidence;
a knob that fixes a problem the machine does not show earns nothing.

## What a goal is for

Every goal stands for a few workloads (`workload.rs`), and a setting enters its plan only when one of them notices it:

| goal | about | on the side | no part of it |
|---|---|---|---|
| **Gaming** | games | everyday desktop use, file transfers, network traffic | long computations, idle time |
| **Bare throughput** | builds and long computations, file transfers | network traffic | games, desktop use, idle time |
| **Optimal desktop** | everyday desktop use, network traffic, battery and idle time | file transfers | games, long computations |
| **Power saving** | battery and idle time | everyday desktop use | games, long computations, file transfers, network traffic |

One table names the workloads of each setting, by families (`cpu.*`, `net.wifi_power_save`); the longest pattern that
fits counts. A test fails for a setting without an entry. Which setting belongs to which workload is a judgement from
what the kernel documents it to do, not a measurement. What follows from it (`scope_pass`):

- **about** (`direct`): the setting is decided as described above.
- **on the side** (`indirect`): it has to win by twice the margin. A rule has no score of its own, so the researched
  estimate of its value is held against that margin. Without an estimate it is left to you.
- **no part of it** (`irrelevant`): it stays out, however well it scores. This happens before the joint search, so such a
  setting cannot sway the choice of the others.
- **cannot be told** (`uncertain`): it stays out and is listed under "You can try by hand" with the reason.

A measurement on this machine outranks the table: a setting that the benchmarks see and that gains at least twice the
measured margin beyond its noise is treated as `indirect`. Records of one setting at a time need the evidence of two runs.

Not judged at all: repairs of a value that a tool left behind (clock source, a parked CCD, expedited RCU, MGLRU, KSM,
workqueue scope), repairs of the safety audit, and the roles of the cores in a game. Settings that one rule writes
together (BBR and fq, the swap rows, the two HDA rows) stay or go together.

**Changing the goal.** Applying a preset, a scene or the proposal takes back what it does not name. For the other ways
(*Apply checked* in the Classic look, a preset for a game) the plan does it itself: a live value that is held by an
earlier Autotune plan in `autotune-history.jsonl`, and that this goal has no use for, goes back to its boot value. A
value no plan ever held is yours and is left alone. Without a boot value (no boot-guard snapshot) nothing can be taken
back, unless this goal's own rule names another value.

**Choosing values.** In the lists of the Experimental look a press on the proposed value takes it, a press on the running
value leaves it alone. This also works for the values beside the plan ("You can try by hand", left out for the goal,
weighed and left out); Apply and "Save as preset…" then include them, and a new proposal keeps them as long as it still
names them.

**Fewer changes.** Of two values that win by about the same (within one margin) the one in effect stays.

In the report: `workloads` lists the goal's workloads with `relation` (`direct`, `indirect`). Each of `decisions` has
`workloads` and `relation`; `restore` there means that no workload needs the setting and that it undoes what something
else left behind. An entry of `skipped` that was left out for the goal has `code` (`irrelevant`, `indirect_small`,
`uncertain`), `value` (what would have been set), `workloads` and `note`. Entries without `code` are not possible on this machine.

## Rules and measurements

A rule's choice is prior knowledge (kernel documentation plus this machine's
evidence); a calibration run is a measurement with a field of view. Two things
keep a benchmark that cannot see a knob from voting on it:

- **Benchmark observability.** A knob counts as *seen* when at least one of its values moves
  one of the objectives this goal weighs in the joint model by a Bonferroni-corrected z: with m
  such effects (values x weighted objectives), z ≥ Φ⁻¹(1 − α/(2m)), α = 0.03 (2.17 for one
  effect, 3.11 for a 4-value knob over 4 objectives; a fixed 2 sd gave noise 16 chances).
  Each objective is assessed separately. The score uses the fitted sampling variance
  of the posterior mean conditional on a zero contrast, `V × (1 − V/P)`, where
  `P` and `V` are the target contrast's prior and calibrated posterior variances.
  The context mixture and the covariance within each phase enter both variances.
  A contrast needs at least 25 % of its prior variance resolved. Weak modelled
  contrasts still count toward the threshold, and the verdict is unknown when
  they prevent a conclusion. Complete evidence can retain a previous seen verdict
  up to 0.3 below the entry threshold, with matching method, target context and
  weights in `autotune-seen.json`. Only
  then do measured effects replace the rule's estimates (in proportion to the
  evidence, as before). For a knob the benchmarks do not see, "measured: no
  effect" is the benchmark's blindness: the estimate stays. The same holds for the knobs a
  rule decides when no measurement does (swappiness, page_cluster, the elevator, read-ahead,
  preemption, THP defrag): on a knob the benchmarks cannot see, the rule decides, and the joint
  pass takes its value back only on credible contrary evidence. (Before, the zero-effect
  measured values lost to the boot value and the rule was skipped: "measured: no effect"
  overturned the rule.)
- **A rule's choice needs credible evidence against it.** In the joint pass a
  value chosen by a rule pays neither margin nor modesty and goes back to the
  reference only when the model puts it below the reference with confidence
  (mean + 1 sd < 0, in the context of the other choices). Values picked from the
  measurements alone (keys no rule knows) and every *additional* change still
  have to clear the margin in context.
- **A change in effect is not re-litigated.** A measured change the live preset
  already carries earns the margin back (it paid for the switch once): it is
  dropped only when it falls below zero in context, where a new change must clear
  the margin. The reference gets no such head start. On the B1 simulator (10
  sessions on one machine) this cut the decisions that flip from one run to the
  next from 23 to 7 and the regret from 0.204 to 0.169; a head start for the
  reference as well locked good new changes out (regret 0.244).

Before this, every calibrated knob had to prove itself again in the benchmarks:
whatever they could not measure went back to its boot default, and the more a
machine was calibrated the less autotune changed. The notes of a run say how
many rule-based choices were kept and how many of them sit on unseen knobs.

Default weights (latency, throughput, power, footprint, stability, storage; heat and
GPU budget are relevances like load, 0–1):

| goal       | lat | thr | pwr  | mem | stab | storage | heat | budget |
|------------|-----|-----|------|-----|------|---------|------|--------|
| Gaming     | 1.0 | 0.6 | 0.15 | 0.4 | 1.0 | 0.5 | 0.5  | 1.0 |
| Desktop    | 0.7 | 0.3 | 0.7  | 0.6 | 1.0 | 0.6 | 0.15 | 0 |
| Throughput | 0.2 | 1.0 | 0.2  | 0.5 | 1.0 | 0.7 | 0.6  | 0 |
| Power save | 0.2 | 0.1 | 1.0  | 0.5 | 1.0 | 0.4 | 0    | 0 |

**Heat** is the share of the time the goal runs heat-soaked (see *Heat as a design
factor*); **budget** the relevance of the CPU-GPU power budget (see *CPU-GPU budget*).

**Storage** is a relevance, not a fifth objective: the calibrated I/O knobs
(Storage rows and the dirty window) are measured by their own benchmark suite
(the IO phase below), and its latency / throughput / power / footprint count
with the four weights above *times* the storage weight. 0 = the disk does not
matter for this goal (those knobs keep their rule-based values), 1 = an I/O
effect counts as much as the same CPU/memory effect. A game streams assets but
is mostly CPU/GPU-bound, a desktop waits on saves and launches, bulk work moves
data — hence the defaults.

**Load share** is the second relevance (0–1): how much the calibration's loaded
phase (memory held down and fragmented, half the CPUs busy) counts against the
quiet one for a knob measured in both. Defaults: throughput 0.7, gaming 0.6,
desktop 0.4, power saving 0.2. It was a constant per goal; it is now a weight
(`load`).

Change them per goal with **Weights…** next to the Autotune button, or
`centurion-autotune <goal> --weights latency=1.2,footprint=0.8,storage=1,load=0.5`.
Range 0–3 (load 0–1); stability cannot go below 0.5. The weights used are stored
in the preset's `autotune` block. The GUI stores and sends only the weights you
changed.

**Weights follow the machine's history.** Three weights left at their defaults
lean towards what this machine has shown over its recorded uptime (see *Evidence*
below), each by at most half, upwards only, and only with five hours of history:

| weight | leans on | full effect at |
|---|---|---|
| footprint | share of uptime some task stalled on memory | 1 % |
| storage | share of uptime some task waited on I/O | 4 % |
| load | share of uptime a runnable task waited for a CPU | 20 % |

For the gaming goal the **heat** share leans the same way on how the machine is actually
played: the share of recorded game time (centurion-gamemode's session log, the newest 40
finished sessions, at least 5 sessions and 2 h) that ran past a 5-minute heat-soak ramp, half
the distance at most. Two-hour evenings move it from 0.5 towards 0.95, quick matches towards 0.

Every change is a line in the report's notes. A weight you set is used as given.

## Measurement conditions

A knob's effect is only as good as the conditions it was measured in. Every calibration
session records them, and the model keeps them apart.

**Power source per run.** Every row carries what its power objective was read from:
RAPL (the CPU package, on AC) or the battery (the whole machine). They are different
quantities - a 10 % package saving is a few percent of the machine - so the idle/load
power models never mix them: a phase's power model uses the goal's source when it has at
least 12 such rows (battery for power saving, RAPL for the others), else the other source
alone, and the report says so. Rows of older signatures carry the file's last-session
flag as their source.

**Measurement context.** Each session records its context: power profile, AC or battery,
the CPU firmware limits (PL1/PL2/PL3, cross-loading limit `ppt_cpu_cl`, temperature limit, CPU+GPU offset), the GPU limits
(cTGP, Dynamic Boost; only read while the dGPU is usable), the fan mode and the Curve
Optimizer state (ryzen-co-helper records what it applied in
`/run/centurion/co-state.json`). Where a phase's runs were measured in more than
one context, the context enters the model as pseudo-knobs (`ctx.profile`, `ctx.power`,
`ctx.limits` = limits + fan + curve, `ctx.cl` = `ppt_cpu_cl`, its own dimension because it was
recorded later: sessions without it count as the reference and keep their `ctx.limits` id) whose interactions with every knob are learned like
any other pair: EPP and boost under a 45 W Quiet limit are not EPP and boost under 130 W
Performance. Autotune reads every effect *in the context the preset will run in*:
the profile of the scene it is for (GUI: *Autotune for … for scene X*, CLI: `--profile`),
on AC (on battery for power saving), with the firmware limits of the newest session
measured there. A context value never measured is ignored (an unmeasured value says
nothing), and a signature measured in one context behaves exactly as before.

The *reference* value of each context dimension (the context the pseudo-knobs are measured
against) is fixed per phase when the phase first sees a second value, and kept in the signature
(`ctx_ref`). It moves only when no row of it is left. It used to be recomputed as the value with
the most rows, so a few sessions in another profile could flip it and change the coding of every
row of the phase; signatures without the record compute it that way once and then keep it.

**Knob references per context.** A knob's reference (its live value when a session started) is
kept per measurement context (`refs_cx`: context id -> knob -> value; `refs` keeps the newest
session's and stands in for contexts without a record). A knob whose live value follows the power
context - EPP is `balance_performance` under one profile and `performance` under another - simply
has two references: each session's rows mean "left alone = at *this context's* reference", and the
model input reads a row of another context's reference as having that knob at its own level
(nothing is rewritten on disk). The models are coded against the reference of the context the
decision is for (autotune: the target context; calibration and `--show`: the newest), and
`Calibration::get` / the joint pass ask for effects relative to that reference. Only a reference
that moves *inside* one context (a new kernel default) re-codes that context's rows (`rebase_key`).
Before, every reference change anywhere re-coded all rows, so a session in another profile
rewrote the meaning of every other context's runs.

`sudo centurion-calibrate --scene NAME` measures in a scene's power context: its power profile,
firmware limits and fan mode are written before the session (through the same root
helpers) and put back afterwards; its Optimizations preset is not applied (those knobs are
what is measured), curves are recorded, never changed.

**Calibration hold.** While a session runs nothing else may change the power profile,
firmware limits, fan or curves: centurion-calibrate writes `/run/centurion/calibrating.json`
and legion-profile-helper, fwattr-helper, legion-gpu-helper, ryzen-co-helper and
intel-uv-helper refuse writes from anyone else; the GUI's scene engine defers automatic
switches (a charger plug/unplug) until the hold is gone, then applies the scene for the
power source. Before, a scene switched by a charger event in the middle of a session was
measured as if it were the knob under test.

**Temperature.** Leakage power and boost headroom move with the die temperature, and runs
used to start as warm as the previous run left the die. Now:

- before every cool run the die gets time to come back near the phase's cool starting
  temperature (the phase's first cool run sets it; at most 8 s, 15 s in the DEV phase,
  and never longer than it keeps cooling);
- the start temperature (k10temp Tctl / coretemp package) is recorded per run, relative to
  the session's typical start in the same heat state, and enters the model as a linear
  nuisance term (prior 0.01 objective units per °C, shared by all sessions). A knob whose
  runs happened to start warmer no longer reads as costing power;
- the fans follow their own curve, as in daily use; the start temperature above corrects for
  what the curve's hysteresis changes. With `--fan-max` (*Run the fans at maximum* in the
  calibration menu) the EC fan is held at full speed on AC for the session: more even cooling,
  but loud. The fan mode is part of the context and is put back afterwards (`--restore` after a
  crash).

**Battery cadence.** The EC refreshes the discharge reading far more slowly than it was
polled: a 2 s window held one or two real readings, one of them often from the run before.
On battery the session first measures the reading's update period, and every idle-power
window then lasts at least four updates, drops the first one (it may straddle the knob
change) and averages fresh updates only.

**Drive temperature (IO phase).** The storage suite heats the drive, not the die: a PCIe 4/5
NVMe drive warms by tens of °C over a few runs and throttles near its warning temperature
(WCTEMP, the NVMe hwmon's `temp1_max`; drivetemp for ATA disks). IO rows now carry the
*drive's* start temperature as their temperature covariate (they carried the CPU's, which says
nothing about a drive; older IO rows lose theirs when the file is read), every IO run waits
(at most 20 s, and never longer than the drive keeps cooling) until the drive is back within
5 °C of the phase's first start and 8 °C under its warning temperature, and a run that ends at
or above the warning temperature is discarded.

**Forced idle and hidden samplers.** The firmware can park CPUs in forced idle through the ACPI
processor aggregator (`acpi_pad`, `ACPI000C`, a platform power-capping request); the scheduler
does not see those CPUs as busy, so the run meter cannot either. `idlecpus` is read before and
after every run: a run measured while CPUs were forced idle is discarded, and the session and
autotune say so. Kernel-side samplers that wake every CPU from kernel timers are named at the
start of a session (CoreFreq's driver while corefreqd holds it): the per-run CPU meter counts
user-space programs only.

**Power adapter.** On a USB-C (USB-PD) charger the firmware caps CPU and GPU power whatever the
power profile and the limits read. The charger ("usb-c 140 W") is part of the session's context
and of the `ctx.limits` pseudo-knob; on the barrel adapter nothing is added, so the contexts of
earlier sessions keep their ids. Autotune reads AC decisions in a barrel-adapter session's
context first.

**Display.** The requested brightness and the panel's DPMS state are read before every run and kept
in its telemetry (`run_telemetry`: `display`, `segment`). On AC the brightness changes nothing: power is
read from the CPU package, which moved by 0.05 W of 22 W between 80 % and 10 % on an idle Legion. A panel
that goes off or on does (4.2 W, 19 %), so it weakens no run but starts a new **segment** of the session,
beginning with a reference run; the model gives every segment an offset of its own, and every count
of sessions (leave-one-session-out, parking) still sees one session. `row_seg` in the signature holds the
segments after the first. On battery the whole machine is read: a run under another brightness than its
segment's first run counts 20 % there, until the size of that effect has been measured. Rows weakened by the
earlier rule (any change, 20 %, also on AC) count in full again when they are read, in a segment of their
own, because they do not say whether the brightness changed or the panel went off. Rows from before the
causes were kept are known by a weight of exactly 0.2, which no other rule gave. The file keeps the stored
weight; rows measured on battery stay weakened.

**Power source interruptions.** A session watches its power source before and after every run. A
charger pulled during an AC session (or plugged in during a battery session) moves the firmware
limits and the power reading: the run in flight is thrown away and the session waits up to two
minutes for the source to come back (then settles 5 s). If it does not, the session ends cleanly
with exit status 75; the boot calibration takes that as "wait for AC and run the session again"
instead of giving up.

**Sleep.** While it measures, the calibration holds a sleep lock (`systemd-inhibit` or `elogind-inhibit`, whichever
is there), so the desktop's automatic sleep does not split it. On AC the screen may still go off: that costs one
reference run and saves energy. On battery it stays on, because the whole machine's power is read there. A sleep the
user asks for is refused or asks for confirmation for that time, as the desktop does with any such lock; the lid keeps
its own setting. Without either tool a note says so and the calibration goes on. A sleep that happens all the same is
seen in the clocks (`CLOCK_BOOTTIME` runs on, `CLOCK_MONOTONIC` stands still): the run it interrupted is thrown away
and the next one is a reference. The lock ends with the process, however that ends.

**Saving.** Every phase writes its runs to the signature after at most six measured ones, also in the first scan and
between single settings, where it used to wait for the end. A crash, a freeze or a power cut costs no more than those
six. The models are not refitted for it.

**Values the kernel refuses.** A value whose write fails (or whose files cannot be read back, so
nothing would really change) is left out of the rest of the session: designs, doubt-driven picks,
dose refinement and confirmation no longer offer it. It used to be tried again and again, and a run
whose files were all skipped measured the reference under the candidate's label - a silent
"no effect".

**Session quality.** Every design session keeps a quality record (`--show`, last 64): runs and
reference runs, the reference runs' scatter per objective, runs that counted less (busy machine,
forced idle, display or drive state), refused values, runs thrown away, power-source waits.
Why a run counts less is kept beside its row (`row_why`: busy CPU, IRQ/disk/network/GPU traffic, power
or thermal limit, SLC cache, display on battery) and shown per phase; rows from before this was
recorded say "unknown cause". A run that started with a full power budget counts in full: the model has a
term for the budget kept with the row. It used to count half as well; such rows are read without that
factor (`recovered` in the report counts the rows that got weight back). A run is thrown away for forced
idle or for more than about 3 CPUs of other programs, never because small causes came together.
Eight runs thrown away in a row (a machine that stays busy, a drive that stays at its warning
temperature, firmware power capping) end the phase with what it measured. The storage phase is not
planned at all on a drive whose temperature cannot be read (NVMe hwmon, or the `drivetemp` module
for a SATA drive): no storage run starts without it, and its time goes to the other phases.

## Heat as a design factor

Every benchmark window is shorter than a second: what the calibration saw was a cool,
bursting machine. EPP, boost and C-state choices that win a burst can lose an hour-long
game once boost headroom is spent and leakage is up. From the "crowd" stage of the
progressive sessions on (and in deep/max sessions; `--heat` / `--no-heat` force it), heat
is a design factor: a run with the pseudo-knob `ctx.heat = hot` is preceded by a 15 s heat
soak (every CPU busy; consecutive hot runs only top it up), balanced against every knob
like a knob, so the model learns which knob effects change with heat (knob × heat pairs).
Hot runs of a batch go last by default. With `CENTURION_HEAT_BLOCK_AB=1`, the
initial space-filling and subsequent uncertainty-driven stages share one alternating
mixed-block order (cool first, then hot first); single-state blocks do not consume
an orientation. A cool run after heat waits through the existing bounded gate.
Candidates, reference frequency and time-budget checks are unchanged. The phase's
quality record describes observed reference-bracketed mixed segments and their
hot-minus-cool mean position, measured end-time and start-temperature differences.
Missing timestamps/temperatures are excluded from the corresponding summaries.
These are descriptive, not causal estimates: omitted probes, unequal block sizes,
measurement durations or workload differences can still confound order and heat.
Decisions mix the cool and hot context by the goal's **heat** weight; the optima the calibration confirms are
the cool ones. The doubt-driven runs no longer get their heat state by a coin flip (30 % hot):
every candidate is offered both cool and heat-soaked, and the value per second of run time
(below) decides - a hot run pays its soak.

## Devices (DEV phase, battery only)

Device power states are whole-machine power that RAPL never sees, so on AC they could
only be scored by rules. A session on battery adds a DEV phase: runtime PM of PCI and
connected USB devices, HDA codec / controller power-down, USB autosuspend of connected
devices, NVMe APST tolerance, SATA ALPM and AHCI runtime PM, disk APM, panel ABM, Ethernet
EEE. A run lets the devices settle for 3 s and averages the battery reading over at least
10 s and four fresh updates; nothing else runs during that window. Left out on purpose: PCIe ASPM policy and
per-link ASPM (they reach the NVIDIA dGPU's links; a D3cold wake failure is a hard hang),
radios (a choice of what to use), the iGPU DPM level, suspend mode and Wake-on-LAN. The
DEV model adds to the joint model with the power weight and, for the drive's wake-up, the
latency weight times the storage weight; rule-chosen device values stay unless the
measurements credibly contradict them.

**What waking the drive costs.** A session with the NVMe sleep limit
(`pm.nvme_latency_us`) also reads the drive after the power window: it leaves every NVMe
drive alone for 2.5 s, then times one 4 KiB direct read at a random place (read-only), twice
per run (about 6 s more). A wait during which any other I/O reached a drive is repeated, at
most four waits per run; without two quiet ones the run has no such figure. The value is
compared as `ln((frame + wake) / (frame + reference))` with a frame of 16.7 ms: 8 ms instead
of 0.1 ms counts as half a frame, not as eighty times worse. That scale is a judgement, not a
measurement. Tried are 0 (no sleep) and a tenth of the live limit, never a deeper limit than
the live one: a low limit may be there because the drive fails to wake. The limit picks
among a few sleep states, so no value between two measured ones is proposed. The rows of
single drives stay manual.

## Wi-Fi power save

`sudo centurion-calibrate --wifi-probe` (about 3 minutes, a command of its own so that it does not
lengthen every session) switches 802.11 power save off / on / on / off in 15 s blocks and
pings the local gateway about twice a second, nothing else. Neighbouring blocks are compared
in pairs, typical and 90 % answer times against the same 16.7 ms frame; a 95 % interval
that holds zero counts as "no difference" only when it stays within ±0.1. Nothing is stored when
the interval is wider than that (too noisy to tell), when the gateway does not answer or
leaves more than 10 % of the pings of a state unanswered, when the connection drops or changes gateway, or when another program
changes power save. The setting goes back in every case (`--restore` after a crash). The adapter's own sleep needs a new
start of the interface or the driver at every change; which one is on record in `/run/centurion/calibrate-wifi.json`
meanwhile, so that `--restore` can switch Wi-Fi on again when the probe was killed between off and on.

The signature keeps the adapter's driver and model, the answer times and the date, not the
network's name or addresses. Autotune takes the result in place of its latency estimate while
that adapter is present; what the radio draws stays an estimate. The result holds for the access
point it was measured with: run it again on another network. The probe refuses to run
while the wireless power-management switch is on, and it needs IPv4 and `iw`.

With `--only KEY` the same probe measures the adapter's own sleep: `net.rtw88_no_deep_sleep`,
`net.rtw89_no_sleep` (PCI cards) or `net.iwlwifi_uapsd` (its access-point bit). The drivers read these
only when they start or connect, so the probe starts the interface again at every change, for
rtw89 the driver on its card, and waits up to 45 s for the connection. Wi-Fi is gone for
those seconds, about eight times in all. 802.11 power save must be on: the adapter sleeps only
under it. Autotune decides such a row only after its probe; until then it stays a suggestion
for trying by hand. The probe has not been tried on such an adapter yet.

## CPU-GPU budget

On a laptop whose GPU takes what the CPU leaves (NVIDIA Dynamic Boost), a watt the CPU
saves in a GPU-bound game becomes GPU clock. For the gaming goal on AC with an NVIDIA dGPU,
autotune credits the power objective as throughput: the power weight grows by
`budget x throughput weight x k`, `k = c x eps x P_cpu / P_gpu`:

- `c` = the share of a CPU watt the GPU gets, `eps` = the GPU clock gained per relative
  GPU watt, both measured by `sudo centurion-calibrate --gpu-coupling` while a GPU-bound game or
  benchmark runs (the CPU is switched between two power levels - EPP performance / power,
  else - and while dynamic EPP owns EPP - boost on / off - in 15 s blocks; GPU power and clock are read with nvidia-smi; the
  result is marked rough when the GPU was not fully busy in both states);
- until then `c` comes from the firmware's Dynamic Boost ceiling (at most what the boost
  can move for a 30 % CPU saving) and `eps` = 0.35 is an assumption, which the report says;
- `P_cpu` = the game loop's package power from the last calibration, `P_gpu` = cTGP +
  Dynamic Boost of the target context. No Dynamic Boost recorded (or the dGPU off while
  calibrating): no credit.

## Verifying a preset (`--verify`)

`sudo centurion-calibrate --verify NAME [--rounds N] [--io] [--phase load] [--goal G|all] [--sequential]` measures a whole preset
from the approved store against the boot state, ABBA-interleaved (drift cancels), on the
idle benchmark suite (and the storage suite with `--io`). Every run is tagged with its ABBA
round and position; the gains are **paired**: per round one difference B − A (mean of the
block's preset runs minus mean of its boot-state runs), and the gain is the mean of those
differences with its standard error and a 95 % Student-t interval (degrees of freedom = blocks − 1).
Drift between blocks cancels instead of inflating the error, and with `--io` the two phases'
utilities are summed slot by slot - only slots both phases measured (they were summed by index,
so one dropped run paired the rest with another round's). A block missing a side counts for
nothing. It reports the paired gain per objective, the weighted gain for the goal (from `--goal`
or the preset's name) with its interval (better / worse only when the interval excludes 0) and
what the joint model predicted for the preset's calibrated part - `as predicted`,
or `SURPRISE` when the uncalibrated part or interactions the model has not seen matter. CPU
offlining, driver switches, firmware limits and radios are never written by a verification.
An error that ends the runs (the power source gone, the ballast braked for good, the write budget)
still reports and keeps the blocks measured so far (`ended_early` in the record); the verification
does not pass.
`--phase load` runs the load suite under the memory ballast instead of the idle suite (the model
check then reads the load model). `--goal all` also reports every other goal's weighted gain from
the same runs (signature `gains`). `--sequential` makes `--rounds` a maximum: from the third block
on, the run stops once the goal's interval excludes 0 at the per-look level 5 % / looks (Bonferroni;
looks = rounds − 2), and the final verdict is read at that level too, so repeated looks keep false
"better / worse" verdicts under 5 % (simulated: 3.2 % over 12 rounds). Signature: `phase`,
`sequential` = {looks, decided_at}.
The result is kept in the signature (`verify`, last 20: `gain` = [mean, se] of the paired
differences, `ci95`, `rounds` = complete blocks, `paired: true`); when every change is a calibrated
knob the runs also join the design log.

### Diagnostic sequential preset race (opt-in)

```bash
sudo centurion-calibrate --verify-race "Gaming A,Gaming B,Gaming C" --goal gaming --rounds 8
```

Use 2–4 distinct approved presets with the same changed tunable keys and an explicit single goal.
The optional limit is 3–12 rounds (default 6); only the full idle suite is supported. Each active
candidate runs its own ABBA/BAAB block against the restored live state. The candidate order rotates
and reverses between rounds. All candidates use a common objective scale frozen on the first
complete round. Missing measurements/objectives, refused writes, OOM indications, context or baseline
changes, or interruptions stop the race instead of filling missing slots.

From the third complete round, a candidate may be eliminated if its reference contrast is
credibly negative or if a positive contender has a credible advantage on their matched-round
contrasts. Student-t decision intervals use a fixed Bonferroni denominator of
`(candidate-reference comparisons + candidate-pair comparisons) × (maximum rounds − 2)`.
Ties remain in the race; reaching the limit without a unique positive survivor yields no
recommendation. The maximum full-run count is `4 × candidates × rounds`; early eliminations
can reduce this, but savings and decision quality depend on the measurements.

This is diagnostic only, using the idle suite's existing measurement and restoration paths.
The t intervals rely on sufficiently independent block differences; the empirically frozen
first-round scale, carryover, disturbances and correlated noise can affect nominal coverage.
The race does not write verification receipts or learning rows, does not revoke older receipts,
does not change the default calibration or the managed GUI, and cannot authorize Apply.
Run the ordinary `--verify` separately for the selected preset. No IO/device changes are supported.

## Field evidence: real games (A/B)

Centurion records the last 500 game launches in `~/.local/state/centurion/game-sessions.jsonl`. Enable
*A/B field comparison* under Optimizations → Game launch to alternate between skipping
the game preset (A) and applying it (B). Set `CENTURION_GAME_WORKLOAD` in the launcher to
the same label when repeating the same game build, test route, resolution and graphics
settings. Use a new label when any of those change.

*Record their frame times (MangoHud)* lets MangoHud log these launches by itself: every frame for ten
minutes, from 30 s after the start, into `~/.local/state/centurion/frametimes` (the newest 40 files are
kept). `centurion-gamemode` WRAP and RUN extend `MANGOHUD_CONFIG`; without one, your config file is read as before
and the overlay stays hidden unless you already use it. If your settings already log, they are left alone. Vulkan
games load MangoHud by themselves; an OpenGL game needs `mangohud` in its launch options.

Import the original frame-time files after the launches end using *Import game telemetry*
or `sudo centurion-calibrate --field LOG...`. The importer supports FLM CSV (`interval_ns`),
MangoHud CSV (`frametime`) and one frame time in milliseconds per line. It uses the file's
modification time to identify the launch. Keep that timestamp if you copy the file.

Open the machine signature's *Measured Game Sessions* tab. Two distinct A launches
and one B launch with the same recorded boot, workload, scene, platform and reference
settings are needed for a comparison. A busy or unconfirmed launch, an ambiguous timestamp
or a legacy record appears under *Unmatched*. The matched results give the median, tail
and pacing reductions relative to the median of the reference launches. A prior Gaming
load verification with the same preset and recorded conditions can supply the synthetic
model prediction. *Per game* compares all launches of both sides under the same recorded conditions:
their number and the reduction of the median, the worst 1 % and the pacing with a 95 % interval
(Welch's t on the logarithms; no interval below two launches of each). The prediction uses model units and game measurements use frame times
or percentage reductions. Imported frames are retained as observations.

## Field stability

A benchmark sees what a setting gains, never what it risks. Centurion keeps the record that can
show it, at no cost while the machine runs (`/var/lib/centurion/exposure.json`):

- exposure: which knobs were changed, to what, from when to when - tune-helper adds a
  segment after every apply/restore, centurion-boot-guard opens each boot, calibration time is
  marked as its own (`@calibrate`), and so is time with a live Health → Misc change (`@testing`);
- events: at a clean shutdown the boot's classified kernel events (Xid, GSP timeouts,
  uncorrectable AER and machine checks, lockups, D3cold wake failures, amdgpu resets); a
  boot centurion-boot-guard watched that never reached its shutdown counts as an unclean end
  (a boot without the guard stays open: exposure only, no events) (weights: unclean 3,
  lockup / GSP / D3cold / other critical 2, amdgpu reset 1, corrected errors 0; at most 6
  per boot);
- per knob, the weighted event rate while it was changed is compared with the rate while
  it was at its boot value (Gamma-Poisson posteriors). With at least 3 h on each side, two
  weighted events while changed and P(rate >= 1.5x) >= 0.8, the knob pays a stability
  cost of up to -0.5 (shown in the report). Knobs that are always changed (a boot preset)
  cannot be judged and are never charged; field evidence never retires a key on its own
  (the events are shared by everything changed at the same time).

A calibration run in flight when the machine died is the prime suspect: its
configuration is written to `/var/lib/centurion/calibrate-inflight.json`
(fsynced) before each run, and centurion-boot-guard turns it into an unsafe set of the signature
at the next boot when that boot did not end cleanly. Such a freeze set is pinned
(`unsafe_pinned`): the cap of 50 unsafe sets never drops it. Over the cap the largest
combinations go first (they forbid the least), oldest first among equals, and single values and
freeze sets always stay; every drop is reported on stderr (the oldest set used to go silently).

## The calibration menu

*Calibration… → Calibrate now…* or *Calibrate at next boot…* (Optimizations) open the same window.

- **What:** *Automatic* gives every group its share. *Choose groups* limits the calibration to the ticked ones
  (`--groups`). Each group shows how much it lacks data: a long bar means that new runs would change the most.
  The first figures come from the coverage alone; a moment later the fitted model takes over (`--need`): the
  expected loss of deciding each knob with today's knowledge, `E[max(gain, 0)] - max(E[gain], 0)`, averaged over
  the four goals. A knob without a run counts like a typical knob before its first one. *Pick the neediest* ticks
  the groups without data and those near the top.
- **How:** sessions and minutes, the power context of a scene, depth, warm runs, the situations (at rest, under
  load, storage, on battery), the daily write limit, the final check, longer measurements, stopping when the
  computer is not quiet, own Autotune weights. Full fan speed is off unless ticked.
- **Starting point:** a calibration compares every knob with its default. When settings are changed, the window
  asks to return to the defaults first and offers to apply the active preset again at the end. Both happen in the
  one authorized request (`calibrate_now` with `restore`, `recover` and `reapply`; the preset is applied by name
  from the approved store only). A run that ends early says why in a window.
- **Going on:** a calibration that was stopped, lost its power source or crashed leaves the time it still had, with
  its choices, in `/var/lib/centurion/calibrate-resume.json` (renewed once a minute, taken away when a calibration
  completes; less than five minutes are not kept). The window then shows *Unfinished calibration: 10 min left* with
  *Resume* and *Discard*; nothing starts by itself. *Resume* sends an ordinary `calibrate_now` request: the same
  checks and questions, and the scene is read anew. The new sessions count the runs that were saved. For a boot
  calibration, only whole sessions are counted as done.

## Calibrating at the next boot

*Calibrate at next boot…* (Optimizations) or `sudo centurion-calibrate --schedule-boot
[--sessions N] [--budget MIN] [--scene NAME]` (`--cancel-boot` cancels) automates the
"pause Scenes, reboot, calibrate" routine. At the next boot the boot preset is held
(centurion-tune applies nothing while a calibration is scheduled) and the centurion-calibrate-boot
service takes the calibration hold at once, so the login scene waits too. It then waits
for AC power, five minutes without keyboard/mouse/touchpad input (it watches
`/dev/input/event*`, reading only), a quiet CPU and no game, and runs the sessions one by
one. A key press or mouse move stops the running session cleanly (what it measured is
kept); it resumes after the next quiet stretch (at most six stops, four hours in all).
Afterwards it applies the boot preset and releases the hold; the GUI applies the scene for
the power source. The flag is consumed at the start, so a crash does not repeat it at
every boot. Status: `centurion-calibrate --status` (and the Optimizations tab); log:
`/var/log/centurion/calibrate-boot.log`. The service is one-shot: scheduling adds it to the boot
(`rc-update add … default` / `systemctl enable`), and it removes itself as soon as it has taken
the schedule (cancelling removes it too), so it exists for that one boot only.

## Kept models between runs

The models depend on the signature's rows, never on the weights. Every autotune run (a goal, a
changed weight, a scene) is its own process, and each refitted every phase from scratch -
hyperparameter search, screening fit, outlier reweighting: seconds per phase on a large signature.
Autotune now keeps what that work found in `~/.cache/centurion/fit-store.json` (per objective the
hyperparameters, final observation weights, prior scales and leave-one-out statistics; per phase the screening
heredity, the four screening fits' hyperparameters and the interaction order; store format 2),
bound to the machine fingerprint and to a fingerprint of the exact model input - and of the model
itself: `model::MODEL_VERSION` and the model's constants (drift and OU priors, temperature prior,
risk z) are part of the key, so fits kept by another version of the model code are refitted, never
read back. A run with the same input rebuilds each fit with one factorisation - the same fit, bit
for bit, so the same decisions. Any change of rows, references, kernel, power source or kept scales
is another input and is fitted again. Rows age in one-day steps counted from the phase's newest row
(under 0.8 % of a weight, all weights alike) so the input does not change every second.

The calibration leaves its own fits too: after every save `centurion-calibrate` writes the phase
models its retunes hold to `/var/lib/centurion/fit-store.json` (root-owned, world-readable, same
format and input binding), and autotune reads it after the user's store. Because the age steps
start at each phase's newest row, the first autotune within a day of a calibration has exactly the
input that calibration fitted and skips the fitting altogether (no hyperparameter search, no
screening, no reweighting) - before, the first run after every calibration, and the first run of
every new 6-hour step, paid the whole fit.

The report notes per phase whether its model was kept or fitted and how long that and the decisions
took. On a 3100-row signature: 4.5 s -> 0.9 s (kept scales), 19 s -> 0.9 s (none kept).

Scales kept in the signature by another version of the model are not used: they are searched for again
once.

Within one run every fit caches the projection L⁻¹k(X, p) of each configuration term it
has solved, so the decisions' posterior variances (most of a decision's time: one triangular solve
per term) reuse the terms the context mixture and the contrasts keep repeating - across the main
decision, the trade-offs and the sensitivity steps alike. The factor is kept packed (half the
memory). Decisions are unchanged (checked preset for preset on a 3100-row signature).

## Alternatives and sensitivity

The fits are per objective, so other trade-offs cost no new measurement. Every autotune
run (GUI, or `centurion-autotune <goal>` without `--no-explore`) also reports:

- **predicted**: what the calibrated part of the preset does per objective (mean ± sd)
  against the boot state;
- **alternatives**: the same data under three other trade-offs - cooler and quieter (power
  x2.5), more performance (latency and throughput x1.3, power x0.4), leaner memory
  (footprint x2) - with the settings that change and their predicted effect; *Use these
  weights* saves that trade-off for the goal and runs autotune again;
- **close calls**: the decisions that flip when a single weight moves 30 % down or up.

## Evidence

Evidence-driven rules (`watermark_scale_factor`, boosted reclaim, working-set
protection, THP) read reclaim / stall / swap counters and pressure-stall time.

- **Across boots.** `centurion-boot-guard` stores each boot's counters at a clean
  shutdown (`/var/lib/centurion/evidence.json`, last 40 boots, 30-day
  half-life, boots under ten minutes ignored). Autotune adds them to the running
  boot's. Before, only the running boot counted - and a freshly booted machine,
  which is what a calibration asks for, has no history: those rules never fired.
  Nothing runs while the machine is up; the file is written once, at shutdown.
- **Without the calibration.** The load phase's ballast is hours' worth of
  allocation stalls and direct reclaim. `centurion-calibrate` records what the counters
  gained during its sessions (`/run/centurion/calib-evidence.json`,
  per boot); autotune and the shutdown record subtract it, and the 5-minute
  pressure averages are not read for ten minutes after a session. Before, an
  autotune run after a calibration in the same boot read its own test load as the
  machine's habit.

The report header shows the stall shares, the hours and boots behind them, and
how many minutes of calibration were left out.

## Anchored at boot defaults

The machine's own boot state is the reference, not a constant: `centurion-boot-guard`
snapshots every tunable after the kernel, the distro and your `sysctl.conf`
have run, but before TLP and before any preset
(`/var/lib/centurion/defaults.json`; `clean` = no TLP/Centurion yet;
a clean snapshot of a kernel is never replaced by a dirty one). TLP's udev rule can start it while the
hardware is still being found, before any service; the snapshot then says so (`unclean`) and only the
settings TLP manages are in doubt. Enable it once:
`rc-update add centurion-boot-guard boot` / `systemctl enable centurion-boot-guard`.
Without it the centurion-tune boot op takes the snapshot, else the kernel defaults are the reference.
The radio switches (`rf.wlan`, `rf.bluetooth`, `rf.wwan`) are never in the snapshot: early in boot
rfkill still holds whatever the drivers came up with, and systemd-rfkill / NetworkManager restore the
real state later, so a snapshot value of "radio off" is an accident of timing, not a default
(older snapshots that hold them are read without them).

For every scored knob:

- the boot value is the reference; a live value that drifted goes back to it
  when no candidate wins;
- distance from it costs modesty (log2 for numbers), and a number may move at
  most **2×** away (up to 8× for evidence-driven knobs such as
  `watermark_scale_factor`, in proportion to the reclaim evidence);
- a calibration that started from another value than this boot's (another kernel, distro or
  `sysctl.conf`) still counts: when the boot value was measured too, effects are the difference
  between the two values and the joint pass weighs the knob against the boot value. A boot value
  that was never measured keeps the knob out of the joint pass; the notes name those knobs, and a
  calibration from the present boot state measures them;
- **0 is a mode, not a dose**: where 0 switches a feature off (writeback
  throttling, boosted reclaim, background compaction, NVMe APST, codec
  power-down, …) going to or from 0 costs like a choice. As a dose it sat ten or
  more doublings from any boot value, so earlier versions silently dropped every
  "off" candidate whenever a boot snapshot existed. No dose is interpolated
  between 0 and a setting either;
- the THP group starts from the boot THP configuration when the kernel honours it;
- **learning:** every apply of a guarded knob and every guard rollback is
  counted per key (`outcomes.json`). A rollback adds a stability cost of
  0.6 × rollbacks / (applies + 1); two rollbacks retire the key's alternatives
  — autotune only offers its boot value from then on.

`vm.dirty_*` is the exception: the boot default is a share of RAM that knows
nothing about the disk, so those two stay derived from the write rate.

## Machine signature (calibration)

`sudo centurion-calibrate` builds a **signature** of this machine: what every CPU,
scheduler, memory and storage knob does here, alone and next to the others, idle,
under load and on the disk. Records accumulate
across runs in `/var/lib/centurion/signature.json`, tied to a
hardware fingerprint (DMI product, CPU model, RAM ±2 %; a signature of other
hardware is set aside, not merged).

**Plan.** Generated from the tunable table (CPU, Scheduler, Memory, Storage groups),
minus keys that are structural or unsafe to flip — CCD governor and EPP roles,
CPU offlining, driver switches, firmware power/thermal limits, the watchdog,
khugepaged pacing (needs minutes), the periodic writeback interval and data age
(5–60 s: longer than a run, so a run cannot see them) and the like
(`centurion-calibrate --list` shows the plan, every excluded key and why). Candidates:
all options for choice rows, the flip for switches, live ÷2 / ×2 for numbers, and
per-key ladders where that is wrong (swappiness 60…180, watermark headroom
128/256/512 MiB, boost ≤ 15000, per-CPU page lists 8/32/128, read-ahead
¼…4× the live value, writeback throttling off / ½ / 2× / 4×, shorter queue depths
only, …). Ladders stay inside autotune's trust region: a dose it could never pick
is a wasted run.

**Frequency caps.** One value per row, not a ladder. On an X3D chip each die's cap is tried
on the quiet machine: 4.4 GHz on the V-Cache die (the desktop rule's cap) and 70 % of the
maximum on the frequency die. Only the Desktop goal uses the result, and a measured loss
takes its cap back; the other goals keep their own rule. A cap on a die whose boost ends up
off is left out, because the base clock is lower. On Intel `max_perf_pct` is tried at 70
(ignored by Gaming and Throughput) and `min_perf_pct` at twice its live value.
`cpu.dynamic_epp` is out of the plan: switching it lets the kernel rewrite every policy's EPP
behind the journal, so the run measured an EPP change and later runs started from another
EPP than the reference. Rows an older version logged for it stay in the model as context.

**Kernel work and interrupts.** `wq.cpumask` and `irq.affinity` are tried on every CPU against
the frequency die (X3D) or the E-cores (Intel hybrid). Gaming keeps them off the game's
cores whatever was measured. `irq.affinity` is skipped while irqbalance runs.

**Switches** (`calib::SWITCH_KEYS`): `sched.ext`, `cpu.smt`, `cpu.pstate_status`, `cpu.intel_pstate_status`. Each
replaces what other rows act on, so a run changes one of them and nothing else, and the design never combines them.
Their runs stand next to the space-filling ones, take at most 15 % of a phase (one run at least), least measured first,
and stop after 6 runs per value. `sched.ext` tries every installed scheduler and the modes that start it with
other arguments (`lavd.gaming`), so `sched.ext_mode` has no runs of its own; it is skipped while a scheduler
runs already. SMT is only ever switched off, for a run. Autotune does not follow these results: they are in
`--show`, and the choice stays yours. The same holds for `kernel.sched_rt_runtime_us`, whose stock limit is compared
with none, on 6.12+ only, where the kernel keeps time for ordinary tasks by itself.

*What they reset.* A new driver mode starts every policy with its own governor, limits and EPP, and SMT takes
CPUs away. Before such a write every CPU row's files, the scheduler domains' and (SMT) the interrupts' go into the
journal. The restore puts the switch back first and then writes what differs. nvidia-powerd is stopped
while CPUs are offline and started again afterwards.

*After a kill.* Every calibration has a guard process in a session of its own. When the calibration ends in
any way, SIGKILL included, and a journal is left, the guard runs `--restore`. After a crash of the whole
machine these settings are back by themselves, and the in-flight record keeps the value from being tried again.

**Interrupts of the NVMe drives.** `irq.nvme`, `irq.nvme1` and `irq.nvme2` are tried the same way in
the storage phase, a numbered row only for the drive the suite reads from (`--dir PATH` picks
the other one). The kernel places the disk queues itself, so only a drive's control interrupt
moves and an effect is unlikely; the data will show it and leave the rows out. Autotune uses
`irq.nvme` where its own rule only repeats the stock spread, never in Gaming, and never
chooses a numbered row: the number may name another drive later.

**Floor under a power limit.** `cpu.floor_freq` is tried in the load phase, where the package can reach its
limit. Gaming keeps the rule's value, because a game shares the limit with the graphics card
and no benchmark loads that. The row exists only on CPUs with AMD's CPPC Performance Priority.

**Rows with an estimate that are measured.** `effects::MEASURED` names rows of the hand-set
table the existing benchmarks can see: long kernel jobs and wait accounting, the 16 KB to
1 MB shared-memory pages (`always` is left out: the wasted memory is not seen), and in the
storage phase the limits per disk, the NVMe scatter-list threshold and the writeback
threads. On other hardware: UMWAIT, C1 demotion, and the ondemand / conservative rows while
that governor is in use. At most two values each. `cpu.wake_latency_ccd1` is tried at 20 and
200 µs; when autotune picks it, the limit of the whole chip leaves the preset.

**Settings the benchmarks cannot judge.** `vm.overcommit_memory` with its companions
(`vm.overcommit_ratio`, `vm.user_reserve_kbytes`, `vm.admin_reserve_kbytes`),
`vm.lowmem_reserve_ratio_dma32`, `kernel.sched_rr_timeslice_ms`, `kernel.watchdog_thresh`,
`kernel.watchdog_cpumask`, `net.tcp_ecn_option`,
`kernel.split_lock_mitigate` and `fs.fuse_max_pages_limit` are out of the plan. No
benchmark depends on them, and strict overcommit (2) can stop a game, a browser or Wine
from starting while memory is free: that is never tried unattended. What an older
signature holds for them decides nothing; the split-lock rule of autotune stays.

**Frequency floor.** `cpu.min_freq` is measured on the quiet machine (idle power, frame
loop, game-loop frame time and power): the two floors `lowest_nonlinear` and
`cpuinfo_min` against each other. Autotune follows the measurement where the benchmarks
see an effect and its rule otherwise. A floor that is neither of the two, or differs
between cores, is not measured. Intel offers one floor only, so there is nothing to compare.

**V-Cache preference.** `cpu.x3d_mode` (X3D chips with the `amd_x3d_vcache` driver) is
measured on the quiet machine: `cache` against `frequency` in the game loop, the cache loop,
single-thread speed and idle power. Not in the load phase: its spinners take the preferred
die, and the probes would measure the other one. Autotune follows the measurement where the
benchmarks see an effect and its rule otherwise (`cache` for gaming, `frequency` for
throughput). Gaming always keeps `cache`: a game belongs on the V-Cache die, while the
benchmark loops may land on either. Compare a real game with A/B verify.

**Boost of the frequency die.** On an X3D chip with a boost file per die (kernel 6.11+) the
frequency die's boost, `cpu.boost_ccd1` or `cpu.boost_ccd0`, is measured on against off, on
the quiet machine. The desktop rule turns it off; a measured loss takes that back. Gaming
and power saving ignore the result. The global `cpu.boost` row is not measured there: it
writes both dies and would overwrite the other row. The benchmarks put no load on the
graphics card, so what the saved power gives the GPU in a game is not in the result.

**One EPP for both dies.** On a CPU with two CCDs the global EPP row is hidden and the
CCD rows are roles, so EPP was never measured there. `cpu.epp_dies` is a measurement key
without a row of its own (like `launch.slice_us`): it writes one value to both CCD rows,
and every run of the session starts from its reference on both. Values: performance, 64
(only where the driver takes numbers: amd-pstate since 7.1, intel_pstate with HWP EPP),
balance_performance, balance_power, power. It is skipped while a governor is
`performance` or dynamic EPP is on. Autotune lets a measured value replace the goal's rule
only when the rule's own value was measured too and loses by the margin; while gaming on an
X3D part only the V-Cache die changes, the frequency die keeps its role.

**Design, not a queue.** The old flow measured one knob at a time (`ref, c1 … cn,
ref`), so every effect rested on two or three runs, interactions were never
seen, and a change had to prove itself alone. The default mode is a
**sequential experimental design** whose depth grows with the budget:

| depth | budget | runs/phase | space-filling | runs change | batch | confirm | chased interactions | dose refinements |
|---|---|---|---|---|---|---|---|---|
| lean | ≤ 20 min | ≤ 240 | 55 % | 3–7 (45 %: 2–4 in one cluster) | 5 | 2× | — | — |
| deep | ≤ 50 min | ≤ 520 | 50 % | 4–9, 20 % crowded with 8–14 | 6 | 3× | 8 | 4 |
| max | > 50 min, `--all` | ≤ 1000 | 45 % | 4–10, 35 % crowded with 10…half of all knobs | 8 | 4× | 16 | 8 |

(`--depth lean|deep|max` fixes the shape.) The budget is kept by wall clock — the
measured cost per run, not the estimate — so fitting time and slow runs are
counted.

**Progressive lean sessions.** A short session without `--depth` does not
repeat the same lean shape: it builds on the log and spends its time on the
next thing the data lacks, per phase, so 15-minute sessions started whenever
the machine is free (or `--sessions N` back to back) add up to a deep
calibration:

| stage | until | what the session does |
|---|---|---|
| base | every value of every knob was in ≥ 6 runs, counted by what the model gives them: a disturbed or old run is part of one, and runs of another kernel bring a value at most 5 of the 6 runs | lean space-filling (knobs that are new — new kernel, new tunable — first) |
| pairs | 90 % of knob pairs changed together in ≥ 2 runs | space-filling aimed at the pairs never seen together, interaction doubt |
| crowd | max(24, knobs) runs with ≥ 8 changes | half of the runs change 8–14 knobs at once |
| refine | one refinement session ran | doubt-driven runs, dose midpoints around the optima, 3× confirmation |
| polish | — | rotating, the least-run first: interaction/triple doubt · crowd · dose refinement |

The first three stages are read from the data itself (runs of deep/max
sessions count too); every session's strategy is noted in the signature
(`strategies`). When a progressive session's decisions are settled before its
time is up it keeps filling coverage gaps instead of stopping. `--list` shows
each phase's stage and what the log holds. A value no run can hold - unsafe on
its own (an OOM kill, a freeze, the memory brake twice), or refused by the kernel
in the phase's newest session - is left out of these counts: it can never reach
6 runs, and one such value kept every later session in the base stage.

1. *Space-filling start.* Every run changes a random set of knobs together,
   balanced so every knob, every value and every **pair** of knobs appears
   about equally often — counting the runs already in the log, so a new
   session fills the gaps of earlier ones. Values too: a knob's value deck holds
   only its least-measured values (log included), so a value the log lacks is
   drawn until it has caught up (the decks used to start over blind each session,
   while the Base stage waits for every value to have 6 runs); a drawn
   configuration that repeats an earlier one is not run, and its values go back
   to the bottom of their decks instead of being lost. Part of the runs change several
   knobs of one coupled cluster (memory/reclaim/THP/writeback, or CPU
   frequency + scheduler); crowded runs (deep/max) change many knobs at once —
   saturation and higher-order effects live there, and so does the optimum.
   A reference run every 6th run. Idle and load phases are designed separately;
   the time is split so each knob gets a similar number of runs.
2. *Runs chosen by doubt.* After each batch the model asks, for every goal,
   which decisions ("change this knob / leave it") are still uncertain and —
   deep/max — which **interactions** among the knobs that matter are still in
   doubt (the 2×2 contrast of two knobs in the context of the goal's optimum),
   and picks the next runs by the **expected drop in the chance of a wrong call**
   per second of run time. For every doubtful contrast a one-step Gaussian update
   gives its posterior variance after the run (per objective: covariance with the
   run, squared, over the run's predictive variance plus the noise; the run's
   variance and the covariance are widened by the fit's `var_scale` like the
   contrast's own variance - before, only the contrast's was); the expected
   probability of a wrong call afterwards averages over where its mean may move
   (preposterior, so a contrast sitting on its margin gains most, not nothing).
   The sum over contrasts and goals is divided by the run's expected duration (a
   heat-soaked run adds its soak). Measured on the offline simulator
   (`sim::sweep`, 16 seeds x 6 noise/budget cases, two seed sets): the decision
   quality is unchanged within noise (0.6436 vs 0.6457 before; ±0.01 between seed
   sets). Two fifths of each batch (2 of 5) are not chosen by doubt: they go to the
   knobs and values measured least so far, because doubt never returns to an effect no
   goal's decision hangs on. On the synthetic machines this raised the detection of
   strong effects from 0.86 to 0.93 at the same number of runs (mean regret 0.075 to
   0.079). The phase stops early when the expected number of
   wrong decisions drops below 0.35 and no interaction is left in doubt.
3. *Dose refinement* (deep/max). For numeric knobs of the predicted optima the
   geometric midpoints between the chosen dose and its measured neighbours (never between
   "off" - 0 or -1 - and a setting: that is a mode, not a dose)
   (rounded to the knob's grid: 100 MHz, thousands, hundredths of the dirty
   window) become new levels and are measured inside that optimum.
4. *Confirmation.* The best configuration the models predict per goal is
   measured (2–4×) and compared with the prediction: `as predicted` or
   `SURPRISE` (tolerance: twice the prediction's sd combined with the goal's run-to-run noise
   as the model measured it, or as this session's own reference runs scatter when that is more); either way it joins the data. The count is
   kept in the session's quality record (`checks`, `surprises`), and every check (and every
   `--verify` with a prediction) is logged as (predicted mean, sd, observed) in the signature's
   `predcheck` (last 200). `--show` prints the share of the last 50 inside ±2 sd and a five-bin
   PIT histogram; below 70 % (with ≥ 10 checks) autotune adds a warning note. A bias shows
   there only once it is large, so the sign is checked too: the checks of one calibration run and
   phase count as one (its goals share their runs), and when at least 6 of them fall short of
   their predictions by more than 0.5 sd on average, more than two standard errors under 0,
   `--show` and autotune say that the predicted gains are optimistic (the configuration checked
   is the one predicted best, which favours lucky estimates). **Rule:** when more than 30 %
   of the phase's checks in its last 4 sessions with confirmations (at least 3 checks) were
   surprises, the next progressive session of that phase chases doubt - the
   `lean/polish-doubt` shape (doubtful interactions and triples) - as soon as the coverage
   stages are done (from the crowd stage on), out of turn. A surprise says the model misses
   something; more random coverage does not find it, chasing its doubtful interactions does.

Every run measures **all four objectives** (latency, throughput, power, memory;
union of the benches the phase's knobs need), so any goal or custom weights are
decided from the same data — experiments are goal-agnostic, fits are per
objective and combined per goal without refitting.

**Phases.** Idle: quiet machine (idle power, single-thread work, wake-up, frame-loop
and thread ping-pong latency, the game loop, the contended window, short jobs,
heap probes). Load: a ballast child holds memory down to
max(1 GiB, 5 % RAM) free, re-faults 64 MiB blocks and keeps half the CPUs busy
(the same CPU suite, allocation stalls/s, heap probe, package power).
Every 4th ballast block is small pages with every other page freed again and is
re-made now and then (compaction heals it): free memory without a free 2 MiB
block, as on a machine that has been up for days — what THP defrag and the
compaction knobs really meet.
IO: the storage suite (below) on the disk holding `--dir`, nothing else running
and no ballast — the I/O knobs live here only, so storage metrics no longer
dilute the CPU/memory objectives (nor their noise the CPU/memory knobs; before,
every idle run carried the I/O benchmark and a 20 % fsync gain shrank to a
seventh of the latency objective).
Single-thread work, the frame loop, the wake-up sleeper and the ping-pong pair run as fresh threads in
several short sub-runs, so one scheduler placement (V-Cache vs frequency CCD, same core
vs another) does not decide a whole run. Package power reads only the RAPL package
domain (not psys or the MMIO duplicate) and survives counter wrap-around; the power
source (battery or RAPL) is fixed for the whole session. CPU time used by other
programs during a run is metered (kernel threads such as kswapd/kcompactd are
not counted — they are part of what the knobs change); a run where others kept
more than 0.6 CPU busy counts proportionally less.
Brakes: the ballast dies at once if MemAvailable < 256 MiB or PSI memory
full > 40 %; it is the OOM killer's first target. A run that caused an OOM kill
is bisected (halves, at most 6 extra runs) to the smallest set of changes that
still does; a single value is stored as **unsafe**, a combination as an
**unsafe set** — neither is ever picked (subsets of an unsafe set are fine). Every half run of
the search counts as an attempt in the phase's time budget (they were timed but not counted, so
the cost per run looked higher and the phase ended early), and a half that ran without an OOM kill
is an ordinary run of the design. A loaded run the memory brake stopped is thrown away, but the
event is kept (`brakes`, last 40): when the brake fires under the same configuration again, or
under one that contains it or is contained in it, the smaller one becomes **soft-unsafe**
(`soft_unsafe`): left out of the calibration's designs, and in autotune a configuration holding it
pays a stability cost of 0.25 × the stability weight (a price, not a ban).

**THP.** Tested as its own family: the `thp` group (enabled never / madvise /
always, each with or without 16–64 KiB mTHP), `thp.defrag`, `thp.shmem_enabled`
and the 128 KiB – 1 MiB mTHP sizes as separate knobs, idle and loaded, and so is
`thp.mthp_shmem_64k` (within_size / never; `always` wastes memory this probe cannot see). The heap
probe (a disposable child, 2 MiB-aligned heaps) measures what THP changes:
sparse-heap footprint (bloat), fault latency and huge-page coverage of a plain
heap, dependent random loads over a plain heap (TLB reach programs get without
asking), over a `MADV_HUGEPAGE` heap (programs that opt in, with its per-2 MiB
fault p99 — defrag/compaction stalls) and over shared memory (memfd,
`shmem_enabled`). `centurion-calibrate --only @thp` runs just this family (`@mem`,
`@cpu`, `@sched` likewise).

**Measuring tails.** Every latency figure is the expected shortfall at p99 —
the mean of the worst 1 % of the window's samples, at least 5. A single order
statistic of a short window jitters more than the effects being measured (p99
of 40 fsyncs is simply the maximum). A tail is reported only with at least 20
raw samples and an estimated effective count of 10. Separate bursts must each
contain at least five raw samples and two effective samples; overlapping job
launchers use the largest individual effective count, not their sum. The
estimate discounts positive short-lag autocorrelation (up to 64 lags) in time
order; it is a screening heuristic, not a p99 confidence guarantee. Constant,
invalid or insufficient windows cannot justify a tail. Medians and other
available metrics remain usable, and missing tails stay missing rather than
zero. Adaptive wake-up stopping also requires adequate evidence in each window
within its existing duration cap. No extra probes are added. Previously stored
rows do not contain the raw time series and cannot be retrospectively screened.

**Frame loop.** A thread wakes every 4 ms (240 Hz) on an absolute deadline,
runs a fixed piece of work over a 256 KiB working set and records deadline →
done. That is what a game's frame loop or a compositor meets: timer wake-up,
C-state exit and how fast the clock comes up for a short burst after idling
(EPP, boost, idle governor, wake-up QoS). The sleeper (wake p99) and the
sustained spin (1-thread work) each see only part of it.

**Workloads the knobs act on** (benchmark set 4). The earlier CPU suite had two
kinds of load: a core that is 7 % busy (frame loop) and cores that are 100 % busy
(1-thread and all-thread spin) on a machine with free CPUs. Most CPU and scheduler
knobs do their work in between, or only when CPUs are short:

| probe | metric (objective) | what moves it |
|---|---|---|
| **game loop**: 125 Hz frame, main thread ~60 % busy (4.8 ms fixed work, 1 MiB set), a 2.4 ms job to each of 3 worker threads per frame; frame ends when all are done | typical frame time (thr = fps), frame tail (lat = 1 % lows) | EPP, per-core EPP boost (acts on cores more than half busy), boost, CCD clock caps, C-states, where job threads wake up |
| frame loop, 240 Hz, 7 % busy | tail and now also the **median** (lat) | timer wake-up, C-state exit, clock given to a mostly idle core; the median carries the same effect at a fraction of the tail's noise |
| **contended window**: 1.5 spinning threads per CPU plus the frame loop | all-thread work, work/joule, frame tail with every CPU taken (lat) | slice, preemption, wake-up placement, migration cost, BORE - with free CPUs these have nothing to decide |
| **short jobs**: half the CPUs keep starting a child that faults a fresh 8 MiB heap, works 2 ms and exits | jobs/s (thr) | placement and clock ramp of new tasks, exec/fault path, THP; under load: reclaim on every fresh heap |

The fixed work is sized once per session, before any knob is touched (iterations
per millisecond at full clock, best of 12 windows), so it never scales with the
clock a setting gives. A CPU run takes about 6.7 s idle and 4.2 s loaded (5.4 / 2.5
before): fewer runs per session, each of which can see the knob it changes.
`kernel.sched_burst_cache_lifetime` (BORE) is no longer excluded - the short jobs
are the fork benchmark it lacked.

**Cache-bound game loop** (benchmark set 5). Every probe above works inside L2
(the largest working set is 1 MiB), so a 96 MiB V-Cache die and a 32 MiB
frequency die differed by their clock only - and a spin loop always prefers the
clock. The settings whose whole point is *which L3 a thread sits on* (cache-aware
balancing and its tolerances, preferred-core ranking, wake-up placement, buddy
and migration-cost settings, workqueue scope) were measured blind, or with the
sign of the clock.

| probe | metric (objective) | what moves it |
|---|---|---|
| **cache-bound game loop**: the game loop's frame (125 Hz, main thread + 3 jobs), the work being dependent loads over one shared set of half the largest L3 (48 MiB on a 96 + 32 MiB part): 2.4 ms for the main thread, 1.2 ms per job where the set is cached | typical frame time (thr), frame tail (lat) | all four threads on the L3 that holds the set, on the smaller one, split over both, or just migrated; THP (the set is a plain heap) |
| game loop, same run | **frame pacing**: mean frame-to-frame change over every frame (lat) | the stutter the tail shows, at a fraction of its noise (the tail is the five worst frames of a window) |
| game loop, same run, quiet phase | **package power** while it delivers its fixed frames (pwr) | what EPP boost, core boost and C-states cost for the same frames |

The loads per frame are sized once per session (`cache unit`: a thread pinned to
each L3 domain in turn, the best one counts), before any knob is touched. The
set is a line-granular single random cycle: no prefetcher follows it, and every
line is visited before any repeats, so its whole size has to stay cached.

The calibrator runs its probes with a timer slack of 1 ns. With the default
50 µs the kernel may deliver every sleep and deadline that much late - a
constant the size of the effects the idle governor, C-state and timer settings
have on a wake-up.

A CPU run now takes about 7.9 s idle and 5.4 s loaded (with the burst-job tail); the plan has
fewer levels to cover. Rows of benchmark set 4 are kept and count 60 %.

**RCU wait** (idle phase, only in a session with one of the five `kernel.rcu_*` rows, about
0.4 s per run). `membarrier(MEMBARRIER_CMD_GLOBAL)` is `synchronize_rcu()` and nothing else:
the wait that loading a module, starting a container or changing a cgroup sits through. The
mean of up to 64 waits in 350 ms, each started at another point of the tick (back to back they
lock to it and last a whole number of ticks), next to one computing thread (on an empty
machine the first check ends every wait and the later-check row could never show). It is read
against 100 ms, the time in which an action feels immediate: a wait of 8 ms cut to nothing is
worth 7 % of its family, not a thousandfold gain. Not measured under load, where the wait flips
between two lengths with where the threads happen to sit, nor on `nohz_full` kernels, which
refuse the call. What the interrupts of expedited waits cost other programs is not measured.

**Wait for the GPU** (idle phase, only in a session with `irq.nvidia`, about 0.3 s per run). `centurion-gpustress
wait` sends the NVIDIA card pieces of work of about 0.5 ms and takes the GPU's own time off what the program waited:
submission, interrupt and wake-up are left (*GPU wait*, latency). It is read against a tenth of a 60 Hz frame. On AC only
and never on a sleeping card, because the open device keeps the card awake. There is no such benchmark for an NPU.

**Collapse probe** (idle phase, only in a session with one of the three khugepaged limits
`thp.khp_max_ptes_none`, `_shared`, `_swap`, about 0.1 s per run). A heap filled with small pages asks
for huge pages, khugepaged visits it once, and two things are read: the memory it and its forked child
hold afterwards (footprint), and the time of a random load over it (throughput). A quarter of the heap
has a few empty pages, a quarter is almost empty, a quarter shares pages with the child, and a quarter
has pages in swap, so each limit decides about its own part. What the footprint costs a real program
depends on how its heap looks; this mix is an assumption. khugepaged is made to look at once by writing
its live `scan_sleep_millisecs` back: that ends its pause and changes no setting. It visits all
programs in turn, so other programs' heaps get their huge pages earlier than they would have, by the
limits of that run. After 1.5 s the run goes on without a result. The lines read fit in the cache, so
the time is the page walk almost alone; it is read against 100 ns, a load from memory. Not measured:
khugepaged's pace (`pages_to_scan`, `scan_sleep_ms`, `alloc_sleep_ms`), which shows over minutes, and
`khugepaged_defrag`, which acts only when no free 2 MB block is left. KSM is not measured either: its
result repeats, but it only says how fast pages merge that the benchmark itself made equal.

These groups are families of their own, and an objective sums over families, so the other rows
keep their scale and the benchmark set numbers stay as they are.

**Storage suite** (IO phase, `size` = 256 MiB, 512 with `--thorough`; unlinked
temp files):

| step | metric (objective) | what moves it |
|---|---|---|
| streaming buffered write + fsync, a 4 KiB fsync prober every 10 ms | write MB/s (thr), fsync tail (lat) | dirty window, scheduler, merging |
| cold sequential read, 128 KiB reads | read MB/s (thr) | read-ahead, merging |
| 4 KiB O_DIRECT random reads, queue depth 1 | random-read tail (lat) | scheduler |
| the same from several threads | IOPS (thr), busy CPU per read incl. irq (pwr) | iostats, add_random, nomerges, rq_affinity, scheduler |
| random reads while a second writer streams and commits | read tail under writes (lat) | writeback throttling, scheduler, queue depth, dirty window |
| sparse first touches of a cold mmap | mmap fault tail (lat), page cache brought in (mem) | read-ahead (fault read-around) |

With a small-file row in the session (`calib::FILE_KEYS`: three ext4 rows, four F2FS rows of
the two slots and the F2FS memory share) two more steps run, about 0.2 s per run:

| step | metric (objective) | what moves it |
|---|---|---|
| list 8192 files in 64 directories with every file's record, straight after the cache drop | cold file listing ms (thr) | ext4 inode read-ahead, F2FS directory read-ahead |
| write 256 files of 4, 32 and 128 KiB, every 8th fsynced, then commit; median of 3 rounds | small files written ms (thr) | ext4 small-file limit and preallocation, F2FS accounting |

The listed files are made once per session, in a private `.centurion-files-*` directory in
`--dir`. It is removed when the session ends; after a crash the next session removes it. The
new files add 13 MiB of writes per run. A row is left out when `--dir` is on another file
system or another F2FS volume, or with `CENTURION_IO_SCOPED_CACHE` (no global cache drop, so
no cold listing). The rows of a numbered F2FS slot are measured for the report only: the
number may name another volume later, so autotune does not pick them.

The disk is the one holding `--dir` (default: the first of `/var/tmp`,
`/var/cache`, `/home`, `/` on a local disk; found through mountinfo, LUKS/LVM
slaves and partitions). tmpfs and network file systems are refused — they would
measure RAM. The Storage rows write every disk the same value, so the measured
disk speaks for all; point `--dir` at a game library to measure that drive.
A Storage row whose disks disagree (a USB stick next to the NVMe drives) is
measured from the suite disk's value; unplug removable disks before
calibrating. One IO run writes about 1.5 × `size`. The idle phase no longer
runs the I/O benchmark, so a full session writes less than before.

**Objective scale.** An objective used to be the mean of its metrics. A knob moves
the one or two metrics it acts on, so every benchmark added made every knob look
smaller: a 10 % better frame tail among eight latency metrics came out as 1.3 %,
under the 0.03 margin of that time whatever the evidence. An objective is the gain *summed*
over its scenarios, counted as if two of them carried it (mean × k/2, never below
the mean): that frame tail is worth 5 %, and a knob lands on the same scale whether
or not the session also ran the memory probes.

The scenarios are metric families (benchmark set 6, `Metric::family`): latency =
interactive wake-ups (wake, ping-pong, frame loop), the game (tail, pacing, cache
tail), a contended machine (busy frame tail, burst-job tail), memory (fault tails,
stalls); throughput = compute, game frame time, process start (short jobs, heap
fault-in), memory access (TLB probes, THP coverage, bandwidth); power = idle and
loaded; storage = its read and its write side. Inside a family the metrics are
noise-weighted, families count alike. Set 5 summed per *metric*: a change that moves
every metric (EPP, boost, C-states, the governor) came out 5.5× in latency and
throughput and 1.5× in power on the idle phase (6× / 1× under load), so power weighed
a quarter of what the goal said: a 3 % faster / 8 % hungrier EPP scored +0.087 for
the desktop goal. Now 2× / 2× / 1× (+0.007, under the margin).

The noise weights come from the session's reference runs pooled with this machine's
earlier sessions of the same phase and power source (the `baselines` record, worth 6
reference runs); a session with fewer than 4 reference runs used equal weights and so
put the same knob on another scale than a long one.

**Older signatures.** Idle/load rows and one-at-a-time records of benchmark sets
1-3 are dropped when the file is read (they were blind to most CPU and scheduler
knobs and would vote "no effect" against the new runs); those phases start over.
IO rows are kept and rescaled (the storage suite is unchanged), unsafe values and
unsafe sets stay. `centurion-calibrate` says so once; a few lean sessions rebuild it.
Signatures before format 10 (benchmark set 5, IO set 6) are brought to the family
scale when read: each row by the metrics its session's baseline recorded (else the
set's own list), exact for a change that moves its objective's metrics alike; they
count 60 % (device rows, one metric, stay current), and their fitted scales are
fitted again.

**From runs to a model** (`src/model.rs`). Per run and metric: log-ratio to the
session's reference runs (+ = better), clipped to ±0.5, then combined per
objective (scale above) **weighted by the metric's noise**: from the session's reference runs
(robust sd of the log values) w = 1 / (sd² + mean sd² of the objective) —
halfway between equal weights and inverse variance — kept within ⅓…3× of the
equal share (fewer than 4 reference runs: equal weights). A tail that jumps
30 % between identical runs no longer drowns a bandwidth that moves 1 %, and no
single metric can take an objective over. No noise thresholding, so small real
effects are not thrown away; a metric counts only if 80 % of the runs have it. The model is an additive Gaussian
process per objective (Bayesian regression in kernel form):

- main effects per value; numeric ladders use a random-walk prior over their
  ordered values (neighbouring doses share strength, doses between measured
  points are interpolated), unordered choices get one term per value;
- **every pair** of knobs, and from max(150, 4 × knobs) rows **every triple**,
  as kernel terms (elementary symmetric polynomials — no term list to
  enumerate); pairs inside a coupled cluster, pairs across clusters, triples
  inside and across each have their own prior scale; a knob that responds on
  its own carries more interaction prior (heredity): one mains-only screening fit per objective,
  a knob's strength per objective in units of that objective's noise (squared main coefficients
  per prior length over σ²), the strongest of them relative to the mean over the knobs. The
  screening used to fit the sum of the objectives, where a knob trading +0.10 latency for −0.10
  throughput summed to nothing and got the heredity of an inert knob (0.45 vs 1.61 for a
  latency-only knob; now 1.75 / 1.16 against 0.45). The screening scales are kept per objective
  (`idleh0` .. `loadh3`, the battery power one `…h2b`); the single key of older signatures
  (`idleh`) only starts each objective's search;
- each session has its own offset and trend, plus a slow drift over wall-clock
  time (thermal, background) that the reference runs pin down; prior scales and
  the noise level come from evidence maximisation and are kept in the signature
  (re-tuned every few batches). The noise of a run is Student-t (4 degrees of
  freedom), so a run something else on the machine hit counts little. The prior of the
  stand-alone effects is heavy-tailed too (Student-t, 1 degree of freedom, never narrower
  than the common scale): most knobs do nothing and a few do a lot, and one common scale shrank
  the large effects and read some of them as nil. The common scale has a boundary-avoiding
  prior: with little data its most likely value was often zero, which reads as "certainly no
  effect";
- **a score has a limit**: every metric's change is cut at ±0.5, and an objective read from one family
  (memory, power under load) is cut there as a whole. On a real signature 22 % of the idle memory scores
  and 52 % of the storage ones stood on exactly ±0.5. Two changes that each reach the limit still show
  0.5 together, but the model added them up to 0.9 and called the difference an interaction. A run at
  the limit is now fitted as "at least this much" (a censored observation, `model::cut_site`), and a
  prediction bends at the limit (`model::cut`). Predicting the repeated configurations at the end of
  each session from earlier runs only, the memory error (RMS) fell from 0.155 to 0.003 (idle, 55
  configurations), 0.110 to 0.029 (load, 35) and 0.068 to 0.018 (storage, 27). On 24 virtual calibrations of machines
  drawn from that signature's own model, which had no say in the design, the chosen settings gained 15 % more. The
  rules that choose the next run (`BATCH_BY`) were compared there too and came out level, so today's stays.
  Objectives of several families are untouched;
- **sessions are not equally good**: a session's own noise is read from its reference runs
  (robust sd, shrunk towards the typical session's with the few degrees of freedom a handful of
  references carry); a session that credibly scattered more counts by the variance ratio (down to
  a fifth). A busy or thermally unsettled session used to pull the effects - or inflate the noise
  every other session was judged with - at full weight;
- **honest intervals**: the leave-one-out residuals are checked against the model's own predictive
  spread (median z² against a standard normal's 0.455, shrunk towards 1 for small fits). When they
  are wider - an interaction the model has no term for, a drift it cannot see - every posterior
  variance is widened by that factor (never narrowed). Decisions, "seen" tests, the evidence weight
  `n` and the doubt that drives the next experiments all use the widened variance; `--show` and the
  autotune report say when it happened;
- the power objective keeps separate prior scales for battery and RAPL rows (`idle2b` / `idle2`):
  the battery's coarse reading scatters several times more, and a battery-fitted power model used
  to run on RAPL's noise level;
- diagnostics: leave-one-out R² and the share of 90 % intervals that hold; the same for a whole
  session left out, per phase **and objective** (their average hid objectives the model cannot
  predict: an R² of zero or less is named with "measure this phase again");
  the strongest credible interactions — pairs and triples, per objective, as
  **synergy** (more together), **overlap** (both help, less together) or
  **conflict** (together credibly worse than the better one alone) — are
  printed after a calibration and by `--show`. Rows decay with a 180-day
  half-life, another kernel (major.minor) counts 0.9 however many versions lie between, another BIOS or
  microcode 0.85, other `mitigations=` or `preempt=` boot parameters 0.5, rows from an older
  benchmark version 0.6, at most 1100 idle / 1100 load / 600 IO / 300 DEV rows kept per phase
  (oldest first; one shared cap of 1600 used to let long idle/load logs push out the rare IO and
  battery-only DEV runs), 1100 fitted per phase. The old
  one-at-a-time records stay valid: they join as single-knob rows worth half
  their evidence. Idle/load rows of an older benchmark set that changed an
  I/O knob stay out of the idle/load models (their objectives mixed storage
  metrics in); the I/O knobs are learned in the IO phase from scratch.

**Decisions (autotune).** Every quantity is a posterior. For a goal's weights:

- stand-alone effects for the per-knob rules and THP/dirty come from the model
  (`n` = how much the data narrowed the prior), replacing the estimate in
  proportion to the evidence as before;
- then a **joint pass** searches the best combination of all calibrated knobs
  together — coordinate ascent, joint moves of coupled pairs, restarts — on the
  posterior mean minus 0.5 sd, minus modesty and learned rollback risk, and a
  margin (0.016) that every change must pay by itself. Modesty counts half here
  (0.05 × deviation): these are measured values, not estimates, and with 0.03 and
  0.10 a knob needed a gain of about 6 %, so many small gains were lost one by one.
  The calibration still chooses its runs with
  0.03 and 0.10: with the decision's own values it was simulated at equal time, made changes on
  one machine where nothing had an effect and gained less where effects were small
  (`calsim.rs`, `search_thresholds`).
  On eight simulated machines that were not used to choose the values (`calsim.rs`,
  `joint_thresholds`) this took 233 changes instead of 132 and 42 % more true gain, and
  still none where no knob had an effect; with effects 0.4 times as large, 21 instead of
  2. 3 of these 254 changes made things worse. That was with a margin of 0.02; 0.016 on four of
  the machines took 198 changes instead of 183, 2.4 % more true gain, still none where no knob
  had an effect, and 2 changes that made things worse instead of none. Not checked on hardware: verify a preset
  as a whole with `centurion-calibrate --verify`. The per-knob choices are
  the starting point, so the outcome is never worse under the model; a rule's
  choice among them is held unless the model credibly contradicts it (see
  *Rules and measurements*), and a rule's value that was never measured is left
  out of the search;
- every change is then checked *in context*: gain of the whole combination
  minus the combination without that knob, lower bound `mean − 0.5·sd ≥ margin`,
  else the knob goes back to its reference (this is what drops a redundant
  second knob and keeps a pair that only pays together);
- interpolated doses are not offered for a knob that is part of an unsafe
  combination: they were never run, so nothing says that one next to the unsafe
  value is safe;
- kept: the boot-default trust region (2×, widened by one doubling for values
  the model has evidence for), unsafe values and unsafe sets, retired keys,
  the phase blend per goal (load share: throughput 70 %, gaming 60 %,
  desktop 40 %, power saving 20 %; a knob only one phase models keeps its full
  weight there; the IO model adds with the storage weight), scoped roles (cpu.epp vs cpu.epp_ccd0 — CCD roles stay
  structural), THP and the dirty window as fixed context;
- the `why` of a changed knob says what it gains alone and in context; the
  notes carry the predicted weighted gain ± sd of the whole combination.
- your weights still decide; stability risk still comes from the model and
  the guard's rollback history, never from a benchmark. The cost a rule gives a
  value (working-set protection: -0.25, -0.6 on a tight machine; writeback
  throttling off: -0.05) is charged in the joint pass as well: before, that pass
  weighed modesty and rollback history only, so a measured gain alone could buy a
  value whose risk no benchmark sees. A value the rule itself chose is not
  charged twice.

**Signature file.** `/var/lib/centurion/signature.json` is written atomically; the first write of
every process keeps the file it replaces as `signature.json.bak`. A file that cannot be read
(damaged, too large, wrong owner) is set aside as `signature.json.damaged-TIME` and the session
continues from the backup when that is this machine's; a signature of other hardware is set aside as
`signature.json.other-TIME` (before, a damaged file was treated as other hardware and the
calibration silently started from nothing). A file that would come near the 8 MiB read limit drops
its oldest design rows first.

**Evidence in the report.** Autotune notes, per phase, what its measured part rests on: runs and
sessions, model R², the share of 90 % intervals that hold, whether the uncertainty had to be
widened, rows of another kernel, and the age of the newest run (a fresh session is suggested past
120 days).

**Safety:** refuses while an Optimizations preset is active (Restore
originals first), holds the tune lock, journals every original before
writing, restores after each knob and on Ctrl-C; `sudo centurion-calibrate --restore`
after a crash. A phase that ends early (Ctrl-C, a key press during a boot calibration, the
charger gone for good, the ballast braked repeatedly, a failed write to the ledger) first commits the runs
it measured since its last commit; they used to be dropped - up to the whole space-filling
stage, which commits only at its end. The daily write limit (`--io-budget`, 20 GiB, counted per UTC day over every session)
is no such end: the storage phase is planned for the runs that still fit (at what a run of this session really
wrote), including its closing reference and confirmation, and its other time goes to the other phases; below five
runs the phase is left out. When the runs write more than expected and the limit comes early, the time left goes to
the phase with the largest share. `--verify --io` checks before its first run how many rounds the limit allows. Power on AC is the CPU package only (RAPL); device power
states need a run on battery.

```sh
centurion-calibrate --list [--budget N]            # knobs, excluded keys, depth, runs and time per phase, rows logged
sudo centurion-calibrate --scene Gaming            # measure in the Gaming scene's power context
sudo centurion-calibrate --verify "Auto Gaming"    # the whole preset against the boot state (ABBA)
sudo centurion-calibrate --gpu-coupling            # while a GPU-bound game runs: CPU-GPU power coupling
sudo centurion-calibrate --wifi-probe              # connected to Wi-Fi: what power save adds to the way to the gateway
sudo centurion-calibrate --wifi-probe --only net.iwlwifi_uapsd   # the same for the adapter's own sleep (Intel, Realtek)
sudo centurion-calibrate --field ~/flm/*.csv       # import game sessions' frame-time logs (A/B)
sudo centurion-calibrate --schedule-boot --sessions 4   # calibrate at the next boot (idle, on AC)
centurion-calibrate --status                       # boot calibration status
sudo centurion-calibrate                           # 15-minute progressive lean session (next stage of what the log lacks)
sudo centurion-calibrate --sessions 4              # four of them back to back: start it and walk away
sudo centurion-calibrate --budget 60               # max depth: crowded runs, interactions chased, doses refined
sudo centurion-calibrate --budget 30 --only @thp   # the THP family only (also @mem, @cpu, @sched, @io)
sudo centurion-calibrate --only @io --dir /mnt/games   # storage only, measured on the games disk
sudo centurion-calibrate --budget 30 --phase load  # load phase only
sudo centurion-calibrate --seed 7 --no-confirm     # other random design; skip the confirmation runs
sudo centurion-calibrate --oat                     # legacy one-knob-at-a-time flow
centurion-calibrate --parked --verdicts            # settings left out of calibration, and what the data say about the others
sudo centurion-calibrate --park KEY                # leave a setting out; --unpark KEY measures it again
centurion-calibrate --show                         # effects per value (n = evidence), pair/triple interactions, model quality
```

All options:

| option | effect |
|---|---|
| `--budget MIN` | time for the session (default 15), split between the idle and load phases; kept by wall clock. ≤ 20 min = lean (progressive unless `--depth`), ≤ 50 deep, more max |
| `--all` | no time limit: max depth up to its run cap (1000 per phase) |
| `--depth lean\|deep\|max` | fixed shape regardless of budget; `lean` turns progression off |
| `--sessions N` | N sessions back to back (1–48); progressive ones each take the next stage |
| `--phase idle,load,io,dev\|both` | only these phases (default `both` = all) |
| `--only K1,K2,…` | only these keys; group aliases `@thp` (thp group, defrag, shmem, mTHP sizes), `@mem` (Memory), `@cpu` (CPU), `@sched` (Scheduler), `@io` (Storage rows + dirty window) |
| `--groups G1,G2,…` | only these groups of knobs: `cpu`, `idle` (sleep and wake-ups), `sched` (timing), `balance` (core placement), `bore`, `memory`, `thp`, `storage`, `devices`. Every tested knob is in exactly one |
| `--thorough` | every measurement window ×1.6 and a 512 MiB I/O file (less noise, slower runs; `--oat`: two rounds per knob) |
| `--dir PATH` | directory for the storage suite's temporary files, on the disk to measure (default: first of `/var/tmp`, `/var/cache`, `/home`, `/` on a local disk) |
| `--seed N` | another random design (default fixed, so a session is reproducible) |
| `--goal G --own-weights JSON` | plan the runs for these Autotune weights too, besides the four goals (*Calibrate now* offers it when the goal's weights are changed) |
| `--no-confirm` | skip the confirmation runs of the predicted optima |
| `--oat` | legacy one-knob-at-a-time flow (no interactions, no IO phase) |
| `--list` | the plan: knobs and values, excluded keys and why, depth or progressive stage per phase, runs and time, rows logged (no root needed) |
| `--list --json [--need]` | the same as data, with the state of every group: coverage, minutes the first look still takes, knobs still open. `--need` also fits the model and ranks the groups by the expected loss of deciding with today's knowledge |
| `--show` | the signature: effects per value and phase, model quality, pair/triple interactions (no root needed) |
| `--parked [--verdicts] [--json]` | settings left out of calibration and why; `--verdicts` also judges the others (no root needed, see *Settings left out of calibration*) |
| `--park K1,K2,…` / `--unpark K1,K2,…` | leave settings out of the calibrations to come / measure them again |
| `--restore` | (the guard of a killed calibration runs it by itself) put back every value an interrupted run left changed (journal in `/run/centurion/calibrate.json`), the scene power context, the fan mode, the Wi-Fi adapter of a killed probe; clears a dead calibration hold |
| `--scene NAME` | measure in a scene's power context (profile, firmware limits, fan); put back afterwards |
| `--fan-max` | hold the fans at full speed on AC for the session (default: they follow their own curve) |
| `--heat` / `--no-heat` | force heat as a design factor on / off (default: deep/max and progressive stages from "crowd") |
| `--verify NAME [--rounds N] [--io] [--phase load] [--goal G\|all] [--sequential]` | the whole preset NAME against the boot state, ABBA |
| `--gpu-coupling [--secs S]` | CPU-GPU power coupling while a GPU-bound load runs |
| `--wifi-probe [--only KEY] [--secs S]` | answer times of the local gateway with Wi-Fi power save, or the adapter's own sleep switch KEY, on and off (default 180 s) |
| `--field LOG... [--game NAME]` | import game sessions' frame-time logs (see *Field evidence*) |
| `--schedule-boot [--sessions N] [--budget MIN] [--scene NAME]`, `--cancel-boot` | calibration at the next boot |
| `--status` | boot calibration status (JSON) |
| `@dev` (with `--only`) | the device power-state rows (DEV phase, battery only) |

A numeric option (`--budget`, `--sessions`, `--rounds`, `--seed`, `--secs`, `--io-budget`) whose
value is missing, not a number or negative ends the run with an error (it fell back to the
default silently: `--budget 30m` ran 15 minutes, `--budget nan` ran without a time limit).

Needs root, a clean state (no active Optimizations preset) and the tune lock;
Ctrl-C at any point restores everything and keeps what was measured. For
device-level power, run once on battery (on AC the power figure is the CPU
package only).

Run it again to add evidence: rows accumulate, and the next design starts where
the doubt is. Offline check of the design against a noisy synthetic machine
(same number of runs, same decision rule, net utility): `cargo test -p
centurion-helpers --bin centurion-calibrate sequential`; the noise/budget sweep is
`cargo test --release -p centurion-helpers --bin centurion-calibrate sweep -- --ignored --nocapture`.

### Settings left out of calibration

A session that ends normally judges every setting of the whole plan and stops measuring those the data show to
have no effect, so later sessions spend their time on the rest. Only the measuring stops: the rows stay, and
autotune keeps its rule for the setting and what the model knows about it.

"No effect" and "not measured enough" are kept apart. A setting is left out by data only when

- every value the plan offers was measured in at least 3 sessions, in every phase the setting belongs to;
- the newest runs of those phases used the benchmark set this session uses;
- every objective that counts has a model (one that no run of the phase could measure is named in `unmeasured`);
- for every value, goal (and your own weights, if the session was given them) and measured context, the 80 % interval
  of the effect lies inside the joint pass's margin, for the setting alone and on top of the goal's best configuration.

The interval is what the runs alone say, without the model's prior. The prior expects small effects, so with it a
setting that was hardly measured looks like one without any. The rule was chosen on synthetic machines
(`calsim::parking_rates`, an ignored test, repeats the check on others).

A setting you take back is measured again and can be left out by data only after 3 new sessions. One left out by data
also comes back by itself when a phase's benchmark set changes, because the new one may see it. One you leave out
stays out until you take it back. `--only KEY` measures a setting that is left out, without taking it back. What is
excluded for safety or never offered here is not on this list and cannot be brought in with it (`--list` says why).

`centurion-calibrate --parked --json` needs no root (`schema` 1, `kind` "calibration_parked"):

- `parked[]`: `key`, `label` (null for the families without a row of their own), `by` ("data" or "user"), `t`,
  `kernel`, `other_kernel` (recorded on another kernel version), `active` (false: measured again because the
  benchmarks changed). By data also `reference`, `values`, `sessions` (of the least measured value), `runs`, `margin`,
  `unmeasured` and `effect`, the widest one: `value`, `phase`, `goal`, `mean`, `lo`, `hi`, as utility (0.01 is about
  1 %, + is better).
- `taken_back[]`: `key`, `label`, `t`.
- `verdicts`: null, or with `--verdicts` (fits the models, which takes seconds on a long log) one per setting still
  measured: `verdict` "no_effect" (left out at the end of the next session), "effect" or "open", and for "open" `why`:
  "sessions" (too few), "objective" (one that counts has no model yet), "precision" (the interval reaches over the
  margin) or "combination" (it does so only on top of a goal's best configuration); `effect` can be null.
- `margin`, `interval` and `min_sessions`: the rule's numbers.

The page is Optimize → Calibration → Left out (`calibrationreportpage.cpp`): the list, and *Measure again* for the selected settings.
The window changes the list through tune-helper: `{"op":"calibration_park","park":[key,..]}` or `"unpark"`; the answer
is `{"ok":true}` or `ok` false with `error`. It is refused while a calibration runs.

## Settings added with benchmark set 5

| knob | how it is decided |
|------|------|
| `vm.percpu_pagelist_high_fraction` | measured (idle and loaded): 0 = kernel-sized per-CPU free lists, 8 / 32 / 128 = pinned. 1–7 are refused by the kernel and by the audit |
| `vm.extfrag_threshold` | measured in the load phase (fragmented free memory): 250 / 500 / 750 |
| `kernel.nmi_watchdog` | scored: off saves a performance counter per CPU and its NMIs, and costs the hard-lockup trace. The estimate alone never clears the margin; a measured idle-power gain can. `nowatchdog` / `nmi_watchdog=` on the command line wins. The soft-lockup detector (`kernel.watchdog`) is still never turned off |
| `sched.feat_sis_util`, `sched.feat_ttwu_queue`, `sched.feat_cache_hot_buddy`, `sched.feat_wakeup_preemption`, `sched.feat_place_lag`, `sched.feat_place_deadline_initial`, `sched.feat_place_rel_deadline` | measured only (no rule): wake-up search width, remote wake-ups by IPI or directly, buddies kept on their cache, batch behaviour |
| `sched.feat_pick_buddy`, `sched.feat_delay_zero`, `sched.feat_wa_idle`, `sched.feat_wa_weight`, `sched.feat_wa_bias`, `sched.feat_util_est`, `sched.feat_ni_random` | measured only (no rule): honouring the next buddy, lag clipping of delayed dequeues, wake-affine idle / load / bias steps, utilisation estimates for frequency ramp-up, new-idle balancing by random draw. Idle and load phases like the other EEVDF bits |
| `sched.feat_attach_age_load`, `sched.feat_nontask_capacity`, `sched.feat_lb_min`, `sched.feat_ni_rate`, `sched.feat_paranoid_avg` | measured only (no rule): idle and load phases like the other EEVDF bits |
| `sched.feat_hrtick_dl` | never tested and never set (`calib::EXCLUDED`): only programs of the deadline class feel it, and the benchmarks have none. Manual only (Optimizations → Scheduler) |
| `blk.max_sectors_kb` | measured in the IO phase: ¼ and ½ of the live request size, jointly with read-ahead and the elevator |
| `clock.source` | structural: switched back to `tsc` when another clock is in use and the kernel still lists the TSC. Never benchmarked |
| launch block `timerslack_ns` | Gaming: 1 ns for the game's process tree (`centurion-gamemode RUN` / `WRAP`); in the GUI: Game launch → *Precise timers* |

## Settings added with the E series (ROADMAP-AUTOTUNE §2b)

| knob | how it is decided |
|------|------|
| launch block `slice_us` | EEVDF slice request (`sched_setattr` `sched_runtime`, 6.12+) for the game's process tree, inherited over clone / fork / exec like the timer slack; WRAP resets the waiting parent to the default. Calibrated as the pseudo-knob `launch.slice_us` (1000 / 2000 / 3000 µs against the default; CPU suite, idle and load): only the game and cache loops request it for their own threads, nothing system-wide is written. Gaming takes the winner only when it was *seen* and clears the margin; never set without a measurement. Skipped under sched_ext and Project C. GUI: Game launch → *Time slice* |
| launch block `cpu_weight` | manual: the game cgroup (`/sys/fs/cgroup/centurion-game`, the same one soft park partitions) gets this `cpu.weight` against every other top-level cgroup (100). Removed with the cgroup by the restore that ends game mode. GUI: *Game CPU share* |
| launch block `zram_recompress` | manual: game start marks every zram page idle, the POST that ends game mode recompresses the pages still idle (`type=idle`, at most 16384 pages per device). Needs a recompression algorithm from the boot zram configuration: the kernel refuses `recomp_algorithm` on an initialised device, so it is not a knob |
| `blk.kyber_*`, `blk.dl_*`, `blk.bfq_*` | manual (`EXCLUDED`): `queue/iosched/*` of the active elevator; the rows exist only where that elevator runs and come after `blk.scheduler` in the table, so apply writes them once it is active |
| `btrfs.discard_*` | manual (`EXCLUDED`): async discard pacing of every mounted btrfs file system |
| `kernel.yield_type` | measured only (no rule), Project C kernels only. On such a kernel the profile says so and the scheduler rules (`sched.*`, `kernel.sched_*`) are dropped |
| `net.tcp_notsent_lowat`, `net.tcp_fastopen`, `net.gro_flush_timeout`, `net.napi_defer_hard_irqs`, `net.busy_poll`, `net.busy_read`, `net.napi_threaded` | manual (Network group: no network benchmark). Per-interface rows cover every physical interface. NAPI threads are ordinary kthreads: the soft-park partition moves them off the game CCD by itself |
| `thp.use_zero_page`, `vm.compact_unevictable_allowed` | measured in the load phase (generic flip) |
| `thp.khp_max_ptes_shared` | measured only (no rule), by the collapse probe |
| `mm.ksm_advisor`, `vm.dirtytime_expire_seconds` | manual (`EXCLUDED`, same reasons as their KSM / dirty-expire siblings) |
| `mm.ksm_pages_to_scan`, `mm.ksm_sleep_ms`, `mm.damon_reclaim` | manual (`EXCLUDED`): KSM scan pacing (no effect while KSM is off) and DAMON proactive reclaim (acts on pages idle for minutes). Kernel tuning page |
| `pm.ec_no_wakeup`, `pm.freeze_filesystems`, `pm.disk_events_poll_ms` | manual (Devices group: no idle-power or suspend benchmark). EC wake-ups in s2idle, file-system freeze before suspend, removable-disk media polling |

## C-state caps

`cpu.cstate_max` (and `cpu.wake_latency_us`, its PM QoS sibling) is calibrated like any CPU knob,
but a calibration window is shorter than a second and starts from a cooled die: it sees the faster
wake-up and none of the sustained cost - cores that never sleep burn idle power all day, heat the
package and leave the busy cores less boost headroom (on a laptop the shared power limit is reached
sooner). That cost is charged as stability whatever the measurements say, in the per-knob choice and
in the joint pass:

| value | cost (desktop / laptop) |
|---|---|
| `≤ POLL` (no idle state at all), or a wake-latency limit below the shallowest real C-state | -0.9 / -1.2 |
| deepest state disabled | -0.10 / -0.15 |
| each further state disabled | another -0.08 / -0.12 |

`≤ POLL` therefore needs an overwhelming measured gain (about +1 weighted utility) before autotune
picks it; a shallow cap with a real measured latency gain can still win for gaming.

## Memory and writeback

| knob | rule |
|------|------|
| `vm.dirty_bytes` / `dirty_background_bytes` | sustained write rate × window (1 s / 0.25 s by default; 0.25–2 s scored, calibrated in the IO phase), capped at 2 % of RAM and 1 GiB, floors 32 / 8 MiB, MiB-aligned. Rate: probe → `/sys/block/*/stat` → device class |
| THP group (`enabled`, `max_ptes_none`, khugepaged pace, mTHP sizes) | searched jointly. `always` costs footprint (a touched 2 MB range takes a whole huge page; the split shrinker only returns it under pressure). With any mTHP size on, `max_ptes_none` is only 0 or 511 (kernel 7.x). Pace never above 2× the default. A `transparent_hugepage=` boot parameter is left alone |
| `vm.watermark_scale_factor` | raised only with evidence (direct-reclaim share, allocstall, `kswapd_low_wmark_hit_quickly`); max 300 and 2 % of RAM / 1 GiB of headroom. That headroom leaves MemAvailable |
| `vm.watermark_boost_factor` | never above 15000. Note: boosting *frees* page cache after fragmentation events; it does not hold memory |
| `vm.min_free_kbytes` | never raised; a live value above 1 % of RAM / 256 MiB is repaired |
| `mm.lru_gen_min_ttl` | scored against OOM risk; with the default weights it stays off |
| `vm.compaction_proactiveness`, `vm.vfs_cache_pressure` | scored; at least one defrag path stays on with THP `always` |

## Scheduler defaults

- `sched.feat_next_buddy` has no rule: the kernel switched it on in Nov 2025 and off again in
  Jan 2026, and releases ship with it off. Only a measurement turns it on.
- `wq.affinity_scope` goes back to the kernel's default: `cache_shard` since 7.1, `cache` before.
- `kernel.rcu_expedited` left at 1 is set to 0, unless `rcupdate.rcu_expedited` is on the kernel
  command line: then it is your choice and only noted. A measurement can overrule it.

## Storage

F2FS: power saving sets the checkpoint interval to 120 s (stock 60) and, on kernel 7.4+, the
metadata writeback to 15 s (stock 5). Both are estimates; a crash can lose up to about 2 min of
work no program synced. Other goals leave them alone.

Without a signature: flash-only machines get `none`, a spinning disk
`bfq`/`mq-deadline`; read-ahead 256 KiB for gaming, 512 KiB (2 MiB on a
spinning disk) for throughput; writeback throttling is scored. With an IO-phase
signature every Storage row (`scheduler`, `wbt_lat_usec`, `read_ahead_kb`,
`rq_affinity`, `nomerges`, `iostats`, `add_random`, `nr_requests`) and the dirty
window are decided by measurement, jointly with their interactions (elevator ×
queue depth × throttling × dirty window), weighed by the storage weight.

## Devices

Runtime PM, ASPM, USB autosuspend, NVMe APST, HDA power save, Wi-Fi power save
and suspend mode are scored with a stability cost. On MediaTek adapters (mt76) gaming turns runtime PM
and deep sleep off and power saving turns them on (estimates, not measured; other goals leave them
alone). The wireless power-management switch keeps them from being turned on.

**Suspend mode leans towards s2idle.** It is the path current laptop firmware and drivers are
validated on and it resumes in about a second; S3 (`deep`) saves drain but its firmware path is
rarely tested on new machines (and riskier still with `pcie_aspm=force`). Both values are scored
against a neutral point, so whichever is the boot default the other is weighed against it: from a
`deep` boot default the desktop goal moves to s2idle and power saving keeps deep (gaming and
throughput leave the suspend mode alone, nothing they are for notices it); from
an s2idle boot default no goal moves to deep with its default weights (a power weight of about 2.5
or more still can). Boot parameters win:
`usbcore.autosuspend=` → USB autosuspend is never touched; `pcie_aspm=force` →
deeper ASPM states carry a larger risk; `pcie_aspm=off` → no ASPM rows.
`kernel.watchdog` is never turned off (a hang would leave no log).

## Settings no benchmark sees

Most rows of the Optimize page touch the weights without any benchmark showing it: how long an SSD waits before it dozes,
how often a lost connection is tried again. The calibration does not measure them, because every further key makes small
effects harder to tell apart. Autotune weighs an estimate for them instead (`estimate_pass` in `autotune.rs`).

[AUTOTUNE_ESTIMATES.md](AUTOTUNE_ESTIMATES.md) lists each of these rows with its effects, its source and how often the
effect shows. The file is written from `effects_research.rs`, `effects.rs` and `effects_tuned.rs`; a test fails when it is
out of date (`CENTURION_WRITE_DOCS=1 cargo test -p centurion-helpers estimates_document` writes it again).

`score = Σ weight × effect × reach × confidence`, with 0.03, 0.08 and 0.15 for one, two and three steps.

| Factor | Value |
|---|---|
| reach | 1 in everyday use, 0.5 under some load or with some devices, 0.25 in special set-ups or when something goes wrong |
| confidence | 1 for a published measurement, 0.75 for documentation or source code |

A row is chosen (source `researched`) when its score reaches the Autotune win threshold. It is never chosen when it

- costs stability, or has nothing but stability to offer
- carries a warning, or has a reason to stay with you (`by_hand`: a limit of the cooling, a rate the device asks for)
- was changed by you or your system, or is refused by this computer
- is overridden by another setting of the plan
- was part of a proposal that had to be taken back
- is noticed by nothing the goal is for, see [What a goal is for](#what-a-goal-is-for)

Of settings that do the same thing only the best one is taken. Two steps in one direction at stock weights are rare, so
usually no more than one or two rows get in; a lower win threshold lets more in. The report lists every estimate it
weighed under `estimates` with its verdict (page: "Estimates weighed and left out"). What fits the weights but is left to
you is listed under `advice` (page: "You can try by hand"), at most 12.

Off: Optimize → Autotune → Weights and thresholds… → *Also choose settings on researched estimates*,
`centurion-autotune GOAL --no-estimates`, or `"estimates": false` in a helper request. They are then still weighed and listed.

The rows of the System tools pages are not weighed. Their estimate is shown in the tooltip only.

A chosen estimate is not proof. The 20 second trial and the verification of a saved preset apply to it as to every other change.

## Hard limits (audit)

`centurion-autotune audit` and tune-helper check every preset/scene/live value:

- **refused**: `dirty_background_bytes` < 1 MiB, `dirty_bytes` < 4 MiB or ≤ background,
  `watermark_scale_factor` > 1000, `min_free_kbytes` > 3 % of RAM, `vfs_cache_pressure` < 10
- **warned** (with a fix): `max_ptes_none` ≠ 0/511 with mTHP on, khugepaged faster than 2×,
  boost > 15000, reserves above 1 %, `zone_reclaim_mode` on a single node, …

tune-helper never stores or writes a refused value. Old presets/scenes (e.g. the
int32-wrapped `dirty_bytes` 8192 / 290489958 from earlier GUI versions):

    centurion-autotune audit            # list
    centurion-autotune audit --fix      # repair (keeps *.json.bak), then re-save scenes in the GUI

## Pressure guard

After an apply that wrote memory/writeback knobs, a detached helper samples PSI
once a second for 120 s. If `io full` stays ≥ max(2×before + 10, 25) % for 15 s,
`memory full` ≥ max(before + 5, 10) % for 10 s, or allocation stalls exceed
500/s for 10 s, it restores exactly those knobs, writes
`/run/centurion/tune/guard.json` and a kernel-log warning (visible
in the Health tab). It stops early when anything else changes those knobs.

## Tools

    sudo centurion-autotune probe       # ≤ 512 MiB / ≤ 4 s O_DIRECT write into an unlinked temp file
    centurion-autotune report [SEC]     # meminfo, watermarks, THP/writeback settings, PSI, vmstat deltas
    centurion-autotune <goal> --json    # full output incl. per-knob scores and constraint notes

Baseline entries whose original came from TLP are listed as `tlp_originals` in
the helper state: "restore" returns them to TLP's state, not the kernel default.

## Experimental Autotune/Calibration second-stage workflow (November 2026)

This source branch adds opt-in experiments to the existing journal/restore,
thermal protection, memory-pressure safeguards and IO write budgets. It is
**not validated on physical hardware** and must not be used as a privileged
helper until its Rust/Qt tests and a paired hardware baseline comparison pass.

* `CENTURION_FAST_SCAN=1`: only in the idle phase with an available power sensor,
  exploratory candidates may run a shorter suite. Candidates selected to resolve
  decision uncertainty, every third attempted run, references, dose refinements
  and confirmations use the established full suite. Partial rows keep latency,
  throughput and memory objectives **missing**, not zero; power remains
  measured where the corresponding power metric was sampled. This policy adds no rejection rule
  based on partial rows. The default remains the full suite for
  every candidate. Simulated in equal time (`search_flags`) it lost 9-20 % of the true
  gain on the realistic machines (mixed with small effects): leave it off.
* `CENTURION_DEPENDENCY_CHECK=1`: opt-in idle-design diagnostic. Every second
  sequential batch can replace one of its coverage picks with a previously
  measured, still-allowed cool singleton, at most three distinct keys per phase.
  The strongest multi-metric contrasts take priority. Full, undisturbed samples
  and the existing reference brackets are used; significant reference drift
  (within a bracket or between the old and current bracket) marks the check
  stale and stops further dependency controls for that phase. No extra slots,
  reference runs, writes outside the ordinary Runner, or change to the
  confirmation reserve. The full-suite cost estimate must fit alongside that
  reserve. Quality JSON `dependency_control` records the config, sample indices,
  old/new raw log ratios, thresholds and reproduced/changed/missing outcomes
  (or incomplete/reference_shift). The threshold is three times the greater of
  the metric noise floor and prior reference log scatter, not a confidence
  interval. These are descriptive single-setting/metric observations, not
  causal multi-knob interactions; the ordinary measured rows still go through
  existing processing. Historical baseline checks, strict mode, model fitting
  and safety rules are unchanged. Default off; hardware acceptance is pending.
* `CENTURION_LOCAL_SENSITIVITY=1`: optional idle/load sequential experiment
  screening, not an autotune decision or safety filter. Only random pool
  candidates can be skipped, and only against a previously picked candidate
  differing in one real key/level in the same actual context/heat state.
  Optima and all target-derived experiments (including interaction corners
  and their generated companions) are protected. The phase must have at
  least 16 undisturbed full rows in the same context, source, benchmark, kernel and recorded environment;
  observed reference drift or power waits fall back to ordinary acquisition.
  Each fitted objective must have at least 16 observations, finite LOSO
  coverage >= 0.8, a known exact configuration, and a contrast with at least
  half the prior variance resolved. The evidence-corrected absolute effect
  plus three corrected SDs must be below the existing margin on every
  objective separately (no cancellation). This conservative rule is not a
  simultaneous confidence interval. At most 24 comparisons and two skips
  per acquisition batch; a skip needs enough remaining positive candidates
  to supply the requested batch. No stored exclusions: recompute on every
  analysis and leave coverage, references, confirmation, refinement, unsafe
  checks and default execution intact. Quality JSON counts comparisons and
  skipped optional acquisition candidates, not measured time or writes saved.
  Simulated in equal time (`calsim.rs`, `search_flags`) it never screened anything: harmless, no gain.
  Hardware acceptance remains pending.
* `CENTURION_ADAPTIVE_PROBES=1`: try confidence-based stopping of the timer
  wake-up probe only after at least 4 independent windows (the full established
  duration) and 600 observed wake-ups; cap at 6 windows, so the probe is never
  shorter than before, only longer when its tail is unstable. This changes idle/load benchmark provenance
  (`BENCH_VERSION+1`) and is disabled by default. The other tail probes and
  battery measurements retain their established minimum durations.
* `CENTURION_GP_SHARED_KERNEL=1`: reuse exact observation-design immutable
  kernel arrays across objective fits when the model space pointer, session,
  time, position, and start temperature are bit-for-bit identical. One bounded
  process-local cache; objective noise/weights and response values never shared.
* `CENTURION_PAR_MIN_ITEMS=N`: serial threshold for inexpensive parallel map
  calls (default 1 = unchanged behaviour). No persistent worker pool is claimed.

### Feature rollback and measurement provenance (CAL-S05)

The measurement protocol is versioned separately from the signature format.
The standard and adaptive idle/load protocols (6/7) and global/scoped IO
protocols (7/8) do not share designed rows. A newly requested idle
`CENTURION_COLD_CACHE=1` protocol has its own version (22/23 depending on
adaptive wake probes); the label records the request, not successful cache
eviction. This existing opt-in is disruptive and must not be used for ordinary
comparison runs. Legacy pre-current rows retain the established downweight on
the standard protocol only. Unknown newer versions are excluded. Field evidence
retains its separate source rules. Tagged one-at-a-time records follow their
protocol; previously untagged legacy OAT records retain their standard-only
fallback, not experimental evidence. Historical cold-cache/OAT provenance
that was never recorded cannot be reconstructed.

The latest known designed protocol selects the consumer's model; the root
producer uses its requested protocol for new measurements, coverage and
progress. To roll back a measurement flag, turn it off on the measurement
process and complete a new standard-protocol measurement session. Merely setting
a variable on the GUI does not change which recorded evidence its model uses.
Incompatible records remain in the signature within the existing retention
caps; unsafe settings and recovery records are not scoped to flags. Baseline
scatter and shift comparisons use matching recorded benchmark versions. Old
untagged baseline/quality records are tagged only if surviving session rows
unambiguously establish the protocol; orphan or mixed history isn't compared.
Model prediction comparison during Verify is skipped if the measured benchmark
differs; the actual paired verification and authorization checks remain intact.
Fit cache keys include the protocol and GP shared-kernel flag; mixed histories
use protocol-local kept scales. Previous fit caches are rebuilt as needed.

The read-only JSON report includes protocol, compatible/excluded design counts,
reference version, requested calibration/model flags and actual fast-run count.
The original schema, raw history, benchmark math and default flag states remain
intact. Flags that only change selection, scheduling or implementation keep
the declared measurement protocol; their quality must be compared separately.
A flag off/on/off comparison on equal seeds, budgets, context and isolated
signature copies is required before changing defaults. No hardware acceptance
or automatic flag promotion is implied. This is rollback on the current
binary, not a guarantee that older binaries understand newly tagged protocols.

The flags are read by the process that *measures* (the calibration, as root:
set them in the service or the root environment). The model side never reads
them to decide which rows count: the benchmark set of a phase is taken from its
newest known designed session (`Calibration::active_bv`), so autotune in the GUI's
environment sees the same rows whatever that environment holds.
`CENTURION_FIT_ROW_CAP` below 1100 selects rows with the coreset rule even
without `CENTURION_FIT_CORESET`.

### User-approved ABBA verification of high-risk autotuned presets

In the Optimizations GUI, save and approve the exact named autotuned preset
before applying high-risk or extensive changes (a caution setting, or 12 or more
rows that change a live value). The **Verify now** action prompts for privilege
through `pkexec` (fixed paths: `/usr/bin/pkexec`, `/usr/bin/centurion-calibrate`)
and runs the existing paired ABBA
calibration path with a strict positive-improvement requirement. Settings are
journaled and restored by the calibration runner after the measurement. A
passing record is only accepted if the root-owned machine signature contains
at least 3 complete blocks, zero skipped keys, a positive multiple-look
confidence interval and the exact same preset values, recorded within 24 h.
Older verification records are never treated as approved. Keys the verify run
cannot measure (`NOT_IN_VERIFY`: SMT, RAPL limits, TCC offset, IRQ affinity,
radios, …) are always skipped, so a preset containing them never passes; the
dialog offers **Apply without verification** for those, after the usual caution
warning. The running verification cannot be cancelled from the GUI (the root
process refuses the user's signals); it stops and restores on its own. A failed
verification never automatically applies the preset; run
`sudo centurion-calibrate --restore` if the interrupted runner reports an
unrestored journal. Ordinary manual presets retain their previous warning
and apply workflow. **Apply preset** and the tray menu pass the same check; scenes, game mode,
the boot preset and the drift watch's re-apply do not ask.

An Apply authorized by such a record is all or nothing: if a value is refused or reads back
differently, the helper writes the previous values back and reports whether that was complete.

The GUI passes the goal and objective weights saved with the autotuned preset, including
when the preset has a custom name. A verification record matches those criteria and the exact
setting values. Records from before version 3 remain in the history and require a new run
for approval. On the CLI, `--goal` selects the primary goal and `--verify-weights` accepts
a JSON object of overrides, for example `--goal gaming --verify-weights '{"power":2}'`.

Each counted block has two baseline and two candidate observations at the planned positions
in every requested phase. A missing measurement of an otherwise sampled weighted objective
excludes that slot from the gain. Objectives without a sensor throughout the phase provide
no evidence. Approval requires coverage of every weighted objective. Model checks
compare the main phase to a prediction made before its rows are added to the training history.

Equivalent shell command, after saving and approving the preset:

```sh
sudo centurion-calibrate --verify 'Auto Gaming' --rounds 4 --sequential --require-improvement
```

`--require-improvement` exits nonzero on insufficient evidence, unknown,
excluded or unverifiable settings, or no statistically positive corrected
interval. It does **not** certify long-term system stability.

### Importing real-game telemetry

The GUI **Import game CSV…** action accepts up to 4 user-selected FLM or
MangoHud logs, runs `centurion-calibrate --field` through `pkexec`, and
requires recorded user game sessions with matched baseline/candidate A/B
samples. The import validates that each file is a regular non-symlink file
owned by the invoking user and at most 256 MiB. One unmatched game log alone
does not alter a model or automatically apply any setting.

### Benchmark acceptance gates

Compare the original release and experimental branch against the same source
signature and hardware context: model fit p50/p95 for n=64/128/256/512/1100,
LOSO 90% interval coverage, interaction recovery, decision regret, idle/load
measurement false-negative rate, IO write bytes, thermal gate and restore
under crash/permission failure. Do not enable experimental flags merely
because their code is present. `cargo test --workspace --locked`, `cargo clippy
--workspace --all-targets --locked -- -D warnings`, the Qt6 build and the Python
tests pass on this branch; that is not a hardware validation.


### Read-only calibration diagnostics (AT-C2)

Use `centurion-calibrate --show --json` for the machine signature analysis,
or `centurion-calibrate --list --json` for the same proposed measurements as
`--list` (including options such as `--only`, `--phase`, `--depth`, and
`--budget`). Neither command starts a calibration, takes the write lock,
installs a signature, changes settings, or requires administrator privileges.
The existing text commands remain unchanged. The JSON output is a single object
with integer `schema: 1` and `kind: "calibration_report"` or `"calibration_plan"`.
Do not use the report to authorize writes.

- `signature_status`: `current`, `missing`, `backup`, `damaged` or
  `other_hardware`. A backup or incompatible/empty record is not a fresh
  measurement; migration flags and masked legacy battery rows are reported.
- Report `phases[]`: phase name, raw design rows/session counts, counts of finite
  objectives, latest timestamp and selected power source. `model` is null when
  no fit exists. Its objective records contain fitted observation count,
  `loo_r2`, `loo_rmse`, `cover90`, `loso_r2`, `loso_cover90`,
  `variance_scale` and its square root (`sd_multiplier`). Coverage is a fraction,
  and unavailable statistics are null or absent, not zero.
- `effects[]` gives setting, reference, value, phase-reference posterior
  estimates in model log-ratio units (positive is better). The four objective
  slots are latency, throughput, power, memory. An estimate is
  `{mean,sd,lo90,hi90}` using the actual model posterior variance and
  mean ± 1.64485362695 SD; null means no objective fit. These are neither
  observed FPS changes nor ABBA confidence intervals. `seen_z`,
  `seen_threshold`, `seen_tests` and `seen` use the conditional contrast
  seen test for the phase at the reference, without goal-specific context
  or historical hysteresis. A null verdict indicates incomplete evidence.
  Hard and soft unsafe flags are separate.
  `effect_total` makes the per-phase 2,000 value display cap explicit.
- `progress` in a report is descriptive for **historically observed model
  factors**, not proof of complete coverage of today's available settings.
  The plan contains live eligible values, excluded reasons, per-phase planned
  stages, estimated cost, actual coverage, strategy and budget; unbounded
  budget is null. Its estimates are not guaranteed runtime.
- `interactions` reports up to eight credible pairs and eight triples per
  phase (where modelled) with equal objective weights at phase reference.
  `unsafe_sets`, `soft_unsafe`, environment weight distribution, recent
  quality (including parasites and baseline shifts), verify and prediction
  history are included. `baselines` is the reference-run history per session
  and phase (`t`, `sess`, `phase`, `cx`, `src`, and `m`: metric name →
  `[median, robust_sd]`, robust SD null when unknown), shown in the
  Calibration tab's Baseline drift charts next to each session's quality
  `noise`. Histories preserve their total counts and return
  the latest 100 records with selected fields. Historical weighted effects
  without a posterior interval are separate and capped at 2,000.
- The Optimizations → Calibration tab loads these reports asynchronously
  using the installed unprivileged CLI. It presents actual fitted statistics,
  LOSO/LOO coverage bars, a paginated forest plot and recent quality,
  interaction and verification details, plus a separately requested live
  plan. Unknown values are explicitly marked. The original Calibration
  Data snapshot viewer remains available for complete stored records and
  offline format 10/11 snapshots. No automatic calibration is started.


### Managed preset verification (AT-C4)

The Calibration menu offers **Verify saved preset…** and **Verification
results…**. A high-risk autotune Apply may also offer verification. In either
case the preset must have an exact approved root-owned record (no omitted
values). The authorization request is limited to the preset name, reviewed
values and goal/weight criteria. The admin helper checks the approved record
and snapshots its values and criteria under the run ID before registering the
detached supervisor. The worker never follows a modified user preset or rereads
a replacement approved file. Only predefined goals and finite bounded known
weights are accepted; there are no free-form arguments.

The GUI-managed worker uses four fixed ABBA blocks in the main idle phase,
with no IO, scene change or fan lock; unsupported settings cannot pass. It
shares C3's exclusive start/stop, child ownership, journal and recovery rules.
The displayed block and phase are observations of a root receipt, not proof
of restoration. Closing the GUI after launch registration does not request
cancellation. A run-ID-scoped Stop requests SIGINT and waits for restoration;
a retained journal blocks a new run. A completed negative/no-credible-gain
measurement is not an authorized Apply. The GUI never automatically applies
the verified settings; a separate Apply rechecks the existing exact receipt,
boot, context and baseline authorization. No storage/device workload support
or relaxation of the old authorization rules is introduced.

`centurion-calibrate --verify-history --json` is a separate unprivileged
read-only command (schema 1, kind `verification_history`, `signature_status`,
`reason`, `generated_at`, `verify` with `total` and `records`). It does not
fit models, start benchmarks or write the signature. The same historical
records appear in `--show --json`. New verification records contain:
- `run_id` for a managed run (null for CLI); the UI matches this ID, not just
  the latest timestamp or preset name. If the run has no measurement record,
  it shows that explicitly.
- `objective_intervals` (latency, throughput, power, memory and IO-prefixed
  objectives when present for explicit CLI IO). Each finite paired estimate
  has `mean`, `se`, `blocks`, `ci: [lower, upper]`, and `level`. The GUI's
  fixed-size run uses a nominal per-objective 95% Student-t confidence
  interval, with no claim of simultaneous coverage over every objective.
  Legacy sequential CLI runs use the same per-look alpha correction as
  their decision rule. Missing or fewer than two complete paired blocks
  yield null. These are model utility/log-ratio units, not FPS; a partial
  objective estimate is not proof of a complete verification.
- `prediction_check` with `state` (`as_predicted`, `surprise`, or
  `incomparable`), calibrated/total changes, main phase, predicted value,
  posterior SD, measured gain and combined SD. Comparison requires full,
  restored, same-reference and fully modelled measurement. No prediction
  is null. A surprise means the measured gain lies outside ±2 combined SD,
  not a hypothesis about causality.
- Previous `objectives` (mean / SE), `ci95`, `decision_ci`, `complete`,
  `passed`, context, coverage and restoration fields remain readable and
  the root authorization schema stays at version 3. The weighted decision
  interval is distinct from each objective interval. Old records with mean
  and SE only do not gain retroactively constructed intervals. The signature
  retains the latest 20 verification records as before.

Real hardware acceptance remains open: verify Polkit, launch and reopen,
actual SIGINT restore/readback, AC/battery and failure recovery, including
the previously pending C3 acceptance. Synthetic process and Qt fixtures do
not authorize real hardware acceptance.
