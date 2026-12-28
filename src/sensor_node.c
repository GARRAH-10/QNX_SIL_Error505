/*
 * sensor_node.c - P1: field sensors + gate controller
 * Group Error_505 - QNX SIL precision irrigation
 *
 * Threads (SCHED_FIFO, all pinned to CPU 0):
 *   gate_ctrl        prio 60  T=100 ms  D=20 ms   opens/closes field gates (hard real time)
 *   watchdog         prio 55  T=500 ms            checks heart-beats, prints live status
 *   level_sensor     prio 50  T=100 ms            water level -> shared state + broker
 *   field_env        prio 40  T=1 s               soil moisture / temperature -> broker
 *   irrigation_sched prio 35  T=1 s               decides the pump + gate plan
 *
 * Usage:  ./sensor_node --mode=baseline|resolved [--duration=30]
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <math.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/dispatch.h>
#include "common.h"

static shared_area_t *sh;
static uint64_t g_t0, g_end;
static int g_broker_coid = -1;

static task_stats_t st_gate, st_wdog, st_level, st_env, st_irrig;

/* ---------------- shared memory set-up ---------------- */
static void create_shared_area(int mode, int duration_s)
{
    shm_unlink(SHM_NAME);   /* remove a stale object from an older run */
    int fd = shm_open(SHM_NAME, O_RDWR | O_CREAT, 0666);
    if (fd == -1) { perror("shm_open"); exit(EXIT_FAILURE); }
    if (ftruncate(fd, sizeof(shared_area_t)) == -1) { perror("ftruncate"); exit(EXIT_FAILURE); }
    sh = mmap(NULL, sizeof(shared_area_t), PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (sh == MAP_FAILED) { perror("mmap"); exit(EXIT_FAILURE); }
    close(fd);

    memset(sh, 0, sizeof *sh);
    sh->mode = mode;
    sh->duration_s = duration_s;

    if (mode == MODE_RESOLVED) {
        pthread_mutexattr_t a;
        pthread_mutexattr_init(&a);
        pthread_mutexattr_setpshared(&a, PTHREAD_PROCESS_SHARED);
        /* THE FIX: priority inheritance on the lock that guards gate_pump_state */
        pthread_mutexattr_setprotocol(&a, PTHREAD_PRIO_INHERIT);
        int rc = pthread_mutex_init(&sh->mtx, &a);
        if (rc != 0) { fprintf(stderr, "pthread_mutex_init: %s\n", strerror(rc)); exit(EXIT_FAILURE); }
        pthread_mutexattr_destroy(&a);
    } else {
        /* baseline: plain lock, no inheritance */
        if (sem_init(&sh->sem, 1, 1) == -1) { perror("sem_init"); exit(EXIT_FAILURE); }
    }

    /* frame 0 starts on a whole second, at least 3 s from now, so P3 can join */
    uint64_t now = now_ns();
    sh->t0_ns = (now / 1000000000ULL + 3ULL) * 1000000000ULL;
    __sync_synchronize();
    sh->magic = SHM_MAGIC;   /* written last: P3 waits for it */
}

/* ---------------- broker connection ---------------- */
static void connect_broker(void)
{
    for (int i = 0; i < 20 && g_broker_coid == -1; i++) {
        g_broker_coid = name_open(BROKER_NAME, 0);
        if (g_broker_coid == -1) usleep(100000);
    }
    if (g_broker_coid == -1) {
        fprintf(stderr, "[sensor_node] broker '%s' not found - running without IPC\n", BROKER_NAME);
    }
}

static void send_to_broker(uint16_t type, float level, float soil, float temp, uint32_t seq)
{
    if (g_broker_coid == -1) return;
    sensor_msg_t m;
    broker_reply_t r;
    memset(&m, 0, sizeof m);
    m.h.type = type;
    m.h.seq = seq;
    m.level_cm = level;
    m.soil_moist = soil;
    m.temp_c = temp;
    m.sent_ns = now_ns();
    msg_seal(&m.h, sizeof m);
    if (MsgSend(g_broker_coid, &m, sizeof m, &r, sizeof r) == -1) {
        perror("[sensor_node] MsgSend");
    }
}

/* ---------------- generic periodic loop ---------------- */
typedef void (*job_fn_t)(uint32_t k);

typedef struct {
    task_stats_t *st;
    job_fn_t      job;
} task_ctx_t;

static void *periodic_thread(void *arg)
{
    task_ctx_t *c = (task_ctx_t *)arg;
    task_stats_t *s = c->st;
    pin_to_cpu0();

    for (uint64_t k = 0;; k++) {
        uint64_t rel = release_ns(g_t0, s->period_ms, s->offset_ms, k);
        if (rel >= g_end) break;
        sleep_until_ns(rel);
        uint64_t c0 = ClockCycles();
        c->job((uint32_t)k);
        uint64_t c1 = ClockCycles();
        stats_record(s, g_t0, rel, now_ns(), c1 - c0);

        if (s == &st_gate && s->rec[s->nrec - 1].response_ms > GATE_DEADLINE_MS) {
            printf("[gate_ctrl] job %u released at +%u ms: response %.2f ms  >>> DEADLINE MISS (D=%d ms)\n",
                   s->jobs, s->rec[s->nrec - 1].release_ms,
                   s->rec[s->nrec - 1].response_ms, GATE_DEADLINE_MS);
        }
    }
    return NULL;
}

/* ---------------- the jobs ---------------- */

/* gate_ctrl: always uses the lock (in both modes) */
static void job_gate_ctrl(uint32_t k)
{
    gate_lock(sh);
    gate_pump_state_t s = sh->gate;            /* read   */
    spin_us(GATE_WORK_US - 300);               /* decide */
    int open = s.level_cm < 12.0f;             /* open gates when the paddy is dry */
    for (int g = 0; g < NUM_GATES; g++) s.gate_open[g] = (uint8_t)open;
    s.version++;
    s.last_writer = 1;
    sh->gate.version = s.version;              /* write  */
    memcpy(sh->gate.gate_open, s.gate_open, sizeof s.gate_open);
    sh->gate.last_writer = s.last_writer;
    sh->writes_gate_ctrl++;
    gate_unlock(sh);
    spin_us(300);                              /* drive the actuator */
    sh->hb_gate++;
    (void)k;
}

/* irrigation_sched: baseline forgets the lock -> race (lost update) */
static void job_irrig_sched(uint32_t k)
{
    int locked = (sh->mode == MODE_RESOLVED);
    if (locked) gate_lock(sh);

    gate_pump_state_t s = sh->gate;            /* read a private copy      */
    spin_us(IRRIG_RMW_US);                     /* compute the 1 s plan     */
    s.pump_on = (uint8_t)((k % 2) == 0);
    s.version++;                               /* stale version if gate_ctrl wrote meanwhile */
    s.last_writer = 2;
    sh->gate.version = s.version;              /* write back the stale copy */
    sh->gate.pump_on = s.pump_on;
    memcpy(sh->gate.gate_open, s.gate_open, sizeof s.gate_open);
    sh->gate.last_writer = s.last_writer;
    sh->writes_irrig++;

    if (locked) gate_unlock(sh);
}

static void job_level_sensor(uint32_t k)
{
    float level = 10.0f + 4.0f * sinf((float)k * 0.05f);   /* simulated paddy water level */
    spin_us(LEVEL_WORK_US / 2);                            /* sample + filter */
    if (level <= 0.0f) {
        printf("[level_sensor] WARNING: bad reading ignored (reading %u)\n", k);
        sh->hb_level++;
        return;
    }
    gate_lock(sh);
    sh->gate.level_cm = level;
    gate_unlock(sh);
    send_to_broker(MSG_LEVEL, level, 0.0f, 0.0f, k);
    spin_us(LEVEL_WORK_US / 2);
    sh->hb_level++;
}

static void job_field_env(uint32_t k)
{
    float soil = 35.0f + 5.0f * sinf((float)k * 0.3f);
    float temp = 29.0f + 2.0f * cosf((float)k * 0.2f);
    spin_us(ENV_WORK_US);
    send_to_broker(MSG_ENV, 0.0f, soil, temp, k);
}

static void job_watchdog(uint32_t k)
{
    static uint32_t last_gate, last_level;
    spin_us(WDOG_WORK_US);
    if (k > 0) {
        if (sh->hb_gate == last_gate)   printf("[watchdog] WARNING gate_ctrl heart-beat stalled\n");
        if (sh->hb_level == last_level) printf("[watchdog] WARNING level_sensor heart-beat stalled\n");
    }
    last_gate = sh->hb_gate;
    last_level = sh->hb_level;

    if (k % 10 == 9) {   /* every 5 s: live status line for the demo video */
        uint32_t writes = sh->writes_gate_ctrl + sh->writes_irrig;
        printf("[status t=%2us] gate_ctrl worst %.2f ms, misses %u/%u | lost gate updates %u/%u\n",
               (k + 1) / 2, st_gate.worst_ms, st_gate.misses, st_gate.jobs,
               writes - sh->gate.version, writes);
    }
}

/* ---------------- main ---------------- */
int main(int argc, char **argv)
{
    int mode = MODE_BASELINE, duration = 30;
    for (int i = 1; i < argc; i++) {
        if (strncmp(argv[i], "--mode=", 7) == 0) mode = parse_mode(argv[i] + 7);
        else if (strncmp(argv[i], "--duration=", 11) == 0) duration = atoi(argv[i] + 11);
        else { fprintf(stderr, "usage: %s --mode=baseline|resolved [--duration=30]\n", argv[0]); return 1; }
    }

    pin_to_cpu0();
    set_my_priority(PRIO_MAIN);
    ClockPeriod(CLOCK_REALTIME, &(struct _clockperiod){ .nsec = 100000, .fract = 0 }, NULL, 0); /* 0.1 ms tick, best effort */
    calibrate_spin();

    create_shared_area(mode, duration);
    connect_broker();
    g_t0 = sh->t0_ns;
    g_end = g_t0 + (uint64_t)duration * 1000000000ULL;

    printf("[sensor_node] mode=%s duration=%d s, frame 0 starts in %.1f s\n",
           mode_name(mode), duration, (double)(g_t0 - now_ns()) / 1e9);
    printf("[sensor_node] lock on gate_pump_state: %s\n",
           mode == MODE_RESOLVED ? "pthread mutex, PTHREAD_PRIO_INHERIT"
                                 : "binary semaphore (no priority inheritance), irrigation_sched writes WITHOUT lock");

    stats_init(&st_gate,  "gate_ctrl",        PRIO_GATE_CTRL,    GATE_PERIOD_MS,  GATE_OFFSET_MS,  GATE_DEADLINE_MS);
    stats_init(&st_wdog,  "watchdog",         PRIO_WATCHDOG,     WDOG_PERIOD_MS,  WDOG_OFFSET_MS,  WDOG_DEADLINE_MS);
    stats_init(&st_level, "level_sensor",     PRIO_LEVEL_SENSOR, LEVEL_PERIOD_MS, LEVEL_OFFSET_MS, LEVEL_DEADLINE_MS);
    stats_init(&st_env,   "field_env",        PRIO_FIELD_ENV,    ENV_PERIOD_MS,   ENV_OFFSET_MS,   ENV_DEADLINE_MS);
    stats_init(&st_irrig, "irrigation_sched", PRIO_IRRIG_SCHED,  IRRIG_PERIOD_MS, IRRIG_OFFSET_MS, IRRIG_DEADLINE_MS);

    static task_ctx_t c_gate  = { &st_gate,  job_gate_ctrl };
    static task_ctx_t c_wdog  = { &st_wdog,  job_watchdog };
    static task_ctx_t c_level = { &st_level, job_level_sensor };
    static task_ctx_t c_env   = { &st_env,   job_field_env };
    static task_ctx_t c_irrig = { &st_irrig, job_irrig_sched };

    pthread_t t[5];
    t[0] = start_rt_thread(periodic_thread, &c_gate,  PRIO_GATE_CTRL);
    t[1] = start_rt_thread(periodic_thread, &c_wdog,  PRIO_WATCHDOG);
    t[2] = start_rt_thread(periodic_thread, &c_level, PRIO_LEVEL_SENSOR);
    t[3] = start_rt_thread(periodic_thread, &c_env,   PRIO_FIELD_ENV);
    t[4] = start_rt_thread(periodic_thread, &c_irrig, PRIO_IRRIG_SCHED);

    set_my_priority(5);   /* main only waits now */
    for (int i = 0; i < 5; i++) pthread_join(t[i], NULL);

    uint32_t writes = sh->writes_gate_ctrl + sh->writes_irrig;
    stats_print_header("sensor_node", mode_name(mode), duration);
    stats_print(&st_gate);
    stats_print(&st_wdog);
    stats_print(&st_level);
    stats_print(&st_env);
    stats_print(&st_irrig);
    printf("lost gate updates (race on gate_pump_state): %u of %u writes\n",
           writes - sh->gate.version, writes);

    char path[128];
    snprintf(path, sizeof path, "results/sensor_node_%s.csv", mode_name(mode));
    task_stats_t *list[] = { &st_gate, &st_wdog, &st_level, &st_env, &st_irrig };
    stats_write_csv(path, list, 5);

    if (g_broker_coid != -1) name_close(g_broker_coid);
    return 0;
}
