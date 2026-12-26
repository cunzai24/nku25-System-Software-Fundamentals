#include <default_pmm.h>
#include <defs.h>
#include <error.h>
#include <kmalloc.h>
#include <memlayout.h>
#include <mmu.h>
#include <pmm.h>
#include <sbi.h>
#include <dtb.h>
#include <proc.h>
#include <stdio.h>
#include <string.h>
#include <sync.h>
#include <vmm.h>
#include <riscv.h>

// virtual address of physical page array
struct Page *pages;
// amount of physical memory (in pages)
size_t npage = 0;
// The kernel image is mapped at VA=KERNBASE and PA=info.base
uint_t va_pa_offset;
// memory starts at 0x80000000 in RISC-V
const size_t nbase = DRAM_BASE / PGSIZE;

// virtual address of boot-time page directory
pde_t *boot_pgdir_va = NULL;
// physical address of boot-time page directory
uintptr_t boot_pgdir_pa;

// physical memory management
const struct pmm_manager *pmm_manager;

static void check_alloc_page(void);
static void check_pgdir(void);
static void check_boot_pgdir(void);

// init_pmm_manager - initialize a pmm_manager instance
static void init_pmm_manager(void)
{
    pmm_manager = &default_pmm_manager;
    cprintf("memory management: %s\n", pmm_manager->name);
    pmm_manager->init();
}

// init_memmap - call pmm->init_memmap to build Page struct for free memory
static void init_memmap(struct Page *base, size_t n)
{
    pmm_manager->init_memmap(base, n);
}

// alloc_pages - call pmm->alloc_pages to allocate a continuous n*PAGESIZE
// memory
struct Page *alloc_pages(size_t n)
{
    struct Page *page = NULL;
    bool intr_flag;
    local_intr_save(intr_flag);
    {
        page = pmm_manager->alloc_pages(n);
    }
    local_intr_restore(intr_flag);
    return page;
}

// free_pages - call pmm->free_pages to free a continuous n*PAGESIZE memory
void free_pages(struct Page *base, size_t n)
{
    bool intr_flag;
    local_intr_save(intr_flag);
    {
        pmm_manager->free_pages(base, n);
    }
    local_intr_restore(intr_flag);
}

// nr_free_pages - call pmm->nr_free_pages to get the size (nr*PAGESIZE)
// of current free memory
size_t nr_free_pages(void)
{
    size_t ret;
    bool intr_flag;
    local_intr_save(intr_flag);
    {
        ret = pmm_manager->nr_free_pages();
    }
    local_intr_restore(intr_flag);
    return ret;
}

