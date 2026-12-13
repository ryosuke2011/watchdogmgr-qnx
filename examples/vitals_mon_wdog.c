/* vitals_mon_wdog.c - PulseGuard's patient-monitor core
 * (qnx-pulseguard/src/vitals_mon.c, HEAD f2e9b47) plus the
 * WDOG SHIM block below: the monitor supervising itself
 * through WatchdogMgr. Detector, alarms and statistics are
 * the unmodified PulseGuard code. */
/* vitals-mon: QRS detection, heart-rate estimation, alarm engine,
 * and the determinism proof: every received batch is timestamped
 * on arrival; end-to-end latency (generator stamp -> monitor
 * receipt) is accumulated into mean / max statistics.
 *
 * Detector: Pan-Tompkins chain - bandpass front end, derivative,
 * squaring, moving-window integration (100 ms), adaptive threshold,
 * 240 ms refractory, and the two textbook mechanisms the first
 * version lacked: SEARCH-BACK and a median rate estimate.
 * Search-back: when the gap since the last beat exceeds 1.66x the
 * running median RR, the buffered MWI is scanned for the largest
 * peak above a second, halved threshold (THR2 = THR1 / 2), and
 * that peak is registered as the missed beat. The asystole watch
 * runs a forced search-back scan of the whole gap before it may
 * declare silence - a beat the primary threshold missed under
 * noise is a detection gap, not an arrest. Rate alarms latch
 * only after the estimate stays beyond the threshold at two
 * consecutive batch checks with at least 7 RR intervals on
 * record, so a still-filling RR buffer cannot latch a wrong-
 * direction alarm. The MWI window is 100 ms, not the textbook
 * 150 ms: in this signal model the QRS narrows with rate, and
 * the shorter window raises the QRS peak against the noise
 * floor (host-replica A/B in RESULTS.md; the guest matrix is
 * the evidence of record). The front end is HP 5 Hz (wander)
 * + 50 Hz notch (mains) + LP 30 Hz (HF noise): the canonical
 * 5-15 Hz Pan-Tompkins bandpass was measured first and REJECTED
 * - at 128 BPM the synthetic QRS narrows to ~5 ms and the 15 Hz
 * LP removes it (0/39 beats, false ASYSTOLE; RESULTS.md has the
 * before/after matrices). Lead-status classification runs on
 * the RAW signal, before the filter: filtering is allowed to
 * change what a beat looks like, never what a dead channel
 * looks like. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <time.h>
#include <sys/neutrino.h>
#include <sys/dispatch.h>
#include <sys/syspage.h>
#include "pulseguard.h"
/* =====================================================================
 * WDOG SHIM (added for the WatchdogMgr cross-project integration run;
 * everything outside the WDOG SHIM markers is PulseGuard's
 * vitals_mon.c, byte-identical to qnx-pulseguard HEAD f2e9b47).
 * The shim supervises the monitor through WatchdogMgr's public
 * three-call contract: open /dev/wdog, devctl REGISTER with a budget,
 * write one byte per completed work cycle (here: per processed ECG
 * batch). Feeding is tied to work completion, not a timer - if batch
 * processing stalls, the feeds stop and the deadline fires.
 * Activation is by environment only, so the binary behaves exactly
 * like the stock monitor when the variables are absent:
 *   WDOG_SUPERVISE=1     enable supervision
 *   WDOG_BUDGET_MS=n     deadline budget (default 500 ms)
 *   WDOG_STALL_AT_BATCH=n, WDOG_STALL_MS=m
 *                        test hook: block m ms just before the feed
 *                        of batch n (simulates a stuck processing
 *                        call, for the detection measurement)
 * ===================================================================== */
