/**
 * @file    rtos_task.c
 * @brief   任务管理实现
 *
 * @details 实现任务创建/删除/延时/挂起/恢复/优先级调整/任务通知。
 *          所有修改内核数据结构的 API 都通过临界区保护。
 *
 *          任务生命周期:
 *            create -> READY -> RUNNING -> (delay/blocked) -> READY -> ...
 *                  -> delete -> TCB 回收(若动态分配)
 *
 *          栈溢出检测: 空闲巡检检查保存的栈指针，方法2还检查实际栈底。
 *          任务通知: 轻量级同步，无独立对象，直接写 TCB 字段。
 */
#include "rtos_task.h"

#include <stdbool.h>
#include <string.h>

#include "rtos_heap.h"
#include "rtos_internal.h"
#include "rtos_perf.h"
#include "rtos_sched.h"

/** @brief 通知状态枚举(内部)。 */
#define NOTIFY_IDLE 0U
#define NOTIFY_PENDING 1U
#define NOTIFY_RECEIVED 2U

/** @brief 栈溢出检测魔数。 */
#define RTOS_STACK_MAGIC (0xDEADBEEFU)

/* ============================== 延迟释放(自删除场景) ============================== */
/* 当任务自删除且为动态分配时, TCB 与栈不可立即释放: PendSV 切换上下文时仍需
 * 写入 current_tcb->top_of_stack。先把 TCB 链入此表，待 PendSV 切出后，
 * 由 Idle 或创建动态任务的线程回收。
 *
 * 链表使用 TCB 的 next_ready 字段复用为链表指针(任务已删除, 不在就绪表)。
 * 操作均在临界区内, 无需额外同步。 */
static rtos_tcb_t *s_pending_free_list = NULL;
static uint32_t s_pending_free_count;

enum {
    TASK_REGISTRY_BUCKET_COUNT = 16U,
    /* 初始帧、FPU 异常现场及进入任务后的调用余量，单位为 32 位栈字。 */
    TASK_MIN_STACK_WORDS = 96U,
};

typedef struct task_create_config {
    rtos_tcb_t *tcb;
    rtos_stack_t *stack_buffer;
    rtos_task_func_t entry;
    void *arg;
    const char *name;
    uint32_t stack_size;
    rtos_prio_t priority;
    rtos_bool_t is_static;
} task_create_config_t;

#if defined(RTOS_HIL_AUDIT_PENDSV)
void audit_task_constructing_hook(rtos_tcb_t *tcb);
#endif

static rtos_tcb_t *s_task_registry[TASK_REGISTRY_BUCKET_COUNT];

static inline uint32_t task_registry_bucket(const rtos_tcb_t *tcb)
{
    const uintptr_t address = (uintptr_t)tcb;
    /* Fold address bits above the mandatory alignment so regular TCB strides
     * do not all select the same bucket. The pointer itself is never read. */
    const uintptr_t hash = (address >> 2U) ^ (address >> 6U) ^ (address >> 10U);
    return (uint32_t)(hash & (TASK_REGISTRY_BUCKET_COUNT - 1U));
}

static rtos_bool_t task_spans_overlap(uintptr_t first, size_t first_size,
                                      uintptr_t second, size_t second_size)
{
    if (first <= second) {
        return (second - first < first_size) ? RTOS_TRUE : RTOS_FALSE;
    }
    return (first - second < second_size) ? RTOS_TRUE : RTOS_FALSE;
}

/* Static callers provide both spans. Reserve them together before writing
 * either span, including when another task is still constructing its stack. */
static rtos_status_t task_reserve_check(const rtos_tcb_t *tcb, const rtos_stack_t *stack_buf,
                                         uint32_t stack_size, rtos_bool_t is_static)
{
    const uintptr_t tcb_start = (uintptr_t)tcb;
    const uintptr_t stack_start = (uintptr_t)stack_buf;
    const size_t stack_bytes = (size_t)stack_size * sizeof(*stack_buf);
    const uint32_t bucket = task_registry_bucket(tcb);
    const uint32_t first = (is_static != RTOS_FALSE) ? 0U : bucket;
    const uint32_t end = (is_static != RTOS_FALSE) ? TASK_REGISTRY_BUCKET_COUNT : bucket + 1U;
    rtos_bool_t has_overlap = RTOS_FALSE;

    for (uint32_t index = first; index < end; ++index) {
        for (const rtos_tcb_t *task = s_task_registry[index]; task != NULL;
             task = task->next_all) {
            if (task == tcb) {
                return RTOS_ERR_ALREADY;
            }
            if (is_static != RTOS_FALSE) {
                const uintptr_t other_tcb = (uintptr_t)task;
                const uintptr_t other_stack = (uintptr_t)task->stack_base;
                const size_t other_bytes = (size_t)task->stack_size * sizeof(*stack_buf);

                if (task_spans_overlap(tcb_start, sizeof(*tcb), other_tcb, sizeof(*task)) ||
                    task_spans_overlap(tcb_start, sizeof(*tcb), other_stack, other_bytes) ||
                    task_spans_overlap(stack_start, stack_bytes, other_tcb, sizeof(*task)) ||
                    task_spans_overlap(stack_start, stack_bytes, other_stack, other_bytes)) {
                    has_overlap = RTOS_TRUE;
                }
            }
        }
    }
    return (has_overlap != RTOS_FALSE) ? RTOS_ERR_PARAM : RTOS_OK;
}

/* Public mutations may only operate on fully constructed live tasks. Lookup
 * first, then inspect the known registry node rather than an arbitrary handle. */
