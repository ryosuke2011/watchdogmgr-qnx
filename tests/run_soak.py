#!/usr/bin/env python3
"""WatchdogMgr extended chaos soak (brush-up wave).

Two 600 s seeded chaos runs (vs the 120 s canonical run), with the
manager log reconciled pid-by-pid against the driver's FATE ground
truth and the full detection-latency distribution computed from
every MISS line. Raw logs land in verification/soak-<seed>.out /
soak-<seed>-wdog.log; the summary in verification/soak-results.json.
"""
import json, os, re, socket, subprocess, sys, time

PROJECT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
OUTDIR = os.path.join(PROJECT, "verification")
SERIAL_SOCK = "/tmp/qnx-serial.sock"
PORT = 8912
SEEDS = (777001, 424242)
DURATION = 600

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

def pct(vals, p):
    if not vals:
        return None
    s = sorted(vals)
    return s[min(len(s) - 1, max(0, int((len(s) - 1) * p / 100.0)))]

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
            "stats": stats,
            "latency_us": {"n": len(lats), "min": min(lats) if lats else None,
                           "p50": pct(lats, 50), "p95": pct(lats, 95),
                           "p99": pct(lats, 99), "max": max(lats) if lats else None,
                           "mean": round(sum(lats) / len(lats)) if lats else None}}

def main():
    os.makedirs(OUTDIR, exist_ok=True)
    server = subprocess.Popen([sys.executable, "-m", "http.server", str(PORT),
                               "--bind", "0.0.0.0"], cwd=PROJECT,
                              stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    results = {}
    try:
        time.sleep(1)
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
        for seed in SEEDS:
            out = con.cmd("cd /data/qnx-watchdog && slay wdog 2>/dev/null; sleep 1; "
                          "rm -f soak-wdog.log soak.out && "
                          "nohup ./wdog > soak-wdog.log 2>&1 & sleep 2 && "
                          "./wdog-chaos %d %d > soak.out 2>&1; sleep 1; "
                          "slay wdog 2>/dev/null; echo DONE; tail -2 soak.out" % (DURATION, seed),
                          "SOAK%d" % seed, timeout=DURATION + 300)
            print(out[-300:], flush=True)
            log = con.cmd("cat /data/qnx-watchdog/soak-wdog.log", "LOG%d" % seed, timeout=120)
            o = con.cmd("cat /data/qnx-watchdog/soak.out", "OUT%d" % seed, timeout=120)
            def body(text, tag):
                t = text.split("PG-BEGIN-%s" % tag, 1)[1].split("PG-END-%s" % tag, 1)[0]
                return t.replace("\r\n", "\n").replace("\r", "\n")
            log_t, out_t = body(log, "LOG%d" % seed), body(o, "OUT%d" % seed)
            with open(os.path.join(OUTDIR, "soak-%d-wdog.log" % seed), "w") as f:
                f.write(log_t)
            with open(os.path.join(OUTDIR, "soak-%d.out" % seed), "w") as f:
                f.write(out_t)
            results[str(seed)] = reconcile(out_t, log_t)
            print(seed, json.dumps(results[str(seed)]), flush=True)
            with open(os.path.join(OUTDIR, "soak-results.json"), "w") as f:
                json.dump(results, f, indent=2)
        con.s.close()
    finally:
        server.terminate()
    print(json.dumps(results, indent=2))

if __name__ == "__main__":
    main()