#include <fcntl.h>
#include <devctl.h>
#include "wdog.h"
static int wdog_fd = -1;
static long wdog_batch = 0;
static long wdog_stall_at = -1;
static long wdog_stall_ms = 0;
static void wdog_shim_init(void) {
    const char *b, *sa, *sm;
    uint64_t budget_ns;
    if (!getenv("WDOG_SUPERVISE")) return;
    b = getenv("WDOG_BUDGET_MS");
    budget_ns = (uint64_t)(b ? atol(b) : 500) * 1000000ull;
    sa = getenv("WDOG_STALL_AT_BATCH"); sm = getenv("WDOG_STALL_MS");
    if (sa && sm) { wdog_stall_at = atol(sa); wdog_stall_ms = atol(sm); }
    wdog_fd = open(WDOG_PATH, O_RDWR);
    if (wdog_fd < 0) { perror("wdog open"); return; }
    if (devctl(wdog_fd, DCMD_WDOG_REGISTER, &budget_ns, sizeof budget_ns, NULL) != 0) {
        perror("wdog REGISTER"); close(wdog_fd); wdog_fd = -1; return;
    }
    printf("vitals-mon-wdog: supervising via /dev/wdog budget=%llu ms\n",
           (unsigned long long)(budget_ns / 1000000ull));
}
static void wdog_shim_feed(void) {
    if (wdog_fd < 0) return;
    if (wdog_batch == wdog_stall_at && wdog_stall_ms > 0) {
        printf("vitals-mon-wdog: INJECTED STALL %ld ms at batch %ld\n",
               wdog_stall_ms, wdog_batch);
        fflush(stdout);
        delay((unsigned)wdog_stall_ms);
    }
    if (write(wdog_fd, "f", 1) < 0) perror("wdog feed");
    wdog_batch++;
}
/* ======================= end of WDOG SHIM ========================== */

#define WIN 25                 /* 100 ms at 250 Hz */
#define REFRACTORY 60          /* 240 ms at 250 Hz */
#define MWI_HIST 2048          /* search-back MWI history (power of 2) */

static double ring[WIN]; static int ring_i = 0; static double ring_sum = 0.0;
static double mwi_hist[MWI_HIST];
static double prev_x = 0.0, prev_d = 0.0;
/* filter stages (RBJ biquads; kind: 0 = LP, 1 = HP, 2 = notch) */
typedef struct { double b0, b1, b2, a1, a2, x1, x2, y1, y2; } biquad_t;
static biquad_t hp_stage, notch_stage, lp_stage; static int filt_init = 0;
static void bq_set(biquad_t *q, double f, int kind, double Q) {
    double w = 2.0 * M_PI * f / PG_SAMPLE_RATE_HZ, cw = cos(w), sw = sin(w);
    double alpha = sw / (2.0 * Q), a0 = 1.0 + alpha;
    if (kind == 1)      { q->b0 = ((1 + cw) / 2) / a0; q->b1 = (-(1 + cw)) / a0; q->b2 = ((1 + cw) / 2) / a0; }
    else if (kind == 0) { q->b0 = ((1 - cw) / 2) / a0; q->b1 = (1 - cw) / a0;      q->b2 = ((1 - cw) / 2) / a0; }
    else                { q->b0 = 1.0 / a0;            q->b1 = (-2.0 * cw) / a0;   q->b2 = 1.0 / a0; }
    q->a1 = (-2.0 * cw) / a0; q->a2 = (1.0 - alpha) / a0;
    q->x1 = q->x2 = q->y1 = q->y2 = 0.0;
}
static double bq_run(biquad_t *q, double x) {
    double y = q->b0 * x + q->b1 * q->x1 + q->b2 * q->x2 - q->a1 * q->y1 - q->a2 * q->y2;
    q->x2 = q->x1; q->x1 = x; q->y2 = q->y1; q->y1 = y;
    return y;
}
static void filt_reset(void) {
    hp_stage.x1 = hp_stage.x2 = hp_stage.y1 = hp_stage.y2 = 0.0;
    notch_stage.x1 = notch_stage.x2 = notch_stage.y1 = notch_stage.y2 = 0.0;
    lp_stage.x1 = lp_stage.x2 = lp_stage.y1 = lp_stage.y2 = 0.0;
}
static double signal_peak = 0.0, noise_peak = 0.0, threshold = 0.0;
static long sample_idx = 0, last_beat_idx = -1000000;
static long last_primary_idx = -1;   /* last primary-threshold beat */
static long beat_count = 0;
static double rr_intervals[16]; static int rr_n = 0, rr_i = 0;
static uint64_t lat_sum = 0, lat_max = 0, lat_n = 0;
static uint64_t hist[8]; /* <50us <100us <250us <500us <1ms <2ms <5ms >=5ms */
static const uint64_t hist_edge[7] = { 50000, 100000, 250000, 500000,
                                       1000000, 2000000, 5000000 };
