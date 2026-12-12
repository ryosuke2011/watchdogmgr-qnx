/* WatchdogMgr shared header: /dev/wdog supervision protocol. */
#ifndef WDOG_H
#define WDOG_H
#include <stdint.h>
#include <devctl.h>
#include <sys/dcmd_misc.h>

#define WDOG_PATH "/dev/wdog"

typedef struct {
    uint64_t registered;   /* registrations accepted */
    uint64_t feeds;        /* total feeds received */
    uint64_t misses;       /* deadline misses detected */
    uint64_t vanished;     /* registered clients lost via close */
    uint64_t worst_detect_ns; /* worst (now - deadline) at detection */
    uint64_t last_detect_ns;  /* most recent detection latency */
    int32_t  active;       /* currently registered clients */
} wdog_stats_t;

#define DCMD_WDOG_REGISTER (__DIOT(_DCMD_MISC, 1, uint64_t))     /* in: budget_ns */
#define DCMD_WDOG_GETSTATS (__DIOF(_DCMD_MISC, 2, wdog_stats_t)) /* out: stats */

#endif
