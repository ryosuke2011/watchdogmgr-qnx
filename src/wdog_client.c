/* wdog-client: test/supervision client for /dev/wdog.
 * Modes: healthy | hang | victim | stats */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <devctl.h>
#include "wdog.h"

static void print_stats(int fd, const char *tag) {
    wdog_stats_t s;
    if (devctl(fd, DCMD_WDOG_GETSTATS, &s, sizeof s, NULL) != 0) {
        perror("GETSTATS");
        return;
    }
    printf("[%s] registered=%llu feeds=%llu misses=%llu vanished=%llu "
           "worst_detect=%llu us active=%d\n", tag,
           (unsigned long long)s.registered, (unsigned long long)s.feeds,
           (unsigned long long)s.misses, (unsigned long long)s.vanished,
           (unsigned long long)(s.worst_detect_ns / 1000ull), (int)s.active);
}

static int reg(int fd, uint64_t budget_ms) {
    uint64_t b = budget_ms * 1000000ull;
    return devctl(fd, DCMD_WDOG_REGISTER, &b, sizeof b, NULL);
}

int main(int argc, char **argv) {
    const char *mode = (argc > 1) ? argv[1] : "stats";
    int fd = open(WDOG_PATH, O_RDWR);
    if (fd < 0) { perror("open /dev/wdog"); return 1; }
    printf("wdog-client: pid=%d mode=%s\n", (int)getpid(), mode);

    if (strcmp(mode, "healthy") == 0) {
        if (reg(fd, 300) != 0) { perror("REGISTER"); return 1; }
        for (int i = 0; i < 30; i++) { if (write(fd, "f", 1) < 0) perror("feed"); delay(100); }
        print_stats(fd, "healthy-end");
    } else if (strcmp(mode, "hang") == 0) {
        if (reg(fd, 300) != 0) { perror("REGISTER"); return 1; }
        if (write(fd, "f", 1) < 0) perror("feed");
        delay(100);
        if (write(fd, "f", 1) < 0) perror("feed");
        printf("wdog-client: now hanging for 2 s (deadline will pass)\n");
        sleep(2);
        print_stats(fd, "after-hang");
        /* resume feeding: the miss stays counted, supervision re-arms */
        if (write(fd, "f", 1) < 0) perror("feed");
    } else if (strcmp(mode, "victim") == 0) {
        if (reg(fd, 300) != 0) { perror("REGISTER"); return 1; }
        printf("wdog-client: victim feeding; kill -9 me now\n");
        fflush(stdout);
        for (;;) { if (write(fd, "f", 1) < 0) break; delay(100); }
    } else {
        print_stats(fd, "stats");
    }
    close(fd);
    return 0;
}
