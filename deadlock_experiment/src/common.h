/*
 * common.h - shared definitions for the QNX SIL precision-irrigation demo
 * Group Error_505 - SCSE 3143 Ubiquitous Computing
 *
 * Three QNX processes:
 *   P1 sensor_node            gate_ctrl, watchdog, level_sensor, field_env, irrigation_sched
 *   P2 ipc_security_broker    MsgReceive server (token + CRC32 check)
 *   P3 telemetry_genai_client telemetry_agg, udp_bridge, fault_injector, alert_listener
 *
 * Two modes:
 *   baseline : hazards ON  - irrigation_sched writes gate_pump_state without the lock (race)
 *                            and the lock is a plain binary semaphore with no priority
 *                            inheritance (priority inversion).
 *   resolved : QNX fixes   - every write goes through one process-shared mutex created
 *                            with PTHREAD_PRIO_INHERIT.
 */
#ifndef IRRIG_COMMON_H
#define IRRIG_COMMON_H

#include <stdint.h>
#include <pthread.h>
#include <semaphore.h>
#include <time.h>
#include <sys/neutrino.h>
#include <sys/iomsg.h>

#define BROKER_NAME   "irrig_broker"      /* name_attach() / name_open() */
#define SHM_NAME      "/irrig_gate_shm"   /* shared gate_pump_state      */
#define SHM_MAGIC     0x505A11CEu
#define AUTH_TOKEN    0xE505C0DEu         /* token checked by the broker */

enum { MODE_BASELINE = 0, MODE_RESOLVED = 1 };

/* ---------------- QNX thread priorities (higher runs first) ---------------- */
#define PRIO_MAIN          62   /* only during start-up / calibration */
#define PRIO_GATE_CTRL     60
#define PRIO_WATCHDOG      55
#define PRIO_LEVEL_SENSOR  50
#define PRIO_BROKER        45
#define PRIO_FIELD_ENV     40
#define PRIO_FAULT_INJ     40
#define PRIO_IRRIG_SCHED   35
#define PRIO_TELEMETRY     20
#define PRIO_ALERT         15
#define PRIO_UDP_BRIDGE    10

/*
 * Timing (ms). Every task is released at  t0 + k*PERIOD + OFFSET.
 * The offsets inside each 1000 ms frame are chosen to create the worst-case
 * phasing on purpose, so both hazards appear in every frame:
 *
 *   frame +1 ms   irrigation_sched starts a 3 ms read-modify-write of gate_pump_state
 *   frame +2 ms   gate_ctrl is released inside that window          -> RACE
 *   frame +500 ms telemetry_agg takes the lock for 5 ms
 *   frame +502 ms gate_ctrl is released and blocks on the lock
 *   frame +503 ms fault_injector (prio 40) burns the CPU for 20 ms  -> INVERSION
 */
#define GATE_PERIOD_MS     100
#define GATE_OFFSET_MS     2
#define GATE_DEADLINE_MS   20
#define GATE_WORK_US       1500

#define WDOG_PERIOD_MS     500
#define WDOG_OFFSET_MS     250
#define WDOG_DEADLINE_MS   500
#define WDOG_WORK_US       200

#define LEVEL_PERIOD_MS    100
#define LEVEL_OFFSET_MS    50
#define LEVEL_DEADLINE_MS  100
#define LEVEL_WORK_US      2000

#define ENV_PERIOD_MS      1000
#define ENV_OFFSET_MS      700
#define ENV_DEADLINE_MS    1000
#define ENV_WORK_US        3000

#define IRRIG_PERIOD_MS    1000
#define IRRIG_OFFSET_MS    1
#define IRRIG_DEADLINE_MS  1000
#define IRRIG_RMW_US       3000   /* read-modify-write window on gate_pump_state */

#define TELEM_PERIOD_MS    1000
#define TELEM_OFFSET_MS    500
#define TELEM_DEADLINE_MS  1000
#define TELEM_LOCK_US      5000   /* critical section length */

#define UDP_PERIOD_MS      2000
#define UDP_OFFSET_MS      800
#define UDP_DEADLINE_MS    2000
#define UDP_WORK_US        3000

#define FAULT_PERIOD_MS    1000
#define FAULT_OFFSET_MS    503
#define FAULT_HOG_US       20000  /* CPU hog length */

#define BROKER_DEADLINE_MS 50

/* ---------------- shared memory: gate_pump_state ---------------- */
#define NUM_GATES 4

typedef struct {
    uint32_t version;              /* +1 on every gate/pump command          */
    uint8_t  gate_open[NUM_GATES]; /* 1 = open                                */
    uint8_t  pump_on;
    uint8_t  last_writer;          /* 1 = gate_ctrl, 2 = irrigation_sched     */
    float    level_cm;             /* written by level_sensor                 */
} gate_pump_state_t;

typedef struct {
    volatile uint32_t magic;       /* SHM_MAGIC once initialised              */
    int      mode;                 /* MODE_BASELINE / MODE_RESOLVED           */
    int      duration_s;
    uint64_t t0_ns;                /* common start of frame 0 (CLOCK_MONOTONIC) */

    pthread_mutex_t mtx;           /* resolved: PTHREAD_PRIO_INHERIT          */
    sem_t           sem;           /* baseline: plain lock, no inheritance    */

    gate_pump_state_t gate;

    /* each counter is written by exactly one thread, so they are race-free */
    volatile uint32_t writes_gate_ctrl;
    volatile uint32_t writes_irrig;
    volatile uint32_t hb_gate;
    volatile uint32_t hb_level;
} shared_area_t;

