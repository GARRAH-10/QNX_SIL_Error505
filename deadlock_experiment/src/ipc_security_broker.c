/*
 * ipc_security_broker.c - P2: message-passing security broker
 * Group Error_505 - QNX SIL precision irrigation
 *
 * name_attach("irrig_broker") -> MsgReceive loop at prio 45.
 * Every message must carry the right token and a correct CRC32 of its payload,
 * otherwise it is rejected with MsgError(EBADMSG) and the telemetry client is
 * warned through a pulse (MsgDeliverEvent). For the deadlock experiment (paper 4) the
 * client can instead ask for a synchronous MsgSend alert - see raise_alert() below.
 *
 * Usage:  ./ipc_security_broker [--duration=40]
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <signal.h>
#include <time.h>
#include <sys/dispatch.h>
#include <sys/neutrino.h>
#include "common.h"

static task_stats_t st_broker;

/* how rejected messages are reported to the telemetry client (chosen by the client
 * when it registers: ALERT_PULSE is the safe default) */
static int g_alert_mode = ALERT_PULSE;
static int g_alert_coid = -1;      /* connection to the client's alert channel (sync modes) */

/*
 * Tell the telemetry client that a message was rejected.
 *
 * ALERT_PULSE : MsgDeliverEvent() never blocks. The broker is a server, it only ever
 *               answers; it never waits for a client, so the send-hierarchy holds.
 * ALERT_SYNC  : the broker MsgSend()s to its own client. If the client's handler then
 *               MsgSend()s back to the broker (it does: it asks for the counters), both
 *               are blocked on each other for ever = DEADLOCK (circular wait).
 * ALERT_SYNC_TIMEOUT : same, but TimerTimeout() bounds the wait, so the circle is broken.
 */
static void raise_alert(int have_event, int ev_rcvid, struct sigevent *ev, uint32_t rejected)
{
    if (g_alert_mode == ALERT_PULSE || g_alert_coid == -1) {
        if (have_event) MsgDeliverEvent(ev_rcvid, ev);       /* non-blocking */
        return;
    }

    alert_msg_t a;
    int32_t status = -1;
    memset(&a, 0, sizeof a);
    a.h.type = MSG_ALERT_SYNC;
    a.rejected = rejected;
    msg_seal(&a.h, sizeof a);

    printf("[broker] ALERT (%s): MsgSend to the telemetry client and wait for its reply...\n",
           alert_mode_name(g_alert_mode));

    uint64_t t = now_ns();                    /* before TimerTimeout: the next kernel call disarms it */
    if (g_alert_mode == ALERT_SYNC_TIMEOUT) {
        uint64_t to = (uint64_t)ALERT_SYNC_TIMEOUT_MS * 1000000ULL;
        TimerTimeout(CLOCK_MONOTONIC, _NTO_TIMEOUT_SEND | _NTO_TIMEOUT_REPLY, NULL, &to, NULL);
    }
    int rc = MsgSend(g_alert_coid, &a, sizeof a, &status, sizeof status);
    double ms = (double)(now_ns() - t) / 1e6;

    if (rc == -1) {
        printf("[broker] ALERT MsgSend failed after %.1f ms: %s  <<< circular wait broken\n",
               ms, strerror(errno));
    } else {
        printf("[broker] ALERT acknowledged by the client after %.2f ms\n", ms);
    }
}

