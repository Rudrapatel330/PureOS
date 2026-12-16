#include "arch/sys_arch.h"
#include "lwip/opt.h"
#include "lwip/sys.h"
#include "lwip/err.h"

extern uint32_t kmalloc(uint32_t size);
extern void kfree(void *ptr);
extern uint64_t get_timer_ms_hires();
extern void print_serial(const char *);
extern void net_drain_nic(void);

static void yield(void) {
    net_drain_nic();
    __asm__ volatile("sti\n\tnop\n\tint $49\n\tcli");
}

// ---- Wait bounding + recovery registry ----
// All blocking waits below are bounded so a stalled peer (or an orphaned lock
// held by a killed task) can never wedge the whole system.  Every mutex/mbox
// is registered so hang_recover() (in src/kernel/hang.c) can reset them.
#define LWIP_WAIT_MAX_MS 2000
#define LWIP_MAX_TRACKED_LOCKS 64

static sys_mutex_t *g_mutex_slots[LWIP_MAX_TRACKED_LOCKS];
static int g_mutex_slot_count = 0;
static sys_mbox_t *g_mbox_slots[LWIP_MAX_TRACKED_LOCKS];
static int g_mbox_slot_count = 0;

static void register_mutex(sys_mutex_t *mutex) {
    if (g_mutex_slot_count < LWIP_MAX_TRACKED_LOCKS) {
        g_mutex_slots[g_mutex_slot_count++] = mutex;
    }
}

static void unregister_mutex(sys_mutex_t *mutex) {
    for (int i = 0; i < g_mutex_slot_count; i++) {
        if (g_mutex_slots[i] == mutex) {
            g_mutex_slots[i] = g_mutex_slots[--g_mutex_slot_count];
            return;
        }
    }
}

static void register_mbox(sys_mbox_t *mbox) {
    if (g_mbox_slot_count < LWIP_MAX_TRACKED_LOCKS) {
        g_mbox_slots[g_mbox_slot_count++] = mbox;
    }
}

static void unregister_mbox(sys_mbox_t *mbox) {
    for (int i = 0; i < g_mbox_slot_count; i++) {
        if (g_mbox_slots[i] == mbox) {
            g_mbox_slots[i] = g_mbox_slots[--g_mbox_slot_count];
            return;
        }
    }
}

// Reset every registered lock so blocked callers can proceed (and then error
// out via their own timeouts). IRQ-safe. Called by the hang watchdog.
void lwip_recover(void) {
    for (int i = 0; i < g_mbox_slot_count; i++) {
        sys_mbox_t *mbox = g_mbox_slots[i];
        if (mbox && *mbox) {
            __atomic_clear(&((*mbox)->lock), __ATOMIC_RELEASE);
            (*mbox)->head = 0;
            (*mbox)->tail = 0;
            if ((*mbox)->sem) {
                __atomic_store_n(&((*mbox)->sem->count), 0, __ATOMIC_SEQ_CST);
            }
        }
    }
    for (int i = 0; i < g_mutex_slot_count; i++) {
        sys_mutex_t *mutex = g_mutex_slots[i];
        if (mutex && *mutex) {
            __atomic_clear(&((*mutex)->locked), __ATOMIC_RELEASE);
        }
    }
}

u32_t sys_now(void) {
    return (u32_t)get_timer_ms_hires();
}

void sys_init(void) {
    print_serial("LWIP: sys_init\n");
}

sys_prot_t sys_arch_protect(void) {
    uint64_t flags;
    __asm__ volatile("pushfq\n\tpopq %0\n\tcli" : "=r"(flags));
    return (sys_prot_t)flags;
}

void sys_arch_unprotect(sys_prot_t pval) {
    if (pval & (1 << 9)) {
        __asm__ volatile("sti");
    }
}

err_t sys_sem_new(sys_sem_t *sem, u8_t count) {
    *sem = (sys_sem_t)kmalloc(sizeof(struct sys_sem_t));
    if (*sem == NULL) return ERR_MEM;
    (*sem)->count = count;
    (*sem)->waiting = 0;
    return ERR_OK;
}

void sys_sem_free(sys_sem_t *sem) {
    if (sem && *sem) {
        kfree(*sem);
        *sem = NULL;
    }
}

