#include <proc.h>
#include <kmalloc.h>
#include <string.h>
#include <sync.h>
#include <pmm.h>
#include <error.h>
#include <sched.h>
#include <elf.h>
#include <vmm.h>
#include <trap.h>
#include <stdio.h>
#include <stdlib.h>
#include <assert.h>
#include <unistd.h>
#include <kmonitor.h>

/* ------------- process/thread mechanism design&implementation -------------
(an simplified Linux process/thread mechanism )
introduction:
  ucore implements a simple process/thread mechanism. process contains the independent memory sapce, at least one threads
for execution, the kernel data(for management), processor state (for context switch), files(in lab6), etc. ucore needs to
manage all these details efficiently. In ucore, a thread is just a special kind of process(share process's memory).
------------------------------
process state       :     meaning               -- reason
    PROC_UNINIT     :   uninitialized           -- alloc_proc
    PROC_SLEEPING   :   sleeping                -- try_free_pages, do_wait, do_sleep
    PROC_RUNNABLE   :   runnable(maybe running) -- proc_init, wakeup_proc,
    PROC_ZOMBIE     :   almost dead             -- do_exit

-----------------------------
process state changing:

  alloc_proc                                 RUNNING
      +                                   +--<----<--+
      +                                   + proc_run +
      V                                   +-->---->--+
PROC_UNINIT -- proc_init/wakeup_proc --> PROC_RUNNABLE -- try_free_pages/do_wait/do_sleep --> PROC_SLEEPING --
                                           A      +                                                           +
                                           |      +--- do_exit --> PROC_ZOMBIE                                +
                                           +                                                                  +
                                           -----------------------wakeup_proc----------------------------------
-----------------------------
process relations
parent:           proc->parent  (proc is children)
children:         proc->cptr    (proc is parent)
older sibling:    proc->optr    (proc is younger sibling)
younger sibling:  proc->yptr    (proc is older sibling)
-----------------------------
related syscall for process:
SYS_exit        : process exit,                           -->do_exit
SYS_fork        : create child process, dup mm            -->do_fork-->wakeup_proc
SYS_wait        : wait process                            -->do_wait
SYS_exec        : after fork, process execute a program   -->load a program and refresh the mm
SYS_clone       : create child thread                     -->do_fork-->wakeup_proc
SYS_yield       : process flag itself need resecheduling, -- proc->need_sched=1, then scheduler will rescheule this process
SYS_sleep       : process sleep                           -->do_sleep
SYS_kill        : kill process                            -->do_kill-->proc->flags |= PF_EXITING
                                                                 -->wakeup_proc-->do_wait-->do_exit
SYS_getpid      : get the process's pid

*/

// the process set's list
list_entry_t proc_list;

#define HASH_SHIFT 10
#define HASH_LIST_SIZE (1 << HASH_SHIFT)
#define pid_hashfn(x) (hash32(x, HASH_SHIFT))

// has list for process set based on pid
static list_entry_t hash_list[HASH_LIST_SIZE];

// idle proc
struct proc_struct *idleproc = NULL;
// init proc
struct proc_struct *initproc = NULL;
// current proc
struct proc_struct *current = NULL;

static int nr_process = 0;

void kernel_thread_entry(void);
void forkrets(struct trapframe *tf);
void switch_to(struct context *from, struct context *to);

//lab4 2512256 移植 Lab4 最终整合版的 proc_run/cpu_idle。
void
proc_run(struct proc_struct *proc)
{
    if (proc == current)
    {
        return;
    }

    bool intr_flag;
    local_intr_save(intr_flag);
    {
        struct proc_struct *prev = current;

        current = proc;

        // proc->pgdir is already a physical address, so no PADDR here.
        uintptr_t satp = ((uintptr_t)SATP_MODE_SV39 << 60) |
                         (proc->pgdir >> RISCV_PGSHIFT);
        write_csr(satp, satp);
        flush_tlb();

        switch_to(&prev->context, &proc->context);
    }
    local_intr_restore(intr_flag);
}

