#!/bin/sh
# run_demo.sh - runs one complete SIL experiment on the QNX target
# Group Error_505
#
#   sh run_demo.sh baseline        hazards ON
#   sh run_demo.sh resolved        QNX fixes ON
#   sh run_demo.sh baseline 30     optional duration in seconds (default 30)
#
# Output:
#   results/console_<mode>.txt      everything printed on screen
#   results/*_<mode>.csv            per-job response times
#   results/trace_<mode>.kev        kernel trace for the System Profiler

MODE=${1:-baseline}
DUR=${2:-30}

if [ "$MODE" != "baseline" ] && [ "$MODE" != "resolved" ]; then
    echo "usage: sh run_demo.sh baseline|resolved [seconds]"
    exit 1
fi

cd "$(dirname "$0")"
mkdir -p results
LOG=results/console_$MODE.txt

{
echo "===================================================="
echo " Group Error_505 - QNX SIL run, mode = $MODE, $DUR s"
echo " $(date)"
echo "===================================================="

# 1. kernel trace for the whole run (+ start-up margin)
tracelogger -n 0 -s $((DUR + 6)) -f results/trace_$MODE.kev &
TRACE_PID=$!
sleep 1

# 2. the three processes
./ipc_security_broker --duration=$((DUR + 8)) &
BROKER_PID=$!
sleep 1
./sensor_node --mode=$MODE --duration=$DUR &
SENSOR_PID=$!
sleep 1
./telemetry_genai_client --inject=all

# 3. wait for everything to finish
wait $SENSOR_PID
wait $BROKER_PID
wait $TRACE_PID 2>/dev/null
mv -f results/ipc_broker.csv results/ipc_broker_$MODE.csv 2>/dev/null

echo ""
echo "Done. Files in results/:"
ls -l results
} 2>&1 | tee $LOG