void sys_sem_signal(sys_sem_t *sem) {
    __atomic_add_fetch(&((*sem)->count), 1, __ATOMIC_SEQ_CST);
}

u32_t sys_arch_sem_wait(sys_sem_t *sem, u32_t timeout) {
    u32_t start_time = sys_now();
    // Bound infinite waits so a never-signaled semaphore cannot hang the OS.
    if (timeout == 0 || timeout > LWIP_WAIT_MAX_MS) {
        timeout = LWIP_WAIT_MAX_MS;
    }
    __atomic_add_fetch(&((*sem)->waiting), 1, __ATOMIC_SEQ_CST);
    
    while ((*sem)->count == 0) {
        if ((sys_now() - start_time) >= timeout) {
            __atomic_sub_fetch(&((*sem)->waiting), 1, __ATOMIC_SEQ_CST);
            return SYS_ARCH_TIMEOUT;
        }
        net_drain_nic();
        extern void timer_wait(uint32_t ticks);
        timer_wait(1);
    }
    
    __atomic_sub_fetch(&((*sem)->waiting), 1, __ATOMIC_SEQ_CST);
    __atomic_sub_fetch(&((*sem)->count), 1, __ATOMIC_SEQ_CST);
    
    return sys_now() - start_time;
}

err_t sys_mutex_new(sys_mutex_t *mutex) {
    *mutex = (sys_mutex_t)kmalloc(sizeof(struct sys_mutex_t));
    if (*mutex == NULL) return ERR_MEM;
    (*mutex)->locked = 0;
    register_mutex(mutex);
    return ERR_OK;
}

void sys_mutex_free(sys_mutex_t *mutex) {
    if (mutex && *mutex) {
        unregister_mutex(mutex);
        kfree(*mutex);
        *mutex = NULL;
    }
}

void sys_mutex_lock(sys_mutex_t *mutex) {
    u32_t start = sys_now();
    while (__atomic_test_and_set(&((*mutex)->locked), __ATOMIC_ACQUIRE)) {
        // If the lock is held for too long it is almost certainly orphaned
        // (the owner task died or stalled). Force-clear it and proceed.
        if ((sys_now() - start) >= LWIP_WAIT_MAX_MS) {
            __atomic_clear(&((*mutex)->locked), __ATOMIC_RELEASE);
            break;
        }
        yield();
    }
}

void sys_mutex_unlock(sys_mutex_t *mutex) {
    __atomic_clear(&((*mutex)->locked), __ATOMIC_RELEASE);
}

err_t sys_mbox_new(sys_mbox_t *mbox, int size) {
    *mbox = (sys_mbox_t)kmalloc(sizeof(struct sys_mbox_t));
    if (*mbox == NULL) return ERR_MEM;
    
    (*mbox)->size = size;
    (*mbox)->head = 0;
    (*mbox)->tail = 0;
    (*mbox)->messages = (void**)kmalloc(sizeof(void*) * size);
    (*mbox)->lock = 0;
    
    sys_sem_new(&((*mbox)->sem), 0);
    register_mbox(mbox);
    
    return ERR_OK;
}

void sys_mbox_free(sys_mbox_t *mbox) {
    if (mbox && *mbox) {
        unregister_mbox(mbox);
        sys_sem_free(&((*mbox)->sem));
        kfree((*mbox)->messages);
        kfree(*mbox);
        *mbox = NULL;
    }
}

void sys_mbox_post(sys_mbox_t *mbox, void *msg) {
    u32_t start = sys_now();
    while (1) {
        while (__atomic_test_and_set(&((*mbox)->lock), __ATOMIC_ACQUIRE)) {
            if ((sys_now() - start) >= LWIP_WAIT_MAX_MS) return; // drop
            yield();
        }
        if ((((*mbox)->head + 1) % (*mbox)->size) == (*mbox)->tail) {
            __atomic_clear(&((*mbox)->lock), __ATOMIC_RELEASE);
            // mbox full: wait for the consumer to drain, but never forever.
            if ((sys_now() - start) >= LWIP_WAIT_MAX_MS) return; // drop
            yield();
        } else {
            (*mbox)->messages[(*mbox)->head] = msg;
            (*mbox)->head = ((*mbox)->head + 1) % (*mbox)->size;
            __atomic_clear(&((*mbox)->lock), __ATOMIC_RELEASE);
            sys_sem_signal(&((*mbox)->sem));
            break;
        }
    }
}