static int alarm_code = 0; static uint64_t alarm_lat_ns = 0;
static long flat_since = -1; static int alarm_raised_for_flat = 0;
/* Lead-status classification. A connected electrode on a real chest
 * never produces a bit-identical signal - there is always micro-
 * variation (baseline noise, wander, hum). A disconnected lead does:
 * the channel sits at exactly 0.0 (dead input) or at the ADC rail.
 * So: a signal that stays bit-identical for 0.5 s is a dead channel
 * (technical fault), not a patient event. Asystole - a live channel
 * with no QRS - must be told apart from it, because the response is
 * opposite: treat the patient vs fix the sensor. */
static double last_raw = 0.0; static long const_run = 0;
static int lead_off = 0; static int leadoff_events = 0, asys_events = 0;
static long watch_epoch = 0;              /* asystole watch reference */
static long learn_until = 2 * PG_SAMPLE_RATE_HZ; /* Pan-Tompkins learning gate */

static long sb_beats = 0;                 /* beats recovered by search-back */

/* Median of the recorded RR intervals (seconds). The multiset is
   what matters, so the circular buffer's rotation is irrelevant:
   slots [0, rr_n) always hold exactly the recorded intervals. */
static double rr_median(void) {
    if (rr_n == 0) return 0.0;
    double v[16];
    for (int i = 0; i < rr_n; i++) v[i] = rr_intervals[i];
    for (int i = 1; i < rr_n; i++) {           /* insertion sort */
        double t = v[i]; int j = i - 1;
        while (j >= 0 && v[j] > t) { v[j + 1] = v[j]; j--; }
        v[j + 1] = t;
    }
    return (rr_n % 2) ? v[rr_n / 2] : 0.5 * (v[rr_n / 2 - 1] + v[rr_n / 2]);
}

static void register_beat(long beat_idx, double mwi, int from_sb) {
#ifdef PG_TAP_BEATS
    /* Measurement tap (real-data validation build only): report
       every registered beat's sample index so an external scorer
       can match detections against reference annotations. The
       detection logic is identical; this only observes it. The
       production binary is built without PG_TAP_BEATS. */
    printf("BEAT %ld %d\n", beat_idx, from_sb);
    fflush(stdout);
#endif
    if (last_beat_idx > 0) {
        double rr = (beat_idx - last_beat_idx) / (double)PG_SAMPLE_RATE_HZ;
        /* an RR across a > 2 s gap (flatline, disconnect) is a
           re-acquisition, not an interval - recording it would
           poison the rate estimate with the gap itself */
        if (rr <= 2.0) {
            rr_intervals[rr_i] = rr; rr_i = (rr_i + 1) % 16; if (rr_n < 16) rr_n++;
        }
    }
    last_beat_idx = beat_idx; beat_count++;
    /* Pan-Tompkins leaky peak estimates, never full replacement:
       a primary beat moves signal_peak 1/8 toward its peak, a
       search-back beat 1/4. Full replacement let one noise-level
       search-back "beat" inside a noisy flatline collapse
       signal_peak - and with it the threshold - to the noise
       level, after which the flatline kept manufacturing beats
       and the ASYSTOLE alarm never fired (guest-measured). */
    if (signal_peak <= 0.0) signal_peak = mwi;
    else if (from_sb) signal_peak = 0.25 * mwi + 0.75 * signal_peak;
    else signal_peak = 0.125 * mwi + 0.875 * signal_peak;
    flat_since = -1; alarm_raised_for_flat = 0;
}

/* Pan-Tompkins search-back over the buffered MWI, position-gated
   and split by purpose. Candidate peaks are only accepted near
   the positions the established rhythm predicts (last beat +
   k * median RR, +-30% of the median RR): a genuinely missed beat
   sits at a predicted position, a noise excursion in a flatline
   does not. The two call paths use different second thresholds,
   because one threshold cannot serve both (all guest-measured on
   a 0.3 mV-noise flatline and on 128 BPM tachycardia):
   - force=0 (rate path, gap > 1.66x median RR): the classic
     0.5 * threshold, which recovers noise-masked beats in a live
     rhythm - but only while a primary-threshold detection is
     recent (<= max(2.5x median RR, 2 s)). It patches a live
     rhythm; it must not resurrect a silent one, or its phantom
     recoveries keep resetting the asystole watch.
   - force=1 (the asystole watch's pre-fire scan): the strict
     noise-anchored threshold noise_peak + 0.125 * (signal_peak -
     noise_peak). The classic form evaluates below noise_peak
     itself at this MWI-domain SNR (0.5 * (NP + 0.25 * (SP - NP))
     < NP whenever SP < 5 * NP), so a noise-only gap passes it
     and the scan invents the beats that veto a true ASYSTOLE.
   The scan never reaches into a learning window (learn_until):
   beats there are uncounted by design, and recovering them would
   corrupt re-acquisition after a lead restore. Returns 1 if a
   beat was recovered. */
