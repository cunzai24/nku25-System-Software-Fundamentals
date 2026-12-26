#include <defs.h>
#include <list.h>
#include <proc.h>
#include <assert.h>
#include <default_sched.h>

//lab6 function3 2512322：Stride 调度，用斜堆维护 stride 最小的可运行进程。
// 单核：调用方负责关中断；当前运行进程由通用 schedule 在 pick_next 后 dequeue。
// BIG_STRIDE 取 0x7FFFFFFF，保证任意两进程 stride 之差可用带符号 32 位整数正确比较，
// 从而正确处理无符号 stride 累加后的回绕（溢出）问题。
#define BIG_STRIDE 0x7FFFFFFF

// 比较两个进程的 stride。返回 -1 表示 a 的 stride 更小（a 应排前），
// 0 表示相等，1 表示 a 更大。通过把无符号差按带符号解释来抵抗回绕。
static int
proc_stride_comp_f(void *a, void *b)
{
    struct proc_struct *p = le2proc(a, lab6_run_pool);
    struct proc_struct *q = le2proc(b, lab6_run_pool);
    int32_t c = (int32_t)(p->lab6_stride - q->lab6_stride);
    if (c > 0)
    {
        return 1;
    }
    else if (c == 0)
    {
        return 0;
    }
    else
    {
        return -1;
    }
}

static void
stride_init(struct run_queue *rq)
{
    list_init(&(rq->run_list));
    rq->lab6_run_pool = NULL;
    rq->proc_num = 0;
    rq->max_time_slice = MAX_TIME_SLICE;
}

static void
stride_enqueue(struct run_queue *rq, struct proc_struct *proc)
{
    assert(proc != idleproc);
    assert(proc->rq == NULL);
    // 时间片无效时按运行队列最大时间片补足，保留合法剩余时间片。
    if (proc->time_slice <= 0 || proc->time_slice > rq->max_time_slice)
    {
        proc->time_slice = rq->max_time_slice;
    }
    rq->lab6_run_pool = skew_heap_insert(rq->lab6_run_pool,
                                         &(proc->lab6_run_pool),
                                         proc_stride_comp_f);
    proc->rq = rq;
    rq->proc_num++;
}

static void
stride_dequeue(struct run_queue *rq, struct proc_struct *proc)
{
    assert(proc->rq == rq);
    assert(rq->proc_num > 0);
    rq->lab6_run_pool = skew_heap_remove(rq->lab6_run_pool,
                                         &(proc->lab6_run_pool),
                                         proc_stride_comp_f);
    proc->rq = NULL;
    rq->proc_num--;
}

static struct proc_struct *
stride_pick_next(struct run_queue *rq)
{
    struct proc_struct *p;
    if (rq->lab6_run_pool == NULL)
    {
        assert(rq->proc_num == 0);
        return NULL;
    }
    p = le2proc(rq->lab6_run_pool, lab6_run_pool);
    // 优先级为 0 时按 1 处理，避免除零；stride 累加步长 = BIG_STRIDE / 优先级。
    if (p->lab6_priority == 0)
    {
        p->lab6_priority = 1;
    }
    p->lab6_stride += BIG_STRIDE / p->lab6_priority;
    return p;
}

static void
stride_proc_tick(struct run_queue *rq, struct proc_struct *proc)
{
    (void)rq;
    if (proc->time_slice > 0)
    {
        proc->time_slice--;
    }
    if (proc->time_slice <= 0)
    {
        proc->time_slice = 0;
        proc->need_resched = 1;
    }
}

struct sched_class stride_sched_class = {
    .name = "stride_scheduler",
    .init = stride_init,
    .enqueue = stride_enqueue,
    .dequeue = stride_dequeue,
    .pick_next = stride_pick_next,
    .proc_tick = stride_proc_tick,
};
