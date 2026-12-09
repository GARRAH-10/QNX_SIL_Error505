# QNX SIL - Precision Irrigation

SCSE 3143 Ubiquitous Computing - QNX assignment
Group: Error_505 (Omar Qaid, Garrah Thabit, Omar Elnamla, Saleh Nabil)

Our project simulates a rice field irrigation controller on QNX (software in the loop, no real hardware).
We show two problems on the shared gate/pump data and how QNX fixes them:

- Race condition: irrigation_sched updates gate_pump_state without a lock, so some gate updates get lost.
- Priority inversion: telemetry_agg (low priority) holds the lock, the fault injector uses the CPU,
  and gate_ctrl (high priority) misses its 20 ms deadline.

In resolved mode we use one mutex with PTHREAD_PRIO_INHERIT for all writes, so both problems go away.

## Programs

- sensor_node: gate_ctrl, watchdog, level_sensor, field_env, irrigation_sched threads
- ipc_security_broker: message passing server (name_attach, MsgReceive, MsgReply), checks token and CRC32
- telemetry_genai_client: telemetry_agg, udp_bridge, fault_injector (CPU hog)

## How to build

Open the QNX SDP environment (qnxsdp-env.bat on Windows) then run:

    make

## How to run (on the QNX target, as root)

    sh run_demo.sh baseline
    sh run_demo.sh resolved

Each run takes about 30 seconds and prints a summary (worst response time, deadline misses, lost updates).
Logs, CSV files and the .kev trace files are saved in the results folder.
We opened the .kev files in the System Profiler to check the timing.