//lab2 请补充你在lab2中的代码
// page_init - detect physical memory space, reserve already used memory,
//             then build the free page list through pmm->init_memmap
static void page_init(void)
{
    extern char end[];

    /* The kernel image is mapped with this fixed virtual/physical offset. */
    va_pa_offset = PHYSICAL_MEMORY_OFFSET;

    uint64_t mem_base = get_memory_base();
    uint64_t mem_size = get_memory_size();

    /* The device tree must describe a sane physical memory range. */
    if (mem_base == 0 || mem_size == 0 || mem_base + mem_size < mem_base)
    {
        panic("page_init: invalid physical memory range");
    }
    if (mem_base < DRAM_BASE)
    {
        panic("page_init: physical memory base 0x%016lx is below DRAM_BASE",
              mem_base);
    }

    /* Never manage memory beyond the upper bound of the direct map. */
    uint64_t mem_end = mem_base + mem_size;
    uint64_t mapped_mem_end = KERNTOP - PHYSICAL_MEMORY_OFFSET;
    if (mem_end > mapped_mem_end)
    {
        mem_end = mapped_mem_end;
    }
    if (mem_end <= mem_base)
    {
        panic("page_init: empty physical memory range");
    }

    /* Page descriptors are indexed by PPN(pa) - nbase. */
    npage = PPN(mem_end);
    if (npage <= nbase)
    {
        panic("page_init: no manageable physical pages");
    }

    cprintf("physical memory map:\n");
    cprintf("  memory: 0x%016lx, [0x%016lx, 0x%016lx].\n",
            mem_end - mem_base, mem_base, mem_end - 1);

    /* Put the Page descriptor array on the first page after the kernel. */
    uintptr_t pages_va = ROUNDUP((uintptr_t)end, PGSIZE);
    size_t managed_pages = npage - nbase;
    if (managed_pages > ((uintptr_t)-1 - pages_va) / sizeof(struct Page))
    {
        panic("page_init: Page descriptor array overflow");
    }
    struct Page *descriptor_end =
        (struct Page *)(pages_va + managed_pages * sizeof(struct Page));
    pages = (struct Page *)pages_va;

    /* The descriptor array itself must fit in the described memory. */
    uintptr_t descriptors_pa = PADDR((uintptr_t)descriptor_end);
    if (descriptors_pa > mem_end)
    {
        panic("page_init: Page descriptors exceed physical memory");
    }

    /* Start with every descriptor reserved; init_memmap() frees the rest. */
    for (struct Page *p = pages; p < descriptor_end; p++)
    {
        p->ref = 0;
        p->flags = 0;
        p->property = 0;
        list_init(&(p->page_link));
        list_init(&(p->pra_page_link));
        p->pra_vaddr = 0;
        SetPageReserved(p);
    }

    /* Only complete pages inside the memory range can be freed. */
    uintptr_t free_start = ROUNDUP(descriptors_pa, PGSIZE);
    uintptr_t free_end = ROUNDDOWN(mem_end, PGSIZE);
    uintptr_t mem_start = ROUNDUP(mem_base, PGSIZE);
    if (free_start < mem_start)
    {
        free_start = mem_start;
    }

    /* Do not register a zero-sized or partial free range. */
    if (free_start < free_end)
    {
        init_memmap(pa2page(free_start), (free_end - free_start) / PGSIZE);
    }
}

// boot_map_segment - setup&enable the paging mechanism
// parameters
//  la:   linear address of this memory need to map (after x86 segment map)
//  size: memory size
//  pa:   physical address of this memory
//  perm: permission of this memory
static void boot_map_segment(pde_t *pgdir, uintptr_t la, size_t size,
                             uintptr_t pa, uint32_t perm)
{
    assert(PGOFF(la) == PGOFF(pa));
    size_t n = ROUNDUP(size + PGOFF(la), PGSIZE) / PGSIZE;
    la = ROUNDDOWN(la, PGSIZE);
    pa = ROUNDDOWN(pa, PGSIZE);
    for (; n > 0; n--, la += PGSIZE, pa += PGSIZE)
    {
        pte_t *ptep = get_pte(pgdir, la, 1);
        assert(ptep != NULL);
        *ptep = pte_create(pa >> PGSHIFT, PTE_V | perm);
    }
}

// boot_alloc_page - allocate one page using pmm->alloc_pages(1)
// return value: the kernel virtual address of this allocated page
// note: this function is used to get the memory for PDT(Page Directory
// Table)&PT(Page Table)
static void *boot_alloc_page(void)
{
    struct Page *p = alloc_page();
    if (p == NULL)
    {
        panic("boot_alloc_page failed.\n");
    }
    return page2kva(p);
}

// pmm_init - setup a pmm to manage physical memory, build PDT&PT to setup
// paging mechanism
//         - check the correctness of pmm & paging mechanism, print PDT&PT
void pmm_init(void)
{
    // We need to alloc/free the physical memory (granularity is 4KB or other
    // size).
    // So a framework of physical memory manager (struct pmm_manager)is defined
    // in pmm.h
    // First we should init a physical memory manager(pmm) based on the
    // framework.
    // Then pmm can alloc/free the physical memory.
    // Now the first_fit/best_fit/worst_fit/buddy_system pmm are available.
    init_pmm_manager();

    // detect physical memory space, reserve already used memory,
    // then use pmm->init_memmap to create free page list
    page_init();

    // use pmm->check to verify the correctness of the alloc/free function in a
    // pmm
    check_alloc_page();

    // create boot_pgdir, an initial page directory(Page Directory Table, PDT)
    extern char boot_page_table_sv39[];
    boot_pgdir_va = (pte_t *)boot_page_table_sv39;
    boot_pgdir_pa = PADDR(boot_pgdir_va);

    check_pgdir();

    static_assert(KERNBASE % PTSIZE == 0 && KERNTOP % PTSIZE == 0);

    // now the basic virtual memory map(see memalyout.h) is established.
    // check the correctness of the basic virtual memory map.
    check_boot_pgdir();

    kmalloc_init();
}

