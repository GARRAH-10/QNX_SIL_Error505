# Running the code on QNX (Omar Elnamla, A24CS0026)

**Target.** We ran it on a QNX 8.0 x86_64 virtual target (hostname `error505`, 2 CPUs). There is no real hardware, this is software in the loop.

**Build.** On the host, load the SDP environment (`qnxsdp-env.bat`) and run `make`. This builds the three programs for x86_64: `ipc_security_broker`, `sensor_node` and `telemetry_genai_client`.

**Run.** On the target, as root: `sh run_demo.sh baseline`, then `sh run_demo.sh resolved`. Each run is 30 s. The script starts `tracelogger` first, then the broker, then `sensor_node`, then the telemetry client. The broker starts before the other two because they connect to it by name (`irrig_broker`).

**Settings.** All our threads are pinned to CPU 0, so the priorities really compete on one core. The broker runs at priority 45 for 38 s, a bit longer than the sensors, so it is still there when they finish.

**Broker result.** In both runs the broker accepted 330 messages and rejected all 6 tampered ones (bad token or CRC32). Its worst response was 1.18 ms in baseline and 0.11 ms in resolved, and the deadline is 50 ms.

**Problems we saw.**
- The scripts need LF line endings to run on QNX, so we added `.gitattributes` to stop Windows changing them to CRLF.
- The three programs print to the same console log, so some lines in `console_baseline.txt` are cut or mixed. For exact numbers use the CSV files.
- The CPU speed calibration changed between programs on the virtual target (349 to 536 loops per microsecond), so the measured times may not be exactly the same on every run.
