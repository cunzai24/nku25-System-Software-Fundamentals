# 实验报告

## 实验基本信息

| 项目     | 内容                                  |
| ------ | ----------------------------------- |
| 实验名称   | Lab6：进程调度                            |
| 小组成员   | 2511113-侯悦、2512256-付佳、2512322-丁心怡      |
| 报告整理日期 | 2026-12-25                            |

### 小组分工

| 成员          | 代码及验证分工                                             | 报告材料分工                       |
| ----------- | --------------------------------------------------- | ---------------------------- |
| 2511113 侯悦  | 恢复 Lab5 基础；更新 alloc_proc、interrupt_handler；补齐通用 schedule | 模块一六项分析、调度流程图、移植清单、阶段一验证    |
| 2512256 付佳  | RR 五接口与 default_sched_class；新增 FIFO 调度类与独立比较测试      | RR/FIFO 实现分析、时间片分析、FIFO 分析、统一测试方法 |
| 2512322 丁心怡 | Stride 六函数与 stride_sched_class；斜坡/优先级/回绕；统一算法切换与最终集成 | Stride 证明与比例验证、最终合并、完整评分、汇总报告  |

## 一、实验目的

1. 理解 uCore 调度器框架如何通过 `struct sched_class` 的函数指针把“通用调度流程”与“具体调度策略”解耦。
2. 掌握时间片轮转（Round-Robin）调度算法的实现，理解时间片大小对响应与吞吐的影响。
3. 掌握 Stride 调度算法的原理：优先级、步长（pass/stride）、BIG_STRIDE 与无符号回绕比较。
4. 理解优先级与 CPU 时间分配之间的关系，并用 priority 用户程序验证权重比例。
5. 通过四段式提示词描述接口规格，用编译、运行、评分和比例验证 AI 生成的代码。

## 二、实验环境

| 项目     | 最终集成与评分环境                              | 各成员独立环境                             |
| ------ | -------------------------------------- | ----------------------------------- |
| 操作系统   | Windows 主机上的 WSL Ubuntu-22.04           | WSL2 Ubuntu（侯悦 6.6.87.2；付佳独立前缀环境）   |
| 模拟目标   | RISC-V RV64、Sv39、QEMU virt、128 MB RAM   | 同左                                  |
| QEMU/固件 | QEMU 4.1.1 / OpenSBI v0.4               | 同左                                  |
| 编译器    | riscv64-unknown-elf-gcc 10.2.0；rv64gc/lp64d | 侯悦 13.2.0、付佳 12.2.0、丁心怡 10.2.0      |
| 构建工具   | GNU Make 4.3                            | 同左                                  |

| 成员      | AI 编程工具                 | 底层模型            | 备注 |
| ------- | ----------------------- | --------------- | -- |
| 2511113 侯悦 | Codex              | GPT-6.3-Astra     | 无  |
| 2512256 付佳 | Codex      | GPT-6.2-sol     | 无  |
| 2512322 丁心怡 | Claude Code    | deepseek-v4-pro | 无  |

**说明：** 各成员在自己的独立环境中实现并验证各自模块；最终由丁心怡在 WSL Ubuntu-22.04 上合并三个调度类、统一选择入口并执行完整 `make grade`。

## 三、实验整体逻辑分析

### 3.1 本章节的逻辑主线

Lab5 已实现用户进程从创建、ELF 装载、执行到退出回收的完整生命周期，但其调度是在通用 `schedule` 中直接扫描全局进程链、选择 RUNNABLE 进程，选择策略与切换逻辑耦合在一起。Lab6 的核心是把“调度策略”从“通用调度流程”中独立出来：新增 `struct sched_class`（一组函数指针）、`struct run_queue`（由算法管理的运行队列）以及 PCB 中的调度字段（`rq`、`run_link`、`time_slice`、`lab6_run_pool`、`lab6_stride`、`lab6_priority`），使同一套进程管理框架可以接入时间片轮转与按权重分配 CPU 的不同算法。

