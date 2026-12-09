# QNX SIL Precision Irrigation Controller

**SCSE 3143 Ubiquitous Computing: Real-Time Concurrency Programming with QNX RTOS**
Group Error_505: Omar Qaid (A24CS0027), Garrah Thabit (A24CS4013), Omar Elnamla (A24CS0026), Saleh Nabil (A24CS0028)
Lecturer: Dr. Dayang Norhayati

## Overview

This project is a software-in-the-loop (SIL) model of an IoT precision-irrigation controller for paddy fields, running on the QNX Neutrino RTOS virtual target. Three QNX processes share a gate and pump state structure (`gate_pump_state`) and communicate through QNX message passing.

The system reproduces two interacting concurrency hazards and then resolves them with QNX mechanisms:

| Hazard | Baseline mode | Resolved mode |
|---|---|---|
| Race condition | `irrigation_sched` performs an unprotected read-modify-write on `gate_pump_state`. Updates made by `gate_ctrl` are lost. | All writes are serialised by one process-shared mutex. |
| Priority inversion | The lock is a binary semaphore with no owner. While `telemetry_agg` (priority 20) holds it, `fault_injector` (priority 40) pre-empts it, and `gate_ctrl` (priority 60) misses its 20 ms deadline. | The mutex is created with `PTHREAD_PRIO_INHERIT`. The holder is boosted to priority 60 and releases the lock within the deadline. |

## Architecture

| Process | Thread | Policy / priority | Period (ms) | Deadline (ms) |
|---|---|---|---|---|
| P1 `sensor_node` | `gate_ctrl` | FIFO 60 | 100 | 20 |
| | `watchdog` | FIFO 55 | 500 | 500 |
| | `level_sensor` | FIFO 50 | 100 | 100 |
| | `field_env` | FIFO 40 | 1000 | 1000 |
| | `irrigation_sched` | FIFO 35 | 1000 | 1000 |
| P2 `ipc_security_broker` | receive loop | FIFO 45 | event-driven | 50 |
| P3 `telemetry_genai_client` | `fault_injector` | FIFO 40 | 1000 | n/a |
| | `telemetry_agg` | FIFO 20 | 1000 | 1000 |
| | `alert_listener` | FIFO 15 | event-driven | n/a |
| | `udp_bridge` | FIFO 10 | 2000 | 2000 |

How the processes work together:

- **Shared memory:** `gate_pump_state` lives in a POSIX shared-memory object (`shm_open` / `mmap`).
- **IPC:**
  - The broker registers a name with `name_attach()`, and clients connect with `name_open()` and `MsgSend()`.
  - Every message carries an authentication token and a CRC32 of its payload. The broker rejects bad messages with `MsgError(EBADMSG)`.
  - On a rejection, the broker notifies P3 with a registered pulse (`MsgRegisterEvent` / `MsgDeliverEvent`).
  - `_PULSE_CODE_DISCONNECT` is handled to release client connections.
- **Scheduling:**
  - All threads use `SCHED_FIFO`.
  - All threads are pinned to CPU 0 with `ThreadCtl(_NTO_TCTL_RUNMASK)`, so the run behaves like a single-core controller.
- **Release times:** releases are absolute (`clock_nanosleep(TIMER_ABSTIME)`) from a common time origin. The phases are set so that both hazards occur in every 1 s frame (worst-case phasing).
- **Timing evidence:**
  - Response time is measured from the nominal release to completion with `CLOCK_MONOTONIC`.
  - Execution time is measured with `ClockCycles()`.
  - Kernel events are captured with `tracelogger` for analysis in the System Profiler.

## Repository layout

```
src/common.h                  priorities, timing parameters, shared-memory and message formats
src/common.c                  timing, calibrated CPU load, statistics, CRC32, lock helpers
src/sensor_node.c             P1: gate control and sensor threads
src/ipc_security_broker.c     P2: message-passing security broker
src/telemetry_genai_client.c  P3: telemetry, UDP bridge, fault injector
Makefile                      builds the three executables with qcc
run_demo.sh                   runs one complete experiment with kernel tracing
results/                      console logs, per-job CSV files and .kev traces
```

## Build

1. Load the QNX SDP environment:
   - Windows: `qnxsdp-env.bat`
   - Linux: `source qnxsdp-env.sh`
2. Build:

```
make                  # x86_64 virtual target
make ARCH=aarch64le   # ARM target
```

## Run

Copy the three executables and `run_demo.sh` to the QNX target, then run as root:

```
sh run_demo.sh baseline     # hazards enabled
sh run_demo.sh resolved     # QNX resolution enabled
```

Each run lasts 30 s by default; pass a second argument to change it. Each process prints a summary table with this information for every task:

- jobs
- worst and average response time
- worst execution time
- deadline misses

`sensor_node` also reports the number of lost gate updates.

The outputs are written to `results/`:

| File | Content |
|---|---|
| `console_<mode>.txt` | full console output |
| `sensor_node_<mode>.csv`, `telemetry_<mode>.csv`, `ipc_broker_<mode>.csv` | per-job records |
| `trace_<mode>.kev` | kernel event trace, opened in the Momentics System Profiler |

## Command-line options

| Program | Option | Meaning |
|---|---|---|
| `sensor_node` | `--mode=baseline\|resolved` | selects the hazard or resolution configuration |
| | `--duration=N` | run length in seconds |
| `telemetry_genai_client` | `--inject=cpu\|all\|none` | `cpu`: CPU hog; `all`: CPU hog plus a tampered message every 5 s |
| | `--host=IP --port=N` | UDP telemetry destination (default 10.0.2.2:5005) |
| `ipc_security_broker` | `--duration=N` | broker lifetime in seconds |
