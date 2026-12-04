# 实验报告

## 实验基本信息

| 项目     | 内容                                |
| ------ | --------------------------------- |
| 实验名称   | Lab5：用户程序                         |
| 小组成员   | 2512256-付佳、2512322-丁心怡、2511113-侯悦 |
| 报告整理日期 | 2026-12-04                        |

### 小组分工

| 成员          | 代码及验证分工                                          | 报告材料分工                     |
| ----------- | ------------------------------------------------ | -------------------------- |
| 2512256 付佳  | Lab4 调度/切换移植、首个用户进程装载、do_wait/do_exit            | 提供提示词及首次用户进程、等待退出的实现与修复记录  |
| 2512322 丁心怡 | trap/syscall、do_yield/do_kill、双重 GDB 分支          | 提供提示词、新版三终端调试记录，负责答辩演示     |
| 2511113 侯悦  | 内存基础、copy_range/dup_mmap/copy_mm/do_fork、最终联调和评分 | 汇总报告，整理内存与进程复制分析、评分及本机复核证据 |

## 一、实验目的

1. 理解从内核线程创建、ELF 装载到首次进入用户态的完整流程。
2. 理解用户态通过 ecall 请求内核服务、经 trapframe 保存和恢复上下文、最终由 sret 返回的机制。
3. 掌握进程复制中地址空间、VMA、物理页、内核栈、trapframe 和返回值之间的关系。
4. 理解退出、等待、让出和终止进程如何与资源回收、调度配合。
5. 通过四段式提示词描述接口与前后条件，用编译、运行、评分和双重 GDB 证据验证 AI 生成的代码。

## 二、实验环境

| 项目        | 集成与评分环境                                       | 双重 GDB 环境                            |
| --------- | --------------------------------------------- | ------------------------------------ |
| 系统        | Windows 主机上的 WSL Ubuntu                       | 另一台电脑上的 Linux/WSL 环境，终端用户名 lucky     |
| 模拟目标      | RISC-V RV64、Sv39、QEMU virt、128 MB RAM         | RISC-V virt、128 MB RAM               |
| QEMU / 固件 | QEMU 4.1.1 / OpenSBI v0.4                     | 截图路径为 qemu-4.1.1 构建目录 / OpenSBI v0.4 |
| 编译器       | riscv64-unknown-elf-gcc 13.2.0；rv64gc / lp64d | riscv64-unknown-elf-gcc 10.2.0       |
| GDB       | gdb-multiarch 15.1，由工程包装器调用                   | 截图显示 GNU GDB 12.1，分别用于客户机与宿主调试       |

| 成员      | AI 编程工具                   | 底层模型（按成员提供的信息）      | 备注         |
| ------- | ------------------------- | ------------------- | ---------- |
| 2512256 | ChatGPT Work 中的 Codex     | GPT 6.1 sol         | 无          |
| 2512322 | 命令行配置的 AI 工具              | DeepSeek-V4.1-Flash | 同时用于调试问题分析 |
| 2511113 | VS Code 中的 Claude Code 面板 | Deepseek-flash High | 无          |

## 三、实验整体逻辑分析

### 3.1 本章节的逻辑主线

Lab4 已能在内核中创建和调度线程，Lab5 在此基础上加入用户地址空间与用户态执行。整个流程是：启动内核并建立内存管理 → 创建内核线程 → 装入用户 ELF 并设置返回现场 → sret 进入用户态 → ecall 请求内核服务 → 创建、调度或回收进程 → 返回用户态或结束进程。

系统调用解决“用户态如何获得内核服务”，ELF 装载解决“第一个用户程序从哪里开始”，fork 解决“如何复制正在运行的用户进程”，exit/wait 解决“进程结束后由谁回收”。这四部分通过 trapframe、mm 和进程树连接起来。仅打印 hello 并不足以证明资源回收正确，只有子进程退出并被等待后，空闲页检查仍通过，才说明生命周期在本次用例中闭合。

