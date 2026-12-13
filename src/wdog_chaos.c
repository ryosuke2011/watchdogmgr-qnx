/* wdog-chaos: randomized soak / chaos driver for WatchdogMgr.
 *
 * For the requested duration the parent keeps spawning clients
 * with seeded-random fates and budgets:
 *   feeder - feeds every 100 ms for 1-4 s, exits cleanly.
 *            Expected: no miss, departure accounted (vanished).
 *   hanger - feeds twice, sleeps past its budget, feeds once
 *            (re-arm) and exits. Expected: exactly one miss.
 *   victim - feeds forever; the parent SIGKILLs it after 1-3 s.
 *            Expected: no miss, departure seen via the close path.
 * Every spawn is printed as a FATE line (the ground truth) so the
 * manager's own log can be reconciled pid-by-pid afterwards:
 * missed detections, false detections and duplicate misses are
 * countable exactly, not estimated.
 *
 * Usage: wdog-chaos [seconds=120] [seed=20261211]
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <time.h>
#include <signal.h>
#include <devctl.h>
#include <sys/wait.h>
#include "wdog.h"

#define MAXKIDS 2048 /* raised from 512 for the 2026-12-13 long soak:
                      * at the observed ~0.85 spawns/s, 512 slots capped
                      * a 600 s run before it elapsed; 2048 leaves room
                      * for a full 1,800 s run */
#define MAXACTIVE 12

static void msleep(int ms) {
    struct timespec ts = { ms / 1000, (long)(ms % 1000) * 1000000L };
    nanosleep(&ts, NULL);
}

static uint64_t now_ms(void) {
    struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000ull + (uint64_t)ts.tv_nsec / 1000000ull;
}

static uint32_t xs(uint32_t *st) {
    uint32_t x = *st;
    x ^= x << 13; x ^= x >> 17; x ^= x << 5;
    *st = x;
    return x;
}

static int reg(int fd, uint64_t budget_ms) {
    uint64_t b = budget_ms * 1000000ull;
    return devctl(fd, DCMD_WDOG_REGISTER, &b, sizeof b, NULL);
}

enum { F_FEEDER, F_HANGER, F_VICTIM };
static const char *fname(int f) {
    return f == F_FEEDER ? "feeder" : f == F_HANGER ? "hanger" : "victim";
}

static void run_child(int fate, uint64_t budget_ms, uint32_t seed) {
    int fd = open(WDOG_PATH, O_RDWR);
    if (fd < 0) _exit(2);
    if (reg(fd, budget_ms) != 0) _exit(3);
    uint32_t st = seed ^ ((uint32_t)getpid() * 2654435761u);
    if (st == 0) st = 1;
    if (fate == F_FEEDER) {
        uint64_t life = 1000 + xs(&st) % 3000;
        uint64_t t0 = now_ms();
        while (now_ms() - t0 < life) {
            if (write(fd, "f", 1) < 0) break;
            msleep(100);
        }
    } else if (fate == F_HANGER) {
        if (write(fd, "f", 1) < 0) _exit(4);
        msleep(100);
        if (write(fd, "f", 1) < 0) _exit(4);
        msleep((int)budget_ms + 500 + (int)(xs(&st) % 1000));
        if (write(fd, "f", 1) < 0) _exit(4);   /* re-arm, then leave */
    } else { /* victim: feed until killed */
        for (;;) {
            if (write(fd, "f", 1) < 0) break;
            msleep(100);
        }
    }
    close(fd);
    _exit(0);
}

typedef struct { pid_t pid; int fate; uint64_t kill_at; int alive; int killed; } kid_t;

int main(int argc, char **argv) {
    int dur_s = argc > 1 ? atoi(argv[1]) : 120;
    uint32_t seed = argc > 2 ? (uint32_t)strtoul(argv[2], NULL, 10) : 20261211u;
    uint32_t st = seed ? seed : 1;
    static const uint64_t budgets[3] = { 200, 300, 500 };

    int sfd = open(WDOG_PATH, O_RDWR);
    if (sfd < 0) { perror("open /dev/wdog"); return 1; }

    static kid_t kids[MAXKIDS];
    int spawned = 0, alive = 0;
    int nfeed = 0, nhang = 0, nvic = 0;
    uint64_t t0 = now_ms(), next_spawn = t0;
    uint64_t tend = t0 + (uint64_t)dur_s * 1000ull;

    while (now_ms() < tend) {
        uint64_t now = now_ms();
        if (alive < MAXACTIVE && spawned < MAXKIDS && now >= next_spawn) {
            uint32_t r = xs(&st) % 100;
            int fate = r < 40 ? F_FEEDER : r < 75 ? F_HANGER : F_VICTIM;
            uint64_t budget = budgets[xs(&st) % 3];
            pid_t p = fork();
            if (p == 0) run_child(fate, budget, seed);
            if (p > 0) {
                kid_t *k = &kids[spawned];
                k->pid = p; k->fate = fate; k->alive = 1; k->killed = 0;
                k->kill_at = fate == F_VICTIM ? now + 1000 + xs(&st) % 2000 : 0;
                printf("FATE pid=%d fate=%s budget_ms=%llu\n",
                       (int)p, fname(fate), (unsigned long long)budget);
                fflush(stdout);
                spawned++; alive++;
                if (fate == F_FEEDER) nfeed++; else if (fate == F_HANGER) nhang++; else nvic++;
                next_spawn = now + 600 + xs(&st) % 400;
            }
        }
        for (int i = 0; i < spawned; i++) {
            kid_t *k = &kids[i];
            if (k->alive && !k->killed && k->fate == F_VICTIM && now >= k->kill_at) {
                kill(k->pid, SIGKILL);
                k->killed = 1;
            }
        }
        pid_t p;
        while ((p = waitpid(-1, NULL, WNOHANG)) > 0) {
            for (int i = 0; i < spawned; i++)
                if (kids[i].alive && kids[i].pid == p) { kids[i].alive = 0; alive--; break; }
        }
        msleep(50);
    }
    /* wind down: kill remaining victims, reap everyone */
    for (int i = 0; i < spawned; i++)
        if (kids[i].alive && kids[i].fate == F_VICTIM) kill(kids[i].pid, SIGKILL);
    while (alive > 0) {
        pid_t p = waitpid(-1, NULL, 0);
        if (p <= 0) break;
        for (int i = 0; i < spawned; i++)
            if (kids[i].alive && kids[i].pid == p) { kids[i].alive = 0; alive--; break; }
    }
    msleep(1000);   /* let the close path account the last departures */

    wdog_stats_t s; memset(&s, 0, sizeof s);
    if (devctl(sfd, DCMD_WDOG_GETSTATS, &s, sizeof s, NULL) == 0)
        printf("CHAOS stats registered=%llu feeds=%llu misses=%llu "
               "vanished=%llu worst_detect_us=%llu active=%d\n",
               (unsigned long long)s.registered, (unsigned long long)s.feeds,
               (unsigned long long)s.misses, (unsigned long long)s.vanished,
               (unsigned long long)(s.worst_detect_ns / 1000ull), (int)s.active);
    printf("CHAOS summary spawned=%d feeders=%d hangers=%d victims=%d "
           "expected_misses=%d duration_s=%d seed=%u\n",
           spawned, nfeed, nhang, nvic, nhang, dur_s, (unsigned)seed);
    fflush(stdout);
    close(sfd);
    return 0;
}