void
cpu_idle(void)
{
    while (1)
    {
        if (current->need_resched)
        {
            schedule();
        }
    }
}

//lab5 function2 2512256 update alloc_proc
static struct proc_struct *
alloc_proc(void)
{
    struct proc_struct *proc = kmalloc(sizeof(struct proc_struct));
    if (proc != NULL)
    {
        memset(proc, 0, sizeof(struct proc_struct));
        proc->state = PROC_UNINIT;
        proc->pid = -1;
        proc->pgdir = boot_pgdir_pa;
        list_init(&(proc->list_link));
        list_init(&(proc->hash_link));

        //lab6 function1-1 2511113 update alloc_proc
        proc->rq = NULL;
        list_init(&(proc->run_link));
        proc->time_slice = 0;
        skew_heap_init(&(proc->lab6_run_pool));
        proc->lab6_stride = 0;
        proc->lab6_priority = 1;
        /* Lab5 adds exit_code, wait_state and the child/sibling links.
         * The zero initialization above covers these new fields as well. */
    }
    return proc;
}

// set_proc_name - set the name of proc
char *
set_proc_name(struct proc_struct *proc, const char *name)
{
    memset(proc->name, 0, sizeof(proc->name));
    return memcpy(proc->name, name, PROC_NAME_LEN);
}

// get_proc_name - get the name of proc
char *
get_proc_name(struct proc_struct *proc)
{
    static char name[PROC_NAME_LEN + 1];
    memset(name, 0, sizeof(name));
    return memcpy(name, proc->name, PROC_NAME_LEN);
}

// set_links - set the relation links of process
static void
set_links(struct proc_struct *proc)
{
    list_add(&proc_list, &(proc->list_link));
    proc->yptr = NULL;
    if ((proc->optr = proc->parent->cptr) != NULL)
    {
        proc->optr->yptr = proc;
    }
    proc->parent->cptr = proc;
    nr_process++;
}

// remove_links - clean the relation links of process
static void
remove_links(struct proc_struct *proc)
{
    list_del(&(proc->list_link));
    if (proc->optr != NULL)
    {
        proc->optr->yptr = proc->yptr;
    }
    if (proc->yptr != NULL)
    {
        proc->yptr->optr = proc->optr;
    }
    else
    {
        proc->parent->cptr = proc->optr;
    }
    nr_process--;
}

// get_pid - alloc a unique pid for process
static int
get_pid(void)
{
    static_assert(MAX_PID > MAX_PROCESS);
    struct proc_struct *proc;
    list_entry_t *list = &proc_list, *le;
    static int next_safe = MAX_PID, last_pid = MAX_PID;
    if (++last_pid >= MAX_PID)
    {
        last_pid = 1;
        goto inside;
    }
    if (last_pid >= next_safe)
    {
    inside:
        next_safe = MAX_PID;
    repeat:
        le = list;
        while ((le = list_next(le)) != list)
        {
            proc = le2proc(le, list_link);
            if (proc->pid == last_pid)
            {
                if (++last_pid >= next_safe)
                {
                    if (last_pid >= MAX_PID)
                    {
                        last_pid = 1;
                    }
                    next_safe = MAX_PID;
                    goto repeat;
                }
            }
            else if (proc->pid > last_pid && next_safe > proc->pid)
            {
                next_safe = proc->pid;
            }
        }
    }
    return last_pid;
}



// forkret -- the first kernel entry point of a new thread/process
// NOTE: the addr of forkret is setted in copy_thread function
//       after switch_to, the current proc will execute here.
static void
forkret(void)
{
    forkrets(current->tf);
}

// hash_proc - add proc into proc hash_list
static void
hash_proc(struct proc_struct *proc)
{
    list_add(hash_list + pid_hashfn(proc->pid), &(proc->hash_link));
}

// unhash_proc - delete proc from proc hash_list
static void
unhash_proc(struct proc_struct *proc)
{
    list_del(&(proc->hash_link));
}

