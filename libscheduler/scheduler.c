#include "scheduler.h"

// Scheduler implementation
// Implement your own functions here...

int ceil_tick(float t)
{
    return (int)ceilf(t - 1e-6f);
}

// FCFS helpers

static inline int fcfs_better_cpu(int a, int b)
{
    int at = tcb[a].arrival_tick;
    int bt = tcb[b].arrival_tick;

    if (at != bt) return at < bt;
    return a < b;
}

static inline int fcfs_better_io(int a, int b)
{
    int at = tcb[a].io_arrival_tick;
    int bt = tcb[b].io_arrival_tick;

    if (at != bt) return at < bt;
    return a < b;
}

// queue

static void queue_grow(queue_t *q)
{
    int new_cap = q->cap ? q->cap * 2 : 4;
    int *nbuf = (int *)malloc((size_t)new_cap * sizeof *nbuf);
    if (!nbuf) {
        perror("malloc");
        exit(EXIT_FAILURE);
    }

    for (int i = 0; i < q->size; i++) {
        nbuf[i] = q->buf[(q->head + i) % q->cap];
    }

    free(q->buf);
    q->buf  = nbuf;
    q->cap  = new_cap;
    q->head = 0;
    q->tail = q->size;
}

void queue_init(queue_t *q, int cap)
{
    if (cap < 4) cap = 4;
    q->buf = (int *)malloc((size_t)cap * sizeof *q->buf);
    if (!q->buf) {
        perror("malloc");
        exit(EXIT_FAILURE);
    }
    q->cap  = cap;
    q->head = 0;
    q->tail = 0;
    q->size = 0;
}

void queue_destroy(queue_t *q)
{
    free(q->buf);
    q->buf  = NULL;
    q->cap  = 0;
    q->head = 0;
    q->tail = 0;
    q->size = 0;
}

void queue_push(queue_t *q, int v)
{
    if (q->size == q->cap) {
        queue_grow(q);
    }
    q->buf[q->tail] = v;
    q->tail         = (q->tail + 1) % q->cap;
    q->size++;
}

int queue_pop(queue_t *q)
{
    int v   = q->buf[q->head];
    q->head = (q->head + 1) % q->cap;
    q->size--;
    return v;
}

int queue_front(queue_t *q)
{
    return q->size ? q->buf[q->head] : -1;
}

int queue_empty(queue_t *q)
{
    return q->size == 0;
}

void queue_remove_at(queue_t *q, int idx)
{
    if (q->size == 0) return;

    idx = (idx % q->cap + q->cap) % q->cap;
    int pos = idx - q->head;
    if (pos < 0) pos += q->cap;

    for (int i = 0; i < q->size - 1 - pos; i++) {
        int from = (q->head + pos + 1 + i) % q->cap;
        int to   = (q->head + pos + i) % q->cap;
        q->buf[to] = q->buf[from];
    }

    q->size--;
    q->tail = (q->head + q->size) % q->cap;
}

int queue_pop_best(queue_t *q, queue_better_fn better)
{
    if (q->size == 0) return -1;

    int best_idx = q->head;
    int best     = q->buf[q->head];

    for (int i = 1; i < q->size; i++) {
        int idx = (q->head + i) % q->cap;
        int v   = q->buf[idx];
        if (better(v, best)) { best_idx = idx; best = v; }
    }

    int tmp          = q->buf[q->head];
    q->buf[q->head]  = q->buf[best_idx];
    q->buf[best_idx] = tmp;

    return queue_pop(q);
}

//CPU Helpers

int ready_pop_fcfs(queue_t *q)
{
    return queue_pop_best(q, fcfs_better_cpu);
}

//SRTF Helpers
static inline int srtf_better_arrived(int a, int b) {
    int ra = tcb[a].rem, rb = tcb[b].rem;
    if (ra != rb) return ra < rb;
    return a < b;
}

int ready_peek_srtf(queue_t *q) {
    if (q->size == 0) return -1;
    int best = -1;
    for (int i = 0; i < q->size; ++i) {
        int v = q->buf[(q->head + i) % q->cap];
        if (tcb[v].arrival_tick > t_time) continue;
        if (best == -1 || srtf_better_arrived(v, best)) best = v;
    }
    return best;
}

int ready_pop_srtf(queue_t *q) {
    if (q->size == 0) return -1;
    int best_idx = -1, best = -1;
    for (int i = 0; i < q->size; ++i) {
        int idx = (q->head + i) % q->cap;
        int v   = q->buf[idx];
        if (tcb[v].arrival_tick > t_time) continue;
        if (best == -1 || srtf_better_arrived(v, best)) { best = v; best_idx = idx; }
    }
    if (best_idx == -1) return -1;
    int tmp = q->buf[q->head]; q->buf[q->head] = q->buf[best_idx]; q->buf[best_idx] = tmp;
    return queue_pop(q);
}

// IO helpers

void io_bring_best_to_front(queue_t *q)
{
    if (q->size <= 1) return;

    int best_idx = q->head, best_tid = q->buf[q->head];
    for (int i = 1; i < q->size; i++) {
        int idx = (q->head + i) % q->cap;
        int v   = q->buf[idx];
        if (fcfs_better_io(v, best_tid)) { best_idx = idx; best_tid = v; }
    }
    int tmp          = q->buf[q->head];
    q->buf[q->head]  = q->buf[best_idx];
    q->buf[best_idx] = tmp;
}

// MLFQ helpers

static int mlfq_first_nonempty_level(void)
{
    for (int l = 0; l < MLFQ_LEVELS; ++l)
        if (!queue_empty(&mlfq[l])) return l;
    return -1;
}

int mlfq_has_any(void)
{
    return mlfq_first_nonempty_level() != -1;
}

int mlfq_next_arrival_tick(void)
{
    int earliest = INT_MAX;
    for (int l = 0; l < MLFQ_LEVELS; ++l) {
        queue_t *q = &mlfq[l];
        for (int i = 0; i < q->size; ++i) {
            int v = q->buf[(q->head + i) % q->cap];
            if (tcb[v].arrival_tick < earliest) earliest = tcb[v].arrival_tick;
        }
    }
    return earliest;
}

static int mlfq_ready_in_range(int start_level, int end_level_excl)
{
    if (start_level < 0) start_level = 0;
    if (end_level_excl > MLFQ_LEVELS) end_level_excl = MLFQ_LEVELS;

    for (int l = start_level; l < end_level_excl; ++l) {
        queue_t *q = &mlfq[l];
        for (int i = 0; i < q->size; ++i) {
            int v = q->buf[(q->head + i) % q->cap];
            if (tcb[v].arrival_tick <= t_time) return 1;
        }
    }
    return 0;
}

int mlfq_ready_now(void)
{
    return mlfq_ready_in_range(0, MLFQ_LEVELS);
}

int mlfq_ready_above(int level)
{
    if (level < 0) level = 0;
    return mlfq_ready_in_range(0, level);
}

void mlfq_push(int tid, int level)
{
    if (level < 0) level = 0;
    if (level >= MLFQ_LEVELS) level = MLFQ_LEVELS - 1;

    tcb[tid].mlfq_level = level;
    queue_push(&mlfq[level], tid);
}

int mlfq_pop(void)
{
    int l = mlfq_first_nonempty_level();
    if (l == -1) return -1;
    return queue_pop_best(&mlfq[l], fcfs_better_cpu);
}
