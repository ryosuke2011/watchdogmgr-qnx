# WatchdogMgr - guest verification results (QNX 8.0, QEMU x86_64)
Run 2026-12-11, via QNX Forge: all 10 checks PASS.
2026-12-12 brush-up: swarm raised to 64 clients (manager
capacity), Forge chaos soak lengthened to 180 s, and a
standalone extended soak of 2 x 600 s run - see the last
section.

## Phase 1: scripted pass - three clients, one manager

| Test | Expected | Observed |
|------|----------|----------|
| healthy client (budget 300 ms, feed every 100 ms x 30) | 30 feeds, 0 misses | **feeds=30, misses=0** |
| hung client (feeds twice, then sleeps 2 s) | exactly 1 miss | **misses=1, detection latency 4,643 us** (5 ms tick) |
| victim client (feeding, then `kill -9`) | departure noticed without any goodbye | **DEPARTED logged via the OCB close path** |
| `cat /dev/wdog` | live supervision table | printed: registered=3 feeds=53 misses=1 vanished=3 worst_detect=4643 us |

Manager log (verbatim):
```
wdog: REGISTER pid=933903 budget=300 ms
wdog: DEPARTED pid=933903 (close path; was in good standing)
wdog: REGISTER pid=942095 budget=300 ms
wdog: MISS pid=942095 budget=300 ms detect_latency=4643 us
wdog: DEPARTED pid=942095 (close path; was in good standing)
wdog: REGISTER pid=950287 budget=300 ms
wdog: DEPARTED pid=950287 (close path; was in good standing)
```
Notes: every registered client's departure is accounted (clean
exit and SIGKILL alike) - that is the close-path property being
demonstrated. The hung client shows "good standing" at departure
because it fed once more after the miss (a feed re-arms the
accounting, by design). Earlier runs measured miss detection at
1,914 us and 3,639 us as well; all within one 5 ms tick.

## Phase 2: concurrency - 32 simultaneous clients (wdog-swarm)

32 clients register at once (budget 300 ms, feed every 100 ms);
8 of them hang for 1.5 s mid-run, then resume and exit cleanly.
Manager counters sampled by the swarm parent (standalone capture
run, same configuration as the Forge gate):

```
SWARM phase=peak      registered=32 active=32 misses=0 feeds=679
SWARM phase=afterhang registered=32 active=32 misses=8 feeds=1514 worst_detect_us=5050
SWARM final           registered=32 feeds=1960 misses=8 vanished=32 active=0 worst_detect_us=5050
```

Peak load: 32/32 registered concurrently, zero misses while all
were feeding. The hang phase produced **exactly 8 misses** - one
per hanging client, none for the 24 that kept feeding - with a
worst detection latency of 5,050 us. At the end all 32
departures were accounted through the close path (vanished=32,
active=0).

## Phase 3: chaos soak - 120 s of randomized clients (wdog-chaos)

Seed 20261211. The driver spawns clients with random fates and
budgets (200/300/500 ms) for 120 s: feeders (feed 1-4 s, exit),
hangers (sleep past budget, re-arm, exit), victims (feed until
SIGKILLed by the parent after 1-3 s). Every spawn is printed as
a FATE line (ground truth); afterwards the manager's own log is
reconciled pid-by-pid against it.

| Metric | Value |
|--------|-------|
| spawned | **147** (feeders 59, hangers 53, victims 35) |
| total feeds | 2,382 |
| misses recorded | **53** |
| expected misses (hangers) | 53 |
| missed detections | **0** |
| false detections (miss on a feeder/victim) | **0** |
| duplicate misses | **0** |
| departures accounted (vanished) | **147 / 147** |
| worst detection latency | 6,085 us |
| active at end | 0 |

Reconciliation line (computed in the guest from chaos.out and
the manager log):
```
CHAOS-RECON spawned=147 hangers=53 miss_events=53 missed_detections=0 false_detections=0 duplicate_misses=0 stats_misses=53 stats_vanished=147 stats_registered=147
```

## Extended soak (2026-12-12 brush-up): 2 x 600 s, 1,024 spawns

