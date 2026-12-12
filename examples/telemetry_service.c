/* wdog-example: WatchdogMgr supervising a realistic service.
 *
 * This is the integration example: a telemetry-gateway style worker
 * that supervises *itself* through /dev/wdog while it works, using
 * exactly the three POSIX calls from the README (open / devctl /
 * write) - no SDK, no linking against the manager.
 *
 * The service loop models a sensor gateway: each cycle it drains a
 * sample buffer, runs a small reduction over it (the "work"), and
 * feeds the watchdog once per completed cycle. The feed is tied to
 * work completion, not to a timer: if the work stalls, the feeds
 * stop, and that is precisely what the deadline means.
 *
 * Modes:
 *   service <seconds> <budget_ms> [stall_cycle] [stall_ms]
 *       Run the work loop. If stall_cycle > 0, the cycle with that
 *       number blocks for stall_ms (a stuck driver call / lock
 *       convoy), then the service recovers and keeps feeding.
 *   trial <budget_ms> <stall_ms>
 *       One controlled deadline trial: register, feed twice at
 *       budget/3 intervals, optionally stall once, feed again,
 *       exit. Used by tests/run_integration.sh to measure
 *       detection latency over repeated injected misses.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <fcntl.h>
#include <unistd.h>
#include <time.h>
#include <devctl.h>
#include "wdog.h"

static uint64_t mono_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000ull + (uint64_t)ts.tv_nsec / 1000000ull;
}

static int reg(int fd, uint64_t budget_ms) {
    uint64_t b = budget_ms * 1000000ull;
    return devctl(fd, DCMD_WDOG_REGISTER, &b, sizeof b, NULL);
}

/* One unit of "work": reduce a sample buffer. Deterministic, small,
 * and pointless on purpose - it stands in for per-cycle processing
 * in a real gateway (parse, filter, aggregate). */
static uint32_t sample_buf[1024];
static uint64_t do_work(uint32_t seed) {
    uint64_t acc = seed;
    for (int i = 0; i < 1024; i++) {
        sample_buf[i] = (uint32_t)(acc * 2654435761u >> 8);
        acc += sample_buf[i] ^ (acc << 3);
    }
    return acc;
}

static int run_service(int seconds, uint64_t budget_ms,
                       int stall_cycle, int stall_ms) {
    int fd = open(WDOG_PATH, O_RDWR);
    if (fd < 0) { perror("open /dev/wdog"); return 1; }
    if (reg(fd, budget_ms) != 0) { perror("REGISTER"); return 1; }
    /* Feed four times per budget window: the deadline is only ever
     * approached if the work itself stops making progress. */
    unsigned cycle_ms = (unsigned)(budget_ms / 4);
    if (cycle_ms == 0) cycle_ms = 1;
    uint64_t t0 = mono_ms();
    uint64_t feeds = 0;
    int cycle = 0;
    printf("TELEMETRY pid=%d service start budget=%llu ms cycle=%u ms run=%d s\n",
           (int)getpid(), (unsigned long long)budget_ms, cycle_ms, seconds);
    fflush(stdout);
    while (mono_ms() - t0 < (uint64_t)seconds * 1000ull) {
        cycle++;
        (void)do_work((uint32_t)cycle);
        if (stall_cycle > 0 && cycle == stall_cycle) {
            printf("TELEMETRY pid=%d stall injected at cycle %d (blocking %d ms)\n",
                   (int)getpid(), cycle, stall_ms);
            fflush(stdout);
            delay((unsigned)stall_ms);
            printf("TELEMETRY pid=%d stall over, resuming work\n", (int)getpid());
            fflush(stdout);
        }
        if (write(fd, "f", 1) < 0) { perror("feed"); break; }
        feeds++;
        if (cycle % 10 == 0) {
            printf("TELEMETRY pid=%d t=%llu ms cycles=%d feeds=%llu\n",
                   (int)getpid(),
                   (unsigned long long)(mono_ms() - t0), cycle,
                   (unsigned long long)feeds);
            fflush(stdout);
        }
        delay(cycle_ms);
    }
    printf("TELEMETRY pid=%d service done cycles=%d feeds=%llu\n",
           (int)getpid(), cycle, (unsigned long long)feeds);
    fflush(stdout);
    close(fd);
    return 0;
}

static int run_trial(uint64_t budget_ms, int stall_ms) {
    int fd = open(WDOG_PATH, O_RDWR);
    if (fd < 0) { perror("open /dev/wdog"); return 1; }
    if (reg(fd, budget_ms) != 0) { perror("REGISTER"); return 1; }
    unsigned third = (unsigned)(budget_ms / 3);
    if (third == 0) third = 1;
    if (write(fd, "f", 1) < 0) perror("feed");
    delay(third);
    if (write(fd, "f", 1) < 0) perror("feed");
    delay(third);
    if (stall_ms > 0) delay((unsigned)stall_ms);
    if (write(fd, "f", 1) < 0) perror("feed");
    printf("TRIAL pid=%d budget=%llu ms stall=%d ms done\n",
           (int)getpid(), (unsigned long long)budget_ms, stall_ms);
    fflush(stdout);
    close(fd);
    return 0;
}

int main(int argc, char **argv) {
    if (argc >= 2 && strcmp(argv[1], "service") == 0) {
        int seconds = (argc > 2) ? atoi(argv[2]) : 8;
        uint64_t budget = (argc > 3) ? strtoull(argv[3], NULL, 10) : 500;
        int stall_cycle = (argc > 4) ? atoi(argv[4]) : 0;
        int stall_ms = (argc > 5) ? atoi(argv[5]) : 2000;
        return run_service(seconds, budget, stall_cycle, stall_ms);
    }
    if (argc >= 2 && strcmp(argv[1], "trial") == 0) {
        uint64_t budget = (argc > 2) ? strtoull(argv[2], NULL, 10) : 300;
        int stall_ms = (argc > 3) ? atoi(argv[3]) : 0;
        return run_trial(budget, stall_ms);
    }
    fprintf(stderr, "usage: %s service <seconds> <budget_ms> [stall_cycle] [stall_ms]\n"
                    "       %s trial <budget_ms> <stall_ms>\n", argv[0], argv[0]);
    return 2;
}
