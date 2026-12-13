#!/bin/sh
# WatchdogMgr x PulseGuard cross-project integration evidence.
#
# Run inside the QNX guest, from the staged project directory
# (alongside wdog, wdog-client, wdog-pgmon, ecg-gen, vitals-mon):
#   sh tests/run_pulseguard_integration.sh
#
# Start order matters and is part of the record: ecg-gen is always
# started BEFORE the monitor. The generator waits up to 5 s for the
# monitor's name, so the sample stream is already flowing when the
# monitor registers with /dev/wdog - the first feed lands well
# inside the budget. (The first attempt started the monitor first
# and recorded one startup miss per run, 1 s of generator absence
# against a 300-500 ms budget; that attempt is preserved in
# verification/ as *-attempt1.* and written up in RESULTS.md.)
#
# The supervised process is PulseGuard's real patient-monitor core
# (vitals_mon_wdog = vitals_mon.c + WDOG SHIM; see examples/). It
# registers with /dev/wdog and feeds once per processed ECG batch
# (100 ms of samples). ecg-gen is PulseGuard's real generator.
#
# Phases (manager restarted per phase, so counters are per-phase):
#   A  healthy monitor   - 20 s at 72 BPM, budget 500 ms; expect
#                          misses=0, departure accounted.
#   B  stall trials x10  - budget 300 ms, a 1,200 ms processing
#                          stall injected at batch 30 of each 6 s
#                          run; expect exactly 10 MISS events and a
#                          detection-latency distribution.
#   C  SIGKILL           - monitor killed -9 mid-run; departure must
#                          be accounted through the OCB close path,
#                          misses=0.
#   D  control           - the UNMODIFIED vitals-mon runs 10 s with
#                          no supervision; the manager must see
#                          nothing (registered=0 feeds=0 misses=0).
#
# Output: PGINTEG-RESULT lines (PASS/FAIL) + raw counters. Manager
# logs (pgA-wdog.log etc.) and monitor logs stay in this directory
# for the raw-evidence archive.

cd "$(dirname "$0")/.." || exit 1
[ -x ./wdog ] && [ -x ./wdog-pgmon ] && [ -x ./ecg-gen ] && [ -x ./vitals-mon ] \
  || { echo "binaries not staged here"; exit 1; }

stats_line() { ./wdog-client stats | grep '^\[stats\]'; }

echo "=== PGINTEG A: healthy PulseGuard monitor (20 s, 72 BPM, budget 500 ms) ==="
slay wdog 2>/dev/null; sleep 1
nohup ./wdog > pgA-wdog.log 2>&1 &
sleep 2
./ecg-gen 72 20 normal > pgA-gen.log 2>&1 &
GENPID=$!
sleep 1
WDOG_SUPERVISE=1 WDOG_BUDGET_MS=500 nohup ./wdog-pgmon > pgA-mon.log 2>&1 &
sleep 10
echo "--- cat /dev/wdog (mid-run) ---"
cat /dev/wdog
wait $GENPID
sleep 1
A_STATS=$(stats_line)
echo "$A_STATS"
grep "FINAL" pgA-mon.log
echo "$A_STATS" | grep -q "misses=0" \
  && echo "PGINTEG-RESULT: PASS A-healthy-no-miss" \
  || echo "PGINTEG-RESULT: FAIL A-healthy-no-miss"
echo "$A_STATS" | grep -q "vanished=1" \
  && echo "PGINTEG-RESULT: PASS A-departure-accounted" \
  || echo "PGINTEG-RESULT: FAIL A-departure-accounted"
grep -q "bpm=72" pgA-mon.log \
  && echo "PGINTEG-RESULT: PASS A-monitor-really-monitoring" \
  || echo "PGINTEG-RESULT: FAIL A-monitor-really-monitoring"
slay wdog 2>/dev/null; sleep 1