Driver `tests/run_soak.py`; raw logs `verification/soak-*.log`,
aggregation `verification/soak-results.json`. Two independent
600 s chaos runs with fresh seeds. Both runs reached the
driver's own 512-kid table cap (MAXKIDS) before the 600 s
elapsed, so the spawn counts are driver-capped, not
manager-capped - stated here so the numbers are not read as a
manager limit.

| Metric | seed 777001 | seed 424242 |
|---|---|---|
| spawned | 512 | 512 |
| hangers (expected misses) | 186 | 175 |
| miss events recorded | **186** | **175** |
| missed detections | **0** | **0** |
| false detections | **0** | **0** |
| duplicate misses | **0** | **0** |
| departures accounted | 512 / 512 | 512 / 512 |
| total feeds | 8,087 | 8,573 |
| detection latency p50 | 2,744 us | 2,774 us |
| detection latency p95 | 4,851 us | 4,843 us |
| detection latency p99 | 4,989 us | 4,974 us |
| detection latency max | 5,985 us | 5,010 us |

Combined: 1,024 spawns, 361 hangers, 361 miss events, zero
missed / false / duplicate detections, all departures
accounted. The latency distribution is what the 5 ms manager
tick predicts: median ~2.7 ms (half a tick), p99 at one tick,
worst case one tick plus scheduling jitter under QEMU.

## Integration (2026-12-13): a realistic service supervising itself

The phases above test the manager with test clients. This run
tests the *integration claim*: a realistic worker service -
`examples/telemetry_service.c`, a telemetry-gateway style loop
that drains a sample buffer, reduces it, and feeds once per
completed work cycle - supervises itself through the public
three-call contract while it works. The feed is tied to work
completion, not to a timer: if the work stalls, the feeds stop.
Driver: `tests/run_integration.sh`. Raw output:
`verification/integration-2026-12-13.out`; manager logs:
`verification/integration-2026-12-13-wdog{A,B,C,D}.log`.
All seven INTEGRATION-RESULT checks PASS.

| Phase | Scenario | Observed |
|-------|----------|----------|
| A | healthy service, 8 s, budget 500 ms, feed per work cycle (~125 ms) | 64 cycles, 64 feeds, **misses=0**, departure accounted (vanished=1). Mid-run `cat /dev/wdog`: `registered=1 feeds=33 misses=0`, the service listed `state=ok remain=490 ms` |
| B | same service, one 2,000 ms block injected at cycle 20 (stuck call) | **exactly 1 miss**, detection latency **2,927 us**; the service then recovered, finished all 48 cycles, departed in good standing |
| C | same service, `kill -9` at ~3 s | **DEPARTED via the OCB close path**, vanished=1, misses=0, no goodbye of any kind |
| D | controlled injection: 10 healthy controls (300 ms, no stall) + 30 stall trials (budgets 200/300/500 ms x 10, stall 1,200 ms) | controls: **0 misses**. stalls: **exactly 30 misses** (one per trial). Totals: registered=40, feeds=120, misses=30, vanished=40 |

Detection latency over the 30 injected misses (deadline expiry
to the tick that records it; the 5 ms tick bounds it):

| n | min | p50 | p95 | p99 | max | mean |
|---|-----|-----|-----|-----|-----|------|
| 30 | 164 us | 2,472 us | 4,609 us | 4,695 us | 5,502 us | 2,676 us |

The max sits one tick (5 ms) plus QEMU scheduling jitter past
the deadline, the same shape as the soak distribution above -
two independent measurement rigs agree on the latency model.

## Cross-project integration (2026-12-14): the manager supervises the PulseGuard patient-monitor core

The integration above supervises a purpose-built example service.
This run supervises a *real workload from another entry*: the
patient-monitor core of PulseGuard (a separate submission in this
same hackathon, Robotics & Medical). Stated plainly: both projects
are by the same author, so this is a cross-project integration
demonstration, **not** external adoption, and it is not written
up as adoption anywhere.

