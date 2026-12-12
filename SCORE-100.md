# WatchdogMgr (qnx-watchdog) — SCORE-100 Checklist
- Category: Low-level Software
- Audit v2: **73 = Tech 22 / Design 15 / Impact 18 / Innovation 18**
- Rule: numbers only from README.md / RESULTS.md / forge-report/report.json.

## 1. Technological Implementation (25) — audit 22
### Evidence needed
- Scripted pass, concurrency stress, and long randomized soak with pid-level reconciliation between ground-truth (FATE) log and manager log — all with raw counters a judge can recount.
### Present
- RESULTS.md Phase 1: healthy feeds=30 misses=0; hung misses=1 latency 4,643 us; victim DEPARTED via OCB close path; `cat /dev/wdog` table registered=3 feeds=53 misses=1 vanished=3 worst_detect=4643 us.
- Phase 2 swarm: 32 concurrent, peak misses=0, hang phase **misses=8 exactly** (24 feeders unaffected), worst 5,050 us, vanished=32.
- Phase 3 chaos: 120 s, seed 20261211, **spawned 147 (feeders 59, hangers 53, victims 35), misses=53 = hangers, missed 0, false 0, duplicates 0, vanished 147/147, worst 6,085 us**; CHAOS-RECON line in RESULTS.md and in `forge-report/report.json` transcript tail.
- Forge: verdict PASS, **10 checks**, test 146.13 s, 4 artifact SHA-256s.
- Three resmgr pitfalls documented in RESULTS.md (pulse coid, iofunc default handlers consuming I/O, devctl reply iov).
### Missing / deductions
- Audit's previous Tech deduction ("scripted 1-pass, 3 clients only") is **resolved** — no remaining Tech gap named except scale class: this is a high-quality small piece, not a driver-class system (king audit context: 1,000 open/play/stop/close cycles, 64-case format matrix — competitor figures for context only).
- [ ] Publish raw chaos.out / manager log alongside RESULTS.md so reconciliation is judge recountable, not just summarised.

## 2. Design (25) — audit 15
### Evidence needed
- Live Devpost page, published video, live-state visualisation (`cat /dev/wdog` table) presented visually, dashboard link.
### Present
- README.md has the 3-call POSIX usage snippet (open/devctl/write) — strong judge-facing simplicity; NEW `dashboard/index.html` (sortable phase table, Forge checks, CHAOS-RECON tab + replay).
### Missing
- **Not submitted** (audit) — effective score 0 until GitHub/Devpost/video publication is done.
- [ ] Publish page + video + link dashboard.

## 3. Potential Impact (25) — audit 18
### Evidence needed
- Integration into another system (a real supervised service), or adoption by another project in / outside the portfolio.
### Present
- Zero-SDK contract: any process supervises itself with open/devctl/write (README.md); departure accounting covers SIGKILL with no goodbye via close path.
- Forge itself runs watchdog as a verified project (qnx-forge RESULTS.md lists qnx-watchdog PASS) — portfolio-internal reuse only.
### Missing / deductions (audit, explicit)
- **External integration evidence is zero.** Evidence thickness is not impact. [ ] Integrate /dev/wdog supervision into one other real service and log it, or obtain an external user.

## 4. Innovation & AI Creativity (25) — audit 18
### Evidence needed
- Show what is QNX-specific and non-generic: resmgr + devctl + SIGEV_PULSE + OCB close-path composition, with the pitfalls as transferable knowledge.
### Present
- DESIGN.md / README.md: resource-manager form factor (live state is a file: `cat /dev/wdog`), DCMD_WDOG_GETSTATS, 5 ms tick with measured 1.9–6.1 ms detection range (README.md).
- Chaos reconciliation method (FATE ground truth vs manager log, pid-by-pid) is a reusable verification pattern.
### Missing
- Concept (deadline watchdog) is well-known; novelty is in QNX composition and proof rigour, not in a new supervision algorithm — no additional mechanism evidenced in this folder.

## Brush-up wave 2026-12-12 — status
- **EXTENDED**: chaos soak 120 s/147 spawns -> 2 x 600 s / 1,024 spawns (361 hangers, 361 misses, missed/false/duplicate all 0, departures 1,024/1,024). Detection-latency distribution over 361 misses: p50 ~2.7 ms, p95 ~4.85 ms, max 5,985 us.
- **EXTENDED**: swarm 32 -> 64 clients (manager capacity), 16 hangers, exact accounting; Forge chaos lengthened to 180 s (220 spawned, 81/81, 0 errors). Forge 10/10 PASS.
- **REMAINING**: no embedding into a larger system yet (evidence-of-impact gap the audit named is unchanged); small, high-quality systems piece by design; not yet submitted.

## Wave 2026-12-13 — status
- **INTEGRATION DONE**: `examples/telemetry_service.c` - a realistic telemetry-gateway service supervising itself through the public contract, run in the guest (tests/run_integration.sh, all 7 checks PASS). Healthy 64 feeds / 0 misses; 2 s injected stall -> exactly 1 miss (2,927 us) + recovery; SIGKILL -> close-path departure. Controlled injection: 30 stalls (200/300/500 ms budgets) -> exactly 30 misses, 10 healthy controls -> 0; latency n=30 p50 2,472 us / max 5,502 us. Raw logs in verification/integration-2026-12-13*. The audit's "[ ] publish raw logs" item is closed by the Raw evidence index in RESULTS.md.
- **KING-PATTERN SECTIONS ADDED** (per KING-PATTERNS-2026-12-13): README now has Judging criteria at a glance, Architecture (Mermaid), Who it is for, Video guide, Evidence of QNX use (API -> source table), How AI was used, Limits stated plainly, and Check-it links on the quantitative claims. Devpost mirror text: qnx-submission-prep/watchdog-devpost-additions-2026-12-13.md.
- **REMAINING**: external adopters still zero (stated plainly in README Limits); Devpost additions not yet applied (browser step, parent task).
