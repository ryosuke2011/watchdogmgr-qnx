#!/usr/bin/env python3
"""WatchdogMgr scale runs (2026-12-13).

Phase A: swarm at 128 / 192 / 256 simultaneous clients (hangers =
n/4, same ratio as the canonical 32/8 and 64/16 runs), against the
manager rebuilt with MAX_CLIENTS=256. Escalation stops at the
first size that does not reach full registration.

Phase B: one 1,800 s chaos soak (seed 31337001) against the
MAXKIDS=2048 driver, reconciled pid-by-pid exactly like
tests/run_soak.py, with the full detection-latency distribution.

Guest discipline: the shared guest is used only while holding
<vm-dir>/guest.lock (atomic mkdir, removed on exit); if the lock
is held by another line this script waits and retries.

Raw logs land in verification/scale-swarm-<n>.out /
scale-swarm-<n>-wdog.log / scale-soak-<seed>.out /
scale-soak-<seed>-wdog.log; the summary in
verification/scale-results.json (rewritten after each phase).
"""
import json, os, re, socket, subprocess, sys, time

PROJECT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
OUTDIR = os.path.join(PROJECT, "verification")
VM_DIR = os.path.expanduser("~/workspace/hackathon-relate/qnx-env/vm")
LOCK = os.path.join(VM_DIR, "guest.lock")
SERIAL_SOCK = "/tmp/qnx-serial.sock"
PORT = 8919
SWARM_SIZES = ((128, 32), (192, 48), (256, 64))
SOAK_DURATION = 1800
SOAK_SEED = 31337001
RESULTS_PATH = os.path.join(OUTDIR, "scale-results.json")


class Lock:
    def __enter__(self):
        waited = 0
        while True:
            try:
                os.mkdir(LOCK)
                return self
            except FileExistsError:
                if waited == 0:
                    print("guest.lock held; waiting...", flush=True)
                time.sleep(20)
                waited += 20
                if waited > 3600:
                    raise SystemExit("guest.lock still held after 60 min")

    def __exit__(self, *exc):
        os.rmdir(LOCK)
        return False


class Console:
    def __init__(self):
        self.s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        self.s.connect(SERIAL_SOCK)
        self.s.settimeout(2.0)
        self.buf = b""

    def read_until(self, needle, timeout):
        end = time.time() + timeout
        while needle.encode() not in self.buf:
            if time.time() > end:
                raise TimeoutError("waiting for %r; tail: %r" % (needle, self.buf[-300:]))
            try:
                data = self.s.recv(65536)
                if data:
                    self.buf += data
            except socket.timeout:
                pass
        idx = self.buf.index(needle.encode()) + len(needle)
        out, self.buf = self.buf[:idx], self.buf[idx:]
        return out.decode(errors="replace")

    def cmd(self, command, tag, timeout=120):
        self.buf = b""
        line = 'echo "PG-BEGIN-""%s"; %s; echo "PG-END-""%s" rc=$?\n' % (tag, command, tag)
        self.s.sendall(line.encode())
        text = self.read_until("PG-END-%s" % tag, timeout)
        try:
            text += self.read_until("\n", 5)
        except TimeoutError:
            pass
        return text


def body(text, tag):
    t = text.split("PG-BEGIN-%s" % tag, 1)[1].split("PG-END-%s" % tag, 1)[0]
    return t.replace("\r\n", "\n").replace("\r", "\n")


def pct(vals, p):
    if not vals:
        return None
    s = sorted(vals)
    return s[min(len(s) - 1, max(0, int((len(s) - 1) * p / 100.0)))]


def lat_stats(lats):
    if not lats:
        return {"n": 0}
    return {"n": len(lats), "min": min(lats), "p50": pct(lats, 50),
            "p95": pct(lats, 95), "p99": pct(lats, 99), "max": max(lats),
            "mean": round(sum(lats) / len(lats))}


def parse_swarm(out_t, log_t):
    lines = {}
    for line in out_t.splitlines():
        m = re.match(r"SWARM (phase=\w+|final) (.*)", line)
        if m:
            kv = dict(p.split("=", 1) for p in m.group(2).split() if "=" in p)
            lines[m.group(1)] = {k: int(v) for k, v in kv.items()
                                 if v.lstrip("-").isdigit()}
    miss_pids = {}
    lats = []
    for m in re.finditer(r"MISS pid=(\d+) budget=\d+ ms detect_latency=(\d+) us", log_t):
        miss_pids[m.group(1)] = miss_pids.get(m.group(1), 0) + 1
        lats.append(int(m.group(2)))
    return {"swarm_lines": lines,
            "miss_events_in_log": sum(miss_pids.values()),
            "distinct_miss_pids": len(miss_pids),
            "pids_with_multiple_misses": sum(1 for v in miss_pids.values() if v > 1),
            "latency_us": lat_stats(lats)}


def reconcile(out_t, log_t):
    hang, miss = {}, {}
    spawned = 0
    stats = {}
    for line in out_t.splitlines():
        if line.startswith("FATE "):
            kv = dict(p.split("=", 1) for p in line.split()[1:] if "=" in p)
            spawned += 1
            if kv.get("fate") == "hanger":
                hang[kv["pid"]] = 1
        if line.startswith("CHAOS stats"):
            kv = dict(p.split("=", 1) for p in line.split()[2:] if "=" in p)
            stats = {k: int(v) for k, v in kv.items() if v.lstrip("-").isdigit()}
    lats = []
    for m in re.finditer(r"MISS pid=(\d+) budget=\d+ ms detect_latency=(\d+) us", log_t):
        miss[m.group(1)] = miss.get(m.group(1), 0) + 1
        lats.append(int(m.group(2)))
    missed = sum(1 for p in hang if p not in miss)
    dup = sum(1 for p in hang if miss.get(p, 0) > 1)
    false = sum(1 for p in miss if p not in hang)
    return {"spawned": spawned, "hangers": len(hang),
            "miss_events": sum(miss.values()), "missed_detections": missed,
            "false_detections": false, "duplicate_misses": dup,
            "stats": stats, "latency_us": lat_stats(lats)}


