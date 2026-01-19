// Interface implementation
// Implement APIs here...

#include "api.h"
#include "scheduler.h"

#define READY_CHANGED() pthread_cond_broadcast(&cv_ready)

//helpers
static inline int any_ready_now(void)
{
    if (policy == SCH_MLFQ) {
        return mlfq_ready_now();
    }
    if (queue_empty(&queue)) return 0;

    // FCFS/SRTF: scan for any arrived
    for (int i = 0; i < queue.size; ++i) {
        int v = queue.buf[(queue.head + i) % queue.cap];
        if (tcb[v].arrival_tick <= t_time) return 1;
    }
    return 0;
}

static inline int next_ready_arrival_tick(void)
{
    int nxt = INT_MAX;
    if (policy == SCH_MLFQ) {
        int m = mlfq_next_arrival_tick();
        if (m < nxt) nxt = m;
    }
    else if (!queue_empty(&queue)) {
        for (int i = 0; i < queue.size; ++i) {
            int v = queue.buf[(queue.head + i) % queue.cap];
            int a = tcb[v].arrival_tick;
            if (a < nxt) nxt = a;
        }
    }
    return nxt;
}

static inline int settle_and_now_fn(int at) {
    if (t_time < at) t_time = at;
    if (inst_pending > 0 && inst_tick == t_time) {
        WAIT_WHILE(inst_pending > 0 && inst_tick == t_time, &cv_tick, &lock);
    }
    return t_time;
}

static inline int pop_next_tid(void) {
    if (policy == SCH_SRTF) return ready_pop_srtf(&queue);
    if (policy == SCH_MLFQ) return mlfq_pop();
    return ready_pop_fcfs(&queue);
}

static inline int schedule_locked_core_pick(void) {
    if (inst_pending > 0 && inst_tick == t_time) {
        WAIT_WHILE(inst_pending > 0 && inst_tick == t_time, &cv_tick, &lock);
    }

    if (cpu_owner != -1) return -1;

    if (!any_ready_now()) {
        int have_any = (policy == SCH_MLFQ) ? mlfq_has_any() : !queue_empty(&queue);
        if (!have_any) return -1;
        int nxt = next_ready_arrival_tick();
        if (nxt == INT_MAX) return -1;
        if (t_time < nxt) t_time = nxt;

        if (inst_pending > 0 && inst_tick == t_time) {
            WAIT_WHILE(inst_pending > 0 && inst_tick == t_time, &cv_tick, &lock);
        }

        if (!any_ready_now()) return -1;
    }

    int next_tid = pop_next_tid();
    if (next_tid == -1) return -1;

    if (t_time < tcb[next_tid].arrival_tick) t_time = tcb[next_tid].arrival_tick;

    cpu_owner = next_tid;
    tcb[next_tid].state = TD_RUNNING;
    pthread_cond_signal(&tcb[next_tid].cond);
    return next_tid;
}

static inline void schedule_if_idle_locked_blocking(void) {
    for (;;) {
        if (t_time == 0 && cpu_owner == -1 && !boot_released) {
            WAIT_WHILE(!boot_released, &cv_bootstrap, &lock);
        }

        if (inst_pending > 0 && inst_tick == t_time) {
            WAIT_WHILE(inst_pending > 0 && inst_tick == t_time, &cv_tick, &lock);
        }

        if (schedule_locked_core_pick() != -1) return;

        if (cpu_owner == -1 && !any_ready_now()) {
            int nxt_ready = next_ready_arrival_tick();
            if (nxt_ready != INT_MAX && t_time < nxt_ready) {
                t_time = nxt_ready;

                if (inst_pending > 0 && inst_tick == t_time) {
                    WAIT_WHILE(inst_pending > 0 && inst_tick == t_time, &cv_tick, &lock);
                }
                if (schedule_locked_core_pick() != -1) return;
            }
        }

        WAIT_WHILE(cpu_owner != -1 || !any_ready_now(), &cv_ready, &lock);
    }
}

