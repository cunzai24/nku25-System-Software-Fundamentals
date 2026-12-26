#include <defs.h>
#include <list.h>
#include <proc.h>
#include <assert.h>
#include <fifo_sched.h>

// Lab6 Challenge 1 2512256：FIFO/FCFS，时钟不抢占，退出/阻塞/yield 可调度。
static void
FIFO_init(struct run_queue *rq)
{
    list_init(&rq->run_list);
    rq->proc_num = 0;
    rq->max_time_slice = MAX_TIME_SLICE;
    rq->lab6_run_pool = NULL;
}

static void
FIFO_enqueue(struct run_queue *rq, struct proc_struct *proc)
{
    assert(proc != idleproc);
    assert(proc->rq == NULL && list_empty(&proc->run_link));
    list_add_before(&rq->run_list, &proc->run_link);
    proc->rq = rq;
    rq->proc_num++;
}

static void
FIFO_dequeue(struct run_queue *rq, struct proc_struct *proc)
{
    assert(proc->rq == rq && !list_empty(&proc->run_link));
    assert(rq->proc_num > 0);
    list_del_init(&proc->run_link);
    proc->rq = NULL;
    rq->proc_num--;
}

static struct proc_struct *
FIFO_pick_next(struct run_queue *rq)
{
    if (list_empty(&rq->run_list))
    {
        assert(rq->proc_num == 0);
        return NULL;
    }
    return le2proc(list_next(&rq->run_list), run_link);
}

static void
FIFO_proc_tick(struct run_queue *rq, struct proc_struct *proc)
{
    // 不能清除已有的 need_resched，否则会吞掉 yield 等调度请求。
    // 不扣时间片，也不主动设置 need_resched；时钟中断本身仍正常运行。
    (void)rq;
    (void)proc;
}

struct sched_class fifo_sched_class = {
    .name = "FIFO_scheduler",
    .init = FIFO_init,
    .enqueue = FIFO_enqueue,
    .dequeue = FIFO_dequeue,
    .pick_next = FIFO_pick_next,
    .proc_tick = FIFO_proc_tick,
};