How the monitor was supervised, exactly: `examples/vitals_mon_wdog.c`
is PulseGuard's `vitals_mon.c` (qnx-pulseguard HEAD f2e9b47) plus
one marked block, the WDOG SHIM - open `/dev/wdog`, devctl
REGISTER with a budget, and one `write()` per *processed ECG
batch* (25 samples = 100 ms of signal), plus its two call sites.
Deleting the shim block and the two call sites restores the
PulseGuard file byte-for-byte (verified mechanically when the
file was produced). The PulseGuard repository itself is
unmodified; its detector, alarms and statistics are the stock
code. The generator is PulseGuard's real `ecg-gen`. Activation is
by environment variable only, so the same binary is the stock
monitor when the variables are absent. Driver:
`tests/run_pulseguard.py` (host) running
`tests/run_pulseguard_integration.sh` in the guest. Raw output:
`verification/pulseguard-integration-2026-12-14.out`; manager
logs `verification/pulseguard-integration-2026-12-14-pg{A,B,C,D}-wdog.log`.
All eight PGINTEG-RESULT checks PASS.

| Phase | Scenario | Observed |
|-------|----------|----------|
| A | healthy monitor, 20 s at 72 BPM, budget 500 ms, feed per processed batch | **200 batches processed, 200 feeds, misses=0**, departure accounted (vanished=1). Mid-run `cat /dev/wdog` lists the monitor's own pid: `state=ok remain=433 ms`. The monitor really monitored: FINAL samples=5000 beats=22 **bpm=72.1 alarm=0** |
| B | 10 stall trials: budget 300 ms, a 1,200 ms processing stall injected at batch 30 of a 6 s run | **exactly 10 MISS events, one per trial** (10 distinct pids), feeds=600 (60 per trial), all 10 monitors recovered and printed FINAL |
| C | monitor `kill -9` mid-run (~5 s in, 40 feeds in) | **DEPARTED via the OCB close path**, vanished=1, misses=0 - the kill is accounted without any goodbye |
| D | control: the *unmodified* `vitals-mon` runs 10 s, no supervision | manager sees nothing: **registered=0 feeds=0 misses=0**, while the stock monitor itself completes normally (bpm=72.1) - supervision is opt-in via the contract, and the manager invents no events |

Detection latency over the 10 injected stalls of phase B
(deadline expiry to the recording tick):

| n | min | p50 | p95 | max | mean |
|---|-----|-----|-----|-----|------|
| 10 | 502 us | 1,427 us | 3,536 us | 4,417 us | 1,715 us |

Same shape as every other rig in this file: bounded by the 5 ms
manager tick, median well under one tick.

The first attempt is part of the record, not edited away
(preserved as `verification/pulseguard-integration-2026-12-14-attempt1.*`):
it started the monitor *before* the generator, so the monitor
registered and then waited ~1 s for its first batch - past the
300-500 ms budget - and every run recorded exactly one startup
miss (phase A misses=1; phase B 20 misses = 10 startup + 10
stall). The manager was right in both attempts: no feed arrived
inside the budget. The rerun starts `ecg-gen` first - it retries
the monitor's name for up to 5 s, so the stream is flowing when
the monitor registers - and the startup misses disappear. The
lesson is a deployment property of deadline supervision, worth
stating on the page: supervision arms at registration, so a
client must register when its work source is live, or feed once
immediately.

Scope, unchanged: the manager detects and accounts; it does not
restart the monitor. All of this ran in the 2-vCPU QEMU guest,
not on hardware.

## Scale runs (2026-12-13): swarm to 256 clients, 1,800 s soak

Driver `tests/run_scale.py`; raw logs `verification/scale-*`,
aggregation `verification/scale-results.json`. Two capacity
constants were raised for these runs, and that is part of the
record, not a footnote: the manager's client table
(`MAX_CLIENTS` in `src/wdog.c`) went 64 -> 256 (~48 B per client,
~12 KB total - at this size the cap was a policy choice, not a
resource limit), and the chaos driver's kid table
(`MAXKIDS` in `src/wdog_chaos.c`) went 512 -> 2,048. The swarm
tool also learned to poll for registration settling instead of
sleeping a fixed 2 s, and to count its own fork failures.