//CPU burst
int cpu_me(float current_time, int tid, int remaining_time)
{
    const int at = ceil_tick(current_time);
    pthread_mutex_lock(&lock);

    if (!tcb[tid].has_registered) {
        tcb[tid].has_registered = 1;
        if (--boot_waiting == 0) {
            boot_released = 1;
            pthread_cond_broadcast(&cv_bootstrap);
        }
    }

    tcb[tid].rem = remaining_time;

    if (remaining_time == 0) {
        if (cpu_owner == tid) cpu_owner = -1;
        tcb[tid].state = TD_NEW;

        if (inst_pending > 0 && inst_tick == at) {
            pthread_cond_broadcast(&cv_tick);
            WAIT_WHILE(inst_pending > 0 && inst_tick == at, &cv_tick, &lock);
        }

        READY_CHANGED();
        (void)schedule_locked_core_pick();

        pthread_mutex_unlock(&lock);
        return at;
    }

    if (tcb[tid].state == TD_NEW) {
        const int arrival = at;
        tcb[tid].arrival_tick = arrival;
        tcb[tid].state        = TD_READY;

        if (policy == SCH_MLFQ) {
            tcb[tid].mlfq_level = 0;
            tcb[tid].slice_left = MLFQ_TIME_QUANTUM[0];
            mlfq_push(tid, 0);
        } else {
            queue_push(&queue, tid);
        }

        tcb[tid].ever_ready = 1;
        READY_CHANGED();
        (void)schedule_locked_core_pick();
    }

    // FCFS
    if (policy == SCH_FCFS) {
        if (cpu_owner == tid) {
            if (t_time < at) t_time = at;
            WAIT_WHILE(inst_pending > 0 && inst_tick == t_time, &cv_tick, &lock);
            t_time += 1;
            pthread_mutex_unlock(&lock);
            return t_time;
        }

        if (cpu_owner == -1) schedule_if_idle_locked_blocking();
        WAIT_UNTIL(cpu_owner == tid, &tcb[tid].cond, &lock);

        if (t_time < at) t_time = at;
        if (inst_pending > 0 && inst_tick == t_time) {
            WAIT_WHILE(inst_pending > 0 && inst_tick == t_time, &cv_tick, &lock);
        }
        t_time += 1;
        pthread_mutex_unlock(&lock);
        return t_time;
    }

    // SRTF
    if (policy == SCH_SRTF) {
        if (cpu_owner == tid) {
            const int now = settle_and_now_fn(at);
            const int best = ready_peek_srtf(&queue);
            if (best != -1) {
                const int best_start = tcb[best].arrival_tick;
                const int best_rem   = tcb[best].rem;
                const int my_rem     = tcb[tid].rem;

                const int better =
                    (best_start <= now) &&
                    (best_rem < my_rem);

                if (better) {
                    tcb[tid].state        = TD_READY;
                    tcb[tid].arrival_tick = now;
                    queue_push(&queue, tid);

                    cpu_owner = -1;
                    READY_CHANGED();

                    while (cpu_owner == -1) {
                        if (schedule_locked_core_pick() != -1) break;
                    }
                } else {
                    WAIT_WHILE(inst_pending > 0 && inst_tick == t_time, &cv_tick, &lock);
                    t_time += 1;
                    pthread_mutex_unlock(&lock);
                    return t_time;
                }
            } else {
                WAIT_WHILE(inst_pending > 0 && inst_tick == t_time, &cv_tick, &lock);
                t_time += 1;
                pthread_mutex_unlock(&lock);
                return t_time;
            }
        } else {
            if (cpu_owner == -1) {
                schedule_if_idle_locked_blocking();
            } else {
                const int now = settle_and_now_fn(at);

                const int owner     = cpu_owner;
                const int owner_rem = tcb[owner].rem;
                const int best      = ready_peek_srtf(&queue);
                if (best != -1) {
                    const int best_start = tcb[best].arrival_tick;
                    const int best_rem   = tcb[best].rem;

                    const int better =
                        (best_start <= now) &&
                        (best_rem < owner_rem);

                    if (better) {
                        tcb[owner].state        = TD_READY;
                        tcb[owner].arrival_tick = now;
                        queue_push(&queue, owner);
                        cpu_owner = -1;
                        READY_CHANGED();

                        while (cpu_owner == -1) {
                            if (schedule_locked_core_pick() != -1) break;
                        }
                    }
                }
            }
        }

        WAIT_UNTIL(cpu_owner == tid, &tcb[tid].cond, &lock);
        if (t_time < at) t_time = at;
        WAIT_WHILE(inst_pending > 0 && inst_tick == t_time, &cv_tick, &lock);
        t_time += 1;
        pthread_mutex_unlock(&lock);
        return t_time;
    }

    // MLFQ
    if (policy == SCH_MLFQ) {
        if (cpu_owner == tid) {
            if (t_time < at) t_time = at;

            const int lvl = tcb[tid].mlfq_level;

            if (mlfq_ready_above(lvl)) {
                tcb[tid].state        = TD_READY;
                tcb[tid].arrival_tick = t_time;
                mlfq_push(tid, lvl);
                cpu_owner = -1;
                READY_CHANGED();

                while (cpu_owner == -1) {
                    if (schedule_locked_core_pick() != -1) break;
                }
            } else {
                int cur = tcb[tid].mlfq_level;
                if (tcb[tid].slice_left <= 0) {
                    if (cur < 0) cur = 0;
                    if (cur >= MLFQ_LEVELS) cur = MLFQ_LEVELS - 1;
                    tcb[tid].slice_left = MLFQ_TIME_QUANTUM[cur];
                }

                WAIT_WHILE(inst_pending > 0 && inst_tick == t_time, &cv_tick, &lock);
                t_time += 1;

                if (tcb[tid].slice_left > 0) tcb[tid].slice_left -= 1;

                if (tcb[tid].slice_left == 0 && remaining_time > 1) {
                    int new_level = tcb[tid].mlfq_level + 1;
                    if (new_level >= MLFQ_LEVELS) new_level = MLFQ_LEVELS - 1;

                    tcb[tid].state        = TD_READY;
                    tcb[tid].arrival_tick = t_time;
                    tcb[tid].slice_left   = MLFQ_TIME_QUANTUM[new_level];
                    mlfq_push(tid, new_level);
                    cpu_owner = -1;
                    READY_CHANGED();

                    while (cpu_owner == -1) {
                        if (schedule_locked_core_pick() != -1) break;
                    }
                }

                pthread_mutex_unlock(&lock);
                return t_time;
            }
        } else {
            if (cpu_owner == -1) {
                schedule_if_idle_locked_blocking();
            } else {
                const int owner = cpu_owner;
                const int owner_level = tcb[owner].mlfq_level;
                if (mlfq_ready_above(owner_level)) {
                    tcb[owner].state        = TD_READY;
                    tcb[owner].arrival_tick = t_time;
                    mlfq_push(owner, owner_level);
                    cpu_owner = -1;
                    READY_CHANGED();

                    while (cpu_owner == -1) {
                        if (schedule_locked_core_pick() != -1) break;
                    }
                }
            }
        }

        WAIT_UNTIL(cpu_owner == tid, &tcb[tid].cond, &lock);
        if (t_time < at) t_time = at;
        WAIT_WHILE(inst_pending > 0 && inst_tick == t_time, &cv_tick, &lock);

        if (tcb[tid].slice_left <= 0) {
            int cur = tcb[tid].mlfq_level;
            if (cur < 0) cur = 0;
            if (cur >= MLFQ_LEVELS) cur = MLFQ_LEVELS - 1;
            tcb[tid].slice_left = MLFQ_TIME_QUANTUM[cur];
        }

        t_time += 1;
        pthread_mutex_unlock(&lock);
        return t_time;
    }

    if (cpu_owner == tid) {
        if (t_time < at) t_time = at;
        WAIT_WHILE(inst_pending > 0 && inst_tick == t_time, &cv_tick, &lock);
        t_time += 1;
        pthread_mutex_unlock(&lock);
        return t_time;
    }
    if (cpu_owner == -1) schedule_if_idle_locked_blocking();
    WAIT_UNTIL(cpu_owner == tid, &tcb[tid].cond, &lock);
    if (t_time < at) t_time = at;
    WAIT_WHILE(inst_pending > 0 && inst_tick == t_time, &cv_tick, &lock);
    t_time += 1;
    pthread_mutex_unlock(&lock);
    return t_time;
}