// get_pte - get pte and return the kernel virtual address of this pte for la
//        - if the PT contians this pte didn't exist, alloc a page for PT
// parameter:
//  pgdir:  the kernel virtual base address of PDT
//  la:     the linear address need to map
//  create: a logical value to decide if alloc a page for PT
// return vaule: the kernel virtual address of this pte
pte_t *get_pte(pde_t *pgdir, uintptr_t la, bool create)
{
    pde_t *pdep1 = &pgdir[PDX1(la)];
    struct Page *new_pd = NULL;
    pde_t *pd;

    if (*pdep1 & PTE_V)
    {
        /* An upper-level large-page leaf has no lower-level table. */
        if (!PTE_TABLE(*pdep1))
        {
            return NULL;
        }
        pd = (pde_t *)KADDR(PDE_ADDR(*pdep1));
    }
    else
    {
        struct Page *page;
        if (!create || (page = alloc_page()) == NULL)
        {
            return NULL;
        }
        set_page_ref(page, 1);
        memset(page2kva(page), 0, PGSIZE);
        pd = (pde_t *)page2kva(page);
        new_pd = page;
    }

    pde_t *pdep0 = &pd[PDX0(la)];
    if (*pdep0 & PTE_V)
    {
        if (!PTE_TABLE(*pdep0))
        {
            if (new_pd != NULL)
            {
                free_page(new_pd);
            }
            return NULL;
        }
        return &((pte_t *)KADDR(PDE_ADDR(*pdep0)))[PTX(la)];
    }

    struct Page *page;
    if (!create || (page = alloc_page()) == NULL)
    {
        /* Undo the empty level-1 directory created by this call. */
        if (new_pd != NULL)
        {
            free_page(new_pd);
        }
        return NULL;
    }
    set_page_ref(page, 1);
    memset(page2kva(page), 0, PGSIZE);
    *pdep0 = pte_create(page2ppn(page), PTE_U | PTE_V);

    /* Publish a fresh directory only once its page table exists. */
    if (new_pd != NULL)
    {
        *pdep1 = pte_create(page2ppn(new_pd), PTE_U | PTE_V);
    }
    flush_tlb();
    return &((pte_t *)page2kva(page))[PTX(la)];
}

// get_page - get related Page struct for linear address la using PDT pgdir
struct Page *get_page(pde_t *pgdir, uintptr_t la, pte_t **ptep_store)
{
    pte_t *ptep = get_pte(pgdir, la, 0);
    if (ptep_store != NULL)
    {
        *ptep_store = ptep;
    }
    if (ptep != NULL && *ptep & PTE_V)
    {
        return pte2page(*ptep);
    }
    return NULL;
}

// page_remove_pte - free an Page sturct which is related linear address la
//                - and clean(invalidate) pte which is related linear address la
// note: PT is changed, so the TLB need to be invalidate
static inline void page_remove_pte(pde_t *pgdir, uintptr_t la, pte_t *ptep)
{
    if (*ptep & PTE_V)
    { //(1) check if this page table entry is
        struct Page *page =
            pte2page(*ptep); //(2) find corresponding page to pte
        page_ref_dec(page);  //(3) decrease page reference
        if (page_ref(page) ==
            0)
        { //(4) and free this page when page reference reachs 0
            free_page(page);
        }
        *ptep = 0;                 //(5) clear second page table entry
        tlb_invalidate(pgdir, la); //(6) flush tlb
    }
}

