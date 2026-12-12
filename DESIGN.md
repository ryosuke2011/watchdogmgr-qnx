# WatchdogMgr - QNX Low-level entry design

## What
A QNX **resource manager** at `/dev/wdog` that supervises client
processes with deadline budgets, built entirely on the low-level
QNX toolkit: the resmgr/iofunc framework, devctl commands, timer
pulses on a private channel, and OCB disconnect handling.

## Why this shape wins the Low-level rubric
- **Technological Implementation**: real resmgr (connect/io func
  tables, iofunc attributes/OCBs), SIGEV_PULSE timer thread,
  per-client state machines, mutex-protected registry - the
  canonical QNX driver pattern, not a userspace poll loop.
- **Innovation**: the supervised-watchdog *as a filesystem object*:
  any process supervises itself with open/devctl/write - no SDK,
  no linking. Death of a client is detected through the OCB close
  path, not heartbeats alone.
- **Impact**: deadline supervision is the pattern real QNX systems
  (medical, automotive) use to catch hung components; misses are
  accounted with measured detection latency.
- **Design**: `cat /dev/wdog` prints the live supervision table.

## Protocol
- `devctl(DCMD_WDOG_REGISTER, uint64 budget_ns)` - register the
  calling connection with a feed deadline.
- `write()` - a feed. Any bytes. Resets the caller's deadline.
- `devctl(DCMD_WDOG_GETSTATS, wdog_stats_t*)` - global counters:
  registered, feeds, misses, vanished, worst detection latency.
- `read()` - human-readable status table (all clients, budgets,
  time-to-expiry, state).
- Timer thread wakes every 5 ms on a pulse; a client whose
  deadline passes is marked MISSED once, detection latency
  (now - deadline) is recorded.
- If a registered client's connection closes (process exit/kill),
  the close handler records a VANISHED event: supervision notices
  death even when the client never missed a feed while alive.

## Proof plan (guest, QEMU x86_64) - all executed, see RESULTS.md
1. Healthy client: budget 300 ms, feeds every 100 ms x 30 ->
   0 misses, stats show the feeds.
2. Hung client: registers, feeds twice, then sleeps 2 s ->
   exactly 1 miss, detection latency ~5-10 ms over the deadline.
3. Killed client: registers, feeds, then _exit() -> VANISHED
   recorded by the close path.
4. `cat /dev/wdog` output captured at each stage.
5. Concurrency (wdog-swarm): 32 clients register at once;
   8 hang mid-run. Gate: 32 active with 0 misses at peak,
   exactly 8 misses after the hang phase, all 32 departures
   accounted at the end.
6. Chaos soak (wdog-chaos): 120 s of seeded-random spawns
   (feeders / hangers / SIGKILL victims, budgets 200-500 ms).
   The driver prints a FATE line per spawn as ground truth;
   the manager log is reconciled pid-by-pid afterwards, so
   missed detections, false detections and duplicate misses
   are counted exactly rather than sampled.
