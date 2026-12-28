/*
 * common.c - timing, scheduling, statistics and message helpers
 * Group Error_505 - QNX SIL precision irrigation
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <sched.h>
#include <sys/neutrino.h>
#include <sys/syspage.h>
#include <inttypes.h>
#include "common.h"

/* ---------------- time ---------------- */
uint64_t now_ns(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ULL + (uint64_t)ts.tv_nsec;
}

void sleep_until_ns(uint64_t abs_ns)
{
    struct timespec ts;
    ts.tv_sec  = (time_t)(abs_ns / 1000000000ULL);
    ts.tv_nsec = (long)(abs_ns % 1000000000ULL);
    while (clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &ts, NULL) == EINTR) {
        /* retry */
    }
}

uint64_t release_ns(uint64_t t0, uint32_t period_ms, uint32_t offset_ms, uint64_t k)
{
    return t0 + (k * period_ms + offset_ms) * 1000000ULL;
}

/* ---------------- CPU work (calibrated busy loop) ----------------
 * A busy loop counts work, not wall-clock time: if the thread is pre-empted,
 * the remaining work simply waits, exactly like a real computation would.
 */
static volatile uint64_t g_sink;
static double g_loops_per_us = 100.0;

static void spin_loops(uint64_t n)
{
    for (uint64_t i = 0; i < n; i++) {
        g_sink += i;
    }
}

void calibrate_spin(void)
{
    const uint64_t n = 2000000ULL;
    uint64_t best = UINT64_MAX;
    for (int r = 0; r < 5; r++) {            /* best of 5 removes pre-emption noise */
        uint64_t a = now_ns();
        spin_loops(n);
        uint64_t d = now_ns() - a;
        if (d > 0 && d < best) best = d;
    }
    g_loops_per_us = (double)n * 1000.0 / (double)best;
    printf("[calib] %.1f loops per microsecond\n", g_loops_per_us);
}

void spin_us(uint32_t us)
{
    spin_loops((uint64_t)(g_loops_per_us * us));
}

/* ---------------- scheduling ---------------- */
void pin_to_cpu0(void)
{
    /* Run every thread on CPU 0 so the demo behaves like a single-core MCU. */
    if (ThreadCtl(_NTO_TCTL_RUNMASK, (void *)(uintptr_t)0x1) == -1) {
        perror("ThreadCtl(RUNMASK)");
    }
}

void set_my_priority(int prio)
{
    struct sched_param p;
    memset(&p, 0, sizeof p);
    p.sched_priority = prio;
    int rc = pthread_setschedparam(pthread_self(), SCHED_FIFO, &p);
    if (rc != 0) {
        fprintf(stderr, "pthread_setschedparam(%d): %s (run as root)\n", prio, strerror(rc));
    }
}

pthread_t start_rt_thread(void *(*fn)(void *), void *arg, int prio)
{
    pthread_attr_t a;
    struct sched_param p;
    pthread_t tid;

    pthread_attr_init(&a);
    pthread_attr_setinheritsched(&a, PTHREAD_EXPLICIT_SCHED);
    pthread_attr_setschedpolicy(&a, SCHED_FIFO);
    memset(&p, 0, sizeof p);
    p.sched_priority = prio;
    pthread_attr_setschedparam(&a, &p);

    int rc = pthread_create(&tid, &a, fn, arg);
    if (rc != 0) {
        fprintf(stderr, "pthread_create(prio %d): %s\n", prio, strerror(rc));
        exit(EXIT_FAILURE);
    }
    pthread_attr_destroy(&a);
    return tid;
}

/* ---------------- statistics ---------------- */
double cycles_to_ms(uint64_t cycles)
{
    uint64_t cps = SYSPAGE_ENTRY(qtime)->cycles_per_sec;
    return cps ? (double)cycles * 1000.0 / (double)cps : 0.0;
}

void stats_init(task_stats_t *s, const char *name, int prio,
                uint32_t period_ms, uint32_t offset_ms, uint32_t deadline_ms)
{
    memset(s, 0, sizeof *s);
    s->name = name;
    s->prio = prio;
    s->period_ms = period_ms;
    s->offset_ms = offset_ms;
    s->deadline_ms = deadline_ms;
}

void stats_record(task_stats_t *s, uint64_t t0, uint64_t rel, uint64_t done,
                  uint64_t exec_cycles)
{
    double resp = (double)(done - rel) / 1e6;
    double exec = cycles_to_ms(exec_cycles);

    s->jobs++;
    s->sum_ms += resp;
    if (resp > s->worst_ms) s->worst_ms = resp;
    if (exec > s->worst_exec_ms) s->worst_exec_ms = exec;
    if (resp > (double)s->deadline_ms) s->misses++;

    if (s->nrec < MAX_JOB_RECORDS) {
        job_rec_t *r = &s->rec[s->nrec++];
        r->job = s->jobs;
        r->release_ms = (uint32_t)((rel - t0) / 1000000ULL);
        r->response_ms = (float)resp;
        r->exec_ms = (float)exec;
    }
}

