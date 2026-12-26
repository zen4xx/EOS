#include "mt.h"
#include "../libc/stdlib.h"
#include "../libc/memory.h"
#include "../libc/string.h"
#include "../libc/stdint.h"
#include "../cpu/gdt.h"
#include "../kernel/as.h"
#include "../kernel/paging.h"
#include "../kernel/alloc.h"

#define MAX_TASKS        16
#define TASK_STACK_SIZE  4096
#define MIN_STACK_SIZE   1024

#define MAX_FD 16

#define SCHED_INT        0x30

#define TASK_ALLOC(size) malloc(size)
#define TASK_FREE(ptr)   free(ptr)
#define KTASK_ALLOC(size) kmalloc(size)
#define KTASK_FREE(ptr)   kfree(ptr)

enum {
    TASK_FREE = 0,
    TASK_READY,
    TASK_RUNNING,
    TASK_DEAD,
    TASK_BLOCKED,
    TASK_ZOMBIE,
    TASK_UNUSED
};

//the size of the task structur is 64 bytes, and this is equal to the cache line on the x86_64 and ARM64 CPUs
struct task {
    uint64_t kernel_rsp;
    uint64_t kernel_stack_top;
    void *kernel_stack;
    void *user_stack;

    char **argv; // memory for arguments
    fd_table_t *table;
    addr_space_t *as;

    uint32_t stack_size;
    uint16_t argc;
    char state;
    char is_fg;
};
_Static_assert(sizeof(struct task) == 64, "struct task must stay one cache line");

struct irq_frame {
    uint64_t r15, r14, r13, r12, r11, r10, r9, r8;  // offsets 0-56
    uint64_t rbp, rdi, rsi, rdx, rcx, rbx, rax;     // offsets 64-112
    uint64_t rip, cs, rflags, rsp, ss;               // offsets 120-152
} __attribute__((packed));

static struct task tasks[MAX_TASKS];
static volatile int current_task = -1;
static volatile int num_fg_task = 0;
static volatile char kill_fg;
volatile int scheduler_enabled = 0;

extern void task_start(void);
extern void start_task(uint64_t rsp);

static inline uint64_t enter_critical(void)
{
    uint64_t flags;
    asm volatile(
        "pushfq\n\t"
        "cli\n\t"
        "popq %0"
        : "=r"(flags)
        :
        : "memory", "cc"
    );
    return flags;
}

static inline void exit_critical(uint64_t flags)
{
    asm volatile(
        "pushq %0\n\t"
        "popfq"
        :
        : "r"(flags)
        : "memory", "cc"
    );
}

static int pick_next(int cur)
{
    for (int i = 1; i <= MAX_TASKS; i++) {
        int idx = (cur + i) % MAX_TASKS;
        if (tasks[idx].state == TASK_READY) {
            return idx;
        }
    }
    return -1;
}

uint64_t schedule_handler(uint64_t rsp)
{
    if (!scheduler_enabled) {
        return rsp;
    }

    if (current_task >= 0) {
        tasks[current_task].kernel_rsp = rsp;

        if (tasks[current_task].state == TASK_RUNNING) {
            tasks[current_task].state = TASK_READY;
        }
    }

    int next = pick_next(current_task);

    if (next < 0) {
        if (current_task >= 0 && tasks[current_task].state != TASK_DEAD) {
            tasks[current_task].state = TASK_RUNNING;
            return tasks[current_task].kernel_rsp;
        }

        for (;;) {
            asm volatile("cli; hlt");
        }
    }

    current_task = next;
    tasks[current_task].state = TASK_RUNNING;

    tss_set_kernel_stack(tasks[current_task].kernel_stack_top);

    uint64_t root = tasks[current_task].as ? tasks[current_task].as->cr3
                                           : paging_kernel_cr3();
    if (root != paging_active_cr3())
        paging_switch(root);

    return tasks[current_task].kernel_rsp;
}

void yield(void)
{
    if (!scheduler_enabled) return;
    if (current_task < 0) return;

    asm volatile("int $0x30" ::: "memory");
}

void task_exit(void)
{
    asm volatile("cli" ::: "memory");

    if (current_task >= 0) {
        struct task *t = &tasks[current_task];

        if (t->table) {
            for (int i = 0; i < t->table->max_fd; i++)
                fd_close(t->table, i);
            fd_table_free(t->table);
            t->table = NULL;
        }

        t->state = TASK_DEAD;
        if (t->is_fg == 1) {
            t->is_fg = 0;
            _is_current_task_foreground = 0;
            --num_fg_task;
        }
    }

    asm volatile("int $0x30" ::: "memory");
    for (;;) asm volatile("cli; hlt");
}

