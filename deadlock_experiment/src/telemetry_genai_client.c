/*
 * telemetry_genai_client.c - P3: telemetry, UDP bridge and fault injector
 * Group Error_505 - QNX SIL precision irrigation
 *
 * Threads (SCHED_FIFO, pinned to CPU 0):
 *   fault_injector  prio 40  every 1 s at +503 ms: 20 ms CPU hog (stress)
 *   telemetry_agg   prio 20  T=1 s   holds the gate_pump_state lock for 5 ms, asks the broker
 *   alert_listener  prio 15          receives security alerts from the broker (pulse, or the
 *                                    sync MsgSend used in the deadlock experiment)
 *   udp_bridge      prio 10  T=2 s   sends a JSON line to the host dashboard over UDP
 *
 * Usage:  ./telemetry_genai_client [--inject=cpu|all|none] [--host=10.0.2.2] [--port=5005]
 *         (mode and duration are read from shared memory written by sensor_node)
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <sys/dispatch.h>
#include "common.h"

#define INJECT_NONE 0
#define INJECT_CPU  1
#define INJECT_ALL  2   /* CPU hog + a tampered message every 5 s */

static shared_area_t *sh;
static uint64_t g_t0, g_end;
static int g_inject = INJECT_CPU;
static int g_alert_mode = ALERT_PULSE;   /* how the broker should alert us (see common.h) */
static int g_broker_coid = -1;
static const char *g_host = "10.0.2.2";
static int g_port = 5005;

static task_stats_t st_telem, st_udp, st_fault;

/* latest telemetry snapshot (shared by telemetry_agg and udp_bridge) */
static pthread_mutex_t snap_mtx = PTHREAD_MUTEX_INITIALIZER;
static struct {
    gate_pump_state_t gate;
    broker_reply_t    broker;
    uint32_t          frame;
} snap;

