/* WatchdogMgr: a QNX resource manager at /dev/wdog that supervises
 * client processes against feed deadlines.
 *
 * Low-level toolkit on purpose: resmgr/iofunc framework, devctl
 * protocol, a SIGEV_PULSE timer thread, and departure detection
 * through the OCB close path (a SIGKILLed client cannot say
 * goodbye - the close still reaches the manager). */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <pthread.h>
#include <sys/neutrino.h>
#include <sys/dispatch.h>
#include <sys/iofunc.h>
#include <sys/resmgr.h>
#include "wdog.h"

#define MAX_CLIENTS 256 /* raised from 64 for the 2026-12-13 scale runs;
                           * the table is ~48 B per client, so 256 slots
                           * cost ~12 KB - capacity is a policy choice,
                           * not a resource limit, at this size */
#define TICK_NS (5ull * 1000 * 1000) /* 5 ms supervision tick */

typedef struct {
    int used;
    pid_t pid;
    uint64_t budget_ns;
    uint64_t deadline_ns;
    int missed;      /* current miss already accounted */
    uint64_t feeds;
} client_t;

static client_t clients[MAX_CLIENTS];
static wdog_stats_t gstats;
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static resmgr_connect_funcs_t connect_funcs;
static resmgr_io_funcs_t io_funcs;
static iofunc_attr_t attr;

static uint64_t mono_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

static client_t *find_client(pid_t pid, int create) {
    client_t *free_slot = NULL;
    for (int i = 0; i < MAX_CLIENTS; i++) {
        if (clients[i].used && clients[i].pid == pid) return &clients[i];
        if (!clients[i].used && !free_slot) free_slot = &clients[i];
    }
    if (create && free_slot) {
        memset(free_slot, 0, sizeof *free_slot);
        free_slot->used = 1;
        free_slot->pid = pid;
        return free_slot;
    }
    return NULL;
}

static void recount_active(void) {
    int n = 0;
    for (int i = 0; i < MAX_CLIENTS; i++) if (clients[i].used) n++;
    gstats.active = n;
}

/* ---------------- timer thread: the supervision tick ------------- */
static void *tick_thread(void *arg) {
    (void)arg;
    int chid = ChannelCreate(0);
    int coid = ConnectAttach(0, 0, chid, _NTO_SIDE_CHANNEL, 0);
    struct sigevent ev;
    SIGEV_PULSE_INIT(&ev, coid, SIGEV_PULSE_PRIO_INHERIT, _PULSE_CODE_MINAVAIL, 0);
    timer_t timerid;
    if (timer_create(CLOCK_MONOTONIC, &ev, &timerid) == -1) { perror("timer_create"); return NULL; }
    struct itimerspec it;
    memset(&it, 0, sizeof it);
    it.it_value.tv_nsec = (long)TICK_NS;
    it.it_interval.tv_nsec = (long)TICK_NS;
    timer_settime(timerid, 0, &it, NULL);
    struct _pulse pulse;
    while (MsgReceivePulse(chid, &pulse, sizeof pulse, NULL) >= 0) {
        uint64_t now = mono_ns();
        pthread_mutex_lock(&lock);
        for (int i = 0; i < MAX_CLIENTS; i++) {
            client_t *c = &clients[i];
            if (c->used && !c->missed && now > c->deadline_ns) {
                uint64_t detect = now - c->deadline_ns;
                c->missed = 1;
                gstats.misses++;
                gstats.last_detect_ns = detect;
                if (detect > gstats.worst_detect_ns) gstats.worst_detect_ns = detect;
                printf("wdog: MISS pid=%d budget=%llu ms detect_latency=%llu us\n",
                       (int)c->pid,
                       (unsigned long long)(c->budget_ns / 1000000ull),
                       (unsigned long long)(detect / 1000ull));
                fflush(stdout);
            }
        }
        pthread_mutex_unlock(&lock);
    }
    return NULL;
}

/* ---------------- io handlers ------------------------------------ */
static int io_devctl(resmgr_context_t *ctp, io_devctl_t *msg, iofunc_ocb_t *ocb) {
    int status = iofunc_devctl_default(ctp, msg, ocb);
    if (status != _RESMGR_DEFAULT) return status;
    int nbytes = 0;
    switch (msg->i.dcmd) {
    case DCMD_WDOG_REGISTER: {
        uint64_t budget = *(uint64_t *)_DEVCTL_DATA(msg->i);
        if (budget == 0) return EINVAL;
        pthread_mutex_lock(&lock);
        client_t *c = find_client(ctp->info.pid, 1);
        if (!c) { pthread_mutex_unlock(&lock); return ENOSPC; }
        c->budget_ns = budget;
        c->deadline_ns = mono_ns() + budget;
        c->missed = 0;
        gstats.registered++;
        recount_active();
        pthread_mutex_unlock(&lock);
        printf("wdog: REGISTER pid=%d budget=%llu ms\n", (int)ctp->info.pid,
               (unsigned long long)(budget / 1000000ull));
        fflush(stdout);
        break;
    }
    case DCMD_WDOG_GETSTATS: {
        pthread_mutex_lock(&lock);
        *(wdog_stats_t *)_DEVCTL_DATA(msg->o) = gstats;
        pthread_mutex_unlock(&lock);
        nbytes = sizeof(wdog_stats_t);
        break;
    }
    default:
        return ENOSYS;
    }
    msg->o.ret_val = 0;
    msg->o.nbytes = nbytes;
    SETIOV(ctp->iov, msg, sizeof(msg->o) + nbytes);
    return _RESMGR_NPARTS(1);
}

