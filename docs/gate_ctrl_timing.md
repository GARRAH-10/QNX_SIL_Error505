# Gate Controller Timing

In baseline mode, the gate_ctrl task sometimes takes longer than its 20 ms deadline.

The main reason is priority inversion when tasks compete for shared resources.

The baseline uses a binary semaphore without priority inheritance, and irrigation_sched also writes without a lock.

This causes delays and synchronization problems when multiple tasks access the shared gate data.

In resolved mode, a mutex with PTHREAD_PRIO_INHERIT is used to manage access to the shared data.

Priority inheritance helps prevent the high-priority gate_ctrl task from waiting too long for lower-priority tasks.

The worst response time improved from 41.13 ms in baseline to 9.52 ms in resolved mode.

As a result, deadline misses decreased from 30 to 0 out of 300 jobs.
