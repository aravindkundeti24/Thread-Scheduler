#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "api.h"
#include "scheduler.h"

// Implement init/finish APIs here..

// Mutexes and Condition Variables
pthread_mutex_t lock;

pthread_cond_t cv_ready;
pthread_cond_t cv_io;
pthread_cond_t cv_tick;
pthread_cond_t cv_bootstrap;

// Scheduler state
enum sch_type   policy           = SCH_FCFS;
int             thread_count     = 0;
int             t_time           = 0;
int             cpu_owner        = -1;


// bootstrap state
int             boot_waiting     = 0;
int             boot_released    = 0;

// Instruction handling
int             inst_tick        = -1;
int             inst_pending     = 0;
int             inst_v_done      = 1;

// IO time
int             io_busy_until    = 0;

// tcb
tcb_t          *tcb              = NULL;

// Queue
queue_t         queue;
queue_t         mlfq[MLFQ_LEVELS];
queue_t         io_q;
queue_t         sem_q[MAX_NUM_SEM];
queue_t         sem_tok[MAX_NUM_SEM];


static inline void reset_tcb(tcb_t *p, int tid)
{
    memset(p, 0, sizeof(*p));
    p->tid = tid;

    p->arrival_tick    = 0; 
    p->io_arrival_tick = 0;     

    p->state           = TD_NEW;
    p->wake            = -1;
    p->rem             = 0;

    p->mlfq_level      = 0;
    p->slice_left      = 0;

    if (pthread_cond_init(&p->cond, NULL) != 0) {
        perror("cond_init");
        exit(EXIT_FAILURE);
    }
}


// scheduler initialization
void init_scheduler(enum sch_type type, int thread_count_param)
{
    // globals
    policy           = type;
    thread_count     = thread_count_param;

    t_time           = 0;
    cpu_owner        = -1;

    io_busy_until    = 0;
    inst_tick        = -1;
    inst_v_done      = 1;
    inst_pending     = 0;

    boot_waiting     = thread_count;
    boot_released    = 0;

    // Init all locks & conditions
    if (pthread_mutex_init(&lock, NULL) != 0) {
        perror("mutex_init");
        exit(EXIT_FAILURE);
    }

    if (pthread_cond_init(&cv_ready, NULL) != 0) {
        perror("cond_init");
        exit(EXIT_FAILURE);
    }

    if (pthread_cond_init(&cv_io, NULL) != 0) {
        perror("cond_init");
        exit(EXIT_FAILURE);
    }

    if (pthread_cond_init(&cv_tick, NULL) != 0) {
        perror("cond_init");
        exit(EXIT_FAILURE);
    }

    if (pthread_cond_init(&cv_bootstrap, NULL) != 0) {
        perror("cond_init");
        exit(EXIT_FAILURE);
    }

    if (tcb != NULL) {
        free(tcb);
        tcb = NULL;
    }

    tcb = (tcb_t *)malloc((size_t)thread_count * sizeof(*tcb));
    if (!tcb) {
        perror("malloc");
        exit(EXIT_FAILURE);
    }

    for (int i = 0; i < thread_count; i++) {
        reset_tcb(&tcb[i], i);
        tcb[i].has_registered = 0;
        tcb[i].ever_ready     = 0;
    }

    queue_init(&queue, thread_count * 2);

    for (int l = 0; l < MLFQ_LEVELS; ++l) {
        queue_init(&mlfq[l], thread_count * 2);
    }

    queue_init(&io_q, thread_count * 2);

    for (int s = 0; s < MAX_NUM_SEM; s++) {
        queue_init(&sem_q[s],   thread_count * 2);
        queue_init(&sem_tok[s], thread_count * 2);
    }
}

// schedule completion
void finish_scheduler(void)
{
    if (tcb != NULL) {
        for (int i = 0; i < thread_count; i++) {
            pthread_cond_destroy(&tcb[i].cond);
        }

        free(tcb);
        tcb = NULL;
    }

    // Destroy
    queue_destroy(&queue);

    for (int l = 0; l < MLFQ_LEVELS; ++l) {
        queue_destroy(&mlfq[l]);
    }

    queue_destroy(&io_q);

    for (int s = 0; s < MAX_NUM_SEM; s++) {
        queue_destroy(&sem_q[s]);
        queue_destroy(&sem_tok[s]);
    }

    pthread_cond_destroy(&cv_ready);
    pthread_cond_destroy(&cv_io);
    pthread_cond_destroy(&cv_tick);
    pthread_cond_destroy(&cv_bootstrap);
    pthread_mutex_destroy(&lock);
}