static int searchback(long idx, int force) {
    if (rr_n < 2 || last_beat_idx < 0) return 0;
    double med = rr_median();
    if (med <= 0.0) return 0;
    long gap = idx - last_beat_idx;
    long trig = (long)(1.66 * med * PG_SAMPLE_RATE_HZ);
    if (trig < REFRACTORY + WIN) trig = REFRACTORY + WIN;
    if (!force && gap <= trig) return 0;
    long med_s = (long)(med * PG_SAMPLE_RATE_HZ + 0.5);
    double thr2;
    if (force) {
        thr2 = noise_peak + 0.125 * (signal_peak - noise_peak);
    } else {
        long recency = 5 * med_s / 2;
        if (recency < 2 * PG_SAMPLE_RATE_HZ) recency = 2 * PG_SAMPLE_RATE_HZ;
        if (last_primary_idx < 0 || idx - last_primary_idx > recency)
            return 0;
        thr2 = 0.5 * threshold;
    }
    long lo = last_beat_idx + REFRACTORY;
    if (lo < learn_until) lo = learn_until;
    long hi = idx - 1;
    if (hi < lo) return 0;
    long win = med_s * 3 / 10;
    if (win < 1) win = 1;
    long best_i = -1; double best_v = thr2;
    for (long k = 1; ; k++) {
        long center = last_beat_idx + k * med_s;
        if (center - win > hi) break;
        long a = center - win, b = center + win;
        if (a < lo) a = lo;
        if (b > hi) b = hi;
        for (long j = a; j <= b; j++) {
            double v = mwi_hist[j & (MWI_HIST - 1)];
            if (v > best_v) { best_v = v; best_i = j; }
        }
    }
    if (best_i < 0) return 0;
    register_beat(best_i, best_v, 1);
    sb_beats++;
    return 1;
}
static void detect(double x, long idx) {
    /* --- lead status, from the raw signal, before any filtering --- */
    int transition = 0;
    if (x == last_raw) const_run++; else const_run = 0;
    last_raw = x;
    if (!lead_off && const_run >= 124) {          /* 125 identical = 0.5 s */
        lead_off = 1; leadoff_events++; transition = 1;
        if (alarm_code == 0) alarm_code = 4;
        printf("TECHNICAL: LEAD OFF - signal constant at %.3f mV for 0.5 s (sample %ld)\n",
               x, idx);
    } else if (lead_off && const_run == 0) {
        transition = 1;
        /* signal varies again: the lead is back. Learned peaks are
           stale after a disconnect, so restart the learning phase,
           and restart the asystole watch from here - what happened
           while the channel was dead is unknowable, not asystole. */
        lead_off = 0; watch_epoch = idx;
        learn_until = idx + 2 * PG_SAMPLE_RATE_HZ;
        alarm_raised_for_flat = 0;
        last_primary_idx = -1;
        signal_peak = 0.0; noise_peak = 0.0; threshold = 0.0;
        printf("TECHNICAL: LEAD RESTORED - signal varying again (sample %ld)\n", idx);
    }
    if (transition) {
        /* blank the detector for the transition sample: the step
           into or out of a dead channel is a device artifact, and
           feeding it to the integrator would poison the learned
           peaks (measured: a rail step cost ~4 beats). Real
           monitors blank on lead events for the same reason. */
        filt_reset(); prev_x = 0.0; prev_d = 0.0;
        return;
    }
    /* Noise level must forget, or a single noise excursion ratchets
       noise_peak up forever and the threshold strangles detection
       (found by the 100k-sample soak: false asystole from ~84k).
       The decay constant was 0.9995 (tau ~8 s) until the MIT-BIH
       real-data validation (RESULTS.md, 2026-12-12): on noisy real
       records the 8 s memory measurably strangled detection for
       seconds after every noise burst (record 203 sensitivity
       0.68). A host-replica A/B over the worst records picked
       0.9990 (tau ~4 s): every problem record improved, the clean
       controls were unchanged, and the false-detection cost was
       +26 FP over 28,933 beats. The textbook 150 ms MWI window
       was A/B-tested in the same wave and REJECTED (more FP,
       lower aggregate sensitivity). */
    noise_peak *= 0.9990;
    if (!filt_init) { bq_set(&hp_stage, 5.0, 1, 0.7071); bq_set(&notch_stage, 50.0, 2, 10.0); bq_set(&lp_stage, 30.0, 0, 0.7071); filt_init = 1; }
    double xf = bq_run(&lp_stage, bq_run(&notch_stage, bq_run(&hp_stage, x)));
    double d = xf - prev_x; prev_x = xf;
    double sq = d * d;
    ring_sum -= ring[ring_i]; ring[ring_i] = sq; ring_sum += sq; ring_i = (ring_i + 1) % WIN;
    double mwi = ring_sum / WIN;
    mwi_hist[idx & (MWI_HIST - 1)] = mwi;
    if (mwi > signal_peak) signal_peak = mwi;
    threshold = noise_peak + 0.25 * (signal_peak - noise_peak);
    if (mwi > threshold && (idx - last_beat_idx) > REFRACTORY && prev_d <= d) {
        /* candidate peak confirmed on the falling edge next sample */
    }
    if (idx > learn_until && mwi > threshold && (idx - last_beat_idx) > REFRACTORY && d < prev_d && prev_d > 0) {
        /* the 2 s gate is the Pan-Tompkins learning phase: peaks are
           being learned from sample 0, but no beat is counted until
           the threshold is established (a near-zero threshold in the
           first samples otherwise counts P/T waves as beats). The
           gate restarts after a lead restore (learn_until). */
        register_beat(idx - 1, mwi, 0);
        last_primary_idx = idx - 1;
    } else if (mwi <= threshold) {
        if (mwi > noise_peak) noise_peak = mwi;
        signal_peak *= 0.999;
    }
    prev_d = d;
    /* search-back: if the primary threshold missed a beat, the
       widening gap triggers a scan of the buffered MWI at the
       halved second threshold. Runs before the asystole watch so
       a recovered beat moves the watch's reference. */
    if (!lead_off && idx > learn_until) searchback(idx, 0);
    /* asystole watch: no beat for > 2 s on a LIVE channel. While the
       lead is off the watch is suspended - absence of signal is a
       technical fault, and calling it asystole would send the
       clinician to the patient when the sensor is the problem. */
    if (flat_since < 0) flat_since = idx;
    long ref = last_beat_idx > watch_epoch ? last_beat_idx : watch_epoch;
    /* the learn_until + 250 clause is the post-learning grace: at
       startup it reproduces the original 3 s bound (500 + 250);
       after a lead restore it gives the re-learning detector one
       second to register the first beat before the watch can fire
       (measured race without it: ASYSTOLE at restore + 501 samples,
       one sample after the learning gate reopened).
       The watch is only ARMED once a rhythm has been acquired
       (a beat seen since acquisition) or 4 s past learning with
       no beat at all: at 42 BPM the first countable beat registers
       at ~3.3 s (R of the third cycle), and an unguarded watch
       fired a false ASYSTOLE at 3.0 s in clean bradycardia -
       "no beat for 2 s" is only meaningful once beats exist. */
    int armed = (last_beat_idx > 0) || (idx > learn_until + 4 * PG_SAMPLE_RATE_HZ);
    if (!lead_off && armed && !alarm_raised_for_flat && (idx - ref) > 2 * PG_SAMPLE_RATE_HZ && idx > learn_until + PG_SAMPLE_RATE_HZ) {
        /* pre-fire scan: the watch may declare silence only after
           the lowered search-back threshold has also found nothing
           in the gap. Under heavy noise the primary threshold can
           miss a beat and open a > 2 s detection gap in a beating
           heart (measured: white 0.3 mV at 42 BPM) - that is a
           blind detector, not an arrest, and the watch now says
           so only when the gap is empty at both thresholds. */
        if (!searchback(idx, 1)) {
            alarm_code = 3; alarm_raised_for_flat = 1; asys_events++;
            alarm_lat_ns = 2000ull * 1000 * 1000; /* detection bound: the 2 s window itself */
            printf("ALARM: ASYSTOLE - no QRS for 2.0 s (sample %ld)\n", idx);
        }
    }
}

