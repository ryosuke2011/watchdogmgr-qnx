/* PulseGuard shared definitions - copied verbatim from the
 * PulseGuard project (qnx-pulseguard/src/pulseguard.h, HEAD f2e9b47)
 * so the supervised monitor build below is self-contained.
 * The definitions are unchanged. */
/* PulseGuard - shared definitions.
 * Deterministic vital-signs monitor on QNX 8.0.
 * Processes: ecg-gen (synthetic ECG source, known ground truth),
 * vitals-mon (QRS detection + alarms + latency proof),
 * vitals-log (statistics sink). QNX message passing throughout. */
#ifndef PULSEGUARD_H
#define PULSEGUARD_H

#include <stdint.h>

#define PG_SAMPLE_RATE_HZ   250
#define PG_BATCH_SAMPLES    25          /* 100 ms of samples per message */
#define PG_MON_NAME         "vitals-mon"
#define PG_LOG_NAME         "vitals-log"

/* message types (msg.hdr.type, _IO_MAX bound: use _MSG_MIN..) */
#define PG_MSG_SAMPLES      0x1001
#define PG_MSG_STATS        0x1002
#define PG_MSG_STOP         0x1003

typedef struct {
    uint16_t type;              /* PG_MSG_SAMPLES */
    uint16_t reserved;
    uint32_t seq;               /* batch sequence number */
    uint64_t t_first_cycle;     /* ClockCycles() at first sample in batch */
    float    samples[PG_BATCH_SAMPLES]; /* millivolts */
} pg_samples_msg_t;

typedef struct {
    uint16_t type;              /* PG_MSG_STATS */
    uint16_t reserved;
    uint32_t ground_truth_bpm;  /* what the generator was told to produce */
    uint32_t detected_bpm;      /* monitor's current estimate (x10) */
    uint32_t beats_detected;
    uint32_t samples_seen;
    uint64_t lat_max_ns;        /* worst end-to-end batch latency */
    uint64_t lat_mean_ns;
    uint32_t alarm_code;        /* 0 none, 1 brady, 2 tachy, 3 asystole,
                                   4 lead off (technical, not patient) */
    uint64_t alarm_latency_ns;  /* threshold crossing -> alarm raised */
} pg_stats_msg_t;

typedef struct { uint16_t type; uint16_t reserved; } pg_stop_msg_t;

#endif