err_t sys_mbox_trypost(sys_mbox_t *mbox, void *msg) {
    while (__atomic_test_and_set(&((*mbox)->lock), __ATOMIC_ACQUIRE)) yield();
    if ((((*mbox)->head + 1) % (*mbox)->size) == (*mbox)->tail) {
        __atomic_clear(&((*mbox)->lock), __ATOMIC_RELEASE);
        return ERR_MEM;
    }
    
    (*mbox)->messages[(*mbox)->head] = msg;
    (*mbox)->head = ((*mbox)->head + 1) % (*mbox)->size;
    __atomic_clear(&((*mbox)->lock), __ATOMIC_RELEASE);
    
    sys_sem_signal(&((*mbox)->sem));
    return ERR_OK;
}

u32_t sys_arch_mbox_fetch(sys_mbox_t *mbox, void **msg, u32_t timeout) {
    u32_t time_waited = sys_arch_sem_wait(&((*mbox)->sem), timeout);
    if (time_waited == SYS_ARCH_TIMEOUT) {
        return SYS_ARCH_TIMEOUT;
    }
    
    while (__atomic_test_and_set(&((*mbox)->lock), __ATOMIC_ACQUIRE)) yield();
    if (msg != NULL) {
        *msg = (*mbox)->messages[(*mbox)->tail];
    }
    (*mbox)->tail = ((*mbox)->tail + 1) % (*mbox)->size;
    __atomic_clear(&((*mbox)->lock), __ATOMIC_RELEASE);
    
    return time_waited;
}

u32_t sys_arch_mbox_tryfetch(sys_mbox_t *mbox, void **msg) {
    while (__atomic_test_and_set(&((*mbox)->lock), __ATOMIC_ACQUIRE)) yield();
    if ((*mbox)->head == (*mbox)->tail) {
        __atomic_clear(&((*mbox)->lock), __ATOMIC_RELEASE);
        return SYS_MBOX_EMPTY;
    }
    
    if (msg != NULL) {
        *msg = (*mbox)->messages[(*mbox)->tail];
    }
    (*mbox)->tail = ((*mbox)->tail + 1) % (*mbox)->size;
    __atomic_clear(&((*mbox)->lock), __ATOMIC_RELEASE);
    
    __atomic_sub_fetch(&(((*mbox)->sem)->count), 1, __ATOMIC_SEQ_CST);
    
    return 0;
}

int sys_mbox_valid(sys_mbox_t *mbox) {
    return (mbox != NULL && *mbox != NULL);
}

void sys_mbox_set_invalid(sys_mbox_t *mbox) {
    if (mbox) *mbox = NULL;
}

int sys_sem_valid(sys_sem_t *sem) {
    return (sem != NULL && *sem != NULL);
}

void sys_sem_set_invalid(sys_sem_t *sem) {
    if (sem) *sem = NULL;
}

err_t sys_mbox_trypost_fromisr(sys_mbox_t *mbox, void *msg) {
    return sys_mbox_trypost(mbox, msg);
}

extern void *create_task(void (*entry)(), char *name);

// Global argument pointer for lwIP tcpip_thread hack
void *g_lwip_thread_arg = NULL;
lwip_thread_fn g_lwip_thread_func = NULL;

static void lwip_thread_wrapper() {
    if (g_lwip_thread_func) {
        g_lwip_thread_func(g_lwip_thread_arg);
    }
    while(1) yield();
}

sys_thread_t sys_thread_new(const char *name, lwip_thread_fn thread, void *arg, int stacksize, int prio) {
    (void)stacksize;
    (void)prio;
    
    g_lwip_thread_func = thread;
    g_lwip_thread_arg = arg;
    
    print_serial("LWIP: Creating thread ");
    print_serial(name);
    print_serial("\n");
    
    void *t = create_task(lwip_thread_wrapper, (char*)name);
    return (sys_thread_t)t;
}