### 3.2 功能的逐步实现

先从 Lab2/3/4 最终代码移植必要的物理页、页表、调度和切换实现，保留 Lab5 新增的父子关系字段和接口。接着建立系统调用入口与 U/S 双向 trap 返回；完成 init_main → user_main → kernel_execve → do_execve → load_icode 的装载链；再补齐 fork 的地址空间复制；最后联调 wait/exit、kill/yield、页表销毁与 SLOB 回收。

集成验证后固定 QEMU/GDB 默认入口，保证直接 make grade 能复现。双重 GDB 则把上述软件路径与 QEMU 模拟的异常、特权级切换联系起来。

## 四、实验内容与实现

### 4.1 功能模块一：用户态系统调用功能

**负责人：2512322-丁心怡。**

#### 模块功能描述

主要接口为 `exception_handler(struct trapframe *tf)`、`syscall(void)`，以及 `static int sys_exit/sys_fork/sys_wait/sys_exec/sys_yield/sys_kill/sys_getpid/sys_putc/sys_pgdir(uint64_t arg[])`。配套修改 trapentry.S 的上下文保存与恢复。

本工程不是 Linux 系统调用 ABI：a0 保存编号，a1— a5 保存参数，结果回写 a0。用户库将请求放入这些寄存器后执行 ecall；用户环境调用进入异常处理时，先将保存的 epc 增加 4，再调用内核 syscall 分发，保证返回后不会再次执行同一条 ecall。sys_getpid 返回 current->pid；其余包装把参数交给对应 do_* 接口。

trapframe 包含 32 个通用寄存器槽和 sstatus/sepc/stval/scause 四个槽。来自用户态时通过 sscratch 切换到内核栈；返回时按 SPP 区分 U/S，返回用户态需要把内核栈顶重新放入 sscratch。恢复 sp 必须在其他寄存器之后，最后执行 sret。

#### 最终提示词及规格设计

完整提示词见 [2512322prompt.md](prompt/2512322prompt.md)

核心规格是：合法编号调用对应处理函数，非法编号写回 -E_INVAL；错误不能导致越界访问分发表。前置条件是 current->tf 有效，后置条件是返回值写入保存现场且原有 trap 链保持可恢复。

#### 实现迭代过程

初步实现之后重点修复了寄存器宽度问题：不能先把 a0 截断为 int 再检查范围，否则高位非零的非法编号可能变成合法小编号。最终用 uintptr_t 检查后查表。用户库原先用 64 位 sd 写入 32 位 int 返回槽，存在破坏邻近栈内容的风险；改为 uintptr_t 接收，再转换成用户接口的 int。固定五个参数并为未使用参数补零，保持内核和用户库约定一致。最终系统调用相关用例随全量评分通过。

### 4.2 功能模块二：创建加载第一个用户进程功能

**负责人：2512256-付佳。**

#### 模块功能描述

```c
static struct proc_struct *alloc_proc(void);
int kernel_thread(int (*fn)(void *), void *arg, uint32_t clone_flags);
static int init_main(void *arg);
static int user_main(void *arg);
static int kernel_execve(const char *name, unsigned char *binary, size_t size);
int do_execve(const char *name, size_t len, unsigned char *binary, size_t size);
static int load_icode(unsigned char *binary, size_t size);
int do_wait(int pid, int *code_store);
```

alloc_proc 初始化状态、上下文、地址空间、退出码和父子兄弟关系。proc_init 建立 idleproc，由其创建 init_main，再由 init_main 创建 user_main。默认用户程序是 hello，用户 ELF 以链接进内核的方式提供，kernel_execve 通过 do_execve 装入后，把 sp 指向新 trapframe 并跳到 __trapret。

load_icode 检查 ELF、创建 mm 和页表、按 PT_LOAD 装载代码与数据，复制文件字节并清零 BSS，建立用户栈；最后设置用户入口 epc、sp 和状态位。第一次进入用户态也沿用 sret 路径，不能只调用 do_execve 而不切换到新现场。