static double current_bpm(void) {
    if (rr_n == 0) return 0.0;
    /* median, not mean: a single doubled interval from a missed
       beat drags a mean for 16 beats; the median ignores it */
    return 60.0 / rr_median();
}

int main(void) {
    name_attach_t *na = name_attach(NULL, PG_MON_NAME, 0);
    if (!na) { perror("name_attach"); return 1; }
    const uint64_t cps = SYSPAGE_ENTRY(qtime)->cycles_per_sec;
    printf("vitals-mon: listening (cycles_per_sec=%llu)\n", (unsigned long long)cps);
    wdog_shim_init(); /* WDOG SHIM */
    int logc = -1;
    for (;;) {
        union { pg_samples_msg_t s; pg_stats_msg_t st; pg_stop_msg_t sp; uint8_t raw[512]; } u;
        int rcvid = MsgReceive(na->chid, &u, sizeof u, NULL);
        if (rcvid < 0) continue;
        uint16_t type = u.s.type;
        if (type == PG_MSG_SAMPLES) {
            uint64_t now = ClockCycles();
            uint64_t lat = (now - u.s.t_first_cycle) * 1000000000ull / cps;
            lat_sum += lat; if (lat > lat_max) lat_max = lat; lat_n++;
            { int b = 0; while (b < 7 && lat >= hist_edge[b]) b++; hist[b]++; }
            MsgReply(rcvid, 0, NULL, 0);
            for (int i = 0; i < PG_BATCH_SAMPLES; i++) detect(u.s.samples[i], sample_idx++);
            wdog_shim_feed(); /* WDOG SHIM: one feed per processed batch */
            double bpm = current_bpm();
            /* rate alarms latch only when the estimate stays
               beyond the threshold at two consecutive batch
               checks (200 ms) with at least 7 RR intervals on
               record: early estimates from a still-filling RR
               buffer under noise otherwise latch wrong-direction
               alarms (measured in the host replica: a 128 BPM run
               latching BRADYCARDIA from two doubled intervals) */
            static int pend_tachy = 0, pend_brady = 0;
            if (alarm_code == 0 && rr_n >= 7) {
                if (bpm > 110.0) { pend_tachy++; pend_brady = 0; }
                else if (bpm < 50.0 && bpm > 0) { pend_brady++; pend_tachy = 0; }
                else { pend_tachy = pend_brady = 0; }
                if (pend_tachy >= 2) { alarm_code = 2; printf("ALARM: TACHYCARDIA %.1f BPM\n", bpm); }
                else if (pend_brady >= 2) { alarm_code = 1; printf("ALARM: BRADYCARDIA %.1f BPM\n", bpm); }
            }
            if (logc < 0) logc = name_open(PG_LOG_NAME, 0);
            if (logc >= 0 && (lat_n % 10) == 0) {
                pg_stats_msg_t s; memset(&s, 0, sizeof s);
                s.type = PG_MSG_STATS;
                s.detected_bpm = (uint32_t)(bpm * 10);
                s.beats_detected = (uint32_t)beat_count;
                s.samples_seen = (uint32_t)sample_idx;
                s.lat_max_ns = lat_max;
                s.lat_mean_ns = lat_n ? lat_sum / lat_n : 0;
                s.alarm_code = (uint32_t)alarm_code;
                s.alarm_latency_ns = alarm_lat_ns;
                MsgSend(logc, &s, sizeof s, NULL, 0);
            }
        } else if (type == PG_MSG_STOP) {
            MsgReply(rcvid, 0, NULL, 0);
            printf("vitals-mon: HIST <50us=%llu <100us=%llu <250us=%llu "
                   "<500us=%llu <1ms=%llu <2ms=%llu <5ms=%llu >=5ms=%llu\n",
                   (unsigned long long)hist[0], (unsigned long long)hist[1],
                   (unsigned long long)hist[2], (unsigned long long)hist[3],
                   (unsigned long long)hist[4], (unsigned long long)hist[5],
                   (unsigned long long)hist[6], (unsigned long long)hist[7]);
            break;
        } else {
            MsgReply(rcvid, 0, NULL, 0);
        }
    }
    printf("vitals-mon: FINAL samples=%ld beats=%ld bpm=%.1f lat_mean=%llu ns lat_max=%llu ns alarm=%d asys_events=%d leadoff_events=%d sb_beats=%ld\n",
           sample_idx, beat_count, current_bpm(),
           (unsigned long long)(lat_n ? lat_sum / lat_n : 0),
           (unsigned long long)lat_max, alarm_code,
           asys_events, leadoff_events, sb_beats);
    return 0;
}