rtos_bool_t rtos_internal_task_is_live(const rtos_tcb_t *tcb)
{
    for (const rtos_tcb_t *task = s_task_registry[task_registry_bucket(tcb)]; task != NULL;
         task = task->next_all) {
        if (task == tcb) {
            return (task->state != RTOS_TASK_INITIALIZING) ? RTOS_TRUE : RTOS_FALSE;
        }
    }
    return RTOS_FALSE;
}

rtos_bool_t rtos_internal_object_has_waiters(const void *obj)
{
    for (uint32_t index = 0U; index < TASK_REGISTRY_BUCKET_COUNT; ++index) {
        for (const rtos_tcb_t *task = s_task_registry[index]; task != NULL;
             task = task->next_all) {
            if ((task->blocked_on == obj) && (task->wait_node.list_head != NULL)) {
                return RTOS_TRUE;
            }
        }
    }
    return RTOS_FALSE;
}

static void task_unregister(rtos_tcb_t *tcb)
{
    for (rtos_tcb_t **link = &s_task_registry[task_registry_bucket(tcb)]; *link != NULL;
         link = &(*link)->next_all) {
        if (*link == tcb) {
            *link = tcb->next_all;
            tcb->next_all = NULL;
            return;
        }
    }
}

/**
 * @brief 将已移出调度链表的动态自删任务加入待释放链表。
 */
static void defer_free_tcb(rtos_tcb_t *tcb)
{
    tcb->next_ready = s_pending_free_list;
    s_pending_free_list = tcb;
    ++s_pending_free_count;
}

/**
 * @brief 在任务上下文中回收已切出的一批动态自删任务。
 * @return 是否回收了待释放任务。
 */
static bool process_pending_free(void)
{
    RTOS_PORT_ENTER_CRITICAL();
    const uint32_t budget = s_pending_free_count;
    RTOS_PORT_EXIT_CRITICAL();

    bool is_reclaimed = false;
    for (uint32_t index = 0U; index < budget; ++index) {
        RTOS_PORT_ENTER_CRITICAL();
        rtos_tcb_t *const tcb = s_pending_free_list;
        /* 尚未切出的任务只能在链首，仍需要其栈和 TCB。 */
        if (tcb == NULL || tcb == rtos_kernel.current_tcb) {
            RTOS_PORT_EXIT_CRITICAL();
            break;
        }
        s_pending_free_list = tcb->next_ready;
        --s_pending_free_count;
        /* 每次只摘除一个任务，并在恢复调度前归还它的两块存储。 */
        rtos_heap_free(tcb->stack_base);
        rtos_heap_free(tcb);
        RTOS_PORT_EXIT_CRITICAL();
        is_reclaimed = true;
    }
    return is_reclaimed;
}

static void *task_allocate_storage(uint32_t size)
{
    void *storage = rtos_heap_alloc(size);
    if (storage == NULL && process_pending_free()) {
        storage = rtos_heap_alloc(size);
    }
    return storage;
}

/* ============================== 内部函数 ============================== */

/* [fix G-5] 原静态函数 check_stack_overflow 已内联进 idle 巡检
 * (钩子移出临界区后不再需要独立函数), 删除以避免死代码。 */

/**
 * @brief 任务退出函数(任务 entry 返回时调用)。
 * @details 任务函数不应返回。若返回，本函数将删除任务并切换。
 *          由 rtos_port_init_stack 作为初始 LR 装入, 必须为外部链接。
 */
void rtos_task_exit_handler(void)
{
    rtos_task_delete(NULL);
    while (1) {
    } /* 永不执行到此 */
}

static rtos_status_t reserve_task_storage(const task_create_config_t *config)
{
    rtos_tcb_t *const tcb = config->tcb;
    RTOS_PORT_ENTER_CRITICAL();
    const rtos_status_t status =
        task_reserve_check(tcb, config->stack_buffer, config->stack_size, config->is_static);
    if (status != RTOS_OK) {
        RTOS_PORT_EXIT_CRITICAL();
        return status;
    }

    /* 尚未完成的任务仅登记地址范围，防止并发构造复用 TCB 或栈。 */
    (void)memset(tcb, 0, sizeof(*tcb));
    tcb->is_static = config->is_static;
    tcb->priority = config->priority;
    tcb->base_priority = config->priority;
    tcb->state = RTOS_TASK_INITIALIZING;
    tcb->task_id = rtos_internal_alloc_task_id();
    tcb->notify_state = NOTIFY_IDLE;
    tcb->stack_base = config->stack_buffer;
    tcb->stack_size = config->stack_size;
    const uint32_t bucket = task_registry_bucket(tcb);
    tcb->next_all = s_task_registry[bucket];
    s_task_registry[bucket] = tcb;
    RTOS_PORT_EXIT_CRITICAL();
    return RTOS_OK;
}

static void publish_ready_task(rtos_tcb_t *tcb, rtos_tcb_t **task_out)
{
    RTOS_PORT_ENTER_CRITICAL();
    rtos_sched_add_ready(tcb);
    tcb->state = RTOS_TASK_READY;
    if (task_out != NULL) {
        *task_out = tcb;
    }
    /* Idle 运行时，同为最低优先级的应用任务也应获得 CPU。 */
    if ((rtos_kernel.sched_state == RTOS_SCHED_RUNNING)
        && ((tcb->priority < rtos_kernel.current_tcb->priority)
            || (rtos_kernel.current_tcb == rtos_kernel.idle_tcb))) {
        rtos_sched_schedule();
    }
    RTOS_PORT_EXIT_CRITICAL();
}