do_execve 必须在销毁旧地址空间之前保存名称和用户提供的 ELF 数据。对用户地址先检查跨度、VMA 和实际页表读权限；检查失败不能破坏原 mm。旧地址空间已释放后若新装载失败，就不能返回原 PC。do_wait 负责等待指定子进程或任意子进程，检查退出码写回地址，在临界区内协调睡眠与唤醒，回收僵尸的 PCB 和内核栈。

#### 最终提示词及规格设计

完整提示词见 [2512256prompt.md](prompt/2512256prompt.md)。规格强调装载成功后入口可执行、用户栈可用、页表与返回现场匹配；资源不足时清理本次分配；输入检查失败时保留原地址空间。提示词把“装入程序”和“进入用户态”列为两个必须衔接的结果。

#### 实现迭代过程

阶段一移植时，旧 fork 基线只维护全局进程链，无法支持 Lab5 的 wait/exit，因此接入 set_links 维护父子关系。后续修订补上 exec 逐页实际可读检查和启动汇编过渡映射。构建曾在 fence.i 的指令集要求处报错，Makefile 显式声明 rv64gc/lp64d。成员早期的语法、模拟检查不等同于最终 QEMU 成功，最终运行结果使用集成阶段的真实截图。

![默认 hello 的装载、退出和内存回收](images/qemu_success.png)

图 1：用户直接执行 make qemu，打印 hello pass.、所有用户进程退出和 init check memory pass.，随后进入内核监视器。

### 4.3 功能模块三：复制用户进程功能

**负责人：2511113-侯悦。**

#### 模块功能描述

```c
int copy_range(pde_t *to, pde_t *from, uintptr_t start, uintptr_t end, bool share);
int dup_mmap(struct mm_struct *to, struct mm_struct *from);
static int copy_mm(uint32_t clone_flags, struct proc_struct *proc);
int do_fork(uint32_t clone_flags, uintptr_t stack, struct trapframe *tf);
```

do_fork 是入口，先检查进程数上限，创建 PCB 和内核栈，再调用 copy_mm 和 copy_thread，最后在临界区分配 PID、加入哈希与父子链，并使子进程可运行。建立失败时释放已经分配的栈和 PCB，不能让未初始化的进程进入调度队列。

copy_mm 区分三条路径：父 mm 为空时沿用内核线程行为；CLONE_VM 时共享同一个 mm 并增加引用；普通 fork 创建独立 mm 和根页表，持锁调用 dup_mmap。失败时释放已经建立的映射、页表和 mm，并配对解锁。

dup_mmap 复制每个 VMA 的起止范围和权限，先把新 VMA 插入目标 mm，再调用 copy_range(..., false)。这样中途失败时，统一清理可以通过目标 VMA 找到已安装的映射，避免部分成功资源游离于回收路径之外。

copy_range 对有效映射逐页处理：普通复制分配新物理页并 memcpy 整页，再建立映射；共享分支映射同一物理页并维护引用。缺失页表的区域跳过；页分配或映射失败及时返回，尚未登记的页面由本层释放，已登记页面由上层回收。普通 fork 使用非共享分支，不是 COW。

| 对象                | 普通 fork 后的关系          |
| ----------------- | --------------------- |
| 用户虚拟地址与 VMA 范围    | 对应区间相同，描述符为新对象        |
| 用户物理页             | 内容初始相同，但对应独立物理页       |
| mm 与页表            | 分别建立，内核公共映射遵循原框架      |
| PCB、内核栈、trapframe | 各自独立，不能共用栈上现场         |
| 用户返回值             | 父进程收到子 PID，子进程 a0 为 0 |

父子能够从同一段用户代码继续，是因为复制了现场；能够走不同分支，是因为 copy_thread 将子 trapframe 的 a0 设为 0，而父返回路径得到子 PID。用户虚拟地址相同不意味着共享数据页。

