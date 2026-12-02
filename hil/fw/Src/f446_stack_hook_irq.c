/** @file f446_stack_hook_irq.c
 * @brief Exercise stack-guard callback lifetime and diagnostic registry coverage.
 */

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

#include "hil_target.h"
#include "rtos.h"

#if RTOS_CONFIG_CHECK_FOR_STACK_OVERFLOW != 2 || !RTOS_CONFIG_USE_PERF_MONITOR
#error "This regression needs mode-2 stack guards and the performance registry"
#endif
#if !RTOS_CONFIG_USE_PREEMPTION
#error "This regression needs a preemptive Idle task"
#endif

enum {
    STACK_HOOK_TASK_COUNT = 2U,
    STACK_HOOK_WORKER_PRIORITY = 12U,
    STACK_HOOK_STACK_WORDS = 256U,
    STACK_REGISTRY_TASK_COUNT = RTOS_CONFIG_PERF_TASK_REGISTRY_SIZE + 1U,
    STACK_REGISTRY_STACK_WORDS = 128U,
    STACK_REGISTRY_OBSERVE_TICKS = 650U,
    STACK_HOOK_IRQ_PRIORITY = RTOS_CONFIG_MAX_SYSCALL_INTERRUPT_PRIORITY >>
                              (8U - __NVIC_PRIO_BITS),
    STACK_HOOK_WAIT_TICKS = 1500U,
    STACK_HOOK_OBSERVE_TICKS = 20U
};

typedef struct stack_hook_trace {
    uint32_t reports;
    uint32_t stale_reports;
    uint32_t interrupt_count;
    uint32_t target;
    rtos_status_t signal_status;
    bool is_armed;
} stack_hook_trace_t;

static rtos_tcb_t s_tasks[STACK_HOOK_TASK_COUNT];
static _Alignas(8) rtos_stack_t s_stacks[STACK_HOOK_TASK_COUNT][STACK_HOOK_STACK_WORDS];
static rtos_stack_t s_canaries[STACK_HOOK_TASK_COUNT];
static uint32_t s_original_ids[STACK_HOOK_TASK_COUNT];
static rtos_sem_t s_rebuild;
static stack_hook_trace_t s_trace;
static rtos_tcb_t s_registry_tasks[STACK_REGISTRY_TASK_COUNT];
static _Alignas(8) rtos_stack_t s_registry_stacks[STACK_REGISTRY_TASK_COUNT]
                                               [STACK_REGISTRY_STACK_WORDS];
static volatile uint32_t s_registry_reports;
static bool s_registry_armed;

void f446_stack_hook_irq_run(void *argument);
void __wrap_rtos_stack_overflow_hook(rtos_tcb_t *task);
void EXTI3_IRQHandler(void);

void EXTI3_IRQHandler(void)
{
    if (rtos_port_isr_priority() == RTOS_CONFIG_MAX_SYSCALL_INTERRUPT_PRIORITY) {
        ++s_trace.interrupt_count;
        s_trace.signal_status = rtos_sem_give(&s_rebuild);
    }
}

void __wrap_rtos_stack_overflow_hook(rtos_tcb_t *task)
{
    if (s_registry_armed && task == &s_registry_tasks[STACK_REGISTRY_TASK_COUNT - 1U]) {
        ++s_registry_reports;
        return;
    }
    if (!s_trace.is_armed) {
        return;
    }
    for (uint32_t index = 0U; index < STACK_HOOK_TASK_COUNT; ++index) {
        if (task != &s_tasks[index]) {
            continue;
        }
        if (task->task_id != s_original_ids[index] || task->state == RTOS_TASK_DELETED) {
            ++s_trace.stale_reports;
        }
        ++s_trace.reports;
        if (s_trace.reports == 1U) {
            s_trace.target = (index == 0U) ? 1U : 0U;
            /* An ISR may wake the supervisor, which legally deletes and
             * recreates the other task on its existing static storage. */
            NVIC_SetPendingIRQ(EXTI3_IRQn);
        }
        return;
    }
}

static void park_worker(void *argument)
{
    (void)argument;
    for (;;) {
        rtos_task_delay(RTOS_WAIT_FOREVER);
    }
}

static rtos_status_t create_worker(uint32_t index)
{
    return rtos_task_create_static(&s_tasks[index], s_stacks[index], STACK_HOOK_STACK_WORDS,
                                   park_worker, NULL, STACK_HOOK_WORKER_PRIORITY, "guard-probe");
}

