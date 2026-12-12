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