void stats_print_header(const char *proc, const char *mode, int duration_s)
{
    printf("\n================ %s summary  (mode=%s, %d s) ================\n",
           proc, mode, duration_s);
    printf("%-18s %4s %7s %6s %10s %9s %10s %7s\n",
           "task", "prio", "D(ms)", "jobs", "worst(ms)", "avg(ms)", "wcet(ms)", "misses");
}

void stats_print(const task_stats_t *s)
{
    printf("%-18s %4d %7u %6u %10.2f %9.2f %10.2f %7u\n",
           s->name, s->prio, s->deadline_ms, s->jobs, s->worst_ms,
           s->jobs ? s->sum_ms / s->jobs : 0.0, s->worst_exec_ms, s->misses);
}

void stats_write_csv(const char *path, task_stats_t *const *list, int n)
{
    FILE *f = fopen(path, "w");
    if (!f) {
        fprintf(stderr, "cannot write %s: %s\n", path, strerror(errno));
        return;
    }
    fprintf(f, "task,job,release_ms,response_ms,exec_ms,deadline_ms,missed\n");
    for (int i = 0; i < n; i++) {
        const task_stats_t *s = list[i];
        for (uint32_t j = 0; j < s->nrec; j++) {
            const job_rec_t *r = &s->rec[j];
            fprintf(f, "%s,%u,%u,%.3f,%.3f,%u,%d\n", s->name, r->job, r->release_ms,
                    r->response_ms, r->exec_ms, s->deadline_ms,
                    r->response_ms > (float)s->deadline_ms);
        }
    }
    fclose(f);
    printf("[log] per-job results written to %s\n", path);
}

/* ---------------- CRC32 + message sealing ---------------- */
uint32_t crc32_calc(const void *data, size_t len)
{
    const uint8_t *p = (const uint8_t *)data;
    uint32_t c = 0xFFFFFFFFu;
    for (size_t i = 0; i < len; i++) {
        c ^= p[i];
        for (int k = 0; k < 8; k++) {
            c = (c >> 1) ^ (0xEDB88320u & (0u - (c & 1u)));
        }
    }
    return ~c;
}

void msg_seal(msg_hdr_t *h, size_t total_len)
{
    h->token = AUTH_TOKEN;
    h->crc = crc32_calc((const uint8_t *)h + sizeof *h, total_len - sizeof *h);
}

int msg_check(const msg_hdr_t *h, size_t total_len)
{
    if (h->token != AUTH_TOKEN) return 0;
    return h->crc == crc32_calc((const uint8_t *)h + sizeof *h, total_len - sizeof *h);
}

/* ---------------- modes + the shared lock ---------------- */
int parse_mode(const char *s)
{
    if (strcmp(s, "baseline") == 0) return MODE_BASELINE;
    if (strcmp(s, "resolved") == 0) return MODE_RESOLVED;
    fprintf(stderr, "unknown mode '%s' (use baseline or resolved)\n", s);
    exit(EXIT_FAILURE);
}

const char *mode_name(int mode)
{
    return mode == MODE_RESOLVED ? "resolved" : "baseline";
}

int parse_alert(const char *s)
{
    if (strcmp(s, "pulse") == 0) return ALERT_PULSE;
    if (strcmp(s, "sync") == 0) return ALERT_SYNC;
    if (strcmp(s, "sync-timeout") == 0) return ALERT_SYNC_TIMEOUT;
    fprintf(stderr, "unknown alert mode '%s' (use pulse, sync or sync-timeout)\n", s);
    exit(EXIT_FAILURE);
}

const char *alert_mode_name(int alert)
{
    switch (alert) {
    case ALERT_SYNC:         return "sync";
    case ALERT_SYNC_TIMEOUT: return "sync-timeout";
    default:                 return "pulse";
    }
}

/*
 * baseline: a binary semaphore. It protects the data but has no owner, so the
 *           kernel cannot boost the thread that holds it -> priority inversion.
 * resolved: a mutex with PTHREAD_PRIO_INHERIT -> the holder runs at the
 *           priority of the highest waiter until it unlocks.
 */
void gate_lock(shared_area_t *sh)
{
    if (sh->mode == MODE_RESOLVED) {
        pthread_mutex_lock(&sh->mtx);
    } else {
        while (sem_wait(&sh->sem) == -1 && errno == EINTR) {
            /* retry */
        }
    }
}

void gate_unlock(shared_area_t *sh)
{
    if (sh->mode == MODE_RESOLVED) {
        pthread_mutex_unlock(&sh->mtx);
    } else {
        sem_post(&sh->sem);
    }
}