### Swarm: 128 / 192 / 256 simultaneous clients (hangers = n/4)

Same shape as the canonical runs: budget 300 ms, feed every
100 ms, the first n/4 clients hang for 1.5 s mid-run.

| Clients | Hangers | Peak (registered / active / misses) | Misses (expected) | Distinct miss pids | Duplicates | Departures accounted | Total feeds | Fork failures |
|---|---|---|---|---|---|---|---|---|
| 128 | 32 | 128 / 128 / 0 | **32 (32)** | 32 | 0 | 128 / 128 | 7,840 | 0 |
| 192 | 48 | 192 / 192 / 0 | **48 (48)** | 48 | 0 | 192 / 192 | 11,760 | 0 |
| 256 | 64 | 256 / 256 / 0 | **64 (64)** | 64 | 0 | 256 / 256 | 15,680 | 0 |

Completeness is exact at 4x the previous ceiling: every hanger
missed exactly once, no other client missed, every departure
accounted through the close path.

Detection latency over the hang misses (from the `MISS` lines
in each run's manager log):

| Clients | n | min | p50 | p95 | p99 | max | mean |
|---|---|---|---|---|---|---|---|
| 128 | 32 | 327 us | 2,742 us | 42,275 us | 42,292 us | 43,472 us | 10,864 us |
| 192 | 48 | 34 us | 3,598 us | 42,193 us | 42,235 us | 52,151 us | 7,254 us |
| 256 | 64 | 59 us | 2,969 us | 60,510 us | 62,517 us | 66,207 us | 13,268 us |

The honest caveat: the **median does not move** (~3 ms at every
size, as the 5 ms tick predicts), but at 128 clients and above
in this 2-vCPU QEMU guest the **tail degrades**. The late
detections arrive in clusters of near-equal lateness (e.g. a
run of 38-66 ms values at 256), the signature of whole-guest
scheduling stalls while hundreds of clients wake on the same
100 ms cadence - not of per-client manager cost, which is a
256-entry table scan per tick. On physical hardware this tail
is expected to shrink; in this guest it is measured, not
hidden: worst case 66 ms at 256 clients.

![Swarm misses: measured equals expected (32/48/64) at 128/192/256 clients, duplicates 0](verification/scale-swarm-misses.png)

*Measured misses vs expected misses (hangers = clients/4) at
128 / 192 / 256 simultaneous clients, from
`verification/scale-results.json`: exact at every size, zero
duplicate detections.*

![Detection latency vs swarm size: p50 stays ~3 ms, p95 and max grow at 256 clients](verification/scale-latency.png)

*Detection latency percentiles vs swarm size, same source:
the median does not move (~3 ms), the tail does (max 66.2 ms
at 256 clients in this 2-vCPU QEMU guest).*

### Long soak: 1,800 s chaos, seed 31337001

One continuous 1,800 s run (3x the previous 600 s runs),
reconciled pid-by-pid against the driver's FATE ground truth
with the same code as `tests/run_soak.py`.

| Metric | Value |
|---|---|
| spawned | **2,048** (feeders 801, hangers 725, victims 522) |
| total feeds | 32,833 |
| miss events recorded | 728 |
| expected misses (hangers) | 725 |
| missed detections | **0** |
| false detections | **3** (see below) |
| duplicate misses | **0** |
| departures in manager log | **2,048 / 2,048** (2,047 good standing + 1 had-missed) |
| detection latency (n=728) | min 12 us, p50 2,806 us, p95 5,649 us, p99 28,507 us, max 66,491 us, mean 3,463 us |

Two qualifications, stated plainly:

1. **The spawn total is driver-capped again.** 2,048 is exactly
   the raised `MAXKIDS`; the table filled before the 1,800 s
   elapsed, so the run's second half exercised a draining
   population rather than fresh spawns. The manager registered
   all 2,048 - the cap is the driver's, not the manager's.
2. **The 3 false detections are real, and they are the swarm
   tail arriving on schedule.** All three are clients with the
   tightest budget (200 ms) whose own feed loop was stalled
   past the deadline by guest scheduling: a victim
   (latency 4,448 us), and two feeders (9,513 us and
   66,491 us - the run's worst). The manager's deadline
   semantics fired correctly - no feed arrived within budget -
   but by the fate-based ground truth these clients were not
   supposed to miss, so they are recorded here as false
   detections, not explained away. The 66,491 us feeder exited
   during its stall, before feeding again; it is the single
   "had missed" departure, which is why the `vanished`
   counter (good-standing departures only) reads 2,047 while
   the log accounts for all 2,048 departures line by line.
   Zero hangers were missed by the manager in return:
   725 / 725 detected, none twice.

Operational note: the first attempt at this soak was aborted
by an environment failure - the QEMU process and later the
QEMU binary vanished mid-run (the known VM-swap pattern). The
attempt produced no data and is not counted anywhere above;
the run was restarted from scratch once the guest was
restored, and the numbers above are that single clean run.

## Raw evidence index (recount it yourself)

Every number in this file and in the README traces to a raw
artifact committed in this repository:

| Claim | Raw artifact |
|-------|--------------|
| Phase 1-3 (scripted / swarm 32 / chaos 120 s) | `forge-report/report.html`, `forge-report/report.json` (Forge gate transcript, 10/10 PASS) |
| Swarm at 64 clients, chaos 180 s | `forge-report/report.json` (Forge gate transcript committed in this repo: swarm-peak-64-clients and the four chaos checks, all PASS) |
| Extended soak, seed 777001 | `verification/soak-777001.out` (driver FATE lines), `verification/soak-777001-wdog.log` (manager log) |
| Extended soak, seed 424242 | `verification/soak-424242.out`, `verification/soak-424242-wdog.log` |
| Soak aggregates + latency percentiles | `verification/soak-results.json` (produced by `tests/run_soak.py` from the raw logs) |
| Integration phases A-D (2026-12-13) | `verification/integration-2026-12-13.out`, `verification/integration-2026-12-13-wdog{A,B,C,D}.log` |
| PulseGuard cross-project integration A-D (2026-12-14) | `verification/pulseguard-integration-2026-12-14.out`, `verification/pulseguard-integration-2026-12-14-pg{A,B,C,D}-wdog.log`, `verification/pulseguard-integration-2026-12-14-results.json` |
| PulseGuard integration, first attempt (start-order flaw) | `verification/pulseguard-integration-2026-12-14-attempt1.out`, `verification/pulseguard-integration-2026-12-14-attempt1-pg{A,B,C,D}-wdog.log` |
| Swarm at 128 / 192 / 256 clients (2026-12-13) | `verification/scale-swarm-<n>.out` (SWARM lines), `verification/scale-swarm-<n>-wdog.log` (manager log; latencies are its `MISS` lines) |
| 1,800 s soak, seed 31337001 | `verification/scale-soak-31337001.out` (driver FATE lines), `verification/scale-soak-31337001-wdog.log` (manager log) |
| Scale aggregates + latency percentiles | `verification/scale-results.json` (produced by `tests/run_scale.py` from the raw logs) |

Recount example: the soak's miss events are the
`wdog: MISS pid=...` lines in each `soak-*-wdog.log`
(`grep -c "MISS pid="`), the ground truth is the `FATE` lines
in the matching `.out`, and `tests/run_soak.py` is the exact
reconciliation code that produced the table above.

## Bugs found by the guest tests (and fixed)
1. Timer pulse never arrived: SIGEV_PULSE_INIT was given the
   channel id where a *connection* id is required. Fixed with
   ConnectAttach(_NTO_SIDE_CHANNEL).
2. Feeds silently swallowed: on QNX 8, iofunc_write_default /
   iofunc_read_default consume character-device I/O themselves
   (return 0, not _RESMGR_DEFAULT = -2147483647), so handlers that
   delegate first never see the data. Both handlers now implement
   the I/O directly.
3. devctl reply garbage: the reply needs an explicit iov covering
   header + payload (SETIOV with sizeof(msg->o) + nbytes);
   relying on the default single-part reply truncated the data.