// find_proc - find proc frome proc hash_list according to pid
struct proc_struct *
find_proc(int pid)
{
    if (0 < pid && pid < MAX_PID)
    {
        list_entry_t *list = hash_list + pid_hashfn(pid), *le = list;
        while ((le = list_next(le)) != list)
        {
            struct proc_struct *proc = le2proc(le, hash_link);
            if (proc->pid == pid)
            {
                return proc;
            }
        }
    }
    return NULL;
}



//lab5 function2 2512256 update kernel_thread
int
kernel_thread(int (*fn)(void *), void *arg, uint32_t clone_flags)
{
    struct trapframe tf;
    memset(&tf, 0, sizeof(struct trapframe));
    tf.gpr.s0 = (uintptr_t)fn;
    tf.gpr.s1 = (uintptr_t)arg;
    tf.status = (read_csr(sstatus) | SSTATUS_SPP | SSTATUS_SPIE) & ~SSTATUS_SIE;
    tf.epc = (uintptr_t)kernel_thread_entry;
    return do_fork(clone_flags | CLONE_VM, 0, &tf);
}

// setup_kstack - alloc pages with size KSTACKPAGE as process kernel stack
static int
setup_kstack(struct proc_struct *proc)
{
    struct Page *page = alloc_pages(KSTACKPAGE);
    if (page != NULL)
    {
        proc->kstack = (uintptr_t)page2kva(page);
        return 0;
    }
    return -E_NO_MEM;
}

// put_kstack - free the memory space of process kernel stack
static void
put_kstack(struct proc_struct *proc)
{
    free_pages(kva2page((void *)(proc->kstack)), KSTACKPAGE);
}

// setup_pgdir - alloc one page as PDT
static int
setup_pgdir(struct mm_struct *mm)
{
    struct Page *page;
    if ((page = alloc_page()) == NULL)
    {
        return -E_NO_MEM;
    }
    pde_t *pgdir = page2kva(page);
    memcpy(pgdir, boot_pgdir_va, PGSIZE);

    mm->pgdir = pgdir;
    return 0;
}

// put_pgdir - free the memory space of PDT
static void
put_pgdir(struct mm_struct *mm)
{
    free_page(kva2page(mm->pgdir));
}



//lab5 function3 2511113 update copy_mm
/* Copy or share the current process's address space for the child. */
static int
copy_mm(uint32_t clone_flags, struct proc_struct *proc)
{
    struct mm_struct *mm, *oldmm = current->mm;

    /* Case 1: a kernel thread has no user address space. */
    if (oldmm == NULL)
    {
        return 0;
    }

    /* Case 2: share the parent's mm and page table. */
    if (clone_flags & CLONE_VM)
    {
        mm_count_inc(oldmm);
        proc->mm = oldmm;
        proc->pgdir = current->pgdir;
        return 0;
    }

    /* Case 3: build an independent address space for a normal fork. */
    if ((mm = mm_create()) == NULL)
    {
        return -E_NO_MEM;
    }
    if (setup_pgdir(mm) != 0)
    {
        mm_destroy(mm);
        return -E_NO_MEM;
    }

    int ret = 0;
    lock_mm(oldmm);
    {
        ret = dup_mmap(mm, oldmm);
    }
    unlock_mm(oldmm);

    if (ret != 0)
    {
        /* No mapping of the new mm has ever been visible: reclaim it. */
        exit_mmap(mm);
        put_pgdir(mm);
        mm_destroy(mm);
        return ret;
    }

    mm_count_inc(mm);
    proc->mm = mm;
    proc->pgdir = PADDR(mm->pgdir);
    return 0;
}