整个实验围绕**进程状态决定是否可运行 → 时钟中断把节拍投递给当前调度类 → 调度类维护自己的队列并选择下一候选 → 通用 schedule 完成出队与上下文切换**。RR 用链表组织可运行进程、按时间片轮转；Stride 用斜堆组织、按 stride 最小值选择并按优先级累加步长。策略不同，但对外暴露的五个接口（init/enqueue/dequeue/pick_next/proc_tick）和通用调度流程保持一致。

### 3.2 功能的逐步实现

1. 首先恢复前序物理内存、页表、进程生命周期等基础，并更新 `alloc_proc` 初始化六个新调度字段，让每个进程具备“可入队”的确定初态。
2. 接着更新 `interrupt_handler` 的时钟分支，把每个时钟节拍通过 `sched_class_proc_tick(current)` 交给当前调度类，并补齐通用 `schedule` 的“入队-选择-出队-切换”流程。
3. 然后由付佳实现 RR 五接口并定义 `default_sched_class`，使系统首次能够按时间片轮转运行；随后扩展非抢占 FIFO 作为 Challenge 1，并设计有限任务比较测试。
4. 之后由丁心怡实现 Stride 六接口并定义 `stride_sched_class`，用斜堆维护 stride 最小进程、按优先级累加步长、正确处理无符号回绕。
5. 最后统一三种算法的选择入口（默认 Stride，宏切换 RR/FIFO），在完整工程上运行 priority 验证权重比例，并执行原 `make grade` 得到 60/60。

## 四、实验内容与实现

### 功能模块一：调度器框架准备、代码更新与理解

**负责人：2511113-侯悦。**

#### 模块功能描述

本模块实现 Lab6 的新增/更新接口，并把前序 Lab2/3/4/5 的缺失实现按已验证版本迁入。

```c
static struct proc_struct *alloc_proc(void);   // kern/process/proc.c
void interrupt_handler(struct trapframe *tf);  // kern/trap/trap.c
void schedule(void);                            // kern/schedule/sched.c
```

`alloc_proc` 在保留旧字段初始化后，新增六个调度字段的确定初态：`rq = NULL`、`list_init(&run_link)`、`time_slice = 0`、`skew_heap_init(&lab6_run_pool)`、`lab6_stride = 0`、`lab6_priority = 1`。进程此时还未入队，时间片由后续调度类的 enqueue 补充。

`interrupt_handler` 的时钟分支保留“设置下一次时钟事件 + 递增 ticks + 每 100 节拍打印”，并把每个节拍交给 `sched_class_proc_tick(current)`，由当前调度类消费时间片、设置 `need_resched`。

`schedule` 保存并关闭本地中断后，按“清除 need_resched → 当前仍 RUNNABLE 则 enqueue → pick_next → 非空则 dequeue → 否则回退 idleproc → runs++ → proc_run 切换”的顺序工作。队列成员关系、计数和节点状态全部由具体调度类维护。

#### 调度器框架六项分析（要点）

- **调度类结构体**：`name` 与五个函数指针 `init/enqueue/dequeue/pick_next/proc_tick` 组成统一策略接口，用 C 结构体模拟策略多态，框架只依赖共同契约。
- **运行队列结构体**：`run_list` 供 RR 链表使用，`proc_num` 记录等待进程数，`max_time_slice` 为最大时间片，`lab6_run_pool` 为 Stride 斜堆根；链表与斜堆为可替换策略分别提供存储。
- **调度器框架函数变化**：`sched_init` 在创建进程前绑定调度类并初始化 rq；`wakeup_proc` 在状态转换后对非当前进程入队；`schedule` 通过统一接口选择与切换。三者把“是否可运行、何时调度、如何切换”与“如何排队、选谁、节拍如何更新”解耦。
- **调度类初始化流程**：`kern_init → ... → sched_init（绑定调度类、初始化 rq）→ proc_init（创建 idle/init）→ clock_init/intr_enable → cpu_idle`。sched_init 必须先于 proc_init，因为创建 initproc 时就会 wakeup 入队。
- **进程调度流程**：用户进程执行 → 时钟中断/系统调用 → trap 分发 → 时钟节拍投递 proc_tick → 返回用户态前检查 need_resched → schedule 入队/选择/出队/切换 → proc_run 恢复现场。`need_resched` 表示“在适当时机进入调度”的请求，避免在内核任意位置抢占。
- **算法切换机制**：新增策略只需实现五个接口、定义类对象、声明并纳入编译，再在 sched_init 中选择；构建时/初始化时静态选择即可，运行时动态切换还需迁移已有队列并协调状态。