/* ---------------- messages to ipc_security_broker ---------------- */
/* Types must stay below _IO_BASE (0x100) so they never clash with QNX I/O messages. */
#define MSG_LEVEL          0x01
#define MSG_ENV            0x02
#define MSG_GET_TELEMETRY  0x03
#define MSG_REGISTER_EVENT 0x04
#define MSG_ALERT_SYNC     0x05   /* broker -> telemetry client, only in the sync alert modes */

/*
 * How the broker tells the telemetry client about a rejected (tampered) message.
 * This is the third concurrency problem (deadlock, paper 4):
 *   ALERT_PULSE        broker uses MsgDeliverEvent() (non-blocking pulse). Sends only go
 *                      "up" the hierarchy (client -> broker), so no circular wait. DEFAULT.
 *   ALERT_SYNC         broker uses MsgSend() to its own client while the client's alert
 *                      handler MsgSend()s back to the broker  -> circular wait, DEADLOCK.
 *   ALERT_SYNC_TIMEOUT same unsafe design, but the broker bounds its wait with
 *                      TimerTimeout(); the deadlock is detected and broken (recovery).
 */
enum { ALERT_PULSE = 0, ALERT_SYNC = 1, ALERT_SYNC_TIMEOUT = 2 };
#define ALERT_SYNC_TIMEOUT_MS 200

#define PULSE_CODE_STOP    (_PULSE_CODE_MINAVAIL + 1)
#define PULSE_CODE_ALERT   (_PULSE_CODE_MINAVAIL + 2)

typedef struct {
    uint16_t type;
    uint16_t subtype;
    uint32_t token;
    uint32_t crc;      /* CRC32 of the payload after this header */
    uint32_t seq;
} msg_hdr_t;

typedef struct {
    msg_hdr_t h;
    float     level_cm;
    float     soil_moist;
    float     temp_c;
    uint32_t  pad;
    uint64_t  sent_ns;
} sensor_msg_t;

typedef struct {
    msg_hdr_t       h;         /* h.subtype = alert mode the client asks for (ALERT_*) */
    struct sigevent ev;
    int32_t         pid;       /* client pid + alert channel: the broker needs them */
    int32_t         chid;      /* only in the sync alert modes                      */
} register_msg_t;

typedef struct {               /* broker -> client, sync alert modes only */
    msg_hdr_t h;
    uint32_t  rejected;        /* how many messages the broker has rejected so far */
} alert_msg_t;

/* what the client's alert channel can receive */
typedef union {
    uint16_t       type;
    struct _pulse  pulse;
    msg_hdr_t      h;
    alert_msg_t    alert;
} alert_rx_t;

typedef union {
    uint16_t       type;
    struct _pulse  pulse;
    msg_hdr_t      h;
    sensor_msg_t   sensor;
    register_msg_t reg;
} broker_rx_t;

typedef struct {
    int32_t  status;   /* 0 = accepted */
    float    level_cm;
    float    soil_moist;
    float    temp_c;
    uint32_t accepted;
    uint32_t rejected;
} broker_reply_t;

/* ---------------- statistics per task ---------------- */
#define MAX_JOB_RECORDS 2048

typedef struct {
    uint32_t job;
    uint32_t release_ms;   /* release time relative to t0 */
    float    response_ms;
    float    exec_ms;      /* ClockCycles() measured execution segment */
} job_rec_t;

typedef struct {
    const char *name;
    int         prio;
    uint32_t    period_ms, offset_ms, deadline_ms;
    uint32_t    jobs, misses;
    double      worst_ms, sum_ms, worst_exec_ms;
    uint32_t    nrec;
    job_rec_t   rec[MAX_JOB_RECORDS];
} task_stats_t;

/* ---------------- helpers (common.c) ---------------- */
uint64_t now_ns(void);
void     sleep_until_ns(uint64_t abs_ns);
uint64_t release_ns(uint64_t t0, uint32_t period_ms, uint32_t offset_ms, uint64_t k);

void     calibrate_spin(void);
void     spin_us(uint32_t us);              /* burns CPU for about 'us' microseconds of work */

void     pin_to_cpu0(void);                 /* single-core behaviour on any target */
void     set_my_priority(int prio);
pthread_t start_rt_thread(void *(*fn)(void *), void *arg, int prio);

double   cycles_to_ms(uint64_t cycles);
void     stats_init(task_stats_t *s, const char *name, int prio,
                    uint32_t period_ms, uint32_t offset_ms, uint32_t deadline_ms);
void     stats_record(task_stats_t *s, uint64_t t0, uint64_t rel, uint64_t done,
                      uint64_t exec_cycles);
void     stats_print_header(const char *proc, const char *mode, int duration_s);
void     stats_print(const task_stats_t *s);
void     stats_write_csv(const char *path, task_stats_t *const *list, int n);

uint32_t crc32_calc(const void *data, size_t len);
void     msg_seal(msg_hdr_t *h, size_t total_len);   /* fill token + CRC */
int      msg_check(const msg_hdr_t *h, size_t total_len);

int      parse_mode(const char *s);
const char *mode_name(int mode);
int      parse_alert(const char *s);            /* "pulse" | "sync" | "sync-timeout" */
const char *alert_mode_name(int alert);

void     gate_lock(shared_area_t *sh);
void     gate_unlock(shared_area_t *sh);

#endif
