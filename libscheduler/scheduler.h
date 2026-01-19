#pragma once
#include <stdio.h>
#include <stdlib.h>
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include <stdarg.h>
#include <string.h>
#include <math.h>
#include <limits.h>
#include <pthread.h>
#include "api.h"


// Declare your own data structures and functions here...

// Waiting macros
#define WAIT_WHILE(pred, cv, mtx) do { \
    while ((pred)) { \
        pthread_cond_wait((cv), (mtx)); \
    } \
} while (0)

#define WAIT_UNTIL(pred, cv, mtx) do { \
    while (!(pred)) { \
        pthread_cond_wait((cv), (mtx)); \
    } \
} while (0)

int  ceil_tick(float t);

// thread
typedef enum {
    TD_NEW = 0,
    TD_READY,
    TD_RUNNING,
    TD_TERMINATED
} td_state_t;

#define MLFQ_LEVELS 5

typedef struct {
    int            tid;

    // CPU
    int            arrival_tick;

    // IO
    int            io_arrival_tick;

    // sync
    int            has_registered;
    int            ever_ready;
    td_state_t     state;
    pthread_cond_t cond;
    int            wake;

    // Scheduling attributes
    int            rem;

    // MLFQ
    int            mlfq_level;
    int            slice_left;
} tcb_t;


// queue
typedef struct {
    int *buf;
    int  cap;
    int  head;
    int  tail;
    int  size;
} queue_t;


// globals

// lock & conditions
extern pthread_mutex_t lock;

extern pthread_cond_t  cv_ready;
extern pthread_cond_t  cv_io;
extern pthread_cond_t  cv_tick;
extern pthread_cond_t  cv_bootstrap;

// Scheduler state
extern enum sch_type policy;
extern int           thread_count;
extern int           t_time;
extern int           cpu_owner;

// tcb
extern tcb_t         *tcb;

// queues
extern queue_t        queue;
extern queue_t        mlfq[MLFQ_LEVELS];
extern queue_t        io_q;

extern int            io_busy_until;

// Instant window
extern int            inst_tick;
extern int            inst_pending;
extern int            inst_v_done;

// sync
extern int            boot_waiting;
extern int            boot_released;

// semaphores
extern queue_t        sem_q[MAX_NUM_SEM];
extern queue_t        sem_tok[MAX_NUM_SEM];


// ring queue
void queue_init(queue_t *q, int cap);
void queue_destroy(queue_t *q);
void queue_push(queue_t *q, int v);
int  queue_pop(queue_t *q);
int  queue_front(queue_t *q);
int  queue_empty(queue_t *q);
void queue_remove_at(queue_t *q, int idx);
typedef int (*queue_better_fn)(int a, int b);
int  queue_pop_best(queue_t *q, queue_better_fn better);

// CPU queues
int  ready_pop_fcfs(queue_t *q);
int  ready_peek_srtf(queue_t *q);
int  ready_pop_srtf(queue_t *q);

// IO queue
void io_bring_best_to_front(queue_t *q);

// MLFQ helpers (condensed)
int  mlfq_has_any(void);
int  mlfq_ready_now(void);
int  mlfq_next_arrival_tick(void);
void mlfq_push(int tid, int level);
int  mlfq_pop(void);
int  mlfq_ready_above(int level);