//lab4 2512256 移植 Lab4 copy_thread
static void
copy_thread(struct proc_struct *proc, uintptr_t esp, struct trapframe *tf)
{
    proc->tf = (struct trapframe *)(proc->kstack + KSTACKSIZE) - 1;
    *(proc->tf) = *tf;

    // Set a0 to 0 so the child process returns 0
    proc->tf->gpr.a0 = 0;
    proc->tf->gpr.sp = (esp == 0) ? (uintptr_t)proc->tf : esp;

    proc->context.ra = (uintptr_t)forkret;
    proc->context.sp = (uintptr_t)(proc->tf);
}



//lab5 function2 2512256
/* Load an ELF64 image into a fresh address space. The binary must remain
 * readable through the kernel mapping until this function returns. */
static int
load_icode(unsigned char *binary, size_t size)
{
    assert(current->mm == NULL && current->tf != NULL);
    if (binary == NULL || size < sizeof(struct elfhdr))
    {
        return -E_INVAL_ELF;
    }

    struct elfhdr elf;
    memcpy(&elf, binary, sizeof(elf));
    if (elf.e_magic != ELF_MAGIC || elf.e_elf[0] != 2 || elf.e_elf[1] != 1 ||
        elf.e_type != 2 || elf.e_machine != 243 || elf.e_version != 1 ||
        elf.e_ehsize != sizeof(struct elfhdr) ||
        elf.e_phentsize != sizeof(struct proghdr) || elf.e_phnum == 0 ||
        elf.e_phoff > size ||
        elf.e_phnum > (size - elf.e_phoff) / sizeof(struct proghdr))
    {
        return -E_INVAL_ELF;
    }

    int ret = -E_NO_MEM;
    struct mm_struct *mm = mm_create();
    if (mm == NULL)
    {
        return ret;
    }
    if (setup_pgdir(mm) != 0)
    {
        goto bad_mm;
    }

    for (size_t i = 0; i < elf.e_phnum; i++)
    {
        struct proghdr ph;
        memcpy(&ph, binary + elf.e_phoff + i * sizeof(ph), sizeof(ph));
        if (ph.p_type != ELF_PT_LOAD)
        {
            continue;
        }
        ret = -E_INVAL_ELF;
        if (ph.p_filesz > ph.p_memsz || ph.p_offset > size ||
            ph.p_filesz > size - ph.p_offset)
        {
            goto bad_mmap;
        }
        if (ph.p_memsz == 0)
        {
            continue;
        }
        /* Check subtraction bounds before adding lengths or rounding up. */
        if (ph.p_va < USERBASE || ph.p_va >= USTACKTOP - USTACKSIZE ||
            ph.p_memsz > USTACKTOP - USTACKSIZE - ph.p_va)
        {
            goto bad_mmap;
        }
        uintptr_t start = ROUNDDOWN(ph.p_va, PGSIZE);
        uintptr_t end = ROUNDUP(ph.p_va + ph.p_memsz, PGSIZE);
        list_entry_t *le = &(mm->mmap_list);
        while ((le = list_next(le)) != &(mm->mmap_list))
        {
            struct vma_struct *vma = le2vma(le, list_link);
            if (start < vma->vm_end && vma->vm_start < end)
            {
                goto bad_mmap;
            }
        }

        uint32_t vm_flags = 0, perm = PTE_U | PTE_A;
        if (ph.p_flags & ELF_PF_R)
        {
            vm_flags |= VM_READ;
            perm |= PTE_R;
        }
        if (ph.p_flags & ELF_PF_W)
        {
            /* RISC-V does not allow a writable leaf with R == 0. */
            vm_flags |= VM_READ | VM_WRITE;
            perm |= PTE_R | PTE_W | PTE_D;
        }
        if (ph.p_flags & ELF_PF_X)
        {
            vm_flags |= VM_EXEC;
            perm |= PTE_X;
        }
        if (vm_flags == 0)
        {
            goto bad_mmap;
        }
        ret = mm_map(mm, start, end - start, vm_flags, NULL);
        if (ret != 0)
        {
            goto bad_mmap;
        }
        for (uintptr_t va = start; va < end; va += PGSIZE)
        {
            ret = -E_NO_MEM;
            struct Page *page = pgdir_alloc_page(mm->pgdir, va, perm);
            if (page == NULL)
            {
                goto bad_mmap;
            }
            unsigned char *kva = page2kva(page);
            memset(kva, 0, PGSIZE);
            uintptr_t first = (va < ph.p_va) ? ph.p_va : va;
            uintptr_t file_end = ph.p_va + ph.p_filesz;
            if (first < file_end)
            {
                size_t count = file_end - first;
                if (count > PGSIZE - (first - va))
                {
                    count = PGSIZE - (first - va);
                }
                memcpy(kva + first - va, binary + ph.p_offset + first - ph.p_va,
                       count);
            }
        }
    }

    ret = -E_INVAL_ELF;
    struct vma_struct *entry_vma = find_vma(mm, elf.e_entry);
    if (entry_vma == NULL || !(entry_vma->vm_flags & VM_EXEC))
    {
        goto bad_mmap;
    }
    ret = mm_map(mm, USTACKTOP - USTACKSIZE, USTACKSIZE,
                 VM_READ | VM_WRITE | VM_STACK, NULL);
    if (ret != 0)
    {
        goto bad_mmap;
    }
    /* There is no demand paging in this Lab5 skeleton. Allocate the usable
     * stack eagerly, leaving its bottom page unmapped as a guard page. */
    for (uintptr_t va = USTACKTOP - USTACKSIZE + PGSIZE;
         va < USTACKTOP; va += PGSIZE)
    {
        ret = -E_NO_MEM;
        struct Page *page = pgdir_alloc_page(mm->pgdir, va,
            PTE_U | PTE_R | PTE_W | PTE_A | PTE_D);
        if (page == NULL)
        {
            goto bad_mmap;
        }
        memset(page2kva(page), 0, PGSIZE);
    }

    struct trapframe *tf = current->tf;
    uintptr_t status = read_csr(sstatus);
    memset(tf, 0, sizeof(*tf));
    tf->gpr.sp = USTACKTOP;
    tf->epc = elf.e_entry;
    tf->status = (status | SSTATUS_SPIE | SSTATUS_SUM) &
                 ~(SSTATUS_SPP | SSTATUS_SIE);
    mm_count_inc(mm);
    current->mm = mm;
    current->pgdir = PADDR(mm->pgdir);
    asm volatile("fence.i" ::: "memory");
    lsatp(current->pgdir);
    flush_tlb();
    return 0;

bad_mmap:
    exit_mmap(mm);
    put_pgdir(mm);
bad_mm:
    mm_destroy(mm);
    return ret;
}