#### 最终提示词及规格设计

完整的一份综合提示词见 [2511113prompt.md](prompt/2511113prompt.md)。以 `[PROMPT] / [RELY] / [GUARANTEE] / [SPECIFICATION]` 描述内存基础、四个复制函数及必要集成修复。Pre-Condition 约束输入和调用状态；Post-Condition 约束复制结果和资源归属；Case 列出共享、独立复制及分配失败情况。

#### 实现迭代过程

1. **补齐基础依赖。** 从已在 WSL 的 Lab2/4 最终代码按函数恢复 first-fit 与页表操作。新增 print_pgdir 的真实遍历输出；修正打印遍历中误用返回值作为边界导致的循环问题。页表销毁需要检查整个子目录是否仍有有效项，不能因单个 VMA 结束就释放共享目录。
2. **完成四函数复制链。** 用资源归属约定组织部分成功的失败回滚，验证 exit、spin、forktest 和 pgdir。
3. **定位 forktest 收尾失败。** 用户进程已打印 forktest pass.，但 init_main 的空闲页断言失败。问题定位到 SLOB 扩展的小对象页未归还 PMM，而不只是用户页复制。修复完整空闲页的回收，同时区分“新页插入用于分配”和“对象释放触发回收”，保留原断言。
4. **修复 divzero 的工具链差异。** C 表达式 1/zero 的整数除零属于未定义行为，当前编译器没有生成预期的除法指令。用户程序改为 volatile 内联汇编实际执行 divw，结果传给原 cprintf，保留后续 panic；不是硬编码 -1，也没有修改评分期望。
5. **修复控制台和工具入口。** SBI 无输入返回 -1，但 cons_getc 的上层约定是 0，导致监视器反复打印 K>；将 -1 规范成 0。GDB 包装器解决缺少 riscv64-unknown-elf-gdb 的问题，并从评分临时工程加载自身 bin/kernel，最终直接 make grade 通过。

### 4.4 功能模块四：其余系统调用功能

**负责人：do_exit 为 2512256-付佳；do_yield/do_kill 为 2512322-丁心怡。**

```c
int do_exit(int error_code);
int do_yield(void);
int do_kill(int pid);
```

do_exit 在最后引用时释放用户地址空间，保存退出码并进入 PROC_ZOMBIE；唤醒等待父进程，将孤儿移交 initproc。当前进程不能释放自己正在使用的内核栈，因此 PCB 和内核栈留给 do_wait 回收。idleproc/initproc 不能被正常退出路径销毁。

do_yield 设置 need_resched，让调度在合适位置发生，不直接把当前现场丢弃。do_kill 设置目标 PF_EXITING，并在可中断等待时唤醒，使目标在安全检查点进入退出路径；这不同于调用者立即释放目标所有资源。

最终提示词分别复用 [2512256prompt.md](prompt/2512256prompt.md) 和 [2512322prompt.md](prompt/2512322prompt.md)。迭代中补充了 do_kill 对 idleproc 和 initproc 的保护。验证关注退出状态、父子关系、退出码和睡眠唤醒是否配套，最终 exit、spin、yield、badarg 均通过评分。

### 4.5 分支任务：双重 GDB 调试系统调用以及返回

**负责人及答辩演示：2512322-丁心怡；本机复核与报告汇总：2511113-侯悦。**

本节以 2512322 最新提交的三终端成功记录为主要证据，另用 2511113 在集成机器上完成的连续跟踪交叉验证。两个构建的地址不同，以下分别标明，不混用断点地址。完整记录见 [2512322 新版调试记录](logs/gdb_2512322_v2.txt)、[本机客户机日志](logs/gdb_local_manual_guest.log)和[本机宿主日志](logs/gdb_local_manual_host.log)。

#### 调试方法与操作顺序