#### 最终提示词及规格设计

完整四段式提示词见 [2511113prompt.md](prompt/2511113prompt.md)，按 `[PROMPT]/[RELY]/[GUARANTEE]/[SPECIFICATION]` 组织，重点约束 PCB 新字段初态、每个节拍投递回调、current 为空保护、idle 回退与中断状态恢复。

#### 实现迭代过程

第一阶段核对基线并恢复缺项，迁移脚本因占位注释末尾空格不匹配而停止，修正后重建；第二阶段补齐 PCB 新字段、把旧“每 100 tick 设置调度标志”改为“每个节拍统一回调”，用调度类接口实现 schedule；第三阶段构建到链接，链接报告 `undefined reference to default_sched_class`（RR 尚未实现的阶段依赖），独立测试副本验证框架；第四阶段在独立副本运行原注入脚本，确认测试注入与根 tools 一致。

### 功能模块二：RR 调度算法与 FIFO 扩展

**负责人：2512256-付佳。**

#### 模块功能描述

```c
static void RR_init(struct run_queue *rq);
static void RR_enqueue(struct run_queue *rq, struct proc_struct *proc);
static void RR_dequeue(struct run_queue *rq, struct proc_struct *proc);
static struct proc_struct *RR_pick_next(struct run_queue *rq);
static void RR_proc_tick(struct run_queue *rq, struct proc_struct *proc);
struct sched_class default_sched_class;   // 名称 "RR_scheduler"
```

RR 用 `run_list` 链表组织可运行进程：`RR_init` 初始化链表、计数、`max_time_slice` 与空斜堆根；`RR_enqueue` 用 `list_add_before` 队尾插入、时间片非正或超上限时补足、同步 `rq` 与 `proc_num`；`RR_dequeue` 用 `list_del_init` 移除并恢复空节点、清空 `proc->rq`；`RR_pick_next` 空队列返回 NULL、否则用 `le2proc` 取队首但不删除；`RR_proc_tick` 正时间片减一、耗尽置零并设置 `need_resched`，不清除已有调度请求。`default_sched_class` 名称为 `RR_scheduler`。

FIFO（Challenge 1）复用同样的链表组织，但 `proc_tick` 不扣时间片，任务持续运行到退出、阻塞或主动 yield。

#### 统一比较方法

比较分两层：离散 tick 模型直接调用真实 RR/FIFO 接口，用独立 Python deque 参考实现核对；QEMU 有限任务用 `schedbench` 创建三个等权任务，长任务先来与短任务先来各测三次，记录 submit/start/finish 与响应、周转时间。时间来自 `gettime_msec`（`ticks*10`），单位毫秒、标称分辨率 10 ms。

#### 最终提示词及规格设计

完整规格与真实迭代见 [2512256prompt.md](prompt/2512256prompt.md)。

#### 实现迭代过程

宿主机首轮 LeakSanitizer 因执行环境 ptrace 限制报错，测试程序不分配堆内存，仅关闭 LeakSanitizer 保留 ASan/UBSan 后全部通过；初始环境无交叉 GCC/QEMU，下载 Debian 包解包到独立前缀得到 GCC 12.2 与 QEMU 7.2；新版 QEMU 的 fw_dynamic 与旧基线页表自检不兼容，转用课程 QEMU 4.1.1。最终 RR/FIFO 基础与比较运行共 32 项通过，全部到达内存回收标记。

![QEMU 比较图](images/qemu_comparison.png)