//lab5 function2 2512256: exec reads need present readable user pages, not only VMAs.
static bool
exec_mem_readable(struct mm_struct *mm, uintptr_t addr, size_t len)
{
    if (len == 0)
    {
        return 1;
    }
    if (len > ~(uintptr_t)0 - addr || !user_mem_check(mm, addr, len, 0))
    {
        return 0;
    }
    /* The initial kernel_execve reads the embedded kernel image. */
    if (mm == NULL)
    {
        return 1;
    }
    if (mm->pgdir == NULL)
    {
        return 0;
    }
    uintptr_t end = addr + len;
    for (uintptr_t va = ROUNDDOWN(addr, PGSIZE); va < end; va += PGSIZE)
    {
        /* Do not allocate a missing page/table while validating an argument. */
        pte_t *ptep = get_pte(mm->pgdir, va, 0);
        if (ptep == NULL || (*ptep & (PTE_V | PTE_U | PTE_R)) !=
                            (PTE_V | PTE_U | PTE_R))
        {
            return 0;
        }
    }
    return 1;
}

int
do_execve(const char *name, size_t len, unsigned char *binary, size_t size)
{
    if (name == NULL || binary == NULL || size < sizeof(struct elfhdr) ||
        size > KMEMSIZE || current->tf == NULL)
    {
        return -E_INVAL;
    }
    struct mm_struct *mm = current->mm;
    char local_name[PROC_NAME_LEN + 1];
    memset(local_name, 0, sizeof(local_name));
    size_t name_len = (len < PROC_NAME_LEN) ? len : PROC_NAME_LEN;
    if (name_len != 0 &&
        (!exec_mem_readable(mm, (uintptr_t)name, name_len) ||
         !copy_from_user(mm, local_name, name, name_len, 0)))
    {
        return -E_INVAL;
    }

    /* A user-provided image must be saved before its old mm is destroyed.
     * The initial kernel_execve uses a binary embedded in the kernel image. */
    if (!exec_mem_readable(mm, (uintptr_t)binary, size))
    {
        return -E_INVAL;
    }
    unsigned char *saved_binary = NULL;
    if (mm != NULL)
    {
        saved_binary = kmalloc(size);
        if (saved_binary == NULL)
        {
            return -E_NO_MEM;
        }
        memcpy(saved_binary, binary, size);
        binary = saved_binary;
    }

    current->mm = NULL;
    current->pgdir = boot_pgdir_pa;
    lsatp(boot_pgdir_pa);
    flush_tlb();
    if (mm != NULL && mm_count_dec(mm) == 0)
    {
        exit_mmap(mm);
        put_pgdir(mm);
        mm_destroy(mm);
    }

    int ret = load_icode(binary, size);
    if (saved_binary != NULL)
    {
        kfree(saved_binary);
    }
    if (ret != 0)
    {
        /* The old address space is gone: returning to its old PC is unsafe. */
        return do_exit(ret);
    }
    set_proc_name(current, local_name);
    return 0;
}

