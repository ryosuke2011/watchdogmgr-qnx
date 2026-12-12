# WatchdogMgr - deadline supervision as a QNX resource manager

`/dev/wdog` is a resource manager that supervises client processes
against feed deadlines, built on the low-level QNX toolkit: the
resmgr/iofunc framework, a devctl protocol, a SIGEV_PULSE timer
thread, and departure detection through the OCB close path.

Any process supervises itself with three POSIX calls - no SDK:
```c
int fd = open("/dev/wdog", O_RDWR);
uint64_t budget_ns = 300 * 1000000ull;
devctl(fd, DCMD_WDOG_REGISTER, &budget_ns, sizeof budget_ns, NULL);
/* ... loop: */
write(fd, "f", 1);   /* a feed: any bytes reset the deadline */
```
If the client hangs, the manager records a **miss** with the
measured detection latency (5 ms supervision tick; observed
1.9-6.1 ms). If the client dies - even by SIGKILL, with no chance
to say goodbye - the close path reports the departure. Live state
is a file: `cat /dev/wdog`. Counters come back via
`DCMD_WDOG_GETSTATS`.

## Judging criteria at a glance

| Criterion | What this entry does | Check it |
|---|---|---|
| Technological Implementation | A real resource manager on the canonical QNX driver pattern (resmgr/iofunc, devctl protocol, SIGEV_PULSE timer thread, OCB close path), verified by a randomized chaos soak reconciled pid-by-pid against ground truth: 1,024 spawns, 361 hangers -> 361 misses, zero missed / false / duplicate detections | [RESULTS.md](RESULTS.md), [raw soak logs](verification/soak-results.json), [Forge report](forge-report/report.html) |
| Design | Supervision as a filesystem object: the live state is a file (`cat /dev/wdog`), the client contract is three POSIX calls, and every claim on this page links to the file that proves it | [the table, live](RESULTS.md) (Phase 1), [dashboard](dashboard/index.html) |
| Potential Impact | The pattern production QNX systems use to catch hung components, packaged so any process adopts it with no SDK. A realistic telemetry service supervises itself through the public contract - healthy, stalled, and SIGKILLed runs all accounted (2026-12-13) | [integration run](verification/integration-2026-12-13.out), [RESULTS.md](RESULTS.md) (Integration) |
| Innovation & AI Creativity | Deadline supervision composed from QNX-specific machinery: the departure of a SIGKILLed client is detected through the connection lifecycle itself, and client identity comes from the kernel (`ctp->info.pid`), not from anything the client claims. AI use is disclosed in its own section below | [DESIGN.md](DESIGN.md), [How AI was used](#how-ai-was-used) |

## Architecture

```mermaid
flowchart LR
    subgraph clients["Client processes — any binary, no SDK, no linking"]
        C1["daemon A"]
        C2["daemon B"]
        C3["telemetry service (example)"]
    end
    subgraph mgr["wdog — resource manager at /dev/wdog"]
        IO["iofunc handlers<br/>devctl REGISTER / GETSTATS<br/>write = feed &middot; read = live table"]
        REG["client registry<br/>per-pid deadlines, mutex-protected"]
        TICK["timer thread<br/>SIGEV_PULSE every 5 ms"]
        CLOSE["OCB close handler<br/>connection closed = departure"]
    end
    C1 -->|"open / devctl / write"| IO
    C2 -->|"open / devctl / write"| IO
    C3 -->|"open / devctl / write"| IO
    IO --> REG
    TICK -->|"scan deadlines, record misses"| REG
    CLOSE -->|"account departures"| REG
    REG -->|"read()"| CAT["cat /dev/wdog"]
```

Verified end-to-end on a QNX 8.0 QEMU guest, at three scales:
the scripted pass (healthy / hung / killed client), a swarm
(raised to **64 concurrent clients** in the 2026-12-12
brush-up: 64 registrations, exactly 16 misses for the 16
clients that hang, all 64 departures accounted), and a
randomized chaos soak (180 s in the Forge gate: 220 spawned,
81/81 misses, zero errors; standalone extended soak of
2 x 600 s / 1,024 spawns: 361 hangers -> 361 misses - zero
missed detections, zero false detections, zero duplicates,
all departures accounted). Full logs, the reconciliation method, and the three
resmgr pitfalls the tests caught (pulse coid, iofunc default
handlers, devctl reply iov): [RESULTS.md](RESULTS.md)
(Check it: [soak aggregates](verification/soak-results.json),
[Forge gate report](forge-report/report.html)).

And at a fourth scale - integration: a realistic telemetry
service (`examples/telemetry_service.c`) supervising itself
through the public contract while it works (2026-12-13):
healthy run 64 feeds / 0 misses; a 2 s injected stall produced
exactly 1 miss (detection latency 2,927 us) and the service
recovered; a `kill -9` mid-run was accounted through the close
path; and a controlled injection series (30 stalls across
200/300/500 ms budgets, 10 healthy controls) produced exactly
30 misses and 0 false ones, detection latency p50 2,472 us /
max 5,502 us over the 30. Check it:
[integration output](verification/integration-2026-12-13.out),
[manager log, phase D](verification/integration-2026-12-13-wdogD.log),
[RESULTS.md](RESULTS.md) (Integration).

## Who it is for

- **Platform engineers and software leads shipping
  multi-process QNX systems** (automotive, robotics, medical)
  who need hang and death supervision for their own daemons
  before target hardware exists: supervision they can switch on
  with three POSIX calls, in the QEMU guest, today.
- **The on-call engineer for such a system at 3 a.m.**: when a
  component wedges, the first question is "which process stopped
  making progress, and when?" - `cat /dev/wdog` answers it from
  a file, with the miss already timestamped by measured
  detection latency.

The scene this is built for: a gateway daemon on a vehicle or
robot stops answering because a driver call blocks forever. Its
UI still looks alive; its logs just stop. With WatchdogMgr the
hang is a recorded event with a latency figure, and the
daemon's later death - even by SIGKILL during a watchdog
restart - is accounted, not silently absent.

## Video guide

The demo video follows its published narration script;
the timings below are the script's scene timings:

| Time | Scene |
|---|---|
| 0:00 | What WatchdogMgr is: deadline supervision as a resource manager at `/dev/wdog` |
| 0:10 | The three-call contract: open, devctl register, write to feed |
| 0:22 | Healthy client (30 feeds, 0 misses); hung client (exactly 1 miss, 4,643 us) |
| 0:42 | Client killed with `kill -9`: departure reported through the OCB close path |
| 0:58 | Live state as a file: `cat /dev/wdog` prints the supervision table |
| 1:10 | The QNX machinery underneath: resmgr/iofunc, pulse timers, OCB lifecycle |

## Evidence of QNX use

Every QNX mechanism this entry relies on, and the source file
that uses it:

| QNX mechanism | API | Where |
|---|---|---|
| Resource manager attach & message loop | `resmgr_attach`, `dispatch_create`, `dispatch_block`, `dispatch_handler` | [src/wdog.c](src/wdog.c) (`main`) |
| iofunc layer, per-connection OCBs | `iofunc_func_init`, `iofunc_attr_init`, `iofunc_close_ocb_default` | [src/wdog.c](src/wdog.c) |
| devctl protocol | `io_devctl` handler, `_DEVCTL_DATA`, explicit reply iov (`SETIOV`) | [src/wdog.c](src/wdog.c); command codes (`__DIOT` / `__DIOF` on `_DCMD_MISC`) in [src/wdog.h](src/wdog.h) |
| Timer pulse on a private channel | `ChannelCreate`, `ConnectAttach(_NTO_SIDE_CHANNEL)`, `SIGEV_PULSE_INIT`, `timer_create`, `timer_settime`, `MsgReceivePulse` | [src/wdog.c](src/wdog.c) (`tick_thread`) |
| Departure detection | the `close_ocb` handler - the framework delivers connection close for exit and SIGKILL alike | [src/wdog.c](src/wdog.c) (`io_close_ocb`) |
| Monotonic deadlines | `clock_gettime(CLOCK_MONOTONIC)` | [src/wdog.c](src/wdog.c) |
| Client identity from the kernel | `ctp->info.pid` on every message - a client cannot register or feed under another pid | [src/wdog.c](src/wdog.c) |
| Client side (no QNX-specific code at all) | `open`, `devctl`, `write` | [src/wdog_client.c](src/wdog_client.c), [examples/telemetry_service.c](examples/telemetry_service.c) |

Why a resource manager, and not a library or a polling daemon:
a library linked into the client dies with the client and never
sees the SIGKILL; a daemon polling process lists learns about
deaths late and racy, and cannot tell a hung process from a
busy one. The resource-manager form is what makes the two hard
properties structural: the framework *delivers* the close event
for every registered connection, and a feed is a message whose
arrival - or absence past the deadline - is the supervision
signal itself.

## How AI was used

The design was specified by the human author: the
resource-manager form factor, the three-call protocol, the
budgets and tick, and the verification method (ground-truth
FATE lines reconciled pid-by-pid; soak parameters fixed before
the runs). The implementation - the manager, the test clients,
the chaos and soak drivers, the integration example, and this
documentation - was written by an AI coding agent (Claude)
working under that direction. Every number quoted in this
repository was produced by executing the built binaries on a
QNX 8.0 guest and is backed by the raw logs in
`verification/`; no result is quoted from reasoning alone. The
demo video's narration is synthetic (TTS); what it narrates is
the recorded guest runs above.

## Limits, stated plainly

- Verified on a QNX 8.0 QEMU x86_64 guest only; no physical
  target hardware has run this code.
- Capacity is 64 concurrent clients (`MAX_CLIENTS`); the soak's
  512-spawn runs were capped by the *driver's* table, not the
  manager's - stated in RESULTS.md so the numbers are not read
  as a manager limit.
- Detection latency is bounded below by the 5 ms tick: a miss
  is recorded at the first tick after the deadline, so latency
  figures are "deadline to next tick", not reaction time to
  the hang's start.
- The manager accounts and reports; it does not restart
  clients. Recovery policy belongs to the integrator.
- The telemetry service is a realistic stand-in workload, not
  a production deployment, and there are no external adopters
  yet. The integration evidence shows the contract working as
  a consumer uses it; it is not a field trial.

Build: source the SDP 8.0 environment, then `make`
(ntox86_64 qcc -> build/wdog, build/wdog-client,
build/wdog-swarm, build/wdog-chaos; the integration example
is `make build/wdog-example`).