终端 1 执行 `make debug`，以 `-s -S` 启动 QEMU。终端 2 执行 `make gdb`，加载内核符号并连接 QEMU 的远程调试端口，再用 `add-symbol-file obj/__user_hello.out` 加载用户程序符号。终端 3 用宿主 GDB 加载与运行进程匹配的 QEMU 调试符号，`attach` 当次 QEMU 的实际 PID。连接前设置 `set remotetimeout unlimited`。

客户机 GDB 观察 RISC-V 用户程序和 uCore，宿主 GDB 观察 QEMU 在宿主 CPU 上运行的实现。宿主断点暂停的是整个 QEMU，所以须先让宿主继续，再推进客户机；客户机等待宿主恢复不等于内核死锁。本机复核采用宿主 GDB 直接启动 QEMU 的方式，将 QEMU 输出和宿主 GDB 放在同一个终端，另开客户机 GDB；两终端与三终端都保留这两层调试。

选择会返回的 `getpid`，先反汇编定位 `ecall`，在执行它之前准备好内核 `syscall`、实际 `sret` 和用户返回地址断点，再交替推进两层 GDB。不能照抄其他构建的地址或固定执行两次 `si`。

![调试机器上的 QEMU 正常运行](images/gdb_terminal1.png)

图 2：2512322 的调试机器输出 `hello pass.` 和 `init check memory pass.`，编译器为 GCC 10.2.0。内核显示 710 KB；集成机器显示 614 KB。大小差异本身不能证明源码错误，两台机器的构建环境需分别记录。

#### 同一次 getpid 的客户机完整路径

![新版客户机 GDB 对同一次系统调用的连续跟踪](images/gdb_terminal2.png)

图 3：新版记录在执行 `ecall` 之前设置返回断点，并连续检查内核参数、`sret` 和用户返回值。关键数据如下。

| 检查位置       | 2512322 新版记录                                        | 对应含义                             |
| ---------- | --------------------------------------------------- | -------------------------------- |
| 用户调用前      | PC=`0x8000ba`，a0=`18`                               | 当前为 `ecall`，请求 SYS_getpid        |
| 内核 syscall | PID=`2`，cause=`8`，保存的 a0=`18`                       | 用户态环境调用，编号正确传入内核                 |
| 内核保存的返回地址  | epc=`8388798`，即 `0x8000be`                          | exception_handler 已将 ecall 地址加 4 |
| sret 前     | sepc=`0x8000be`，sstatus=`0x8000000000046020`，a0=`2` | SPP 位为 0，返回用户态，返回值等于当前 PID       |
| 返回用户程序     | PC=`0x8000be`，指令 `sd a0,56(sp)`，a0=`2`              | 已到 ecall 后的下一条指令，返回值保留           |

这些地址是用户虚拟地址。源码内联函数有时显示 `num=0`，不能把优化后的局部变量显示当成寄存器实值；本记录以调用前 a0、内核 trapframe 和返回后 a0 共同判断。

#### QEMU 对异常与 sret 的处理

![新版宿主 GDB 的异常处理、helper_sret 和特权级切换](images/gdb_terminal3.png)

图 4：宿主命中 `riscv_cpu_do_interrupt`，单步观察异常原因、委派判断、状态位更新、保存 `sepc` 和跳转 `stvec` 的路径，执行模式切换后 `env->priv=1`，即 S 态。随后在 `helper_sret` 命中断点，调用栈包含 `code_gen_buffer`、`cpu_tb_exec` 和 `cpu_exec`；返回前 `env->sepc=0x8000be`、`env->priv=1`，执行恢复逻辑后同一返回地址保持不变，`env->priv=0`，即 U 态。

本地 QEMU 4.1.1 源码中，`trans_ecall` 生成异常并结束当前翻译块；运行时异常处理根据来源特权级确定异常原因。在本实验委派到 S 态的情况下，QEMU 将异常 PC 保存到 sepc，设置 scause 和状态位，跳转到 stvec 对应入口。ecall 是用户态可执行的环境调用指令，通过同步异常请求内核服务。

