/* wdog-swarm: concurrency evidence for WatchdogMgr.
 *
 * Forks N clients that all register with /dev/wdog at once
 * (budget 300 ms, feed every 100 ms). The first H of them stop
 * feeding for 1.5 s mid-run (a hang each must produce exactly one
 * miss), then resume and exit cleanly. The parent samples the
 * manager's counters at three points and prints SWARM lines:
 *   phase=peak      - all N registered, nobody missed yet
 *   phase=afterhang - exactly H misses recorded
 *   final           - all N departed and accounted (vanished == N)
 *
 * Usage: wdog-swarm [nclients=32] [nhangers=8]
 *
 * 2026-12-13 scale runs: client cap raised to 400, the peak sample
 * now polls until registration settles (all N active, ~2 s bound)
 * instead of sleeping a fixed 2 s, and fork failures are counted
 * and printed - at 128+ clients the fork burst itself is part of
 * what is being measured, so it must not fail silently.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <time.h>
#include <devctl.h>
#include <sys/wait.h>
#include "wdog.h"

static void msleep(int ms) {
    struct timespec ts = { ms / 1000, (long)(ms % 1000) * 1000000L };
    nanosleep(&ts, NULL);
}

static int reg(int fd, uint64_t budget_ms) {
    uint64_t b = budget_ms * 1000000ull;
    return devctl(fd, DCMD_WDOG_REGISTER, &b, sizeof b, NULL);
}

static int getstats(int fd, wdog_stats_t *s) {
    memset(s, 0, sizeof *s);
    return devctl(fd, DCMD_WDOG_GETSTATS, s, sizeof *s, NULL);
}

int main(int argc, char **argv) {
    int n = argc > 1 ? atoi(argv[1]) : 32;
    int nhang = argc > 2 ? atoi(argv[2]) : 8;
    if (n > 400) n = 400;
    int sfd = open(WDOG_PATH, O_RDWR);
    if (sfd < 0) { perror("open /dev/wdog"); return 1; }

    static pid_t kids[512];
    int forks_failed = 0;
    for (int i = 0; i < n; i++) {
        pid_t p = fork();
        if (p < 0) forks_failed++;
        if (p == 0) {
            int fd = open(WDOG_PATH, O_RDWR);
            if (fd < 0) _exit(2);
            if (reg(fd, 300) != 0) _exit(3);
            int hanger = i < nhang;
            for (int it = 0; it < 65; it++) {
                if (!(hanger && it >= 25 && it < 40)) {
                    if (write(fd, "f", 1) < 0) break;
                }
                msleep(100);
            }
            close(fd);
            _exit(0);
        }
        kids[i] = p;
    }

    wdog_stats_t s;
    /* "peak" = registration settled: poll until all N are active,
     * bounded at ~2 s so the sample still precedes the hang window
     * (hangers stop feeding at ~2.5 s, first miss at ~2.8 s). */
    for (int waited = 0; waited < 2000; waited += 200) {
        if (getstats(sfd, &s) == 0 && (int)s.active >= n) break;
        msleep(200);
    }
    if (getstats(sfd, &s) == 0)
        printf("SWARM phase=peak registered=%llu active=%d misses=%llu feeds=%llu\n",
               (unsigned long long)s.registered, (int)s.active,
               (unsigned long long)s.misses, (unsigned long long)s.feeds);
    fflush(stdout);
    msleep(3000);
    if (getstats(sfd, &s) == 0)
        printf("SWARM phase=afterhang registered=%llu active=%d misses=%llu "
               "feeds=%llu worst_detect_us=%llu\n",
               (unsigned long long)s.registered, (int)s.active,
               (unsigned long long)s.misses, (unsigned long long)s.feeds,
               (unsigned long long)(s.worst_detect_ns / 1000ull));
    fflush(stdout);
    for (int i = 0; i < n; i++) if (kids[i] > 0) waitpid(kids[i], NULL, 0);
    msleep(500);
    if (getstats(sfd, &s) == 0)
        printf("SWARM final registered=%llu feeds=%llu misses=%llu "
               "vanished=%llu active=%d worst_detect_us=%llu forks_failed=%d\n",
               (unsigned long long)s.registered, (unsigned long long)s.feeds,
               (unsigned long long)s.misses, (unsigned long long)s.vanished,
               (int)s.active, (unsigned long long)(s.worst_detect_ns / 1000ull),
               forks_failed);
    fflush(stdout);
    close(sfd);
    return 0;
}