// IO
int io_me(float current_time, int tid, int duration)
{
    const int at = ceil_tick(current_time);
    pthread_mutex_lock(&lock);

    if (cpu_owner == tid) {
        cpu_owner = -1;
        READY_CHANGED();
    }

    if (inst_tick == at) {
        WAIT_WHILE(inst_pending > 0 && inst_tick == at, &cv_tick, &lock);
    }

    tcb[tid].io_arrival_tick = at;
    queue_push(&io_q, tid);
    io_bring_best_to_front(&io_q);

    while (!queue_empty(&io_q) && queue_front(&io_q) != tid) {
        pthread_cond_wait(&cv_io, &lock);
    }

    int start = io_busy_until;
    if (start < at) start = at;

    const int finish = start + duration;
    io_busy_until = finish;

    (void)queue_pop(&io_q);
    pthread_cond_broadcast(&cv_io);

    tcb[tid].arrival_tick = finish;
    tcb[tid].state        = TD_READY;

    if (policy == SCH_MLFQ) {
        tcb[tid].mlfq_level = 0;
        tcb[tid].slice_left = MLFQ_TIME_QUANTUM[0];
        mlfq_push(tid, 0);
    } else {
        queue_push(&queue, tid);
    }
    READY_CHANGED();

    (void)schedule_locked_core_pick();

    pthread_mutex_unlock(&lock);
    return finish;
}