static bool run_registry_regression(void)
{
    uint32_t created = 0U;
    for (; created < STACK_REGISTRY_TASK_COUNT; ++created) {
        const rtos_status_t status = rtos_task_create_static(
            &s_registry_tasks[created], s_registry_stacks[created], STACK_REGISTRY_STACK_WORDS,
            park_worker, NULL, STACK_HOOK_WORKER_PRIORITY, "guard-registry");
        if (status != RTOS_OK) {
            break;
        }
    }

    const uint32_t target_index = STACK_REGISTRY_TASK_COUNT - 1U;
    rtos_tcb_t *const target = &s_registry_tasks[target_index];
    bool is_untracked = false;
    bool is_blocked = false;
    bool is_live_snapshot_valid = false;
    bool is_invalid_sp_contained = false;
    if (created == STACK_REGISTRY_TASK_COUNT) {
        is_untracked = rtos_perf_task_registry_count() == RTOS_CONFIG_PERF_TASK_REGISTRY_SIZE;
        for (uint32_t index = 0U; index < rtos_perf_task_registry_count(); ++index) {
            if (rtos_perf_task_at(index) == target) {
                is_untracked = false;
            }
        }
        rtos_task_delay(STACK_HOOK_OBSERVE_TICKS);
        RTOS_PORT_ENTER_CRITICAL();
        is_blocked = target->state == RTOS_TASK_BLOCKED;
        const rtos_stack_t original_guard = s_registry_stacks[target_index][0];
        s_registry_stacks[target_index][0] ^= 1U;
        s_registry_reports = 0U;
        s_registry_armed = true;
        RTOS_PORT_EXIT_CRITICAL();

        rtos_task_delay(STACK_REGISTRY_OBSERVE_TICKS);

        RTOS_PORT_ENTER_CRITICAL();
        s_registry_armed = false;
        s_registry_stacks[target_index][0] = original_guard;
        rtos_perf_task_t stats;
        is_live_snapshot_valid = rtos_perf_get_task(target, &stats) == RTOS_OK &&
                                 stats.task_id == target->task_id;

        /* Simulate the diagnostic with a bad saved SP in adjacent storage.
         * The permanently parked probe must never dispatch with that value. */
        rtos_tcb_t *const parked = &s_registry_tasks[0];
        rtos_stack_t *const saved_sp = parked->top_of_stack;
        parked->top_of_stack = &s_registry_stacks[1][1];
        is_invalid_sp_contained = rtos_perf_get_task(parked, &stats) == RTOS_OK &&
                                  stats.stack_used_bytes == stats.stack_total_bytes &&
                                  stats.stack_free_bytes == 0U;
        parked->top_of_stack = saved_sp;
        RTOS_PORT_EXIT_CRITICAL();
    }

    bool is_cleaned = true;
    for (uint32_t index = 0U; index < created; ++index) {
        is_cleaned = rtos_task_delete(&s_registry_tasks[index]) == RTOS_OK && is_cleaned;
    }
    rtos_perf_task_t deleted_stats = {.task_id = UINT32_MAX};
    const bool is_deleted_snapshot_rejected = created != 0U &&
        rtos_perf_get_task(&s_registry_tasks[0], &deleted_stats) == RTOS_ERR_PARAM &&
        deleted_stats.task_id == UINT32_MAX;
    (void)printf("SGIR|REGISTRY|created=%lu|untracked=%u|blocked=%u|hooks=%lu|clean=%u\r\n",
                 (unsigned long)created, (unsigned int)is_untracked, (unsigned int)is_blocked,
                 (unsigned long)s_registry_reports, (unsigned int)is_cleaned);
    (void)printf("SGIR|SNAPSHOT|live=%u|bad_sp=%u|deleted=%u\r\n",
                 (unsigned int)is_live_snapshot_valid, (unsigned int)is_invalid_sp_contained,
                 (unsigned int)is_deleted_snapshot_rejected);
    return is_untracked && is_blocked && s_registry_reports != 0U && is_cleaned &&
           is_live_snapshot_valid && is_invalid_sp_contained && is_deleted_snapshot_rejected;
}