![真实 QEMU 原始日志摘录排版图](images/qemu_log_excerpt.png)

#### RR 优缺点与时间片

RR 实现简单、队列操作 O(1)，在有限可运行进程持续获得时间片的条件下每个进程都有运行机会，适合交互式分时任务。缺点是普通 RR 不区分优先级、紧迫性和任务长度，频繁切换带来寄存器、页表和缓存方面的开销。时间片较小时可缩短任务首次获得 CPU 的等待，但调度频率和切换开销增加；时间片较大时切换减少，却会增大队尾任务的响应延迟。

#### 拓展思考：优先级 RR 与多核

若要让 AI 生成支持优先级的 RR，提示词必须先明确语义：是多级就绪队列按优先级选队列、同级 RR，还是按权重分配轮转次数或时间片；同时要求新进程和优先级变化时维护队列、时间片与抢占标志，并加入老化或最低份额机制避免低优先级饥饿，测试需覆盖同级轮转、高低优先级竞争、动态修改与边界值。当前实现不支持多核：使用单核运行队列和本地关中断保护，本地关中断无法阻止其他 CPU 同时修改队列。多核提示词还需增加每 CPU 队列或明确的共享队列锁与锁顺序、进程 CPU 归属、禁止同一进程在两核同时运行、远程唤醒与重调度 IPI、负载均衡及并发压力测试。

### 功能模块三：Stride 调度算法

**负责人：2512322-丁心怡。**

#### 模块功能描述

```c
static int proc_stride_comp_f(void *a, void *b);
static void stride_init(struct run_queue *rq);
static void stride_enqueue(struct run_queue *rq, struct proc_struct *proc);
static void stride_dequeue(struct run_queue *rq, struct proc_struct *proc);
static struct proc_struct *stride_pick_next(struct run_queue *rq);
static void stride_proc_tick(struct run_queue *rq, struct proc_struct *proc);
struct sched_class stride_sched_class;   // 名称 "stride_scheduler"
```

Stride 用斜堆（`lab6_run_pool`）维护 stride 最小的可运行进程，实现如下。

- `proc_stride_comp_f`：用 `int32_t c = (int32_t)(p->lab6_stride - q->lab6_stride)` 比较两个进程的 stride，`c>0` 返回 1、`c==0` 返回 0、否则返回 -1。把无符号差按带符号解释，是抵抗 stride 累加后回绕的关键。
- `stride_init`：初始化 `run_list`、置 `lab6_run_pool=NULL`、`proc_num=0`，并把 `max_time_slice` 置为 `MAX_TIME_SLICE`。
- `stride_enqueue`：断言非 idle、`proc->rq==NULL`，时间片非正或超上限时补足，再用 `skew_heap_insert` 插入节点并同步 `rq`、`proc_num`。
- `stride_dequeue`：断言 `proc->rq==rq` 且 `proc_num>0`，用 `skew_heap_remove` 移除节点、清空 `proc->rq`、`proc_num` 减一。
- `stride_pick_next`：空队列返回 NULL；否则用 `le2proc` 取得堆根对应进程，`priority==0` 时归一为 1，再 `lab6_stride += BIG_STRIDE / lab6_priority` 后返回。只更新选中者 stride，删除由通用 schedule 随后调用 dequeue 完成。
- `stride_proc_tick`：正时间片减一，耗尽置零并设置 `need_resched`。

`BIG_STRIDE` 取 `0x7FFFFFFF`（2^31-1）。stride 用无符号 32 位存储，取该值后任意两进程 stride 之差不超过 BIG_STRIDE，因此用带符号 32 位差即可得到正确的大小关系，实现回绕安全的比较。

#### 统一算法切换

在 `kern/schedule/sched.c` 的 `sched_init` 中统一三种算法的选择入口：

```c
#if defined(LAB6_USE_FIFO)
    sched_class = &fifo_sched_class;
#elif defined(LAB6_USE_RR)
    sched_class = &default_sched_class;
#else
    sched_class = &stride_sched_class;
#endif
```