/* 静态和动态创建共用同一次预留、现场构造和发布。 */
static rtos_status_t create_task(const task_create_config_t *config, rtos_tcb_t **task_out)
{
    const rtos_status_t status = reserve_task_storage(config);
    if (status != RTOS_OK) {
        return status;
    }

    rtos_tcb_t *const tcb = config->tcb;
#if defined(RTOS_HIL_AUDIT_PENDSV)
    audit_task_constructing_hook(tcb);
#endif

    if (config->name != NULL) {
        /* 截断时补终止符。strncpy 的返回值始终是目标地址。 */
        (void)strncpy(tcb->name, config->name, RTOS_CONFIG_MAX_TASK_NAME_LEN - 1U);
        tcb->name[RTOS_CONFIG_MAX_TASK_NAME_LEN - 1U] = '\0';
    }

    tcb->top_of_stack = rtos_port_init_stack(config->stack_buffer + config->stack_size,
                                           config->stack_size, config->entry, config->arg);
#if RTOS_CONFIG_CHECK_FOR_STACK_OVERFLOW
    tcb->stack_magic = RTOS_STACK_MAGIC;
#endif
#if RTOS_CONFIG_CHECK_FOR_STACK_OVERFLOW == 2
    config->stack_buffer[0] = RTOS_INTERNAL_STACK_FILL_WORD;
#endif

    /* 任务可运行前准备好性能字段和栈水印，构造期间不延长全局临界区。 */
    rtos_perf_on_task_created(tcb);
    publish_ready_task(tcb, task_out);
    return RTOS_OK;
}

/* ============================== 公共 API ============================== */

rtos_status_t rtos_task_create_static(rtos_tcb_t *tcb, rtos_stack_t *stack_buf, uint32_t stack_size,
                                     rtos_task_func_t entry, void *arg, rtos_prio_t priority,
                                     const char *name)
{
    if (RTOS_PORT_IN_ISR() != RTOS_FALSE) {
        return RTOS_ERR_ISR;
    }
    if ((tcb == NULL) || (stack_buf == NULL) || (entry == NULL)) {
        return RTOS_ERR_NULL;
    }
    if (((uintptr_t)tcb % _Alignof(rtos_tcb_t)) != 0U
        || ((uintptr_t)stack_buf % _Alignof(rtos_stack_t)) != 0U) {
        return RTOS_ERR_PARAM;
    }
    if (priority >= RTOS_CONFIG_MAX_PRIORITIES) {
        return RTOS_ERR_PARAM;
    }
    /* [bug fix BUG-4] 最小栈 = init 伪帧 18 字 + FPU 任务阻塞时 PendSV 压栈
     * (硬件扩展帧 26 + S16-S31 16 + R4-R11 8 + R3/LR 2 = 52 字) + 基本
     * 调用链与局部变量裕量 ≈ 85 字 → 取 96 字。
     * 原校验 20 字漏算 FPU 与调用链(实测: 20 字 FPU 任务首次切换即越界写穿
     * heap header, 全系统任务创建静默失败); 40 字在 FPU+深调用链下仍会下溢
     * (实测确认, 溢出钩子触发)。 */
    if ((stack_size < TASK_MIN_STACK_WORDS)
        || (stack_size > ((uint32_t)INT32_MAX / (uint32_t)sizeof(rtos_stack_t)))) {
        return RTOS_ERR_PARAM;
    }
    const size_t stack_bytes = (size_t)stack_size * sizeof(*stack_buf);
    if (((uintptr_t)tcb > UINTPTR_MAX - sizeof(*tcb)) ||
        ((uintptr_t)stack_buf > UINTPTR_MAX - stack_bytes) ||
        task_spans_overlap((uintptr_t)tcb, sizeof(*tcb), (uintptr_t)stack_buf, stack_bytes)) {
        return RTOS_ERR_PARAM;
    }

    const task_create_config_t config = {
        .tcb = tcb,
        .stack_buffer = stack_buf,
        .entry = entry,
        .arg = arg,
        .name = name,
        .stack_size = stack_size,
        .priority = priority,
        .is_static = RTOS_TRUE,
    };
    return create_task(&config, NULL);
}

rtos_status_t rtos_task_create(rtos_tcb_t **tcb_out, uint32_t stack_size, rtos_task_func_t entry,
                              void *arg, rtos_prio_t priority, const char *name)
{
    if (RTOS_PORT_IN_ISR() != RTOS_FALSE) {
        return RTOS_ERR_ISR;
    }
    if ((tcb_out == NULL) || (entry == NULL)) {
        return RTOS_ERR_NULL;
    }
    if (priority >= RTOS_CONFIG_MAX_PRIORITIES) {
        return RTOS_ERR_PARAM;
    }
    /* Reject impossible byte counts before multiplication. The allocator
     * accounts for block headers, alignment and current heap pressure. */
    const size_t heap_capacity = RTOS_CONFIG_HEAP_SIZE;
    if ((stack_size < TASK_MIN_STACK_WORDS) || (heap_capacity <= sizeof(rtos_tcb_t))) {
        return RTOS_ERR_PARAM;
    }
    const size_t maximum_stack_words =
        (heap_capacity - sizeof(rtos_tcb_t)) / sizeof(rtos_stack_t);
    if (stack_size > maximum_stack_words) {
        return RTOS_ERR_PARAM;
    }
    const uint32_t stack_bytes = stack_size * (uint32_t)sizeof(rtos_stack_t);

    /* 从堆分配 TCB */
    rtos_tcb_t *tcb = task_allocate_storage((uint32_t)sizeof(rtos_tcb_t));
    if (tcb == NULL) {
        return RTOS_ERR_NO_MEM;
    }

    /* 从堆分配栈(8 字节对齐由 rtos_heap_alloc 保证) */
    rtos_stack_t *stack_buf = task_allocate_storage(stack_bytes);
    if (stack_buf == NULL) {
        rtos_heap_free(tcb);
        return RTOS_ERR_NO_MEM;
    }

    const task_create_config_t config = {
        .tcb = tcb,
        .stack_buffer = stack_buf,
        .entry = entry,
        .arg = arg,
        .name = name,
        .stack_size = stack_size,
        .priority = priority,
        .is_static = RTOS_FALSE,
    };
    const rtos_status_t status = create_task(&config, tcb_out);
    if (status != RTOS_OK) {
        /* 失败时回滚堆分配 */
        rtos_heap_free(stack_buf);
        rtos_heap_free(tcb);
    }

    return status;
}

