# Deadlock experiment

When the broker rejects a bad message it alerts the telemetry client. The client then asks the broker
for its counters. There are three ways to send the alert:

- sync: the broker uses MsgSend to its own client. The client sends back to the broker, so both wait
  for each other (deadlock).
- sync-timeout: same design, but the broker stops waiting after 200 ms (TimerTimeout).
- pulse: the broker uses MsgDeliverEvent, which does not block, so there is no circular wait. This is the fix.

Build with `make` in this folder, then on the QNX target as root:

    sh run_deadlock.sh sync
    sh run_deadlock.sh sync-timeout
    sh run_deadlock.sh pulse

Status: not built or run on QNX yet. The output will be saved in results/.