static int io_write(resmgr_context_t *ctp, io_write_t *msg, iofunc_ocb_t *ocb) {
    (void)ocb;
    /* No iofunc_write_default: on QNX 8 it consumes character-device
       writes itself instead of returning _RESMGR_DEFAULT, which would
       starve the feed path (found by guest test: feeds stayed 0). */
    pthread_mutex_lock(&lock);
    client_t *c = find_client(ctp->info.pid, 0);
    if (c) {
        c->deadline_ns = mono_ns() + c->budget_ns;
        c->missed = 0; /* a feed re-arms the miss accounting */
        c->feeds++;
        gstats.feeds++;
    }
    pthread_mutex_unlock(&lock);
    _IO_SET_WRITE_NBYTES(ctp, msg->i.nbytes);
    return _RESMGR_NPARTS(1);
}

static int io_read(resmgr_context_t *ctp, io_read_t *msg, iofunc_ocb_t *ocb) {
    /* No iofunc_read_default either (same reason as io_write). */
    if ((msg->i.xtype & _IO_XTYPE_MASK) != _IO_XTYPE_NONE) return ENOSYS;
    static char buf[4096];
    pthread_mutex_lock(&lock);
    uint64_t now = mono_ns();
    int off = snprintf(buf, sizeof buf,
        "WatchdogMgr supervision table (tick 5 ms)\n"
        "registered=%llu feeds=%llu misses=%llu vanished=%llu worst_detect=%llu us\n",
        (unsigned long long)gstats.registered, (unsigned long long)gstats.feeds,
        (unsigned long long)gstats.misses, (unsigned long long)gstats.vanished,
        (unsigned long long)(gstats.worst_detect_ns / 1000ull));
    for (int i = 0; i < MAX_CLIENTS && off < (int)sizeof buf - 96; i++) {
        client_t *c = &clients[i];
        if (!c->used) continue;
        int64_t remain = (int64_t)c->deadline_ns - (int64_t)now;
        off += snprintf(buf + off, sizeof buf - off,
            "pid=%d budget=%llu ms feeds=%llu state=%s remain=%lld ms\n",
            (int)c->pid, (unsigned long long)(c->budget_ns / 1000000ull),
            (unsigned long long)c->feeds,
            c->missed ? "MISSED" : "ok",
            (long long)(remain / 1000000ll));
    }
    pthread_mutex_unlock(&lock);
    int len = strlen(buf);
    if (ocb->offset >= len) {
        _IO_SET_READ_NBYTES(ctp, 0);
        return _RESMGR_NPARTS(1);
    }
    int n = len - (int)ocb->offset;
    if (n > msg->i.nbytes) n = msg->i.nbytes;
    SETIOV(ctp->iov, buf + ocb->offset, n);
    _IO_SET_READ_NBYTES(ctp, n);
    ocb->offset += n;
    return _RESMGR_NPARTS(1);
}

static int io_close_ocb(resmgr_context_t *ctp, void *reserved, iofunc_ocb_t *ocb) {
    pthread_mutex_lock(&lock);
    client_t *c = find_client(ctp->info.pid, 0);
    if (c) {
        if (!c->missed) {
            gstats.vanished++;
            printf("wdog: DEPARTED pid=%d (close path; was in good standing)\n",
                   (int)c->pid);
        } else {
            printf("wdog: DEPARTED pid=%d (close path; had missed)\n", (int)c->pid);
        }
        fflush(stdout);
        c->used = 0;
        recount_active();
    }
    pthread_mutex_unlock(&lock);
    return iofunc_close_ocb_default(ctp, reserved, ocb);
}

int main(void) {
    dispatch_t *dpp = dispatch_create();
    if (!dpp) { perror("dispatch_create"); return 1; }
    resmgr_attr_t rattr;
    memset(&rattr, 0, sizeof rattr);
    rattr.nparts_max = 1;
    rattr.msg_max_size = 4096;
    iofunc_func_init(_RESMGR_CONNECT_NFUNCS, &connect_funcs,
                     _RESMGR_IO_NFUNCS, &io_funcs);
    io_funcs.devctl = io_devctl;
    io_funcs.write = io_write;
    io_funcs.read = io_read;
    io_funcs.close_ocb = io_close_ocb;
    iofunc_attr_init(&attr, S_IFCHR | 0666, 0, 0);
    if (resmgr_attach(dpp, &rattr, WDOG_PATH, _FTYPE_ANY, 0,
                      &connect_funcs, &io_funcs, &attr) == -1) {
        perror("resmgr_attach");
        return 1;
    }
    pthread_t th;
    if (pthread_create(&th, NULL, tick_thread, NULL) != 0) { perror("pthread_create"); return 1; }
    printf("wdog: supervising at %s (tick 5 ms)\n", WDOG_PATH);
    fflush(stdout);
    dispatch_context_t *ctx = dispatch_context_alloc(dpp);
    while (1) {
        if (dispatch_block(ctx) == NULL) continue;
        dispatch_handler(ctx);
    }
    return 0;
}