uCore 的 exception_handler 将保存的 epc 增加 4，syscall 按 a0 分发，sys_getpid 返回 current->pid，并把结果写回 trapframe 的 a0。trap 返回路径恢复通用寄存器和 CSR。QEMU 的 `trans_sret` 生成 helper 调用，`helper_sret` 从 **sepc 取得返回 PC**，从状态寄存器的 SPP 位取得返回特权级并更新状态。因此返回 PC 不是从 mstatus 取得，也不是 sret 自动把 ecall 地址加 4。

###

#### TCG 与 Lab2 地址翻译的联系

TCG 将客户机指令译成中间操作，再生成可执行的宿主代码，翻译块可以缓存。运行一次指令不代表每次都重新调用翻译函数。图 4 的 `code_gen_buffer → helper_sret` 调用栈给出生成代码调用运行时 helper 的实测证据；`trans_ecall/trans_sret` 的翻译细节来自源码分析，本次没有声称在这两个翻译函数中实际命中过断点。

Lab2 的访存也通过动态翻译生成相应操作；运行时地址转换可命中软件 TLB，未命中等情形再进入 MMU helper 和页表遍历。TCG 翻译解决“客户机指令如何在宿主执行”，页表翻译解决“虚拟地址映射到哪里”，二者协同但不是同一过程。

#### 复现困难与修正

| 现象                             | 原因和处理                                                            |
| ------------------------------ | ---------------------------------------------------------------- |
| 固定两次 si 后错过 ecall              | 两台机器反汇编不同；先用 x/i 或 disassemble 确认指令，在实际 ecall 地址停住               |
| file 提示路径不存在                   | QEMU 构建目录不同；加载本机实际文件，不修改内核来迁就路径                                  |
| handle SIGPIPE 后显示 Broken pipe | 这是信号配置表中的说明文字；出现 (gdb) 表示命令完成，不是本次执行错误                           |
| 客户机 si 一直等待                    | 检查宿主是否已暂停整个 QEMU，协调两侧继续执行                                        |
| 简版指令与成功记录不一致                   | trapentrv.S 应改为 trapentry.S；返回阶段采用成功记录中的 helper_sret；补齐内核与用户返回断点 |
| 内核 current 在用户断点处不可读           | 进入内核 syscall 后再检查 current 和 trapframe                            |
| 优化后局部变量不可见                     | 结合寄存器、有效上下文和反汇编判断，必要时选择 helper_sret 等可观测位置                       |
| attach 后缺少 glibc 源码            | 缺少宿主系统库源码不等于 QEMU 源码或内核失效                                        |

正式答辩由 2512322 在其已验证环境演示用户 ecall、内核参数、QEMU 异常处理、helper_sret 及返回用户位置；其余单步细节和跨机器复核记录保存在本报告及附件中。

## 五、测试与验证

### 5.1 构建与运行方法

在 code 目录中执行：

```bash
chmod +x tools/gdb-riscv-wrapper
make clean
make -j2
make qemu
```

QEMU 启动后，图 1 显示内存自检、hello 与回收检查成功。退出 QEMU 使用 Ctrl+A，松开后按 X。只有一个 K> 后周期性出现 100 ticks 是正常时钟输出。

随后直接执行 `make grade`。Makefile 优先使用 HOME 下已验证的课程 QEMU；包装器优先选择 gdb-multiarch，设置 riscv:rv64 并加载当前工程 bin/kernel，参数和退出码完整透传。

![直接 make grade 的 130/130 结果](images/grade_130.png)

图 5：用户在最终合并工程直接运行 make grade，全部用例通过，总分 130/130。完整输出见 [评分日志](logs/grade.log)。

| 用例                                   | 检查结果 | 主要覆盖内容              |
| ------------------------------------ | ---- | ------------------- |
| badsegment、faultread、faultreadkernel | 均 OK | 非法访问与异常退出           |
| divzero                              | OK   | 真实 divw 测试及后续退出回收   |
| softint、hello、testbss                | 均 OK | 异常、首次用户程序、BSS 和越界测试 |
| pgdir                                | OK   | 页表打印调用及正常回收         |
| yield、badarg                         | 均 OK | 主动让出和参数检查           |
| exit、spin、forktest                   | 均 OK | 等待退出、终止及批量进程复制回收    |