int main(int argc, char **argv)
{
    setvbuf(stdout, NULL, _IOLBF, 0);   /* line-buffered: output survives if the demo is killed */
    int duration = 40;
    for (int i = 1; i < argc; i++) {
        if (strncmp(argv[i], "--duration=", 11) == 0) duration = atoi(argv[i] + 11);
        else { fprintf(stderr, "usage: %s [--duration=40]\n", argv[0]); return 1; }
    }

    pin_to_cpu0();
    set_my_priority(PRIO_BROKER);

    name_attach_t *att = name_attach(NULL, BROKER_NAME, 0);
    if (att == NULL) { perror("name_attach"); return 1; }
    printf("[broker] attached as '%s' (chid %d), running %d s\n", BROKER_NAME, att->chid, duration);

    /* a timer pulse tells the receive loop when to stop */
    int self_coid = ConnectAttach(0, 0, att->chid, _NTO_SIDE_CHANNEL, 0);
    struct sigevent tev;
    SIGEV_PULSE_INIT(&tev, self_coid, PRIO_BROKER, PULSE_CODE_STOP, 0);
    timer_t tid;
    if (timer_create(CLOCK_MONOTONIC, &tev, &tid) == 0) {
        struct itimerspec its;
        memset(&its, 0, sizeof its);
        its.it_value.tv_sec = duration;
        timer_settime(tid, 0, &its, NULL);
    } else {
        perror("timer_create");
    }

    stats_init(&st_broker, "ipc_broker", PRIO_BROKER, 0, 0, BROKER_DEADLINE_MS);
    uint64_t t0 = now_ns();

    float level = 0, soil = 0, temp = 0;
    uint32_t accepted = 0, rejected = 0;

    int have_event = 0, ev_rcvid = 0, ev_scoid = -1;
    struct sigevent client_ev;

    for (;;) {
        broker_rx_t msg;
        struct _msg_info info;
        int rcvid = MsgReceive(att->chid, &msg, sizeof msg, &info);
        if (rcvid == -1) { perror("MsgReceive"); break; }

        if (rcvid == 0) {                                     /* ---- pulses ---- */
            if (msg.pulse.code == PULSE_CODE_STOP) break;
            if (msg.pulse.code == _PULSE_CODE_DISCONNECT) {   /* a client went away */
                if (have_event && msg.pulse.scoid == ev_scoid) {
                    have_event = 0;
                    if (g_alert_coid != -1) { ConnectDetach(g_alert_coid); g_alert_coid = -1; }
                    g_alert_mode = ALERT_PULSE;
                }
                ConnectDetach(msg.pulse.scoid);
            } else if (msg.pulse.code == _PULSE_CODE_UNBLOCK) {
                MsgError(msg.pulse.value.sival_int, EINTR);
            }
            continue;
        }

        if (msg.type == _IO_CONNECT) {                        /* reply to name_open() */
            MsgReply(rcvid, EOK, NULL, 0);
            continue;
        }
        if (msg.type > _IO_BASE && msg.type <= _IO_MAX) {     /* other QNX I/O messages */
            MsgError(rcvid, ENOSYS);
            continue;
        }

        uint64_t rx = now_ns();
        broker_reply_t rep;
        memset(&rep, 0, sizeof rep);

        switch (msg.type) {
        case MSG_LEVEL:
        case MSG_ENV:
            if (info.msglen < sizeof(sensor_msg_t) || !msg_check(&msg.h, sizeof(sensor_msg_t))) {
                rejected++;
                printf("[broker] REJECTED message seq %u: bad token or CRC32\n", msg.h.seq);
                MsgError(rcvid, EBADMSG);
                raise_alert(have_event, ev_rcvid, &client_ev, rejected);   /* warn P3 */
                continue;
            }
            accepted++;
            if (msg.type == MSG_LEVEL) level = msg.sensor.level_cm;
            else { soil = msg.sensor.soil_moist; temp = msg.sensor.temp_c; }
            rep.status = 0;
            rep.accepted = accepted;
            rep.rejected = rejected;
            MsgReply(rcvid, EOK, &rep, sizeof rep);
            /* response = from the moment the client sent it until our reply */
            stats_record(&st_broker, t0, msg.sensor.sent_ns < rx ? msg.sensor.sent_ns : rx,
                         now_ns(), 0);
            break;

        case MSG_GET_TELEMETRY:
            if (!msg_check(&msg.h, sizeof(msg_hdr_t))) {
                rejected++;
                MsgError(rcvid, EBADMSG);
                continue;
            }
            rep.level_cm = level;
            rep.soil_moist = soil;
            rep.temp_c = temp;
            rep.accepted = accepted;
            rep.rejected = rejected;
            MsgReply(rcvid, EOK, &rep, sizeof rep);
            break;

        case MSG_REGISTER_EVENT:                              /* P3 wants alert pulses */
            if (!msg_check(&msg.h, sizeof(register_msg_t))) {
                MsgError(rcvid, EBADMSG);
                continue;
            }
            client_ev = msg.reg.ev;
            ev_rcvid = rcvid;
            ev_scoid = info.scoid;
            have_event = 1;
            g_alert_mode = msg.h.subtype <= ALERT_SYNC_TIMEOUT ? msg.h.subtype : ALERT_PULSE;
            if (g_alert_mode != ALERT_PULSE) {
                /* sync modes: attach to the client's alert channel so we can MsgSend to it */
                g_alert_coid = ConnectAttach(0, msg.reg.pid, msg.reg.chid, _NTO_SIDE_CHANNEL, 0);
                if (g_alert_coid == -1) {
                    perror("[broker] ConnectAttach to client alert channel");
                    g_alert_mode = ALERT_PULSE;
                }
            }
            MsgReply(rcvid, EOK, NULL, 0);
            printf("[broker] telemetry client registered for alerts, mode = %s\n",
                   alert_mode_name(g_alert_mode));
            break;

        default:
            MsgError(rcvid, ENOSYS);
            break;
        }
    }

    stats_print_header("ipc_security_broker", "-", duration);
    stats_print(&st_broker);
    printf("messages accepted %u, rejected %u\n", accepted, rejected);
    task_stats_t *list[] = { &st_broker };
    stats_write_csv("results/ipc_broker.csv", list, 1);

    name_detach(att, 0);
    return 0;
}