int task_create_ex(void (*entry)(int, char**), int argc, char** argv, uint64_t stack_size, char is_foreground, char is_user_space, vfs_file_t *fd0, vfs_file_t *fd1, vfs_file_t *fd2, uint64_t image_base, uint64_t image_size, addr_space_t *as)
{
    if (entry == 0) return -1;
    if (stack_size > 0xFFFFFFF0ULL) return -1;
    if (argc < 0 || argc > 65535) return -1;

    (void)image_base;
    (void)image_size;

    if (stack_size < MIN_STACK_SIZE) {
        stack_size = MIN_STACK_SIZE;
    }

    uint64_t alloc_size = stack_size + 16;
    uint64_t flags = enter_critical();

    int i;
    for (i = 0; i < MAX_TASKS; i++) {
        if (tasks[i].state == TASK_FREE) break;
    }

    if (i == MAX_TASKS) {
        exit_critical(flags);
        return -1;
    }

    void *kstack = KTASK_ALLOC(alloc_size);
    if (!kstack) {
        exit_critical(flags);
        return -2;
    }
    uint64_t ktop = ((uint64_t)kstack + stack_size) & ~15ULL;
    uint64_t utop = 0;
    void* ustack = NULL;
    if (is_user_space)
    {
        ustack = TASK_ALLOC(alloc_size);
        if (!ustack)
        {
            KTASK_FREE(kstack);
            exit_critical(flags);
            return -2;
        }
        utop = ((uint64_t)ustack + stack_size) & ~15ULL;
    }

    struct irq_frame *f = (struct irq_frame *)(ktop - sizeof(struct irq_frame));
    memset(f, 0, sizeof(struct irq_frame));

    fd_table_t* fd_table = fd_table_alloc(MAX_FD);
    
    if(!fd_table)
    {
        TASK_FREE(ustack);
        KTASK_FREE(kstack);
        exit_critical(flags);
        return -2;
    }

    // stdin
    if (fd0) fd_install(fd_table, fd0);
    else     fd_open(fd_table, "/dev/kbd", O_RDONLY);
    // stdout
    if (fd1) fd_install(fd_table, fd1);
    else     fd_open(fd_table, "/dev/console", O_WRONLY);
    // stderr
    if (fd2) fd_install(fd_table, fd2);
    else     fd_open(fd_table, "/dev/console", O_WRONLY);

    f->r12 = (uint64_t)entry;
    f->r13 = (uint64_t)argc;

    char **task_argv = NULL;

    if (argc > 0)
    {
        task_argv = malloc(argc * sizeof(char*));
        if (task_argv)
        {
            for (int i = 0; i < argc; ++i)
            {
                size_t len = strlen(argv[i]) + 1; // +1 for '\0'
                task_argv[i] = malloc(len);
                if (!task_argv[i])
                {
                    for (int j = 0; j < i; ++j) // delete everything that was just created
                    {
                        free(task_argv[j]);
                    }
                    free(task_argv);
                    task_argv = NULL;
                    goto argv_fail;
                }
                memcpy(task_argv[i], argv[i], len); // copying to new array
            }
        }
    }

argv_fail:

    f->r14 = (uint64_t)task_argv;

    addr_space_t *task_as = NULL;
    if (is_user_space)
    {
        task_as = as ? as : as_create();
        if (!task_as)
        {
            for (int j = 0; j < fd_table->max_fd; j++)
                fd_close(fd_table, j);
            fd_table_free(fd_table);
            if (task_argv)
            {
                for (int j = 0; j < argc; ++j) free(task_argv[j]);
                free(task_argv);
            }
            TASK_FREE(ustack);
            KTASK_FREE(kstack);
            exit_critical(flags);
            return -2;
        }
    }

    f->rip = (uint64_t)task_start;

    if (is_user_space)
    {
        f->cs = USER_CS;
        f->ss = USER_SS;
        f->rsp = utop;
    }
    else {
        f->cs = KERNEL_CS;
        f->ss = KERNEL_DS;
        f->rsp = ktop;
    }

    f->rflags = 0x202;

    tasks[i].kernel_rsp = (uint64_t)f;
    tasks[i].kernel_stack_top = ktop;
    tasks[i].state = TASK_READY;
    tasks[i].kernel_stack = kstack;
    tasks[i].user_stack = ustack;
    tasks[i].stack_size = (uint32_t)alloc_size;
    tasks[i].argv = task_argv;
    tasks[i].argc = (uint16_t)argc;
    tasks[i].table = fd_table;
    tasks[i].as = task_as;

    if (num_fg_task == 0) {
        tasks[i].is_fg = is_foreground;
        if (is_foreground == 1) {
            _is_current_task_foreground = 1;
            ++num_fg_task;
        }
    } else {
        tasks[i].is_fg = 0;
    }
    exit_critical(flags);
    return i;
}