// P (wait)
int P(float current_time, int tid, int sem_id)
{
    int at = ceil_tick(current_time);
    pthread_mutex_lock(&lock);

    if (cpu_owner == tid) {
        cpu_owner = -1;
        READY_CHANGED();
        (void)schedule_locked_core_pick();
    }

    if (!queue_empty(&sem_tok[sem_id])) {
        int tok_time = queue_pop(&sem_tok[sem_id]);
        int ret = (at >= tok_time) ? at : tok_time;
        tcb[tid].state = TD_NEW;

        inst_tick    = ret;
        inst_pending = 0;
        inst_v_done  = 1;
        pthread_cond_broadcast(&cv_tick);

        pthread_mutex_unlock(&lock);
        return ret;
    }

    tcb[tid].wake = -1;
    queue_push(&sem_q[sem_id], tid);
    WAIT_UNTIL(tcb[tid].wake != -1, &tcb[tid].cond, &lock);

    int ret = tcb[tid].wake;

    if (inst_tick == ret) {
        WAIT_WHILE(!inst_v_done, &cv_tick, &lock);
    }

    if (inst_tick == ret && inst_pending > 0) {
        inst_pending--;
        if (inst_pending == 0) pthread_cond_signal(&cv_tick);
    }

    tcb[tid].state = TD_NEW;
    READY_CHANGED();
    pthread_mutex_unlock(&lock);
    return ret;
}

// V (contiune)
int V(float current_time, int tid, int sem_id)
{
    (void)tid;
    int at = ceil_tick(current_time);
    pthread_mutex_lock(&lock);

    if (!queue_empty(&sem_q[sem_id])) {

        int best_idx = sem_q[sem_id].head;
        int best_tid = sem_q[sem_id].buf[best_idx];
        for (int i = 1; i < sem_q[sem_id].size; ++i) {
            int idx = (sem_q[sem_id].head + i) % sem_q[sem_id].cap;
            int v   = sem_q[sem_id].buf[idx];
            if (v < best_tid) { best_tid = v; best_idx = idx; }
        }
        queue_remove_at(&sem_q[sem_id], best_idx);

        inst_tick   = at;
        inst_v_done = 0;
        inst_pending++;

        tcb[best_tid].wake      = at;
        pthread_cond_signal(&tcb[best_tid].cond);

        pthread_cond_broadcast(&cv_ready);

        inst_v_done = 1;
        pthread_cond_broadcast(&cv_tick);

        READY_CHANGED();
    } else {
        queue_push(&sem_tok[sem_id], at);
    }

    pthread_mutex_unlock(&lock);
    return at;
}

//end
void end_me(int tid)
{
    pthread_mutex_lock(&lock);

    if (cpu_owner == tid) cpu_owner = -1;
    tcb[tid].state = TD_TERMINATED;

    READY_CHANGED();

    (void)schedule_locked_core_pick();

    pthread_mutex_unlock(&lock);
}