rtos_status_t rtos_task_delete(rtos_tcb_t *tcb)
{
    rtos_bool_t self_delete = RTOS_FALSE;

    /* ISR 中禁止删除任务: 自删除会标记被中断任务为 DELETED 但其继续运行至
     * 下次调度; 删除其他任务虽可行但涉及调度触发, 本实现统一禁止 ISR 调用。
     * ISR 中如需终止任务, 应通过队列/通知委托给任务上下文执行。 */
    if (RTOS_PORT_IN_ISR()) {
        return RTOS_ERR_ISR;
    }

    if (tcb == NULL) {
        tcb = rtos_kernel.current_tcb;
        self_delete = RTOS_TRUE;
    } else if (tcb == rtos_kernel.current_tcb) {
        /* 显式传入自身句柄与 delete(NULL) 语义等价: 任务仍运行在该栈上,
         * 必须走 defer_free 延迟回收。否则立即 free 会释放正在使用的栈,
         * 函数返回/PendSV 写 top_of_stack 均为 use-after-free。 */
        self_delete = RTOS_TRUE;
    }
    if (tcb == NULL) {
        return RTOS_ERR_NULL;
    }

    RTOS_PORT_ENTER_CRITICAL();

    /* [bug fix RACE-3] 双重删除防护: 自删除的动态任务在 idle 回收前, TCB 挂在
     * s_pending_free_list 上且 state=DELETED; 若持旧句柄再次 delete, 非自删路径
     * 会立即 heap_free, 新任务复用该内存后 idle 再释放一次 → 释放正在使用的
     * TCB/栈。同款防护顺带拒绝删除 idle(删 idle 后系统进入不可恢复脏态)。 */
    if (!rtos_internal_task_is_live(tcb) || tcb->state == RTOS_TASK_DELETED) {
        RTOS_PORT_EXIT_CRITICAL();
        return RTOS_ERR_PARAM;
    }
    if (tcb == rtos_kernel.idle_tcb) {
        RTOS_PORT_EXIT_CRITICAL();
        return RTOS_ERR_PARAM;
    }
    if (self_delete && rtos_internal_block_permitted() != RTOS_OK) {
        RTOS_PORT_EXIT_CRITICAL();
        return RTOS_ERR_SCHED;
    }

    /* 从就绪表移除 */
    if (tcb->state == RTOS_TASK_READY || tcb->state == RTOS_TASK_RUNNING) {
        rtos_sched_remove_ready(tcb);
    }
    /* 从延时表移除(DELAYED 态: 带超时阻塞或纯延时)。
     * 必须直接从延时表移除, 不能复用 sched_unblock: unblock 会把任务加入
     * 就绪表并在其优先级更高时触发调度, 使 next_tcb 指向本任务; 随后本任务
     * 状态置 DELETED 且动态内存被释放, PendSV 将切换到已释放的 TCB
     * → use-after-free 崩溃。 */
    else if (tcb->state == RTOS_TASK_DELAYED) {
        rtos_sched_remove_delayed(tcb);
    }
    /* BLOCKED 态(永久阻塞): 不在任何调度链表, 无需处理 */

    /* 从对象等待链表移除(若阻塞在 sem/mutex/queue/event 上):
     * 不移除会留下悬空节点, 后续 wake_highest/wake_all 会解引用已释放的 TCB
     * → use-after-free。notify_wait 无链表(list_head=NULL), 跳过。
     * 若被删任务是互斥锁等待者, 同时通过 waiter_left 重新评估持有者的
     * 继承优先级(等待者减少后撤销多余的提升)。 */
    if (tcb->blocked_on != NULL) {
        if (tcb->wait_node.list_head != NULL) {
            /* [缺陷修复 BM-1] 用同步位图的摘链: 删除等待者同样必须清掉位图中
             * 属于它的优先级位(同优先级可能还有其它等待者, 故由 helper 判定)。 */
            rtos_internal_wait_remove_sync_bitmap(tcb->wait_node.list_head, &tcb->wait_node);
            tcb->wait_node.list_head = NULL;
        }
        if (tcb->wait_node.is_mutex_wait != RTOS_FALSE) {
            rtos_internal_mutex_waiter_left(tcb);
        }
        tcb->blocked_on = NULL;
    }

    tcb->state = RTOS_TASK_DELETED;
    task_unregister(tcb);

    /* [bug fix RACE-1] 若该任务已被选为 next_tcb(PendSV 已 pend 未执行),
     * 必须失效并重选, 否则 PendSV 切换到已 DELETED/已释放的 TCB
     * → use-after-free 或强置 RUNNING 的脏状态。 */
    if (rtos_kernel.next_tcb == tcb) {
        rtos_kernel.next_tcb = NULL;
    }

    /* 性能监视器: 从注册表移除(swap-with-last, O(1))。必须在 delete_hook 前,
     * 避免 hook 中用户查询到已销毁任务的悬空指针。 */
    rtos_perf_on_task_deleted(tcb);

    /* 若该任务持有互斥锁: 将所有权移交给最高优先级等待者(或释放锁)。
     * 必须在 TCB/栈释放前调用, 否则 mutex->owner 指向已释放的 TCB
     * → use-after-free, 且其余等待者永久死锁。 */
    rtos_internal_mutex_release_all(tcb);

#if RTOS_CONFIG_USE_DELETE_HOOK
    rtos_task_delete_hook(tcb);
#endif

    /* 动态分配的内存回收策略:
     *   - 非自删除: TCB 不在运行位置, 可立即释放
     *   - 自删除: TCB 仍是 current_tcb, PendSV 切换时需写入 top_of_stack,
     *     必须延迟到 idle 任务清理
     * 静态任务不释放(用户管理) */
    if (!tcb->is_static) {
        if (self_delete) {
            defer_free_tcb(tcb);
        } else {
            rtos_heap_free(tcb->stack_base);
            rtos_heap_free(tcb);
        }
    }

    if (rtos_kernel.sched_state == RTOS_SCHED_RUNNING) {
        /* Re-select after invalidating an earlier pending choice. */
        rtos_sched_schedule();
    }

    RTOS_PORT_EXIT_CRITICAL();
    return RTOS_OK;
}

