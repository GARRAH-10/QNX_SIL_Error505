# QNX SIL - Precision Irrigation

SCSE 3143 Ubiquitous Computing - QNX SIL implementation code
Group: Error_505

Our project simulates a rice field irrigation controller on QNX (software in the loop, no real hardware).
We show two problems on the shared gate/pump data and how QNX fixes them:

- Race condition: irrigation_sched updates gate_pump_state without a lock, so some gate updates get lost.
- Priority inversion: telemetry_agg (low priority) holds the lock, the fault injector uses the CPU,
  and gate_ctrl (high priority) misses its 20 ms deadline.

In resolved mode we use one mutex with PTHREAD_PRIO_INHERIT for all writes, so both problems go away.

## Members and modules

| Member | Matric | Module |
|---|---|---|
| Garrah Thabit | A24CS4013 | level_sensor, field_env, irrigation_sched (src/sensor_node.c) |
| Omar Qaid | A24CS0027 | gate_ctrl, watchdog (src/sensor_node.c) |
| Omar Elnamla | A24CS0026 | src/ipc_security_broker.c |
| Saleh Nabil | A24CS0028 | src/telemetry_genai_client.c, deadlock experiment |

## Files

- src/: source code of the three programs, plus common.c and common.h
- Makefile: builds the three programs
- run_demo.sh: runs one experiment and records the kernel trace
- results/: console logs, CSV files and the .kev traces of our runs
- docs/: our notes on the QNX run, the gate_ctrl timing and the deadlock
- deadlock_experiment/: separate copy of the code with the deadlock alert modes

## How to build

Open the QNX SDP 8.0 environment (qnxsdp-env.bat on Windows) then run:

    make

## How to run (on the QNX target, as root)

    sh run_demo.sh baseline
    sh run_demo.sh resolved

Each run takes about 30 seconds. The .kev files open in the Momentics System Profiler.

## Our results (30 s runs)

| | baseline | resolved |
|---|---|---|
| gate_ctrl worst response (deadline 20 ms) | 41.13 ms | 9.52 ms |
| gate_ctrl deadline misses | 30 of 300 | 0 of 300 |
| lost gate updates | 30 of 330 | 0 of 330 |

These numbers are in results/console_baseline.txt and results/console_resolved.txt.

Note: the .kev traces and results are from our run on 9 December. The faulty reading check in level_sensor
was added after that run. We only checked it with gcc on the host, and it has not been run on QNX yet.

## Deadlock experiment

This part has not been built or run on QNX yet, so we do not report a result for it.
See deadlock_experiment/README.md.

## AI usage

The group used one generative-AI assistant, Claude (Anthropic), as a support tool, including when writing the code.
The group built the project, ran it on the QNX target, recorded the traces and compared the results.