echo "=== PGINTEG B: 10 stall trials (budget 300 ms, stall 1200 ms at batch 30) ==="
nohup ./wdog > pgB-wdog.log 2>&1 &
sleep 2
i=1
while [ $i -le 10 ]; do
  ./ecg-gen 72 6 normal > pgB-gen-$i.log 2>&1 &
  GENPID=$!
  sleep 1
  WDOG_SUPERVISE=1 WDOG_BUDGET_MS=300 WDOG_STALL_AT_BATCH=30 WDOG_STALL_MS=1200 \
    nohup ./wdog-pgmon > pgB-mon-$i.log 2>&1 &
  wait $GENPID
  sleep 1
  i=$((i+1))
done
B_STATS=$(stats_line)
echo "$B_STATS"
B_MISS=$(grep -c "^wdog: MISS" pgB-wdog.log)
echo "miss events: $B_MISS (expect 10)"
[ "$B_MISS" = "10" ] \
  && echo "PGINTEG-RESULT: PASS B-10-stalls-10-misses" \
  || echo "PGINTEG-RESULT: FAIL B-10-stalls-10-misses"
B_FIN=$(grep -c "FINAL" pgB-mon-*.log | awk -F: '{s+=$2} END {print s}')
echo "monitor FINAL lines: $B_FIN (expect 10)"
[ "$B_FIN" = "10" ] \
  && echo "PGINTEG-RESULT: PASS B-monitor-completed-all-trials" \
  || echo "PGINTEG-RESULT: FAIL B-monitor-completed-all-trials"
echo "--- detection latency distribution (us, all MISS lines) ---"
grep -o "detect_latency=[0-9]*" pgB-wdog.log | sed "s/.*=//" | sort -n > pgB-lat.txt
awk 'NR==1{min=$1} {a[NR]=$1; s+=$1; max=$1} END{if(NR>0) printf "PGINTEG-LAT n=%d min=%d p50=%d p95=%d p99=%d max=%d mean=%.0f\n", NR, min, a[int((NR-1)*0.50)+1], a[int((NR-1)*0.95)+1], a[int((NR-1)*0.99)+1], max, s/NR; else print "PGINTEG-LAT n=0"}' pgB-lat.txt
slay wdog 2>/dev/null; sleep 1

echo "=== PGINTEG C: monitor killed -9 mid-run ==="
nohup ./wdog > pgC-wdog.log 2>&1 &
sleep 2
./ecg-gen 72 60 normal > pgC-gen.log 2>&1 &
sleep 1
WDOG_SUPERVISE=1 WDOG_BUDGET_MS=500 nohup ./wdog-pgmon > pgC-mon.log 2>&1 &
MONPID=$!
sleep 4
kill -9 $MONPID
wait $MONPID 2>/dev/null
sleep 1
C_STATS=$(stats_line)
echo "$C_STATS"
grep -q "DEPARTED" pgC-wdog.log \
  && echo "PGINTEG-RESULT: PASS C-close-path-departure" \
  || echo "PGINTEG-RESULT: FAIL C-close-path-departure"
grep "DEPARTED" pgC-wdog.log
echo "$C_STATS" | grep -q "misses=0" \
  && echo "PGINTEG-RESULT: PASS C-no-miss-before-kill" \
  || echo "PGINTEG-RESULT: FAIL C-no-miss-before-kill"
slay ecg-gen 2>/dev/null
slay wdog 2>/dev/null; sleep 1

echo "=== PGINTEG D: control - unmodified vitals-mon, no supervision ==="
nohup ./wdog > pgD-wdog.log 2>&1 &
sleep 2
./ecg-gen 72 10 normal > pgD-gen.log 2>&1 &
GENPID=$!
sleep 1
nohup ./vitals-mon > pgD-mon.log 2>&1 &
wait $GENPID
sleep 1
D_STATS=$(stats_line)
echo "$D_STATS"
echo "$D_STATS" | grep -q "registered=0 feeds=0 misses=0" \
  && echo "PGINTEG-RESULT: PASS D-unsupervised-invisible" \
  || echo "PGINTEG-RESULT: FAIL D-unsupervised-invisible"
grep "FINAL" pgD-mon.log
slay wdog 2>/dev/null
echo "=== PGINTEG DONE ==="
exit 0