void rtos_task_yield(void)
{
    if (RTOS_PORT_IN_ISR()) return;
    RTOS_PORT_ENTER_CRITICAL();
    if (rtos_kernel.sched_state != RTOS_SCHED_RUNNING) {
        RTOS_PORT_EXIT_CRITICAL();
        return;
    }
    /* 把当前任务移到同优先级就绪链表尾 */
    rtos_tcb_t *cur = rtos_kernel.current_tcb;
    /* [bug fix RACE-4] 阻塞路径"出就绪表→schedule→退出临界区→PendSV 入口"间
     * 存在微窗口, 此时若高优先级 ISR 调用 yield, cur 已是 DELAYED/BLOCKED 但
     * 仍是 current —— rotate 别人的链并把 next_tcb 覆盖为次优选择。非 RUNNING
     * 态直接返回。 */
    if ((cur != NULL) && (cur->state == RTOS_TASK_RUNNING)) {
        rtos_internal_sched_yield();
    }
    RTOS_PORT_EXIT_CRITICAL();
}

void rtos_task_delay(rtos_tick_t ticks)
{
    if (ticks == 0U) {
        rtos_task_yield();
        return;
    }

    if (RTOS_PORT_IN_ISR()) {
        return; /* ISR 不允许延时 */
    }

    RTOS_PORT_ENTER_CRITICAL();
    /* [缺陷修复 SD-1] 挂起期间禁止阻塞: tick 已停走, 阻塞下去永远醒不来。
     * 延时接口返回 void, 无法上报错误码 —— 此处选择"不阻塞、直接返回",
     * 与同函数上方 `RTOS_PORT_IN_ISR()` 的处理方式一致(ISR 中亦是静默不阻塞)。 */
    if (rtos_internal_block_permitted() != RTOS_OK) {
        RTOS_PORT_EXIT_CRITICAL();
        return;
    }
    rtos_tcb_t *cur = rtos_kernel.current_tcb;
    /* 复用 sched_block: 统一处理就绪表移除 + 延时表插入(O(n) 升序) */
    rtos_sched_block(cur, ticks);
    rtos_sched_schedule();
    RTOS_PORT_EXIT_CRITICAL();
}

void rtos_task_delay_until(rtos_tick_t *last_wake_tick, rtos_tick_t period)
{
    if ((last_wake_tick == NULL) || (period == 0U)) {
        return;
    }

    if (RTOS_PORT_IN_ISR()) {
        return; /* ISR 不允许延时/阻塞 */
    }

    RTOS_PORT_ENTER_CRITICAL();
    /* [缺陷修复 SD-1] 挂起期间禁止阻塞(同 rtos_task_delay 的说明)。
     * 这里必须在修改 *last_wake_tick **之前**返回, 否则会白白推进周期基准,
     * 让恢复后的第一次唤醒点被跳过。 */
    if (rtos_internal_block_permitted() != RTOS_OK) {
        RTOS_PORT_EXIT_CRITICAL();
        return;
    }
    rtos_tick_t now = rtos_kernel.tick_count;
    rtos_tick_t elapsed = now - *last_wake_tick;
    rtos_tick_t remain = (period > elapsed) ? (period - elapsed) : 0U;
    /* 落后时跳过所有已错过的周期, 直接对齐到最近的未来唤醒点,
     * 避免任务全速追赶饿死低优先级任务。 */
    if (remain == 0U) {
        rtos_tick_t missed = elapsed / period;
        *last_wake_tick += (missed + 1U) * period;
        remain = *last_wake_tick - now;
    } else {
        *last_wake_tick += period;
    }

    if (remain > 0U) {
        rtos_tcb_t *cur = rtos_kernel.current_tcb;
        /* sched_block(cur, remain) 设置 wake_tick = now + remain，与需求一致 */
        rtos_sched_block(cur, remain);
        rtos_sched_schedule();
    }
    RTOS_PORT_EXIT_CRITICAL();
}

