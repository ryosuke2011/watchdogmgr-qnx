#!/bin/sh
# QNX Forge guest test for WatchdogMgr.
cd /data/qnx-watchdog || exit 1

# --- phase 1: scripted pass (original) ------------------------------
slay wdog 2>/dev/null; sleep 1
nohup ./wdog > forge-wdog.log 2>&1 &
sleep 2
OUT=$(./wdog-client healthy)
echo "$OUT" | grep -q "feeds=30 misses=0" && echo "FORGE-RESULT: PASS healthy-feeds" || echo "FORGE-RESULT: FAIL healthy-feeds"
OUT=$(./wdog-client hang)
echo "$OUT" | grep -q "misses=1" && echo "FORGE-RESULT: PASS hang-miss-detected" || echo "FORGE-RESULT: FAIL hang-miss-detected"
OUT=$(cat /dev/wdog)
echo "$OUT" | grep -q "supervision table" && echo "FORGE-RESULT: PASS status-table" || echo "FORGE-RESULT: FAIL status-table"
slay wdog 2>/dev/null; sleep 1

# --- phase 2: 64-client swarm (manager capacity) --------------------
nohup ./wdog > swarm-wdog.log 2>&1 &
sleep 2
OUT=$(./wdog-swarm 64 16)
echo "$OUT"
echo "$OUT" | grep "phase=peak" | grep -q "registered=64 active=64 misses=0" \
  && echo "FORGE-RESULT: PASS swarm-peak-64-clients" || echo "FORGE-RESULT: FAIL swarm-peak-64-clients"
echo "$OUT" | grep "phase=afterhang" | grep -q "misses=16" \
  && echo "FORGE-RESULT: PASS swarm-hang-misses-exact" || echo "FORGE-RESULT: FAIL swarm-hang-misses-exact"
echo "$OUT" | grep "^SWARM final" | grep -q "vanished=64" \
  && echo "FORGE-RESULT: PASS swarm-all-departed-accounted" || echo "FORGE-RESULT: FAIL swarm-all-departed-accounted"
slay wdog 2>/dev/null; sleep 1

# --- phase 3: 180 s randomized chaos soak ----------------------------
# (180 s keeps the whole script inside Forge's 300 s test budget;
# the 600 s x 2-seed extended soak lives in tests/run_soak.py.)
nohup ./wdog > chaos-wdog.log 2>&1 &
sleep 2
./wdog-chaos 180 20261211 > chaos.out 2>&1
cat chaos.out
awk '
/^FATE / { pid=""; fate=""
  for (i=2; i<=NF; i++) { split($i, kv, "=")
    if (kv[1]=="pid") pid=kv[2]; else if (kv[1]=="fate") fate=kv[2] }
  spawned++; if (fate=="hanger") hang[pid]=1 }
/^CHAOS stats/ { for (i=1; i<=NF; i++) { split($i, kv, "=")
    if (kv[1]=="misses") smiss=kv[2]
    else if (kv[1]=="vanished") svan=kv[2]
    else if (kv[1]=="registered") sreg=kv[2] } }
/MISS pid=/ { for (i=1; i<=NF; i++) if ($i=="MISS") { split($(i+1), kv, "="); miss[kv[2]]++ } }
END {
  nh=0; missed=0; dup=0; total=0
  for (p in hang) { nh++; if (!(p in miss)) missed++; else if (miss[p]>1) dup++ }
  false=0; for (p in miss) { total+=miss[p]; if (!(p in hang)) false++ }
  printf "CHAOS-RECON spawned=%d hangers=%d miss_events=%d missed_detections=%d false_detections=%d duplicate_misses=%d stats_misses=%d stats_vanished=%d stats_registered=%d\n", spawned, nh, total, missed, false, dup, smiss, svan, sreg
  printf "FORGE-RESULT: %s chaos-no-missed-detections\n", (missed==0 ? "PASS" : "FAIL")
  printf "FORGE-RESULT: %s chaos-no-false-detections\n", (false==0 ? "PASS" : "FAIL")
  printf "FORGE-RESULT: %s chaos-no-duplicate-misses\n", (dup==0 ? "PASS" : "FAIL")
  printf "FORGE-RESULT: %s chaos-accounting-match\n", ((smiss==nh && svan==spawned && sreg==spawned) ? "PASS" : "FAIL")
}' chaos.out chaos-wdog.log
echo "--- detection latency distribution (all MISS lines, us) ---"
grep -o "detect_latency=[0-9]*" chaos-wdog.log | sed "s/.*=//" | sort -n > lat.txt
awk 'NR==1{min=$1} {a[NR]=$1; s+=$1; max=$1} END{if(NR>0) printf "CHAOS-LAT n=%d min=%d p50=%d p95=%d p99=%d max=%d mean=%.0f\n", NR, min, a[int((NR-1)*0.50)+1], a[int((NR-1)*0.95)+1], a[int((NR-1)*0.99)+1], max, s/NR; else print "CHAOS-LAT n=0"}' lat.txt
slay wdog 2>/dev/null
exit 0
