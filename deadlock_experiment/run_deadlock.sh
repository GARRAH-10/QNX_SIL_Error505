#!/bin/sh
# run_deadlock.sh - third concurrency problem: circular MsgSend DEADLOCK (paper 4)
# Group Error_505
#
#   sh run_deadlock.sh sync            broker and client MsgSend to each other -> DEADLOCK
#   sh run_deadlock.sh sync-timeout    same design, broker bounds its wait     -> detected + broken
#   sh run_deadlock.sh pulse           broker alerts with a pulse (send-hierarchy) -> no deadlock (the fix)
#   sh run_deadlock.sh sync 30         optional duration in seconds (default 20)
#
# sensor_node always runs in "resolved" mode here, so the race and the priority inversion
# are already fixed. Whatever happens is the deadlock alone.
#
# Output:
#   results/console_deadlock_<alert>.txt   everything printed on screen
#   results/pidin_deadlock_<alert>.txt     thread states when the run hangs (SEND / REPLY)
#   results/*_deadlock_<alert>.csv         per-job response times (only if the run finishes)
#   results/trace_deadlock_<alert>.kev     kernel trace for the System Profiler

ALERT=${1:-sync}
DUR=${2:-20}

case "$ALERT" in
    sync|sync-timeout|pulse) ;;
    *) echo "usage: sh run_deadlock.sh sync|sync-timeout|pulse [seconds]"; exit 1 ;;
esac

cd "$(dirname "$0")"
mkdir -p results
LOG=results/console_deadlock_$ALERT.txt

# The programs name their CSV files after the mode ("resolved"). Put any earlier
# resolved-run results aside so this experiment cannot overwrite them.
for f in sensor_node_resolved telemetry_resolved; do
    [ -f results/$f.csv ] && mv -f results/$f.csv results/$f.csv.keep
done

{
echo "===================================================="
echo " Group Error_505 - DEADLOCK experiment, alert = $ALERT, $DUR s"
echo " $(date)"
echo "===================================================="

# 1. kernel trace for the whole run (+ margin)
tracelogger -n 0 -s $((DUR + 6)) -f results/trace_deadlock_$ALERT.kev &
TRACE_PID=$!
sleep 1

# 2. the three processes (same start-up order as run_demo.sh)
./ipc_security_broker --duration=$((DUR + 8)) &
BROKER_PID=$!
sleep 1
./sensor_node --mode=resolved --duration=$DUR &
SENSOR_PID=$!
sleep 1
# --inject=all: the fault injector sends a tampered message at about +4.5 s,
# the broker rejects it and raises the alert (that is what starts the deadlock)
./telemetry_genai_client --inject=all --alert=$ALERT &
TELEM_PID=$!

# 3. a healthy run ends by itself about DUR + 5 s after sensor_node started
T=0
while [ $T -lt $((DUR + 10)) ] && kill -0 $SENSOR_PID 2>/dev/null; do
    sleep 1
    T=$((T + 1))
done

if kill -0 $SENSOR_PID 2>/dev/null; then
    echo ""
    echo "*** sensor_node is still running $T s after it started: the system is HUNG = DEADLOCK ***"
    echo "*** thread states (SEND / REPLY = blocked on message passing, 'Blocked' column = who) ***"
    pidin > results/pidin_deadlock_$ALERT.txt
    pidin | grep -E "SEND|REPLY|ipc_security|telemetry|sensor_node"
    echo "(full pidin output saved in results/pidin_deadlock_$ALERT.txt)"
    kill -9 $SENSOR_PID $BROKER_PID $TELEM_PID 2>/dev/null
    echo "processes killed"
else
    wait $SENSOR_PID
    wait $TELEM_PID
    wait $BROKER_PID
    echo ""
    echo "Run finished normally: no deadlock."
fi
wait $TRACE_PID 2>/dev/null

for f in sensor_node telemetry; do
    mv -f results/${f}_resolved.csv results/${f}_deadlock_$ALERT.csv 2>/dev/null
done
mv -f results/ipc_broker.csv results/ipc_broker_deadlock_$ALERT.csv 2>/dev/null

echo ""
echo "Done. Files in results/:"
ls -l results
} 2>&1 | tee $LOG

# give the earlier resolved-run files back their names
for f in sensor_node_resolved telemetry_resolved; do
    [ -f results/$f.csv.keep ] && mv -f results/$f.csv.keep results/$f.csv
done