rtos_tcb_t *rtos_task_get_current(void)
{
    return rtos_kernel.current_tcb;
}

rtos_prio_t rtos_task_get_priority(const rtos_tcb_t *tcb)
{
    if (tcb == NULL) {
        tcb = rtos_kernel.current_tcb;
    }
    return (tcb != NULL) ? tcb->priority : (rtos_prio_t)RTOS_CONFIG_MAX_PRIORITIES;
}

rtos_status_t rtos_task_set_priority(rtos_tcb_t *tcb, rtos_prio_t prio)
{
    RTOS_ASSERT_ISR_OK();
    if (tcb == NULL) {
        tcb = rtos_kernel.current_tcb;
    }
    if ((tcb == NULL) || (prio >= RTOS_CONFIG_MAX_PRIORITIES)) {
        return RTOS_ERR_PARAM;
    }

    RTOS_PORT_ENTER_CRITICAL();
    if (!rtos_internal_task_is_live(tcb) || (tcb == rtos_kernel.idle_tcb &&
                                  prio != RTOS_CONFIG_MAX_PRIORITIES - 1U)) {
        RTOS_PORT_EXIT_CRITICAL();
        return RTOS_ERR_PARAM;
    }
    if (tcb->base_priority == prio) {
        RTOS_PORT_EXIT_CRITICAL();
        return RTOS_OK;
    }
    tcb->base_priority = prio;
    const rtos_prio_t effective_priority = rtos_internal_mutex_compute_effective_priority(tcb);
    if (effective_priority != tcb->priority) {
        const bool is_ready = tcb->state == RTOS_TASK_READY || tcb->state == RTOS_TASK_RUNNING;
        if (is_ready) {
            rtos_sched_remove_ready(tcb);
        }
        tcb->priority = effective_priority;
        if (is_ready) {
            rtos_sched_add_ready(tcb);
        }
        /* 只在有效优先级改变时重新排队，保留同级 FIFO。 */
        rtos_internal_requeue_wait_lists(tcb);
    }

    /* [缺陷修复 BM-3] 若该任务正阻塞在某把互斥锁上, 持有者的继承提升值必须
     * 跟着新优先级走 —— 否则持有者仍以旧优先级运行, 中优先级任务继续插队。 */
    if (tcb->wait_node.is_mutex_wait != RTOS_FALSE) {
        rtos_internal_mutex_waiter_requeued(tcb);
    }

    /* 若提升的优先级高于当前，或当前被降低，触发切换 */
    if (rtos_kernel.sched_state == RTOS_SCHED_RUNNING) {
        rtos_sched_schedule();
    }
    RTOS_PORT_EXIT_CRITICAL();
    return RTOS_OK;
}

rtos_status_t rtos_task_suspend(rtos_tcb_t *tcb)
{
    if (tcb == NULL) {
        /* 自挂起: 不允许在 ISR 中调用。
         * 原因: 自挂起需要立即触发调度切换出去, 但 ISR 末尾才挂起 PendSV,
         *       期间 current_tcb 仍指向被标记为 SUSPENDED 的任务, 状态不一致;
         *       且 ISR 中 rtos_sched_schedule 路径会尝试 context_switch, 与
         *       ISR 自身的栈上下文冲突。挂起其他任务可在 ISR 中调用。 */
        if (RTOS_PORT_IN_ISR()) {
            return RTOS_ERR_ISR;
        }
        tcb = rtos_kernel.current_tcb;
    }
    if (tcb == NULL) {
        return RTOS_ERR_NULL;
    }

    RTOS_PORT_ENTER_CRITICAL();
    rtos_bool_t self_suspend = (tcb == rtos_kernel.current_tcb);
    if (!rtos_internal_task_is_live(tcb) || tcb == rtos_kernel.idle_tcb) {
        RTOS_PORT_EXIT_CRITICAL();
        return RTOS_ERR_PARAM;
    }
    if (self_suspend && (RTOS_PORT_IN_ISR() || rtos_internal_block_permitted() != RTOS_OK)) {
        RTOS_PORT_EXIT_CRITICAL();
        return RTOS_PORT_IN_ISR() ? RTOS_ERR_ISR : RTOS_ERR_SCHED;
    }
    RTOS_ASSERT_ISR_OK();

    if (tcb->state == RTOS_TASK_READY || tcb->state == RTOS_TASK_RUNNING) {
        rtos_sched_remove_ready(tcb);
    } else if (tcb->state == RTOS_TASK_DELAYED) {
        /* [fix S-7] 原实现手写复制了 delay_list_remove 的循环(与 rtos_sched.c
         * 重复且漏清 prev_ready) —— 统一调用公共实现(双向 O(1))。 */
        rtos_sched_remove_delayed(tcb);
    }

    /* 若任务正阻塞在某对象(sem/mutex/queue/event)的等待链表上，
     * 必须将其移除，否则对象后续 wake_highest 会误唤醒已挂起任务
     * (导致状态混乱)。notify_wait 无链表(list_head=NULL)，跳过。
     *
     * 必须同时设置 wait_result 为失败: 挂起时本次等待已被中止,
     * 若保留阻塞前的 RTOS_OK, 任务 resume 后从阻塞点恢复执行,
     * sem_take/mutex_take 会直接返回"成功"——但实际上既没有 give
     * 也没有所有权移交, 互斥锁被"偷"进临界区, 互斥语义破坏。
     * 语义沿用 RTOS_ERR_DELETED(对象销毁同款): 等待已作废。 */
    if (tcb->blocked_on != NULL) {
        if (tcb->wait_node.list_head != NULL) {
            /* [缺陷修复 BM-1] 挂起同样会让等待者离开链表, 位图必须同步 */
            rtos_internal_wait_remove_sync_bitmap(tcb->wait_node.list_head, &tcb->wait_node);
            tcb->wait_node.list_head = NULL;
        }
        if (tcb->wait_node.is_mutex_wait != RTOS_FALSE) {
            rtos_internal_mutex_waiter_left(tcb);
        }
        tcb->wait_result = RTOS_ERR_DELETED; /* 等待被挂起中止, 恢复后返回失败 */
        tcb->blocked_on = NULL;
    }

    tcb->state = RTOS_TASK_SUSPENDED;

    /* [bug fix RACE-1] 若该任务已被选为 next_tcb(PendSV 已 pend 但尚未执行,
     * 例如 ISR give 唤醒后又被更高优先级中断 suspend), 必须失效并重选,
     * 否则 PendSV 会把已挂出就绪表的任务强置 RUNNING → 调度链表脏状态。 */
    if (rtos_kernel.next_tcb == tcb) {
        rtos_kernel.next_tcb = NULL;
    }

    if (rtos_kernel.sched_state == RTOS_SCHED_RUNNING) {
        rtos_sched_schedule();
    }
    RTOS_PORT_EXIT_CRITICAL();
    return RTOS_OK;
}

