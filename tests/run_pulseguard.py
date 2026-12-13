#!/usr/bin/env python3
"""WatchdogMgr x PulseGuard integration run (2026-12-14).

Host-side driver, same guest discipline as tests/run_scale.py:
the shared guest is used only while holding <vm-dir>/guest.lock
(atomic mkdir, removed on exit); the guest is booted if the serial
socket is absent. It stages the freshly built binaries plus the
in-guest phase script, runs it over the serial console, and pulls
every log back into verification/ as
pulseguard-integration-2026-12-14*.

The guest-side script is tests/run_pulseguard_integration.sh;
what it does and what the numbers mean is recorded in RESULTS.md.
"""
import json, os, re, socket, subprocess, sys, time

PROJECT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
OUTDIR = os.path.join(PROJECT, "verification")
VM_DIR = os.path.expanduser("~/workspace/hackathon-relate/qnx-env/vm")
LOCK = os.path.join(VM_DIR, "guest.lock")
SERIAL_SOCK = "/tmp/qnx-serial.sock"
PORT = 8921
PREFIX = "pulseguard-integration-2026-12-14"
BINARIES = ["wdog", "wdog-client", "wdog-pgmon", "ecg-gen", "vitals-mon"]
GUEST_FILES = (["pg%s-wdog.log" % p for p in "ABCD"] +
               ["pgA-mon.log", "pgA-gen.log", "pgC-mon.log", "pgD-mon.log"] +
               ["pgB-mon-%d.log" % i for i in range(1, 11)])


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


def ensure_guest():
    if os.path.exists(SERIAL_SOCK):
        return
    print("booting guest...", flush=True)
    subprocess.run(
        ["qemu-system-x86_64", "-m", "1G", "-smp", "2", "-cpu", "max",
         "-kernel", "output/ifs.bin",
         "-drive", "file=output/disk-qemu.vmdk,if=ide,id=drv0",
         "-netdev", "user,id=net0,hostfwd=tcp::2222-:22",
         "-device", "virtio-net-pci,netdev=net0",
         "-object", "rng-random,filename=/dev/urandom,id=rng0",
         "-device", "virtio-rng-pci,rng=rng0",
         "-display", "none",
         "-serial", "unix:%s,server,nowait" % SERIAL_SOCK,
         "-monitor", "none", "-daemonize"],
        cwd=VM_DIR, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, check=True)
    for _ in range(60):
        if os.path.exists(SERIAL_SOCK):
            return
        time.sleep(1)
    raise SystemExit("serial socket never appeared")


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


def main():
    os.makedirs(OUTDIR, exist_ok=True)
    server = subprocess.Popen([sys.executable, "-m", "http.server", str(PORT),
                               "--bind", "0.0.0.0"], cwd=PROJECT,
                              stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    try:
        time.sleep(1)
        with Lock():
            ensure_guest()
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
            dep = con.cmd(
                "mkdir -p /data/qnx-watchdog/tests && cd /data/qnx-watchdog && "
                "for f in %s; do curl -s -O http://10.0.2.2:%d/build/$f; done && "
                "curl -s -o tests/run_pulseguard_integration.sh "
                "http://10.0.2.2:%d/tests/run_pulseguard_integration.sh && "
                "chmod +x %s tests/run_pulseguard_integration.sh && ls -la"
                % (" ".join(BINARIES), PORT, PORT, " ".join(BINARIES)),
                "DEPLOY", timeout=90)
            print(dep[-600:], flush=True)

            out = con.cmd("cd /data/qnx-watchdog && "
                          "sh tests/run_pulseguard_integration.sh "
                          "> pginteg.out 2>&1; echo EXIT=$?; cat pginteg.out",
                          "RUN", timeout=600)
            out_t = body(out, "RUN")
            with open(os.path.join(OUTDIR, PREFIX + ".out"), "w") as f:
                f.write(out_t)
            print(out_t[-2500:], flush=True)

            for name in GUEST_FILES:
                t = con.cmd("cat /data/qnx-watchdog/%s" % name,
                            "F-" + name.replace(".", "_"), timeout=60)
                with open(os.path.join(OUTDIR, PREFIX + "-" + name), "w") as f:
                    f.write(body(t, "F-" + name.replace(".", "_")))

            # aggregate from the pulled-back raw logs
            blog = open(os.path.join(OUTDIR, PREFIX + "-pgB-wdog.log")).read()
            lats = [int(m) for m in
                    re.findall(r"MISS pid=\d+ budget=\d+ ms detect_latency=(\d+) us", blog)]
            results = {
                "checks": re.findall(r"PGINTEG-RESULT: (PASS|FAIL) (\S+)", out_t),
                "lat_line": re.findall(r"PGINTEG-LAT .*", out_t),
                "phaseB_miss_latency_us": lat_stats(lats),
                "phaseA_stats": re.findall(r"\[stats\].*", out_t),
            }
            with open(os.path.join(OUTDIR, PREFIX + "-results.json"), "w") as f:
                json.dump(results, f, indent=2)
            print(json.dumps(results, indent=2), flush=True)
    finally:
        server.terminate()


if __name__ == "__main__":
    main()