/* ---------------- set-up ---------------- */
static void open_shared_area(void)
{
    int fd = -1;
    for (int i = 0; i < 100 && fd == -1; i++) {   /* wait up to 10 s for sensor_node */
        fd = shm_open(SHM_NAME, O_RDWR, 0);
        if (fd == -1) usleep(100000);
    }
    if (fd == -1) { fprintf(stderr, "start sensor_node first (%s missing)\n", SHM_NAME); exit(1); }
    sh = mmap(NULL, sizeof(shared_area_t), PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (sh == MAP_FAILED) { perror("mmap"); exit(1); }
    close(fd);
    for (int i = 0; i < 100 && sh->magic != SHM_MAGIC; i++) usleep(100000);
    if (sh->magic != SHM_MAGIC) { fprintf(stderr, "shared memory not initialised\n"); exit(1); }
    __sync_synchronize();
}

static void connect_broker(void)
{
    for (int i = 0; i < 20 && g_broker_coid == -1; i++) {
        g_broker_coid = name_open(BROKER_NAME, 0);
        if (g_broker_coid == -1) usleep(100000);
    }
    if (g_broker_coid == -1) fprintf(stderr, "[telemetry] broker not found - running without IPC\n");
}

/* ---------------- periodic loop ---------------- */
typedef void (*job_fn_t)(uint32_t k);
typedef struct { task_stats_t *st; job_fn_t job; } task_ctx_t;

static void *periodic_thread(void *arg)
{
    task_ctx_t *c = (task_ctx_t *)arg;
    task_stats_t *s = c->st;
    pin_to_cpu0();

    uint64_t now = now_ns();
    for (uint64_t k = 0;; k++) {
        uint64_t rel = release_ns(g_t0, s->period_ms, s->offset_ms, k);
        if (rel >= g_end) break;
        if (rel < now) continue;               /* joined late: skip past releases */
        sleep_until_ns(rel);
        uint64_t c0 = ClockCycles();
        c->job((uint32_t)k);
        uint64_t c1 = ClockCycles();
        stats_record(s, g_t0, rel, now_ns(), c1 - c0);
    }
    return NULL;
}

/* ---------------- jobs ---------------- */
static void job_telemetry_agg(uint32_t k)
{
    gate_pump_state_t g;

    gate_lock(sh);                 /* low-priority holder of the shared lock */
    g = sh->gate;
    spin_us(TELEM_LOCK_US);        /* aggregate + compress the gate history  */
    gate_unlock(sh);

    broker_reply_t r;
    memset(&r, 0, sizeof r);
    if (g_broker_coid != -1) {
        msg_hdr_t q;
        memset(&q, 0, sizeof q);
        q.type = MSG_GET_TELEMETRY;
        q.seq = k;
        msg_seal(&q, sizeof q);
        if (MsgSend(g_broker_coid, &q, sizeof q, &r, sizeof r) == -1) perror("[telemetry] MsgSend");
    }

    pthread_mutex_lock(&snap_mtx);
    snap.gate = g;
    snap.broker = r;
    snap.frame = k;
    pthread_mutex_unlock(&snap_mtx);
}

static void job_fault_injector(uint32_t k)
{
    if (g_inject == INJECT_NONE) return;
    spin_us(FAULT_HOG_US);         /* medium-priority CPU hog */

    if (g_inject == INJECT_ALL && k % 5 == 4 && g_broker_coid != -1) {
        sensor_msg_t m;            /* tampered message: CRC no longer matches */
        broker_reply_t r;
        memset(&m, 0, sizeof m);
        m.h.type = MSG_LEVEL;
        m.h.seq = 9000 + k;
        m.level_cm = 5.0f;
        m.sent_ns = now_ns();
        msg_seal(&m.h, sizeof m);
        m.level_cm = 99.0f;        /* changed after sealing */
        if (MsgSend(g_broker_coid, &m, sizeof m, &r, sizeof r) == -1) {
            printf("[fault_injector] tampered message refused by broker: %s\n", strerror(errno));
        }
    }
}

static int g_udp_sock = -1;
static struct sockaddr_in g_udp_dst;

static void job_udp_bridge(uint32_t k)
{
    char line[320];
    pthread_mutex_lock(&snap_mtx);
    int n = snprintf(line, sizeof line,
        "{\"group\":\"Error_505\",\"mode\":\"%s\",\"frame\":%u,\"level_cm\":%.2f,"
        "\"soil\":%.1f,\"temp_c\":%.1f,\"pump\":%u,\"gates\":\"%u%u%u%u\","
        "\"accepted\":%u,\"rejected\":%u}\n",
        mode_name(sh->mode), snap.frame, snap.gate.level_cm, snap.broker.soil_moist,
        snap.broker.temp_c, snap.gate.pump_on, snap.gate.gate_open[0], snap.gate.gate_open[1],
        snap.gate.gate_open[2], snap.gate.gate_open[3], snap.broker.accepted, snap.broker.rejected);
    pthread_mutex_unlock(&snap_mtx);

    spin_us(UDP_WORK_US);
    if (g_udp_sock != -1) {
        sendto(g_udp_sock, line, (size_t)n, 0, (struct sockaddr *)&g_udp_dst, sizeof g_udp_dst);
    }
    if (k % 5 == 0) printf("[udp_bridge] -> %s:%d %s", g_host, g_port, line);
}

/* ---------------- alert pulses from the broker ---------------- */
static int g_alert_chid = -1, g_alert_self_coid = -1;

/*
 * Handling an alert needs the broker's current counters, so the handler MsgSend()s to the
 * broker. That is fine as long as the broker never blocks waiting for us (pulse mode).
 * In the sync modes the broker IS blocked waiting for us -> circular wait (deadlock).
 */
static void alert_handle(const char *how)
{
    msg_hdr_t q;
    broker_reply_t r;

    printf("[alert_listener] SECURITY ALERT (%s): asking the broker for its counters...\n", how);
    if (g_broker_coid == -1) return;

    memset(&q, 0, sizeof q);
    memset(&r, 0, sizeof r);
    q.type = MSG_GET_TELEMETRY;
    msg_seal(&q, sizeof q);

    uint64_t t = now_ns();
    if (MsgSend(g_broker_coid, &q, sizeof q, &r, sizeof r) == -1) {
        printf("[alert_listener] counters request failed: %s\n", strerror(errno));
    } else {
        printf("[alert_listener] alert handled in %.2f ms (broker: accepted %u, rejected %u)\n",
               (double)(now_ns() - t) / 1e6, r.accepted, r.rejected);
    }
}

static void *alert_listener(void *arg)
{
    (void)arg;
    pin_to_cpu0();
    for (;;) {
        alert_rx_t m;
        int rcvid = MsgReceive(g_alert_chid, &m, sizeof m, NULL);
        if (rcvid == -1) break;

        if (rcvid == 0) {                                   /* ---- pulses ---- */
            if (m.pulse.code == PULSE_CODE_STOP) break;
            if (m.pulse.code == PULSE_CODE_ALERT) alert_handle("pulse");
            continue;
        }

        if (m.type == MSG_ALERT_SYNC && msg_check(&m.h, sizeof(alert_msg_t))) {
            int32_t status = 0;
            alert_handle("sync message");
            /* if the broker gave up waiting (timeout) this reply simply fails - ignore it */
            MsgReply(rcvid, EOK, &status, sizeof status);
        } else {
            MsgError(rcvid, ENOSYS);
        }
    }
    return NULL;
}

static void register_alert_pulse(void)
{
    g_alert_chid = ChannelCreate(0);
    g_alert_self_coid = ConnectAttach(0, 0, g_alert_chid, _NTO_SIDE_CHANNEL, 0);
    if (g_broker_coid == -1) return;

    register_msg_t m;
    memset(&m, 0, sizeof m);
    SIGEV_PULSE_INIT(&m.ev, g_alert_self_coid, PRIO_ALERT, PULSE_CODE_ALERT, 0);
    /* QNX 7.1+/8.0: the event must be registered before a server may deliver it */
    if (MsgRegisterEvent(&m.ev, g_broker_coid) == -1) perror("MsgRegisterEvent");
    m.h.type = MSG_REGISTER_EVENT;
    m.h.subtype = (uint16_t)g_alert_mode;   /* tell the broker how to alert us        */
    m.pid  = (int32_t)getpid();             /* sync modes: broker attaches to this    */
    m.chid = g_alert_chid;                  /* channel, handled by alert_listener     */
    msg_seal(&m.h, sizeof m);
    if (MsgSend(g_broker_coid, &m, sizeof m, NULL, 0) == -1) perror("[telemetry] register event");
}

/* ---------------- main ---------------- */
int main(int argc, char **argv)
{
    setvbuf(stdout, NULL, _IOLBF, 0);   /* line-buffered: output survives if the demo is killed */
    for (int i = 1; i < argc; i++) {
        if (strncmp(argv[i], "--inject=", 9) == 0) {
            const char *v = argv[i] + 9;
            g_inject = strcmp(v, "none") == 0 ? INJECT_NONE : strcmp(v, "all") == 0 ? INJECT_ALL : INJECT_CPU;
        } else if (strncmp(argv[i], "--alert=", 8) == 0) g_alert_mode = parse_alert(argv[i] + 8);
        else if (strncmp(argv[i], "--host=", 7) == 0) g_host = argv[i] + 7;
        else if (strncmp(argv[i], "--port=", 7) == 0) g_port = atoi(argv[i] + 7);
        else {
            fprintf(stderr, "usage: %s [--inject=cpu|all|none] [--alert=pulse|sync|sync-timeout] [--host=IP] [--port=N]\n", argv[0]);
            return 1;
        }
    }

    pin_to_cpu0();
    set_my_priority(PRIO_MAIN);
    calibrate_spin();
    open_shared_area();
    connect_broker();
    register_alert_pulse();

    g_udp_sock = socket(AF_INET, SOCK_DGRAM, 0);
    memset(&g_udp_dst, 0, sizeof g_udp_dst);
    g_udp_dst.sin_family = AF_INET;
    g_udp_dst.sin_port = htons((uint16_t)g_port);
    inet_pton(AF_INET, g_host, &g_udp_dst.sin_addr);

    g_t0 = sh->t0_ns;
    g_end = g_t0 + (uint64_t)sh->duration_s * 1000000000ULL;
    printf("[telemetry] mode=%s (from sensor_node), inject=%s, alert=%s, UDP -> %s:%d\n",
           mode_name(sh->mode), g_inject == INJECT_NONE ? "none" : g_inject == INJECT_ALL ? "all" : "cpu",
           alert_mode_name(g_alert_mode), g_host, g_port);

    stats_init(&st_fault, "fault_injector", PRIO_FAULT_INJ, FAULT_PERIOD_MS, FAULT_OFFSET_MS, FAULT_PERIOD_MS);
    stats_init(&st_telem, "telemetry_agg",  PRIO_TELEMETRY, TELEM_PERIOD_MS, TELEM_OFFSET_MS, TELEM_DEADLINE_MS);
    stats_init(&st_udp,   "udp_bridge",     PRIO_UDP_BRIDGE, UDP_PERIOD_MS,  UDP_OFFSET_MS,   UDP_DEADLINE_MS);

    static task_ctx_t c_fault = { &st_fault, job_fault_injector };
    static task_ctx_t c_telem = { &st_telem, job_telemetry_agg };
    static task_ctx_t c_udp   = { &st_udp,   job_udp_bridge };

    pthread_t t[3], ta;
    t[0] = start_rt_thread(periodic_thread, &c_fault, PRIO_FAULT_INJ);
    t[1] = start_rt_thread(periodic_thread, &c_telem, PRIO_TELEMETRY);
    t[2] = start_rt_thread(periodic_thread, &c_udp,   PRIO_UDP_BRIDGE);
    ta   = start_rt_thread(alert_listener, NULL, PRIO_ALERT);

    set_my_priority(5);
    for (int i = 0; i < 3; i++) pthread_join(t[i], NULL);
    MsgSendPulse(g_alert_self_coid, PRIO_ALERT, PULSE_CODE_STOP, 0);
    pthread_join(ta, NULL);

    stats_print_header("telemetry_genai_client", mode_name(sh->mode), sh->duration_s);
    stats_print(&st_telem);
    stats_print(&st_udp);
    stats_print(&st_fault);

    char path[128];
    snprintf(path, sizeof path, "results/telemetry_%s.csv", mode_name(sh->mode));
    task_stats_t *list[] = { &st_telem, &st_udp, &st_fault };
    stats_write_csv(path, list, 3);

    if (g_udp_sock != -1) close(g_udp_sock);
    if (g_broker_coid != -1) name_close(g_broker_coid);
    return 0;
}