def save(results):
    with open(RESULTS_PATH, "w") as f:
        json.dump(results, f, indent=2)


def main():
    os.makedirs(OUTDIR, exist_ok=True)
    results = {}
    if os.path.exists(RESULTS_PATH):
        with open(RESULTS_PATH) as f:
            results = json.load(f)
    server = subprocess.Popen([sys.executable, "-m", "http.server", str(PORT),
                               "--bind", "0.0.0.0"], cwd=PROJECT,
                              stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    try:
        time.sleep(1)
        with Lock():
            con = Console()
            for attempt in range(40):
                con.s.sendall(b"\n")
                try:
                    con.read_until("#", 8)
                    break
                except TimeoutError:
                    if attempt == 39:
                        raise
                    print("console busy, waiting (attempt %d)" % attempt, flush=True)
            dep = con.cmd("mkdir -p /data/qnx-watchdog && cd /data/qnx-watchdog && "
                          "for f in wdog wdog-client wdog-swarm wdog-chaos; do "
                          "curl -s -O http://10.0.2.2:%d/build/$f; done && "
                          "chmod +x wdog wdog-client wdog-swarm wdog-chaos && ls -la" % PORT,
                          "DEPLOY", timeout=60)
            print(dep[-400:], flush=True)

            # ---- Phase A: swarm escalation --------------------------
            swarm_results = results.setdefault("swarm", {})
            for n, nhang in SWARM_SIZES:
                if str(n) in swarm_results:
                    print("swarm %d already recorded, skipping" % n, flush=True)
                    continue
                out = con.cmd("cd /data/qnx-watchdog && slay wdog 2>/dev/null; sleep 1; "
                              "rm -f scale-wdog.log scale-swarm.out && "
                              "nohup ./wdog > scale-wdog.log 2>&1 & sleep 2 && "
                              "./wdog-swarm %d %d > scale-swarm.out 2>&1; sleep 1; "
                              "slay wdog 2>/dev/null; echo DONE; cat scale-swarm.out"
                              % (n, nhang), "SWARM%d" % n, timeout=300)
                print(out[-500:], flush=True)
                log = con.cmd("cat /data/qnx-watchdog/scale-wdog.log",
                              "SLOG%d" % n, timeout=120)
                o = con.cmd("cat /data/qnx-watchdog/scale-swarm.out",
                            "SOUT%d" % n, timeout=60)
                log_t = body(log, "SLOG%d" % n)
                out_t = body(o, "SOUT%d" % n)
                with open(os.path.join(OUTDIR, "scale-swarm-%d-wdog.log" % n), "w") as f:
                    f.write(log_t)
                with open(os.path.join(OUTDIR, "scale-swarm-%d.out" % n), "w") as f:
                    f.write(out_t)
                r = parse_swarm(out_t, log_t)
                r["requested_clients"] = n
                r["requested_hangers"] = nhang
                swarm_results[str(n)] = r
                save(results)
                print("swarm", n, json.dumps(r), flush=True)
                peak = r["swarm_lines"].get("phase=peak", {})
                if peak.get("registered") != n:
                    print("swarm %d did not reach full registration (%s); "
                          "stopping escalation" % (n, peak), flush=True)
                    results["swarm_stop_reason"] = (
                        "size %d reached registered=%s of %d requested"
                        % (n, peak.get("registered"), n))
                    save(results)
                    break

            # ---- Phase B: 1,800 s chaos soak ------------------------
            if "soak" not in results:
                out = con.cmd("cd /data/qnx-watchdog && slay wdog 2>/dev/null; sleep 1; "
                              "rm -f scale-soak-wdog.log scale-soak.out && "
                              "nohup ./wdog > scale-soak-wdog.log 2>&1 & sleep 2 && "
                              "./wdog-chaos %d %d > scale-soak.out 2>&1; sleep 1; "
                              "slay wdog 2>/dev/null; echo DONE; tail -2 scale-soak.out"
                              % (SOAK_DURATION, SOAK_SEED), "SOAK",
                              timeout=SOAK_DURATION + 300)
                print(out[-300:], flush=True)
                log = con.cmd("cat /data/qnx-watchdog/scale-soak-wdog.log",
                              "SOAKLOG", timeout=600)
                o = con.cmd("cat /data/qnx-watchdog/scale-soak.out",
                            "SOAKOUT", timeout=300)
                log_t = body(log, "SOAKLOG")
                out_t = body(o, "SOAKOUT")
                with open(os.path.join(OUTDIR, "scale-soak-%d-wdog.log" % SOAK_SEED), "w") as f:
                    f.write(log_t)
                with open(os.path.join(OUTDIR, "scale-soak-%d.out" % SOAK_SEED), "w") as f:
                    f.write(out_t)
                r = reconcile(out_t, log_t)
                r["duration_s"] = SOAK_DURATION
                r["seed"] = SOAK_SEED
                results["soak"] = r
                save(results)
                print("soak", json.dumps(r), flush=True)
            con.s.close()
    finally:
        server.terminate()
    print(json.dumps(results, indent=2))


if __name__ == "__main__":
    main()