void unmap_range(pde_t *pgdir, uintptr_t start, uintptr_t end)
{
    assert(start % PGSIZE == 0 && end % PGSIZE == 0);
    assert(USER_ACCESS(start, end));

    do
    {
        pte_t *ptep = get_pte(pgdir, start, 0);
        if (ptep == NULL)
        {
            start = ROUNDDOWN(start + PTSIZE, PTSIZE);
            continue;
        }
        if (*ptep != 0)
        {
            page_remove_pte(pgdir, start, ptep);
        }
        start += PGSIZE;
    } while (start != 0 && start < end);
}

void exit_range(pde_t *pgdir, uintptr_t start, uintptr_t end)
{
    assert(start % PGSIZE == 0 && end % PGSIZE == 0);
    assert(USER_ACCESS(start, end));

    uintptr_t d1start, d0start;
    int free_pt;
    pde_t *pd0, *pt, pde1, pde0;
    d1start = ROUNDDOWN(start, PDSIZE);
    d0start = ROUNDDOWN(start, PTSIZE);
    do
    {
        // level 1 page directory entry
        pde1 = pgdir[PDX1(d1start)];
        // A large-page leaf is not a directory and must never be freed here.
        if ((pde1 & PTE_V) && PTE_TABLE(pde1))
        {
            pd0 = page2kva(pde2page(pde1));
            // try to free all page tables in the requested range
            do
            {
                pde0 = pd0[PDX0(d0start)];
                if ((pde0 & PTE_V) && PTE_TABLE(pde0))
                {
                    pt = page2kva(pde2page(pde0));
                    // try to free page table
                    free_pt = 1;
                    for (int i = 0; i < NPTEENTRY; i++)
                        if (pt[i] & PTE_V)
                        {
                            free_pt = 0;
                            break;
                        }
                    // free it only when all entry are already invalid
                    if (free_pt)
                    {
                        free_page(pde2page(pde0));
                        pd0[PDX0(d0start)] = 0;
                    }
                }
                d0start += PTSIZE;
            } while (d0start != 0 && d0start < d1start + PDSIZE && d0start < end);
            // Free the level 0 page directory only after checking the whole
            // directory: page tables of other VMAs may still be in use.
            int free_pd0 = 1;
            for (int i = 0; i < NPDEENTRY; i++)
                if (pd0[i] & PTE_V)
                {
                    free_pd0 = 0;
                    break;
                }
            if (free_pd0)
            {
                free_page(pde2page(pde1));
                pgdir[PDX1(d1start)] = 0;
            }
        }
        d1start += PDSIZE;
        d0start = d1start;
    } while (d1start != 0 && d1start < end);
}

//lab5 function3 2511113
// copy_range - copy the [start, end) mappings of page table "from" into "to"
//            - share=false: allocate a new physical page and copy its content
//            - share=true:  map the same physical page and let page_insert
//                           maintain its reference count
int copy_range(pde_t *to, pde_t *from, uintptr_t start, uintptr_t end, bool share)
{
    assert(start % PGSIZE == 0 && end % PGSIZE == 0);
    assert(USER_ACCESS(start, end));

    do
    {
        pte_t *ptep = get_pte(from, start, 0);
        if (ptep == NULL)
        {
            // No page table here: skip the whole 2MB region.
            start = ROUNDDOWN(start + PTSIZE, PTSIZE);
            continue;
        }
        if (*ptep & PTE_V)
        {
            // Keep the leaf permission semantics; RISC-V needs A/D for the
            // framework's eager mapping (see load_icode).
            uint32_t perm = (*ptep & PTE_USER) | PTE_A;
            if (perm & PTE_W)
            {
                perm |= PTE_D;
            }
            struct Page *page = pte2page(*ptep);
            if (share)
            {
                if (page_insert(to, page, start, perm) != 0)
                {
                    return -E_NO_MEM;
                }
            }
            else
            {
                struct Page *npage = alloc_page();
                if (npage == NULL)
                {
                    return -E_NO_MEM;
                }
                memcpy(page2kva(npage), page2kva(page), PGSIZE);
                if (page_insert(to, npage, start, perm) != 0)
                {
                    // Release the page that failed to install; mappings that
                    // were already installed are reclaimed through the target
                    // VMAs by the caller.
                    free_page(npage);
                    return -E_NO_MEM;
                }
            }
        }
        start += PGSIZE;
    } while (start != 0 && start < end);
    return 0;
}