int
do_wait(int pid, int *code_store)
{
    if (pid < 0)
    {
        return -E_BAD_PROC;
    }
    if (code_store != NULL &&
        !user_mem_check(current->mm, (uintptr_t)code_store, sizeof(int), 1))
    {
        return -E_INVAL;
    }
    for (;;)
    {
        if (current->flags & PF_EXITING)
        {
            return do_exit(-E_KILLED);
        }
        bool intr_flag;
        local_intr_save(intr_flag);
        struct proc_struct *child = NULL;
        bool has_child = 0;
        if (pid > 0)
        {
            struct proc_struct *proc = find_proc(pid);
            if (proc != NULL && proc->parent == current)
            {
                has_child = 1;
                if (proc->state == PROC_ZOMBIE)
                {
                    child = proc;
                }
            }
        }
        else
        {
            for (struct proc_struct *proc = current->cptr;
                 proc != NULL; proc = proc->optr)
            {
                has_child = 1;
                if (proc->state == PROC_ZOMBIE)
                {
                    child = proc;
                    break;
                }
            }
        }
        if (child != NULL)
        {
            if (code_store != NULL &&
                !copy_to_user(current->mm, code_store, &child->exit_code,
                              sizeof(int)))
            {
                local_intr_restore(intr_flag);
                return -E_INVAL;
            }
            unhash_proc(child);
            remove_links(child);
            local_intr_restore(intr_flag);
            put_kstack(child);
            kfree(child);
            return 0;
        }
        if (!has_child)
        {
            local_intr_restore(intr_flag);
            return -E_BAD_PROC;
        }
        current->state = PROC_SLEEPING;
        current->wait_state = WT_CHILD;
        /* Keep scan -> sleep atomic with respect to child exit/wakeup. */
        schedule();
        local_intr_restore(intr_flag);
    }
}


//lab5 function3 2511113
/* Create a child process: PCB, kernel stack, address space and trapframe,
 * then publish it in the process tree and make it runnable. */