专项原始记录保存在 [forktest](logs/forktest.log)、[divzero](logs/divzero.log)、[pgdir](logs/pgdir.log) 和 [默认 QEMU 运行日志](logs/qemu.log)。

### 5.2 最终代码一致性与调试证据

2026-12-04 对 `report/source_checksums.sha256` 列出的全部 97 个源码及工程文件逐一重新计算 SHA256：当前提交目录 code、WSL 集成工程及阶段三导出代码三者一致，清单也与提交目录文件集合一致。本次报告更新没有修改源码。结果保存在 [源码一致性核验记录](logs/source_verification_20261204.json)。

### 5.3 迭代结果与验证边界

先前记录中总分从 116/130，经 SLOB 回收修复提高到 123/130，再经 divzero 兼容修复达到 130/130。后续直接 make grade 曾因缺少默认 GDB 程序得到 no $qemu_out 和 0/120；这是测试未取得输出的工具入口问题，不是十三个功能同时退化。原脚本在无输出分支沿用外层 pts，产生 120 的分母；正常检查按每例 7+3 计分，共 130。

首次用户进程收尾在回收断言后进入内核监视器，让原评分器可到达 readline 断点；这是进程实现中的收尾安排，不是修改评分脚本。普通 make qemu 不会自动退出，评分脚本则由 GDB 控制采集并结束 QEMU。

make grade 会清理原工程并在临时目录构建，所以随后手动 GDB 调试前需重新 make -j2。评分通过证明当前用例覆盖的行为，不等于所有异常组合都已被穷尽。分支任务的截图与源码分析也分别标明，未将理论分析写成实际捕获的寄存器记录。

## 六、实验总结与收获

### 对操作系统的理解

| 实验知识点                | 对应 OS 原理及关系                               |
| -------------------- | ----------------------------------------- |
| ecall、trapframe、sret | 受控陷入、上下文保存和特权隔离；系统调用是服务接口，trap 是实现控制转移的机制 |
| load_icode 与用户栈      | 进程映像和虚拟地址空间；ELF 装载把文件中的段变成可访问的运行时页面       |
| fork 四函数链            | 进程资源复制；相同虚拟地址可以映射到不同物理页，复制上下文与复制内存是两项工作   |
| do_exit/do_wait      | 僵尸与父进程回收；退出意图、地址空间释放和 PCB/内核栈回收有不同的时机     |
| do_yield/do_kill     | 调度请求及延迟终止；不能在任意时刻直接销毁正在执行的进程              |
| SLOB 与 PMM           | 对象释放与物理页归还分属不同层，单看用户进程成功输出不能证明内存无残留       |
| 双重 GDB               | 同时观察 OS 与硬件模拟实现，区分客户机状态、宿主执行和 TCG 翻译      |

本实验未实现 COW Challenge、按需分页与换页策略、完整文件系统执行程序路径、文件描述符继承、完整信号语义、多核并发同步和复杂调度策略。

### AI 协作开发的经验

有效提示词首先要写清接口和修改边界，再写成功与失败路径。只要求“实现 fork”容易漏掉部分资源回收、父子链或子返回值；写明资源所有者和失败后的状态，才便于审查实现。旧实验代码只能提供参考，必须适配新框架的 mm、trapframe 和父子关系。

调试中需要区分源码缺陷、工具链差异、模拟器版本和验证脚本行为。我们没有通过删除断言、修改分数或硬编码通过文本解决问题，而是保留真实失败现象并追踪 SLOB、ABI、指令生成和 GDB 入口。报告最终提示词与历史原会话不是同一类材料，后者用于还原真实迭代，前者用于准确表达最终需求。