//lab4 请补充你在lab4中的代码

static void page_release_mapping(struct Page *page)
{
    if (page_ref_dec(page) == 0)
    {
        free_page(page);
    }
}

// page_insert - map the physical page at linear address la in pgdir
//             - returns 0 on success, -E_NO_MEM if a page table is missing
int page_insert(pde_t *pgdir, struct Page *page, uintptr_t la, uint32_t perm)
{
    pte_t *ptep = get_pte(pgdir, la, 1);
    if (ptep == NULL)
    {
        return -E_NO_MEM;
    }

    struct Page *old_page = (*ptep & PTE_V) ? pte2page(*ptep) : NULL;
    if (old_page != page)
    {
        page_ref_inc(page);
    }
    *ptep = pte_create(page2ppn(page), perm);
    tlb_invalidate(pgdir, la);
    if (old_page != NULL && old_page != page)
    {
        page_release_mapping(old_page);
    }
    return 0;
}

// page_remove - clear the mapping at linear address la and drop its reference
void page_remove(pde_t *pgdir, uintptr_t la)
{
    pte_t *ptep = get_pte(pgdir, la, 0);
    if (ptep == NULL)
    {
        return;
    }
    page_remove_pte(pgdir, la, ptep);
}


// invalidate a TLB entry, but only if the page tables being
// edited are the ones currently in use by the processor.
void tlb_invalidate(pde_t *pgdir, uintptr_t la)
{
    asm volatile("sfence.vma %0" : : "r"(la));
}

// pgdir_alloc_page - call alloc_page & page_insert functions to
//                  - allocate a page size memory & setup an addr map
//                  - pa<->la with linear address la and the PDT pgdir
struct Page *pgdir_alloc_page(pde_t *pgdir, uintptr_t la, uint32_t perm)
{
    struct Page *page = alloc_page();
    if (page != NULL)
    {
        if (page_insert(pgdir, page, la, perm) != 0)
        {
            free_page(page);
            return NULL;
        }
        // swap_map_swappable(check_mm_struct, la, page, 0);
        page->pra_vaddr = la;
        assert(page_ref(page) == 1);
        // cprintf("get No. %d  page: pra_vaddr %x, pra_link.prev %x,
        // pra_link_next %x in pgdir_alloc_page\n", (page-pages),
        // page->pra_vaddr,page->pra_page_link.prev,
        // page->pra_page_link.next);
    }

    return page;
}

static void check_alloc_page(void)
{
    pmm_manager->check();
    cprintf("check_alloc_page() succeeded!\n");
}

