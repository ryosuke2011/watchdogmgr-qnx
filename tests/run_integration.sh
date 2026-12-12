#!/bin/sh
# WatchdogMgr integration evidence: a realistic supervised service.
#
# Run inside the QNX guest, from the staged project directory
# (alongside wdog, wdog-client, wdog-example):
#   sh tests/run_integration.sh        (or ./run_integration.sh)
#
# Phases (manager restarted per phase, so counters are per-phase):
#   A  healthy service    - telemetry service runs 8 s, feeds per
#                           work cycle; expect misses=0.
#   B  stall + recovery   - the service blocks 2 s mid-run (stuck
#                           call); expect exactly 1 miss, then the
#                           service recovers and finishes cleanly.
#   C  SIGKILL            - the service is killed -9 mid-run; the
#                           departure must be accounted through
#                           the OCB close path.
#   D  controlled injection - 30 stall trials (10 each at budgets
#                           200/300/500 ms, 1,200 ms stall) plus 10
#                           healthy controls at 300 ms; expect
#                           exactly 30 misses, 0 from controls, and
#                           a detection-latency distribution.
#
# Output: INTEGRATION-RESULT lines (PASS/FAIL) + raw counters.
# The manager logs (intA-wdog.log etc.) are kept next to this
# script's working directory for the raw-evidence archive.

cd "$(dirname "$0")/.." || exit 1
[ -x ./wdog ] && [ -x ./wdog-example ] || { echo "binaries not staged here"; exit 1; }

stats_line() { ./wdog-client stats | grep '^\[stats\]'; }

echo "=== INTEGRATION A: healthy telemetry service (8 s, budget 500 ms) ==="
slay wdog 2>/dev/null; sleep 1
nohup ./wdog > intA-wdog.log 2>&1 &
sleep 2
./wdog-example service 8 500 &
SVC=$!
sleep 4
echo "--- cat /dev/wdog (mid-run) ---"
cat /dev/wdog
wait $SVC
A_STATS=$(stats_line)
echo "$A_STATS"
echo "$A_STATS" | grep -q "misses=0" \
  && echo "INTEGRATION-RESULT: PASS A-healthy-no-miss" \
  || echo "INTEGRATION-RESULT: FAIL A-healthy-no-miss"
echo "$A_STATS" | grep -q "vanished=1" \
  && echo "INTEGRATION-RESULT: PASS A-departure-accounted" \
  || echo "INTEGRATION-RESULT: FAIL A-departure-accounted"
slay wdog 2>/dev/null; sleep 1

echo "=== INTEGRATION B: service stalls 2 s at cycle 20, recovers ==="
nohup ./wdog > intB-wdog.log 2>&1 &
sleep 2
./wdog-example service 8 500 20 2000
B_STATS=$(stats_line)
echo "$B_STATS"
grep -c "^wdog: MISS" intB-wdog.log | grep -q "^1$" \
  && echo "INTEGRATION-RESULT: PASS B-exactly-one-miss" \
  || echo "INTEGRATION-RESULT: FAIL B-exactly-one-miss"
grep "^wdog: MISS" intB-wdog.log
slay wdog 2>/dev/null; sleep 1

echo "=== INTEGRATION C: service killed -9 mid-run ==="
nohup ./wdog > intC-wdog.log 2>&1 &
sleep 2
./wdog-example service 60 500 &
SVC=$!
sleep 3
kill -9 $SVC
wait $SVC 2>/dev/null
sleep 1
C_STATS=$(stats_line)
echo "$C_STATS"
grep -q "DEPARTED" intC-wdog.log \
  && echo "INTEGRATION-RESULT: PASS C-close-path-departure" \
  || echo "INTEGRATION-RESULT: FAIL C-close-path-departure"
grep "DEPARTED" intC-wdog.log
slay wdog 2>/dev/null; sleep 1

echo "=== INTEGRATION D: controlled deadline injection ==="
nohup ./wdog > intD-wdog.log 2>&1 &
sleep 2
echo "--- 10 healthy controls (budget 300 ms, no stall) ---"
i=0; while [ $i -lt 10 ]; do ./wdog-example trial 300 0; i=$((i+1)); done
CTRL_MISS=$(grep -c "^wdog: MISS" intD-wdog.log)
echo "control misses: $CTRL_MISS"
echo "--- 30 stall trials (budgets 200/300/500 ms x 10, stall 1200 ms) ---"
for B in 200 300 500; do
  i=0; while [ $i -lt 10 ]; do ./wdog-example trial $B 1200; i=$((i+1)); done
done
D_STATS=$(stats_line)
echo "$D_STATS"
TOTAL_MISS=$(grep -c "^wdog: MISS" intD-wdog.log)
echo "total miss events: $TOTAL_MISS (controls contributed $CTRL_MISS)"
[ "$CTRL_MISS" = "0" ] \
  && echo "INTEGRATION-RESULT: PASS D-controls-no-false-miss" \
  || echo "INTEGRATION-RESULT: FAIL D-controls-no-false-miss"
[ "$TOTAL_MISS" = "30" ] \
  && echo "INTEGRATION-RESULT: PASS D-30-stalls-30-misses" \
  || echo "INTEGRATION-RESULT: FAIL D-30-stalls-30-misses"
echo "--- detection latency distribution (us, all MISS lines) ---"
grep -o "detect_latency=[0-9]*" intD-wdog.log | sed "s/.*=//" | sort -n > intD-lat.txt
awk 'NR==1{min=$1} {a[NR]=$1; s+=$1; max=$1} END{if(NR>0) printf "INJECT-LAT n=%d min=%d p50=%d p95=%d p99=%d max=%d mean=%.0f\n", NR, min, a[int((NR-1)*0.50)+1], a[int((NR-1)*0.95)+1], a[int((NR-1)*0.99)+1], max, s/NR; else print "INJECT-LAT n=0"}' intD-lat.txt
slay wdog 2>/dev/null
echo "=== INTEGRATION DONE ==="
exit 0