rtos_status_t rtos_task_resume(rtos_tcb_t *tcb)
{
    RTOS_ASSERT_ISR_OK();
    if (tcb == NULL) {
        return RTOS_ERR_NULL;
    }

    /* [bug fix BUG-2] 状态检查必须在整个临界区内完成(原实现在临界区外检查,
     * 通过后若被高优先级 ISR 抢占且 ISR 中也 resume 同一任务并完整执行,
     * 本任务恢复后会再次 add_ready 一个已在环中的节点 → 环形链表前驱指针
     * 被改写 → 同优先级其他任务从调度器中永久消失或 HardFault)。 */
    RTOS_PORT_ENTER_CRITICAL();
    if (!rtos_internal_task_is_live(tcb)) {
        RTOS_PORT_EXIT_CRITICAL();
        return RTOS_ERR_PARAM;
    }
    if (tcb->state == RTOS_TASK_SUSPENDED) {
        /* PendSV 提交前，current 可能已阻塞。用就绪队头重新选择。 */
        rtos_sched_unblock(tcb);
    }
    RTOS_PORT_EXIT_CRITICAL();
    return RTOS_OK;
}

rtos_status_t rtos_task_notify(rtos_tcb_t *tcb, uint32_t value, rtos_notify_type_t type)
{
    if (tcb == NULL) {
        return RTOS_ERR_NULL;
    }
    RTOS_ASSERT_ISR_OK(); /* [guard G-3] 违约优先级中断调用时立即捕获 */

    RTOS_PORT_ENTER_CRITICAL();
    if (!rtos_internal_task_is_live(tcb)) {
        RTOS_PORT_EXIT_CRITICAL();
        return RTOS_ERR_PARAM;
    }
    switch (type) {
        case RTOS_NOTIFY_VALUE:
            tcb->notify_value = value;
            break;
        case RTOS_NOTIFY_BIT:
            tcb->notify_value |= value;
            break;
        case RTOS_NOTIFY_INCREMENT:
            tcb->notify_value++;
            break;
        default:
            RTOS_PORT_EXIT_CRITICAL();
            return RTOS_ERR_PARAM;
    }
    tcb->notify_state = NOTIFY_PENDING;

    /* 若任务在等待通知, 唤醒它。
     * 跨模块陷阱: notify_wait 用 rtos_sched_block 阻塞, finite timeout 时
     * state 为 DELAYED(挂入延时表), WAIT_FOREVER 时为 BLOCKED。旧实现仅检查
     * BLOCKED, 导致带超时的 notify_wait 永远收不到通知(只能等超时)——这是
     * 单模块检查发现不了的跨模块状态不匹配 bug。blocked_on==(void*)tcb 是
     * notify_wait 的唯一标记, 配合 state 判断可精确识别。 */
    if ((tcb->state == RTOS_TASK_BLOCKED || tcb->state == RTOS_TASK_DELAYED) &&
        tcb->blocked_on == (void *)tcb) {
        tcb->blocked_on = NULL;
        rtos_sched_unblock(tcb);
    }
    RTOS_PORT_EXIT_CRITICAL();
    return RTOS_OK;
}