static void check_pgdir(void)
{
    // assert(npage <= KMEMSIZE / PGSIZE);
    // The memory starts at 2GB in RISC-V
    // so npage is always larger than KMEMSIZE / PGSIZE
    size_t nr_free_store;

    nr_free_store = nr_free_pages();

    assert(npage <= KERNTOP / PGSIZE);
    assert(boot_pgdir_va != NULL && (uint32_t)PGOFF(boot_pgdir_va) == 0);
    assert(get_page(boot_pgdir_va, 0x0, NULL) == NULL);

    struct Page *p1, *p2;
    p1 = alloc_page();
    assert(page_insert(boot_pgdir_va, p1, 0x0, 0) == 0);

    pte_t *ptep;
    assert((ptep = get_pte(boot_pgdir_va, 0x0, 0)) != NULL);
    assert(pte2page(*ptep) == p1);
    assert(page_ref(p1) == 1);

    ptep = (pte_t *)KADDR(PDE_ADDR(boot_pgdir_va[0]));
    ptep = (pte_t *)KADDR(PDE_ADDR(ptep[0])) + 1;
    assert(get_pte(boot_pgdir_va, PGSIZE, 0) == ptep);

    p2 = alloc_page();
    assert(page_insert(boot_pgdir_va, p2, PGSIZE, PTE_U | PTE_W) == 0);
    assert((ptep = get_pte(boot_pgdir_va, PGSIZE, 0)) != NULL);
    assert(*ptep & PTE_U);
    assert(*ptep & PTE_W);
    assert(boot_pgdir_va[0] & PTE_U);
    assert(PTE_TABLE(boot_pgdir_va[0]));
    assert(page_ref(p2) == 1);

    assert(page_insert(boot_pgdir_va, p1, PGSIZE, 0) == 0);
    assert(page_ref(p1) == 2);
    assert(page_ref(p2) == 0);
    assert((ptep = get_pte(boot_pgdir_va, PGSIZE, 0)) != NULL);
    assert(pte2page(*ptep) == p1);
    assert((*ptep & PTE_U) == 0);

    page_remove(boot_pgdir_va, 0x0);
    assert(page_ref(p1) == 1);
    assert(page_ref(p2) == 0);

    page_remove(boot_pgdir_va, PGSIZE);
    assert(page_ref(p1) == 0);
    assert(page_ref(p2) == 0);

    assert(page_ref(pde2page(boot_pgdir_va[0])) == 1);

    pde_t *pd1 = boot_pgdir_va, *pd0 = page2kva(pde2page(boot_pgdir_va[0]));
    free_page(pde2page(pd0[0]));
    free_page(pde2page(pd1[0]));
    boot_pgdir_va[0] = 0;
    flush_tlb();

    assert(nr_free_store == nr_free_pages());

    cprintf("check_pgdir() succeeded!\n");
}

static void check_boot_pgdir(void)
{
    size_t nr_free_store;
    pte_t *ptep;
    int i;

    nr_free_store = nr_free_pages();

    for (i = ROUNDDOWN(KERNBASE, PGSIZE); i < npage * PGSIZE; i += PGSIZE)
    {
        assert((ptep = get_pte(boot_pgdir_va, (uintptr_t)KADDR(i), 0)) != NULL);
        assert(PTE_ADDR(*ptep) == i);
    }

    assert(boot_pgdir_va[0] == 0);

    struct Page *p;
    p = alloc_page();
    assert(page_insert(boot_pgdir_va, p, 0x100, PTE_W | PTE_R) == 0);
    assert(page_ref(p) == 1);
    assert(page_insert(boot_pgdir_va, p, 0x100 + PGSIZE, PTE_W | PTE_R) == 0);
    assert(page_ref(p) == 2);

    const char *str = "ucore: Hello world!!";
    strcpy((void *)0x100, str);
    assert(strcmp((void *)0x100, (void *)(0x100 + PGSIZE)) == 0);

    *(char *)(page2kva(p) + 0x100) = '\0';
    assert(strlen((const char *)0x100) == 0);

    pde_t *pd1 = boot_pgdir_va, *pd0 = page2kva(pde2page(boot_pgdir_va[0]));
    free_page(p);
    free_page(pde2page(pd0[0]));
    free_page(pde2page(pd1[0]));
    boot_pgdir_va[0] = 0;
    flush_tlb();

    assert(nr_free_store == nr_free_pages());

    cprintf("check_boot_pgdir() succeeded!\n");
}

// perm2str - use string 'u,r,w,-' to present the permission
static const char *perm2str(int perm)
{
    static char str[4];
    str[0] = (perm & PTE_U) ? 'u' : '-';
    str[1] = 'r';
    str[2] = (perm & PTE_W) ? 'w' : '-';
    str[3] = '\0';
    return str;
}