int task_create(void (*entry)(int, char**), int argc, char** argv, char is_foreground, char is_user_space)
{
    return task_create_ex(entry, argc, argv, TASK_STACK_SIZE, is_foreground, is_user_space, NULL, NULL, NULL, 0, 0, NULL);
}

void task_reap(void)
{
    uint64_t flags = enter_critical();

    for (int i = 0; i < MAX_TASKS; i++) {
        if (i == current_task) continue;

        if (tasks[i].state == TASK_DEAD)
            goto kill;

        if (kill_fg && tasks[i].is_fg)
        {
            _is_current_task_foreground = 0;
            --num_fg_task;
            kill_fg = 0;
            goto kill;
        }

        continue; // if task shoudnt kill then just continue

        kill:
        {
            if (tasks[i].kernel_stack) {
                KTASK_FREE(tasks[i].kernel_stack);
                tasks[i].kernel_stack = 0;
            }
            if (tasks[i].user_stack) {
                TASK_FREE(tasks[i].user_stack);
                tasks[i].user_stack = 0;
            }
            tasks[i].stack_size = 0;
            tasks[i].kernel_rsp = 0;
            tasks[i].kernel_stack_top = 0;
            tasks[i].state = TASK_FREE;

            if (tasks[i].table) { // in case of a task that died without task_exit
                for (int j = 0; j < tasks[i].table->max_fd; j++)
                    fd_close(tasks[i].table, j);
                fd_table_free(tasks[i].table);
                tasks[i].table = NULL;
            }

            if (tasks[i].argv)
            {
                for (int j = 0; j < tasks[i].argc; ++j)
                {
                    free(tasks[i].argv[j]);
                }
                free(tasks[i].argv);
                tasks[i].argv = NULL;
            }

            if (tasks[i].as) {
                as_destroy(tasks[i].as);
                tasks[i].as = NULL;
            }
        }
    }

    exit_critical(flags);
}

void start_first_task(void) {
    uint64_t flags = enter_critical();
    int first = pick_next(-1);

    if (first < 0) {
        exit_critical(flags);
        for (;;) {
            asm volatile("sti; hlt");
        }
    }

    current_task = first;
    tasks[first].state = TASK_RUNNING;
    tss_set_kernel_stack(tasks[first].kernel_stack_top);

    uint64_t root = tasks[first].as ? tasks[first].as->cr3 : paging_kernel_cr3();
    if (root != paging_active_cr3())
        paging_switch(root);

    scheduler_enabled = 1;

    start_task(tasks[first].kernel_rsp);
    __builtin_unreachable();
}

fd_table_t* get_current_fd_table()
{
    return tasks[current_task].table;
}

addr_space_t *get_current_as(void)
{
    if (current_task < 0) return NULL;
    return tasks[current_task].as;
}

int task_finished(int id)
{
    if (id < 0 || id >= MAX_TASKS)
        return 1;

    char s = tasks[id].state;
    return s == TASK_DEAD || s == TASK_FREE;
}

void task_wait(int id)
{
    while (!task_finished(id))
        yield();
}

void task_kill(int id)
{
    asm volatile("cli" ::: "memory");

    if (id >= 0) {
        struct task *t = &tasks[id];

        if (t->table) {
            for (int i = 0; i < t->table->max_fd; i++)
                fd_close(t->table, i);
            fd_table_free(t->table);
            t->table = NULL;
        }

        t->state = TASK_DEAD;
        if (t->is_fg == 1) {
            t->is_fg = 0;
            _is_current_task_foreground = 0;
            --num_fg_task;
        }
    }

    asm volatile("int $0x30" ::: "memory");
    for (;;) asm volatile("cli; hlt");
}

void task_kill_fg(void)
{
    if (num_fg_task > 0)
        kill_fg = 1;
}

int get_current_task(void)
{
    return current_task;
}