static bool run_regression(void)
{
    s_trace = (stack_hook_trace_t){.target = STACK_HOOK_TASK_COUNT,
                                  .signal_status = RTOS_ERR_SCHED};
    uint32_t created = 0U;
    for (; created < STACK_HOOK_TASK_COUNT; ++created) {
        if (create_worker(created) != RTOS_OK) {
            break;
        }
        s_original_ids[created] = s_tasks[created].task_id;
        s_canaries[created] = s_stacks[created][0];
    }

    rtos_status_t waited = RTOS_ERR_SCHED;
    rtos_status_t deleted = RTOS_ERR_SCHED;
    rtos_status_t rebuilt = RTOS_ERR_SCHED;
    bool is_new_guard_intact = false;
    if (created == STACK_HOOK_TASK_COUNT) {
        RTOS_PORT_ENTER_CRITICAL();
        for (uint32_t index = 0U; index < STACK_HOOK_TASK_COUNT; ++index) {
            s_stacks[index][0] ^= 1U;
        }
        s_trace.is_armed = true;
        RTOS_PORT_EXIT_CRITICAL();

        waited = rtos_sem_take(&s_rebuild, STACK_HOOK_WAIT_TICKS);
        const uint32_t target = s_trace.target;
        if (waited == RTOS_OK && target < STACK_HOOK_TASK_COUNT) {
            deleted = rtos_task_delete(&s_tasks[target]);
            if (deleted == RTOS_OK) {
                rebuilt = create_worker(target);
                is_new_guard_intact = rebuilt == RTOS_OK &&
                                      s_tasks[target].task_id != s_original_ids[target] &&
                                      s_stacks[target][0] == s_canaries[target];
            }
            rtos_task_delay(STACK_HOOK_OBSERVE_TICKS);
        }
    }

    RTOS_PORT_ENTER_CRITICAL();
    s_trace.is_armed = false;
    const stack_hook_trace_t observed = s_trace;
    for (uint32_t index = 0U; index < created; ++index) {
        s_stacks[index][0] = s_canaries[index];
    }
    RTOS_PORT_EXIT_CRITICAL();

    bool cleaned = true;
    for (uint32_t index = 0U; index < created; ++index) {
        if (s_tasks[index].state != RTOS_TASK_DELETED) {
            const rtos_status_t status = rtos_task_delete(&s_tasks[index]);
            cleaned = (status == RTOS_OK) && cleaned;
        }
    }
    (void)printf("SGIR|RESULT|hooks=%lu|stale=%lu|irq=%lu|irq_status=%ld|wait=%ld|"
                 "delete=%ld|recreate=%ld|new_guard=%u|clean=%u\r\n",
                 (unsigned long)observed.reports, (unsigned long)observed.stale_reports,
                 (unsigned long)observed.interrupt_count, (long)observed.signal_status,
                 (long)waited, (long)deleted, (long)rebuilt,
                 (unsigned int)is_new_guard_intact, (unsigned int)cleaned);
    return waited == RTOS_OK && deleted == RTOS_OK && rebuilt == RTOS_OK && cleaned &&
           is_new_guard_intact && observed.reports >= 1U &&
           observed.reports <= STACK_HOOK_TASK_COUNT && observed.stale_reports == 0U &&
           observed.interrupt_count == 1U && observed.signal_status == RTOS_OK;
}

void f446_stack_hook_irq_run(void *argument)
{
    (void)argument;
    if (NVIC_GetEnableIRQ(EXTI3_IRQn) != 0U || NVIC_GetPendingIRQ(EXTI3_IRQn) != 0U ||
        rtos_sem_init(&s_rebuild, 0U, 1U) != RTOS_OK) {
        (void)printf("SGIR|SETUP|FAIL\r\nSGIR|DONE|pass=0|fail=1\r\n");
        return;
    }
    const uint32_t previous_priority = NVIC_GetPriority(EXTI3_IRQn);
    NVIC_SetPriority(EXTI3_IRQn, STACK_HOOK_IRQ_PRIORITY);
    NVIC_EnableIRQ(EXTI3_IRQn);

    const bool is_lifetime_valid = run_regression();
    const bool is_registry_valid = run_registry_regression();

    NVIC_DisableIRQ(EXTI3_IRQn);
    NVIC_ClearPendingIRQ(EXTI3_IRQn);
    NVIC_SetPriority(EXTI3_IRQn, previous_priority);
    const bool is_deinitialized = rtos_sem_deinit(&s_rebuild) == RTOS_OK;
    const bool is_passed = is_lifetime_valid && is_registry_valid && is_deinitialized;
    (void)printf("SGIR|DONE|pass=%u|fail=%u\r\n", is_passed ? 1U : 0U, is_passed ? 0U : 1U);
}