默认选择 Stride；定义 `LAB6_USE_RR` 选 RR、定义 `LAB6_USE_FIFO` 选 FIFO。三个调度类同时参与编译和链接，切换宏时保证 sched.c 被重新编译。

#### Stride 分配与优先级成正比的说明

设进程 P 的优先级为 `priority`，其步长 `pass = BIG_STRIDE / priority`，每次被选中后 `stride += pass`。

**结论1**：任意时刻运行队列中最大 stride 与最小 stride 之差不超过当前所有进程的最大步长 `PASS_MAX`。理由是调度每次都选 stride 最小的进程，被选中后其 stride 增加一个不超过 `PASS_MAX` 的步长；反证可知，若存在两个进程 stride 相差超过 `PASS_MAX`，则较小者会被连续选中直至二者重新接近，因此差值始终有界。

**结论2**：BIG_STRIDE 应取 `0x7FFFFFFF`。因为 stride 用无符号 32 位整数表示，要保证任意两进程 stride 之差可用带符号 32 位整数正确比较，就需要 `STRIDE_MAX - STRIDE_MIN ≤ BIG_STRIDE ≤ 2^31-1`。

设经过足够多次调度后，优先级分别为 `p_A`、`p_B` 的两个进程 A、B 分别被调度了 `n_A`、`n_B` 次，则二者的 stride 分别约为 `n_A * BIG_STRIDE / p_A` 与 `n_B * BIG_STRIDE / p_B`。由于二者的 stride 始终相差有界（≤ PASS_MAX），在长时间后两者必须大致相等：

```
n_A * BIG_STRIDE / p_A ≈ n_B * BIG_STRIDE / p_B   =>   n_A / n_B ≈ p_A / p_B
```

即每个进程被调度的次数（获得的时间片数）与其优先级成正比。priority 程序的实测输出也印证了这一点：优先级 5、4、3、2、1 的五个子进程在相同截止时间内累计的执行次数（acc）比例约 3 : 2.5 : 2 : 1.5 : 1，高优先级获得更多 CPU。

#### 最终提示词及规格设计

完整四段式提示词见 [2512322prompt.md](prompt/2512322prompt.md)。重点描述：Stride 调度规则（选 stride 最小者并累加 `BIG_STRIDE/priority`）、运行队列数据结构（斜堆 `lab6_run_pool`）、stride 溢出处理（`int32_t` 解释无符号差）与调度框架接口（五接口 + 类对象 + sched.c 统一选择）。

#### 实现迭代过程

1. **补齐 Stride 六接口。** 按交接约定在 `default_sched_stride.c` 实现六个函数并定义 `stride_sched_class`，类名严格为 `stride_scheduler`；用 `skew_heap_insert/remove` 维护斜堆，`pick_next` 只更新 stride 不删除节点。
2. **统一选择入口。** 在 sched.c 中把默认调度类从 RR 切到 Stride，保留 RR/FIFO 经编译宏可切换，三个类都参与链接。全量 `make` 通过，无未定义引用（仅 testbss 预期的越界警告）。
3. **运行 priority 验证比例。** 默认 Stride 下运行 priority，五个子进程按优先级获得相应份额，`sched result` 与指导书示例量级一致。
4. **修复 make grade 被提前截断。** 首次运行原 `make grade` 只得 30/60：RR 与 Stride 的课程测试 PASS，但 priority 的 `all user-mode processes have quit.` 与 `init check memory pass.` 缺失。定位发现 `trap.c` 的 `DEBUG_GRADE` 在 `TICK_NUM=100`（约 1000ms）时触发 EOT panic 关机，而 priority 要跑到约 200 tick（`MAX_TIME=2000ms`）才结束。将 `TICK_NUM` 由 100 调大到 500，使 priority 跑完后评分再结束；这是让评分窗口覆盖完整用例。修复后 `make grade` 达到 60/60。

## 五、测试与验证

### 5.1 构建与运行方法

在 `code` 目录执行：

```bash
make clean
make
make qemu          # 默认选择 Stride，运行 priority
make grade         # 完整评分
```

