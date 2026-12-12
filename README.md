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
handlers, devctl reply iov): RESULTS.md.

Build: source the SDP 8.0 environment, then `make`
(ntox86_64 qcc -> build/wdog, build/wdog-client,
build/wdog-swarm, build/wdog-chaos).