// get_pgtable_items - In [left, right] range of PDT or PT, find a continuous
// linear addr space
//                  - (left_store*X_SIZE~right_store*X_SIZE) for PDT or PT
//                  - X_SIZE=PTSIZE=4M, if PDT; X_SIZE=PGSIZE=4K, if PT
// paramemters:
//  left:        no use ???
//  right:       the high side of table's range
//  start:       the low side of table's range
//  table:       the beginning addr of table
//  left_store:  the pointer of the high side of table's next range
//  right_store: the pointer of the low side of table's next range
//  return value: 0 - not a invalid item range, perm - a valid item range with
//  perm permission
static int get_pgtable_items(size_t left, size_t right, size_t start,
                             uintptr_t *table, size_t *left_store,
                             size_t *right_store)
{
    if (start >= right)
    {
        return 0;
    }
    while (start < right && !(table[start] & PTE_V))
    {
        start++;
    }
    if (start < right)
    {
        if (left_store != NULL)
        {
            *left_store = start;
        }
        int perm = (table[start++] & PTE_USER);
        while (start < right && (table[start] & PTE_USER) == perm)
        {
            start++;
        }
        if (right_store != NULL)
        {
            *right_store = start;
        }
        return perm;
    }
    return 0;
}

// print_pt_range - print the valid leaf mappings of one page table
static void print_pt_range(uintptr_t *pt, uintptr_t base)
{
    size_t left = 0, right = 0;
    while (get_pgtable_items(0, NPTEENTRY, left, pt, &left, &right) != 0)
    {
        cprintf("  |-- PTE(%03lx) %010lx-%010lx %010lx %s\n",
                (unsigned long)(right - left),
                (unsigned long)(base + left * PGSIZE),
                (unsigned long)(base + right * PGSIZE),
                (unsigned long)pt[left], perm2str(pt[left]));
        left = right;
    }
}

// print_pgdir - print the valid mappings and permissions of the current
//             - address space, recognizing large-page leaves
void print_pgdir(void)
{
    pde_t *pgdir = boot_pgdir_va;
    if (current != NULL && current->mm != NULL && current->mm->pgdir != NULL)
    {
        pgdir = current->mm->pgdir;
    }

    cprintf("-------------------- BEGIN --------------------\n");
    uintptr_t *pd1 = (uintptr_t *)pgdir;
    for (size_t i1 = 0; i1 < NPDEENTRY; i1++)
    {
        uintptr_t pde1 = pd1[i1];
        if (!(pde1 & PTE_V))
        {
            continue;
        }
        uintptr_t base1 = i1 * PDSIZE;
        if (!PTE_TABLE(pde1))
        {
            // 1GB large-page leaf at the top level
            cprintf("PDE(%03x) %010lx-%010lx %010lx %s\n", 1,
                    (unsigned long)base1,
                    (unsigned long)(base1 + PDSIZE),
                    (unsigned long)pde1, perm2str(pde1));
            continue;
        }
        cprintf("PDE(%03x) %010lx-%010lx %010lx %s\n", 1,
                (unsigned long)base1,
                (unsigned long)(base1 + PDSIZE),
                (unsigned long)pde1, perm2str(pde1));

        uintptr_t *pd0 = (uintptr_t *)KADDR(PDE_ADDR(pde1));
        for (size_t i0 = 0; i0 < NPDEENTRY; i0++)
        {
            uintptr_t pde0 = pd0[i0];
            if (!(pde0 & PTE_V))
            {
                continue;
            }
            uintptr_t base0 = base1 + i0 * PTSIZE;
            if (!PTE_TABLE(pde0))
            {
                // 2MB large-page leaf at the middle level
                cprintf("  |-- PDE(%03x) %010lx-%010lx %010lx %s\n", 1,
                        (unsigned long)base0,
                        (unsigned long)(base0 + PTSIZE),
                        (unsigned long)pde0, perm2str(pde0));
                continue;
            }
            uintptr_t *pt = (uintptr_t *)KADDR(PDE_ADDR(pde0));
            print_pt_range(pt, base0);
        }
    }
    cprintf("--------------------- END ---------------------\n");
}