rtos_status_t rtos_task_notify_wait(rtos_tick_t timeout, uint32_t *recv_value)
{
    if (RTOS_PORT_IN_ISR()) {
        return RTOS_ERR_ISR;
    }

    RTOS_PORT_ENTER_CRITICAL();
    rtos_tcb_t *cur = rtos_kernel.current_tcb;

    if (cur == NULL) {
        RTOS_PORT_EXIT_CRITICAL();
        return RTOS_ERR_SCHED;
    }
    if (cur->notify_state == NOTIFY_PENDING) {
        if (recv_value != NULL) {
            *recv_value = cur->notify_value;
        }
        cur->notify_value = 0U;
        cur->notify_state = NOTIFY_IDLE;
        RTOS_PORT_EXIT_CRITICAL();
        return RTOS_OK;
    }

    if (timeout == RTOS_NO_WAIT) {
        RTOS_PORT_EXIT_CRITICAL();
        return RTOS_ERR_TIMEOUT;
    }

    /* [缺陷修复 SD-1] 挂起期间禁止阻塞: 返回显式错误码而非永久挂死。 */
    if (rtos_internal_block_permitted() != RTOS_OK) {
        RTOS_PORT_EXIT_CRITICAL();
        return RTOS_ERR_SCHED;
    }

    /* 阻塞等待 */
    cur->blocked_on = (void *)cur; /* 标记在等通知 */
    cur->wait_node.tcb = cur;
    cur->wait_node.wait_obj = (void *)cur;
    cur->wait_node.on_timeout = NULL;
    cur->wait_node.timed_out = RTOS_FALSE;
    cur->wait_node.next = NULL;
    cur->wait_node.prev = NULL;
    cur->wait_node.list_head = NULL; /* notify 不挂入对象等待链表，超时无需清理 */
    cur->wait_node.queue_bitmap = NULL;
    cur->wait_node.queued_priority = cur->priority;
    cur->wait_result = RTOS_OK;
    rtos_sched_block(cur, timeout);
    rtos_sched_schedule();
    RTOS_PORT_EXIT_CRITICAL();

    /* 被唤醒后(此处当前任务已恢复运行) */
    RTOS_PORT_ENTER_CRITICAL();
    rtos_status_t result = cur->wait_result;
    if (recv_value != NULL) {
        *recv_value = cur->notify_value;
    }
    /* 仅在确实被通知唤醒(result==OK)时清除通知状态。
     * 超时瞬间到达的通知应保留供下次 notify_wait 取走, 避免丢失:
     *   - 通知先到: result=OK(task_notify 唤醒), 清除合理。
     *   - 超时先到: result=TIMEOUT, 此后通知可能在"超时已设置但任务未运行"
     *     的窗口内到达(notify_state=PENDING), 保留让下次 wait 立即返回。
     * 旧实现无条件清除, 导致超时窗口内的通知被静默丢弃。 */
    if (result == RTOS_OK) {
        cur->notify_value = 0U;
        cur->notify_state = NOTIFY_IDLE;
    }
    RTOS_PORT_EXIT_CRITICAL();
    return result;
}

/* ============================== 空闲任务 ============================== */

#if RTOS_CONFIG_CHECK_FOR_STACK_OVERFLOW
static rtos_bool_t task_stack_is_corrupt(const rtos_tcb_t *task)
{
    if (task->stack_base == NULL || task->stack_magic != RTOS_STACK_MAGIC ||
        (uintptr_t)task->top_of_stack < (uintptr_t)task->stack_base) {
        return RTOS_TRUE;
    }
#if RTOS_CONFIG_CHECK_FOR_STACK_OVERFLOW == 2
    return (*task->stack_base != RTOS_INTERNAL_STACK_FILL_WORD) ? RTOS_TRUE : RTOS_FALSE;
#else
    return RTOS_FALSE;
#endif
}

static void report_stack_corruption(rtos_tcb_t *task)
{
    RTOS_PORT_ENTER_CRITICAL();
    const bool is_corrupt = rtos_internal_task_is_live(task) != RTOS_FALSE &&
                            task_stack_is_corrupt(task) != RTOS_FALSE;
    if (is_corrupt) {
        /* 保持借用 TCB 有效，同时允许诊断需要的硬件中断。 */
        rtos_sched_suspend();
    }
    RTOS_PORT_EXIT_CRITICAL();

    if (is_corrupt) {
        rtos_stack_overflow_hook(task);
        rtos_sched_resume();
    }
}

static void inspect_task_stacks(void)
{
    rtos_tcb_t *overflowed[RTOS_CONFIG_PERF_TASK_REGISTRY_SIZE];

    for (uint32_t bucket = 0U; bucket < TASK_REGISTRY_BUCKET_COUNT; ++bucket) {
        uint32_t count = 0U;

        /* The live registry owns lifetime and includes blocked and suspended
         * tasks. Bound each interrupt mask window to one hash bucket. */
        RTOS_PORT_ENTER_CRITICAL();
        for (rtos_tcb_t *task = s_task_registry[bucket]; task != NULL; task = task->next_all) {
            if (task->state != RTOS_TASK_INITIALIZING &&
                task_stack_is_corrupt(task) != RTOS_FALSE &&
                count < RTOS_CONFIG_PERF_TASK_REGISTRY_SIZE) {
                overflowed[count++] = task;
            }
        }
        RTOS_PORT_EXIT_CRITICAL();

        for (uint32_t index = 0U; index < count; ++index) {
            report_stack_corruption(overflowed[index]);
        }
    }
}
#endif

void rtos_idle_task(void *arg)
{
    (void)arg;
    uint32_t idle_count = 0U;

    for (;;) {
        /* 回收已切出的动态自删任务。 */
        if (s_pending_free_list != NULL) {
            (void)process_pending_free();
        }

#if RTOS_CONFIG_GENERATE_RUN_TIME_STATS
        rtos_kernel.idle_run_count++;
#endif
        idle_count++;

#if RTOS_CONFIG_USE_IDLE_HOOK
        rtos_idle_hook();
#else
        __asm volatile("wfi");
#endif

        /* 周期巡检并在交给诊断钩子前逐一复核仍存活的异常任务。 */
#if RTOS_CONFIG_CHECK_FOR_STACK_OVERFLOW
        if ((idle_count & 0xFFU) == 0U) {
            inspect_task_stacks();
        }
#endif
    }
}
