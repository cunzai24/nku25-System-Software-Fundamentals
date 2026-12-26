#include <ulib.h>
#include <stdio.h>

// 2512256：有限 CPU 工作量，避免 priority.c 的全局截止时间偏差。
// 默认长任务先创建；-DBENCH_SHORT_FIRST 可改成短任务先创建。
#define TASKS 3
#define INNER_WORK 5000000U

int main(void)
{
#ifdef BENCH_SHORT_FIRST
    const unsigned int work[TASKS] = {1, 2, 12};
#else
    const unsigned int work[TASKS] = {12, 1, 2};
#endif
    int pids[TASKS];
    unsigned int batch_start = gettime_msec();
    for (int i = 0; i < TASKS; i++)
    {
        // 父进程 fork 前的时间。包含创建开销，不宣称精确的首次入队时间。
        unsigned int submitted = gettime_msec();
        int pid = fork();
        if (pid < 0)
        {
            // 退出后 initproc 接管已创建的有限任务。
            panic("schedbench: fork failed at %d", i);
        }
        if (pid == 0)
        {
            unsigned int started = gettime_msec();
            lab6_setpriority(1); // 三种算法比较时所有任务等权
            volatile unsigned int value = 1;
            for (unsigned int unit = 0; unit < work[i]; unit++)
            {
                for (unsigned int j = 0; j < INNER_WORK; j++)
                {
                    value = value * 1664525U + 1013904223U;
                }
            }
            unsigned int finished = gettime_msec();
            // 输出放在计时结束后；算法可能导致多进程字符交错，解析器会拒绝缺行。
            cprintf("BENCH task=%d pid=%d work=%u submit=%u start=%u finish=%u response=%u turnaround=%u check=%u\n",
                    i, getpid(), work[i], submitted, started, finished,
                    started - submitted, finished - submitted, value);
            exit(0);
        }
        pids[i] = pid;
    }
    for (int i = 0; i < TASKS; i++)
    {
        int status = -1;
        assert(waitpid(pids[i], &status) == 0 && status == 0);
    }
    cprintf("BENCH DONE tasks=%d elapsed=%u\n", TASKS,
            gettime_msec() - batch_start);
    return 0;
}