int
do_fork(uint32_t clone_flags, uintptr_t stack, struct trapframe *tf)
{
    int ret = -E_NO_FREE_PROC;
    struct proc_struct *proc;
    if (nr_process >= MAX_PROCESS)
    {
        goto fork_out;
    }
    ret = -E_NO_MEM;

    // 1. call alloc_proc to allocate a proc_struct
    if ((proc = alloc_proc()) == NULL)
    {
        goto fork_out;
    }

    proc->parent = current;

    // 2. call setup_kstack to allocate a kernel stack for child process
    if (setup_kstack(proc) != 0)
    {
        goto bad_fork_cleanup_proc;
    }
    // 3. call copy_mm to dup OR share mm according clone_flag
    if (copy_mm(clone_flags, proc) != 0)
    {
        goto bad_fork_cleanup_kstack;
    }
    // 4. call copy_thread to setup tf & context in proc_struct
    copy_thread(proc, stack, tf);

    // 5. insert proc_struct into hash_list && proc_list
    bool intr_flag;
    local_intr_save(intr_flag);
    {
        proc->pid = get_pid();
        hash_proc(proc);
        /* Lab5 wait/exit traverse the parent/child links as well. */
        set_links(proc);
    }
    local_intr_restore(intr_flag);

    // 6. call wakeup_proc to make the new child process RUNNABLE
    wakeup_proc(proc);

    // 7. set ret value using child proc's pid
    ret = proc->pid;

fork_out:
    return ret;

bad_fork_cleanup_kstack:
    put_kstack(proc);
bad_fork_cleanup_proc:
    kfree(proc);
    goto fork_out;
}


//lab5 function4 2512256 do_exit
int
do_exit(int error_code)
{
    if (current == idleproc || current == initproc)
    {
        panic("idleproc/initproc cannot exit.\n");
    }
    struct mm_struct *mm = current->mm;
    current->mm = NULL;
    current->pgdir = boot_pgdir_pa;
    lsatp(boot_pgdir_pa);
    flush_tlb();
    if (mm != NULL && mm_count_dec(mm) == 0)
    {
        exit_mmap(mm);
        put_pgdir(mm);
        mm_destroy(mm);
    }

    bool intr_flag;
    local_intr_save(intr_flag);
    current->exit_code = error_code;
    current->state = PROC_ZOMBIE;
    current->wait_state = 0;
    assert(current->parent != NULL);
    if (current->parent->state == PROC_SLEEPING &&
        current->parent->wait_state == WT_CHILD)
    {
        wakeup_proc(current->parent);
    }
    while (current->cptr != NULL)
    {
        struct proc_struct *child = current->cptr;
        current->cptr = child->optr;
        if (current->cptr != NULL)
        {
            current->cptr->yptr = NULL;
        }
        child->parent = initproc;
        child->yptr = NULL;
        child->optr = initproc->cptr;
        if (child->optr != NULL)
        {
            child->optr->yptr = child;
        }
        initproc->cptr = child;
        if (child->state == PROC_ZOMBIE &&
            initproc->state == PROC_SLEEPING && initproc->wait_state == WT_CHILD)
        {
            wakeup_proc(initproc);
        }
    }
    /* Keep this process's PCB and kernel stack until its parent reaps it. */
    schedule();
    local_intr_restore(intr_flag);
    panic("do_exit: zombie process resumed.\n");
}

//lab5 function4 2512322 do_yield
int
do_yield(void)
{
    current->need_resched = 1;
    return 0;
}

//lab5 function4 2512322 do_kill
int
do_kill(int pid)
{
    struct proc_struct *proc = find_proc(pid);
    if (proc != NULL && proc != idleproc && proc != initproc)
    {
        proc->flags |= PF_EXITING;
        if (proc->wait_state & WT_INTERRUPTED)
        {
            wakeup_proc(proc);
        }
        return 0;
    }
    return -E_INVAL;
}


#define __KERNEL_EXECVE(name, binary, size) ({           \
    cprintf("kernel_execve: pid = %d, name = \"%s\".\n", \
            current->pid, name);                         \
    kernel_execve(name, binary, (size_t)(size));         \
})

