# Deadlock notes (Saleh Nabil, A24CS0028)

**How the deadlock happens.** When the broker rejects a tampered message, it has to tell the telemetry client. In `sync` mode it does this with `MsgSend` to the client's alert listener. `MsgSend` blocks until the client replies, so the broker is now REPLY-blocked. The alert listener then needs the broker's counters, so it does `MsgSend` back to the broker. The broker is not in `MsgReceive`, so the listener is SEND-blocked. Now the broker waits for the listener and the listener waits for the broker. This is a circular wait on messages, and neither one can continue.

**What it looks like.** `level_sensor`, `field_env` and `telemetry_agg` also block, because they all send to the broker. `gate_ctrl` and the watchdog do not use the broker, so they keep running, and the watchdog prints "level_sensor heart-beat stalled". QNX does not report this deadlock itself.

**Why the mutex does not help.** `PTHREAD_PRIO_INHERIT` only boosts the owner of a lock that is running. Here nobody owns a lock, every thread in the cycle is blocked, and there is nobody to boost.

**How the pulse fixes it.** In `pulse` mode (the default) the broker alerts the client with `MsgDeliverEvent`. This sends a pulse and does not block, so the broker goes straight back to `MsgReceive`. The listener can then `MsgSend` to the broker and get its reply. This follows the QNX send-hierarchy: clients send up to the broker, and the broker only answers. There is no cycle.

**Second option.** In `sync-timeout` mode the broker uses `TimerTimeout` (200 ms) before `MsgSend`. This breaks the deadlock, but the broker stalls for about 200 ms, so the pulse is better.

**Honest limit.** We designed this deadlock and checked the code, but we have not run `run_deadlock.sh` on the QNX target yet, so I have no measured numbers or `pidin` output to show. I will add them to this file after the run.
