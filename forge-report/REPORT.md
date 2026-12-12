# QNX Forge report - qnx-watchdog
Verdict: **PASS** (all stages passed)
Started: 2026-12-11T20:24:17+0000

## build: OK
- build/wdog (14688 B) sha256 `e3b6a4b09e552865...`
- build/wdog-chaos (13952 B) sha256 `21351371aff61fe6...`
- build/wdog-client (13800 B) sha256 `f39d30f4489e05ab...`
- build/wdog-swarm (13760 B) sha256 `31d74fd2b1dca8e6...`

## boot: OK

## deploy: OK

## test: OK
- PASS: healthy-feeds
- PASS: hang-miss-detected
- PASS: status-table
- PASS: swarm-peak-64-clients
- PASS: swarm-hang-misses-exact
- PASS: swarm-all-departed-accounted
- PASS: chaos-no-missed-detections
- PASS: chaos-no-false-detections
- PASS: chaos-no-duplicate-misses
- PASS: chaos-accounting-match