#define KERNEL_EXECVE(x) ({                                    \
    extern unsigned char _binary_obj___user_##x##_out_start[], \
        _binary_obj___user_##x##_out_size[];                   \
    __KERNEL_EXECVE(#x, _binary_obj___user_##x##_out_start,    \
                    _binary_obj___user_##x##_out_size);        \
})

#define __KERNEL_EXECVE2(x, xstart, xsize) ({   \
    extern unsigned char xstart[], xsize[];     \
    __KERNEL_EXECVE(#x, xstart, (size_t)xsize); \
})

#define KERNEL_EXECVE2(x, xstart, xsize) __KERNEL_EXECVE2(x, xstart, xsize)


//lab5 function2 2512256
static int
kernel_execve(const char *name, unsigned char *binary, size_t size)
{
    bool intr_flag;
    local_intr_save(intr_flag);
    struct trapframe *old_tf = current->tf;
    struct trapframe *tf = (struct trapframe *)(current->kstack + KSTACKSIZE) - 1;
    current->tf = tf;
    int ret = do_execve(name, strlen(name), binary, size);
    if (ret != 0)
    {
        current->tf = old_tf;
        local_intr_restore(intr_flag);
        return ret;
    }
    /* RESTORE_ALL must set sscratch to the kernel stack top for U-mode.
     * S-mode ecall goes to OpenSBI, so enter the common return path directly. */
    asm volatile("move sp, %0\n\tj __trapret" :: "r"(tf) : "memory");
    __builtin_unreachable();
}

static int
user_main(void *arg)
{
#ifdef TEST
    KERNEL_EXECVE2(TEST, TESTSTART, TESTSIZE);
#else
    // Lab6 default workload illustrates the selected scheduling policy.
    KERNEL_EXECVE(priority);
#endif
    panic("user_main: kernel_execve returned.\n");
}

static int
init_main(void *arg)
{
    size_t free_pages_before = nr_free_pages();
    int pid = kernel_thread(user_main, NULL, 0);
    if (pid <= 0)
    {
        panic("create user_main failed: %d.\n", pid);
    }
    int ret;
    while ((ret = do_wait(0, NULL)) == 0)
    {
        schedule();
    }
    assert(ret == -E_BAD_PROC);
    cprintf("all user-mode processes have quit.\n");
    assert(current == initproc && nr_process == 2);
    assert(initproc->cptr == NULL && initproc->optr == NULL && initproc->yptr == NULL);
    assert(nr_free_pages() == free_pages_before);
    cprintf("init check memory pass.\n");
    /* Keep initproc alive and reach readline, which the grading debugger
     * uses as its final breakpoint after collecting the test output. */
    for (;;)
    {
        kmonitor(NULL);
    }
}




//lab4 2512256 移植 Lab4 proc_init；init_main 已更新为 Lab5 用户进程启动链。
void
proc_init(void)
{
    int i;

    list_init(&proc_list);
    for (i = 0; i < HASH_LIST_SIZE; i++)
    {
        list_init(hash_list + i);
    }

    if ((idleproc = alloc_proc()) == NULL)
    {
        panic("cannot alloc idleproc.\n");
    }

    idleproc->pid = 0;
    idleproc->state = PROC_RUNNABLE;
    idleproc->kstack = (uintptr_t)bootstack;
    idleproc->need_resched = 1;
    set_proc_name(idleproc, "idle");
    nr_process++;

    current = idleproc;

    int pid = kernel_thread(init_main, "Hello world!!", 0);
    if (pid <= 0)
    {
        panic("create init_main failed.\n");
    }

    initproc = find_proc(pid);
    set_proc_name(initproc, "init");

    assert(idleproc != NULL && idleproc->pid == 0);
    assert(initproc != NULL && initproc->pid == 1);
}


// For lab6, set the process's priority (bigger value will get more CPU time)
void lab6_set_priority(uint32_t priority)
{
    cprintf("set priority to %d\n", priority);
    if (priority == 0)
        current->lab6_priority = 1;
    else
        current->lab6_priority = priority;
}