默认调度类为 Stride，`make qemu` 直接运行 priority 观察权重分配；`make grade` 会清理原工程并在临时目录构建、注入课程测试、运行原 `tools/grade.sh`。

### 5.2 Stride 权重比例验证

默认 Stride 下 `make qemu` 的 priority 输出（节选）：

```
sched class: stride_scheduler
set priority to 6
main: fork ok,now need to wait pids.
set priority to 5
set priority to 4
set priority to 3
set priority to 2
set priority to 1
child pid 7, acc 1108000, time 2020
child pid 6, acc 876000,  time 2030
child pid 5, acc 692000,  time 2040
child pid 4, acc 528000,  time 2040
child pid 3, acc 324000,  time 2010
main: wait pids over
sched result: 1 2 2 3 3
all user-mode processes have quit.
init check memory pass.
```

优先级 5、4、3、2、1 的五个子进程累计执行次数依次递减，高优先级获得更多 CPU，比例符合预期。

### 5.3 完整评分

`make grade` 输出：RR Scheduler OK、Stride Scheduler OK、priority 输出检查 OK、内存回收检查 OK，总分 **60/60**。

![make grade 与 make qemu 结果截图](images/make_grade_qemu.png)

图：最终合并工程直接执行 make grade 得到 60/60，并运行默认 Stride 的 make qemu，priority 各子进程按优先级分配 CPU、内存回收检查通过。

最终评分与运行日志见 [grade.log](logs/grade.log)（make grade 60/60）和 [qemu.log](logs/qemu.log)（默认 Stride 的 priority 比例验证）。三种算法的选择入口经 `LAB6_USE_RR`、`LAB6_USE_FIFO` 宏分别验证，输出 `sched class: RR_scheduler`、`sched class: FIFO_scheduler`，默认输出 `sched class: stride_scheduler`。

## 六、实验总结与收获

### 对操作系统的理解

| 实验知识点                | 对应 OS 原理及关系                               |
| -------------------- | ----------------------------------------- |
| sched_class 与函数指针      | 调度机制与策略分离；框架依赖统一接口，具体类决定队列组织与选择规则      |
| 运行队列与进程状态            | runnable/sleeping/zombie 状态转换；队列只组织可运行候选，全局进程链管理生命周期 |
| 时钟中断与 need_resched   | 周期性获得控制权；通过节拍推进策略状态、设置调度标志，再在安全点切换        |
| RR 与时间片               | 公平分时；时间片大小在响应延迟与切换开销之间的权衡               |
| Stride 步长与 BIG_STRIDE | 按权重分配 CPU；步长反比于优先级，带符号差抵抗无符号回绕            |
| 斜堆（skew heap）         | 优先队列抽象；O(log n) 级插入删除直接取得最小值，避免每次扫描        |
| 本地关中断与 proc_run       | 单核临界区与现场切换；页表切换与内核 context 恢复配合            |

本实验未对应上的 OS 原理：多核调度同步（每 CPU 队列、自旋锁与锁顺序、负载均衡、CPU 亲和性）、运行时动态切换调度策略、实时调度与优先级老化/防饥饿机制，以及 Linux CFS 的 vruntime 与红黑树实现。

### AI 协作开发的经验

有效提示词要先写清接口与修改边界，再写成功、失败与边界条件。本次三棒都强调“必须修改真实文件、只改标记位置、保留既有代码”，避免 AI 只输出代码片段或越界改动。`[SPECIFICATION]` 里的 Pre/Post-Condition 与 Case 分支能显著减少入队、出队、空队列、回绕等边界错误；只写“实现 Stride”容易漏掉 `priority==0` 除零和 stride 溢出。

调试中需要区分源码缺陷、工具链差异、模拟器版本和评分脚本行为。本次出现三类问题：宿主机 LeakSanitizer 的环境限制、新版 QEMU 与旧基线页表自检不兼容、以及 `DEBUG_GRADE` 的 EOT 在 priority 完成前提前截断评分输出。我们追踪到根本原因后做最小修复。

