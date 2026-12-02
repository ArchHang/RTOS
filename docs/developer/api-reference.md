# API 参考

[开发手册](README.md) · [API 索引 JSON](../ai/api_index.json)

从对应头文件定位符号。点开符号可查实际原型、参数、调用上下文、阻塞条件、返回值、对象寿命和实现链接。遇到同一符号按配置提供不同实现时，从契约及相应头文件分支确认当前行为。

- `application`、`public` 是应用入口或应用工具，仍受每个符号的上下文限制。
- `weak_hook`、`driver-callback` 按协议由应用或平台实现，回调执行上下文见契约。
- `osal-adapter`、`third-party-bridge` 用于组件适配。
- 其余分类包含内核协作、处理器端口、观测、配置或测试入口。其契约说明允许的调用角色。

公共类型和对象式配置常量见 [rtos_types.h](../../RTOS/Core/Inc/rtos_types.h)、[rtos_config.h](../../RTOS/Core/Inc/rtos_config.h) 及 [usb_config.h](../../RTOS/Core/Inc/usb_config.h)。表中 CherryUSB 项目限于与此 RTOS 对接的接口。

## 内核入口

头文件 [rtos.h](../../RTOS/Core/Inc/rtos.h)。

| 符号 | 分类 |
|---|---|
| [`rtos_get_version`](../ai/contracts_kernel.md#api-rtos_get_version) | `application` |
| [`rtos_init`](../ai/contracts_kernel.md#api-rtos_init) | `application` |
| [`rtos_start`](../ai/contracts_kernel.md#api-rtos_start) | `application` |

## 任务与任务通知

头文件 [rtos_task.h](../../RTOS/Core/Inc/rtos_task.h)。

| 符号 | 分类 |
|---|---|
| [`rtos_assert_fail`](../ai/contracts_kernel.md#api-rtos_assert_fail) | `weak_hook` |
| [`rtos_idle_hook`](../ai/contracts_kernel.md#api-rtos_idle_hook) | `weak_hook` |
| [`rtos_idle_task`](../ai/contracts_kernel.md#api-rtos_idle_task) | `internal_export` |
| [`rtos_stack_overflow_hook`](../ai/contracts_kernel.md#api-rtos_stack_overflow_hook) | `weak_hook` |
| [`rtos_task_create`](../ai/contracts_kernel.md#api-rtos_task_create) | `application` |
| [`rtos_task_create_static`](../ai/contracts_kernel.md#api-rtos_task_create_static) | `application` |
| [`rtos_task_delay`](../ai/contracts_kernel.md#api-rtos_task_delay) | `application` |
| [`rtos_task_delay_until`](../ai/contracts_kernel.md#api-rtos_task_delay_until) | `application` |
| [`rtos_task_delete`](../ai/contracts_kernel.md#api-rtos_task_delete) | `application` |
| [`rtos_task_delete_hook`](../ai/contracts_kernel.md#api-rtos_task_delete_hook) | `weak_hook` |
| [`rtos_task_get_current`](../ai/contracts_kernel.md#api-rtos_task_get_current) | `application` |
| [`rtos_task_get_priority`](../ai/contracts_kernel.md#api-rtos_task_get_priority) | `application` |
| [`rtos_task_notify`](../ai/contracts_kernel.md#api-rtos_task_notify) | `application` |
| [`rtos_task_notify_wait`](../ai/contracts_kernel.md#api-rtos_task_notify_wait) | `application` |
| [`rtos_task_resume`](../ai/contracts_kernel.md#api-rtos_task_resume) | `application` |
| [`rtos_task_set_priority`](../ai/contracts_kernel.md#api-rtos_task_set_priority) | `application` |
| [`rtos_task_suspend`](../ai/contracts_kernel.md#api-rtos_task_suspend) | `application` |
| [`rtos_task_yield`](../ai/contracts_kernel.md#api-rtos_task_yield) | `application` |

## 调度、Tick 和内核协作

头文件 [rtos_sched.h](../../RTOS/Core/Inc/rtos_sched.h)。

| 符号 | 分类 |
|---|---|
| [`rtos_kernel`](../ai/contracts_kernel.md#api-rtos_kernel) | `variable` |
| [`rtos_sched_add_ready`](../ai/contracts_kernel.md#api-rtos_sched_add_ready) | `internal_export` |
| [`rtos_sched_block`](../ai/contracts_kernel.md#api-rtos_sched_block) | `internal_export` |
| [`rtos_sched_context_switch`](../ai/contracts_kernel.md#api-rtos_sched_context_switch) | `internal_export` |
| [`rtos_sched_get_state`](../ai/contracts_kernel.md#api-rtos_sched_get_state) | `application` |
| [`rtos_sched_get_tick_count`](../ai/contracts_kernel.md#api-rtos_sched_get_tick_count) | `application` |
| [`rtos_sched_init`](../ai/contracts_kernel.md#api-rtos_sched_init) | `internal_export` |
| [`rtos_sched_remove_delayed`](../ai/contracts_kernel.md#api-rtos_sched_remove_delayed) | `internal_export` |
| [`rtos_sched_remove_ready`](../ai/contracts_kernel.md#api-rtos_sched_remove_ready) | `internal_export` |
| [`rtos_sched_resume`](../ai/contracts_kernel.md#api-rtos_sched_resume) | `application` |
| [`rtos_sched_schedule`](../ai/contracts_kernel.md#api-rtos_sched_schedule) | `internal_export` |
| [`rtos_sched_start`](../ai/contracts_kernel.md#api-rtos_sched_start) | `internal_export` |
| [`rtos_sched_suspend`](../ai/contracts_kernel.md#api-rtos_sched_suspend) | `application` |
| [`rtos_sched_tick`](../ai/contracts_kernel.md#api-rtos_sched_tick) | `internal_export` |
| [`rtos_sched_unblock`](../ai/contracts_kernel.md#api-rtos_sched_unblock) | `internal_export` |

## CPU 端口、异常与底层观测

头文件 [rtos_port.h](../../RTOS/Core/Inc/rtos_port.h)。

| 符号 | 分类 |
|---|---|
| [`RTOS_PORT_CRITICAL_TEST_HOOK`](../ai/contracts_kernel.md#api-RTOS_PORT_CRITICAL_TEST_HOOK) | `macro` |
| [`RTOS_PORT_DISABLE_INTERRUPTS`](../ai/contracts_kernel.md#api-RTOS_PORT_DISABLE_INTERRUPTS) | `macro` |
| [`RTOS_PORT_ENABLE_INTERRUPTS`](../ai/contracts_kernel.md#api-RTOS_PORT_ENABLE_INTERRUPTS) | `macro` |
| [`RTOS_PORT_ENTER_CRITICAL`](../ai/contracts_kernel.md#api-RTOS_PORT_ENTER_CRITICAL) | `macro` |
| [`RTOS_PORT_ENTER_LOCAL_CRITICAL`](../ai/contracts_kernel.md#api-RTOS_PORT_ENTER_LOCAL_CRITICAL) | `port_internal` |
| [`RTOS_PORT_EXIT_CRITICAL`](../ai/contracts_kernel.md#api-RTOS_PORT_EXIT_CRITICAL) | `macro` |
| [`RTOS_PORT_EXIT_LOCAL_CRITICAL`](../ai/contracts_kernel.md#api-RTOS_PORT_EXIT_LOCAL_CRITICAL) | `port_internal` |
| [`RTOS_PORT_IN_ISR`](../ai/contracts_kernel.md#api-RTOS_PORT_IN_ISR) | `macro` |
| [`SystemCoreClock`](../ai/contracts_kernel.md#api-SystemCoreClock) | `variable` |
| [`rtos_port_context_switch`](../ai/contracts_kernel.md#api-rtos_port_context_switch) | `port_internal` |
| [`rtos_port_crit_nest`](../ai/contracts_kernel.md#api-rtos_port_crit_nest) | `variable` |
| [`rtos_port_critical_nesting_error`](../ai/contracts_kernel.md#api-rtos_port_critical_nesting_error) | `internal_export` |
| [`rtos_port_critical_test_hook`](../ai/contracts_kernel.md#api-rtos_port_critical_test_hook) | `hil_only` |
| [`rtos_port_disable_interrupts`](../ai/contracts_kernel.md#api-rtos_port_disable_interrupts) | `port_lowlevel` |
| [`rtos_port_enable_interrupts`](../ai/contracts_kernel.md#api-rtos_port_enable_interrupts) | `port_lowlevel` |
| [`rtos_port_enter_critical`](../ai/contracts_kernel.md#api-rtos_port_enter_critical) | `inline_port` |
| [`rtos_port_enter_local_critical`](../ai/contracts_kernel.md#api-rtos_port_enter_local_critical) | `port_internal` |
| [`rtos_port_exit_critical`](../ai/contracts_kernel.md#api-rtos_port_exit_critical) | `inline_port` |
| [`rtos_port_exit_local_critical`](../ai/contracts_kernel.md#api-rtos_port_exit_local_critical) | `port_internal` |
| [`rtos_port_get_critical_nesting`](../ai/contracts_kernel.md#api-rtos_port_get_critical_nesting) | `port_observation` |
| [`rtos_port_get_interrupt_mask`](../ai/contracts_kernel.md#api-rtos_port_get_interrupt_mask) | `port_observation` |
| [`rtos_port_in_isr`](../ai/contracts_kernel.md#api-rtos_port_in_isr) | `inline_port` |
| [`rtos_port_init_stack`](../ai/contracts_kernel.md#api-rtos_port_init_stack) | `port_internal` |
| [`rtos_port_isr_priority`](../ai/contracts_kernel.md#api-rtos_port_isr_priority) | `port_observation` |
| [`rtos_port_pend_sv_handler`](../ai/contracts_kernel.md#api-rtos_port_pend_sv_handler) | `exception_entry` |
| [`rtos_port_saved_mask`](../ai/contracts_kernel.md#api-rtos_port_saved_mask) | `variable` |
| [`rtos_port_set_interrupt_mask`](../ai/contracts_kernel.md#api-rtos_port_set_interrupt_mask) | `port_lowlevel` |
| [`rtos_port_start_first_task`](../ai/contracts_kernel.md#api-rtos_port_start_first_task) | `port_internal` |
| [`rtos_port_start_scheduler`](../ai/contracts_kernel.md#api-rtos_port_start_scheduler) | `port_internal` |
| [`rtos_port_svc_handler`](../ai/contracts_kernel.md#api-rtos_port_svc_handler) | `exception_entry` |
| [`rtos_port_sys_tick_handler`](../ai/contracts_kernel.md#api-rtos_port_sys_tick_handler) | `exception_entry` |

## 信号量

头文件 [rtos_sem.h](../../RTOS/Core/Inc/rtos_sem.h)。

| 符号 | 分类 |
|---|---|
| [`rtos_sem_deinit`](../ai/contracts_ipc_memory.md#api-rtos_sem_deinit) | `public` |
| [`rtos_sem_get_count`](../ai/contracts_ipc_memory.md#api-rtos_sem_get_count) | `public` |
| [`rtos_sem_give`](../ai/contracts_ipc_memory.md#api-rtos_sem_give) | `public` |
| [`rtos_sem_init`](../ai/contracts_ipc_memory.md#api-rtos_sem_init) | `public` |
| [`rtos_sem_take`](../ai/contracts_ipc_memory.md#api-rtos_sem_take) | `public` |

## 互斥量

头文件 [rtos_mutex.h](../../RTOS/Core/Inc/rtos_mutex.h)。

| 符号 | 分类 |
|---|---|
| [`rtos_mutex_deinit`](../ai/contracts_ipc_memory.md#api-rtos_mutex_deinit) | `public` |
| [`rtos_mutex_give`](../ai/contracts_ipc_memory.md#api-rtos_mutex_give) | `public` |
| [`rtos_mutex_init`](../ai/contracts_ipc_memory.md#api-rtos_mutex_init) | `public` |
| [`rtos_mutex_take`](../ai/contracts_ipc_memory.md#api-rtos_mutex_take) | `public` |

## 消息队列

头文件 [rtos_queue.h](../../RTOS/Core/Inc/rtos_queue.h)。

| 符号 | 分类 |
|---|---|
| [`rtos_queue_deinit`](../ai/contracts_ipc_memory.md#api-rtos_queue_deinit) | `public` |
| [`rtos_queue_get_count`](../ai/contracts_ipc_memory.md#api-rtos_queue_get_count) | `public` |
| [`rtos_queue_get_free`](../ai/contracts_ipc_memory.md#api-rtos_queue_get_free) | `public` |
| [`rtos_queue_init`](../ai/contracts_ipc_memory.md#api-rtos_queue_init) | `public` |
| [`rtos_queue_recv`](../ai/contracts_ipc_memory.md#api-rtos_queue_recv) | `public` |
| [`rtos_queue_send`](../ai/contracts_ipc_memory.md#api-rtos_queue_send) | `public` |

## 事件组

头文件 [rtos_event.h](../../RTOS/Core/Inc/rtos_event.h)。

| 符号 | 分类 |
|---|---|
| [`rtos_event_clear`](../ai/contracts_ipc_memory.md#api-rtos_event_clear) | `public` |
| [`rtos_event_deinit`](../ai/contracts_ipc_memory.md#api-rtos_event_deinit) | `public` |
| [`rtos_event_get`](../ai/contracts_ipc_memory.md#api-rtos_event_get) | `public` |
| [`rtos_event_init`](../ai/contracts_ipc_memory.md#api-rtos_event_init) | `public` |
| [`rtos_event_set`](../ai/contracts_ipc_memory.md#api-rtos_event_set) | `public` |
| [`rtos_event_wait`](../ai/contracts_ipc_memory.md#api-rtos_event_wait) | `public` |

## 通用堆

头文件 [rtos_heap.h](../../RTOS/Core/Inc/rtos_heap.h)。

| 符号 | 分类 |
|---|---|
| [`rtos_heap_alloc`](../ai/contracts_ipc_memory.md#api-rtos_heap_alloc) | `public` |
| [`rtos_heap_free`](../ai/contracts_ipc_memory.md#api-rtos_heap_free) | `public` |
| [`rtos_heap_get_alloc_count`](../ai/contracts_ipc_memory.md#api-rtos_heap_get_alloc_count) | `public` |
| [`rtos_heap_get_free`](../ai/contracts_ipc_memory.md#api-rtos_heap_get_free) | `public` |
| [`rtos_heap_get_free_count`](../ai/contracts_ipc_memory.md#api-rtos_heap_get_free_count) | `public` |
| [`rtos_heap_get_max_alloc`](../ai/contracts_ipc_memory.md#api-rtos_heap_get_max_alloc) | `public` |
| [`rtos_heap_init`](../ai/contracts_ipc_memory.md#api-rtos_heap_init) | `public` |

## 固定块内存池

头文件 [rtos_mem.h](../../RTOS/Core/Inc/rtos_mem.h)。

| 符号 | 分类 |
|---|---|
| [`rtos_mempool_alloc`](../ai/contracts_ipc_memory.md#api-rtos_mempool_alloc) | `public` |
| [`rtos_mempool_free`](../ai/contracts_ipc_memory.md#api-rtos_mempool_free) | `public` |
| [`rtos_mempool_get_free`](../ai/contracts_ipc_memory.md#api-rtos_mempool_get_free) | `public` |
| [`rtos_mempool_init`](../ai/contracts_ipc_memory.md#api-rtos_mempool_init) | `public` |

## 软件定时器

头文件 [rtos_timer.h](../../RTOS/Core/Inc/rtos_timer.h)。

| 符号 | 分类 |
|---|---|
| [`rtos_timer_change_period`](../ai/contracts_services_usb.md#api-rtos_timer_change_period) | `application` |
| [`rtos_timer_create`](../ai/contracts_services_usb.md#api-rtos_timer_create) | `application` |
| [`rtos_timer_delete`](../ai/contracts_services_usb.md#api-rtos_timer_delete) | `application` |
| [`rtos_timer_init`](../ai/contracts_services_usb.md#api-rtos_timer_init) | `initialization-internal` |
| [`rtos_timer_service_task`](../ai/contracts_services_usb.md#api-rtos_timer_service_task) | `internal-task-entry` |
| [`rtos_timer_start`](../ai/contracts_services_usb.md#api-rtos_timer_start) | `application` |
| [`rtos_timer_stop`](../ai/contracts_services_usb.md#api-rtos_timer_stop) | `application` |

## 性能与资源观测

头文件 [rtos_perf.h](../../RTOS/Core/Inc/rtos_perf.h)。

| 符号 | 分类 |
|---|---|
| [`rtos_perf_cycles_to_us`](../ai/contracts_services_usb.md#api-rtos_perf_cycles_to_us) | `internal-timing` |
| [`rtos_perf_get_all_tasks`](../ai/contracts_services_usb.md#api-rtos_perf_get_all_tasks) | `application` |
| [`rtos_perf_get_cpu_usage`](../ai/contracts_services_usb.md#api-rtos_perf_get_cpu_usage) | `application` |
| [`rtos_perf_get_cycles`](../ai/contracts_services_usb.md#api-rtos_perf_get_cycles) | `internal-timing` |
| [`rtos_perf_get_memory`](../ai/contracts_services_usb.md#api-rtos_perf_get_memory) | `application` |
| [`rtos_perf_get_switch_rate`](../ai/contracts_services_usb.md#api-rtos_perf_get_switch_rate) | `application` |
| [`rtos_perf_get_system`](../ai/contracts_services_usb.md#api-rtos_perf_get_system) | `application` |
| [`rtos_perf_get_task`](../ai/contracts_services_usb.md#api-rtos_perf_get_task) | `application` |
| [`rtos_perf_init`](../ai/contracts_services_usb.md#api-rtos_perf_init) | `initialization-internal` |
| [`rtos_perf_init_cycles`](../ai/contracts_services_usb.md#api-rtos_perf_init_cycles) | `internal-timing` |
| [`rtos_perf_on_context_switch`](../ai/contracts_services_usb.md#api-rtos_perf_on_context_switch) | `internal-kernel-hook` |
| [`rtos_perf_on_pend_switch`](../ai/contracts_services_usb.md#api-rtos_perf_on_pend_switch) | `internal-kernel-hook` |
| [`rtos_perf_on_scheduler_start`](../ai/contracts_services_usb.md#api-rtos_perf_on_scheduler_start) | `internal-kernel-hook` |
| [`rtos_perf_on_task_created`](../ai/contracts_services_usb.md#api-rtos_perf_on_task_created) | `internal-kernel-hook` |
| [`rtos_perf_on_task_deleted`](../ai/contracts_services_usb.md#api-rtos_perf_on_task_deleted) | `internal-kernel-hook` |
| [`rtos_perf_register_pool`](../ai/contracts_services_usb.md#api-rtos_perf_register_pool) | `internal-observer` |
| [`rtos_perf_reset`](../ai/contracts_services_usb.md#api-rtos_perf_reset) | `application` |
| [`rtos_perf_task_at`](../ai/contracts_services_usb.md#api-rtos_perf_task_at) | `internal-observer` |
| [`rtos_perf_task_registry_count`](../ai/contracts_services_usb.md#api-rtos_perf_task_registry_count) | `internal-observer` |

## USB 设备、适配与回调

头文件 [rtos_usb.h](../../RTOS/Core/Inc/rtos_usb.h)。

| 符号 | 分类 |
|---|---|
| [`rtos_usb_cdc_available`](../ai/contracts_services_usb.md#api-rtos_usb_cdc_available) | `application` |
| [`rtos_usb_cdc_flush_rx`](../ai/contracts_services_usb.md#api-rtos_usb_cdc_flush_rx) | `application` |
| [`rtos_usb_cdc_init`](../ai/contracts_services_usb.md#api-rtos_usb_cdc_init) | `application` |
| [`rtos_usb_cdc_is_connected`](../ai/contracts_services_usb.md#api-rtos_usb_cdc_is_connected) | `application` |
| [`rtos_usb_cdc_isr`](../ai/contracts_services_usb.md#api-rtos_usb_cdc_isr) | `application` |
| [`rtos_usb_cdc_read`](../ai/contracts_services_usb.md#api-rtos_usb_cdc_read) | `application` |
| [`rtos_usb_cdc_write`](../ai/contracts_services_usb.md#api-rtos_usb_cdc_write) | `application` |
| [`rtos_usb_free`](../ai/contracts_services_usb.md#api-rtos_usb_free) | `application` |
| [`rtos_usb_hid_read`](../ai/contracts_services_usb.md#api-rtos_usb_hid_read) | `application` |
| [`rtos_usb_hid_write`](../ai/contracts_services_usb.md#api-rtos_usb_hid_write) | `application` |
| [`rtos_usb_init`](../ai/contracts_services_usb.md#api-rtos_usb_init) | `application` |
| [`rtos_usb_irq_dispatch`](../ai/contracts_services_usb.md#api-rtos_usb_irq_dispatch) | `application` |
| [`rtos_usb_malloc`](../ai/contracts_services_usb.md#api-rtos_usb_malloc) | `application` |
| [`rtos_usb_mq_create`](../ai/contracts_services_usb.md#api-rtos_usb_mq_create) | `osal-adapter` |
| [`rtos_usb_mq_delete`](../ai/contracts_services_usb.md#api-rtos_usb_mq_delete) | `osal-adapter` |
| [`rtos_usb_mq_recv`](../ai/contracts_services_usb.md#api-rtos_usb_mq_recv) | `osal-adapter` |
| [`rtos_usb_mq_send`](../ai/contracts_services_usb.md#api-rtos_usb_mq_send) | `osal-adapter` |
| [`rtos_usb_msc_get_stats`](../ai/contracts_services_usb.md#api-rtos_usb_msc_get_stats) | `application` |
| [`rtos_usb_msleep`](../ai/contracts_services_usb.md#api-rtos_usb_msleep) | `application` |
| [`rtos_usb_mutex_create`](../ai/contracts_services_usb.md#api-rtos_usb_mutex_create) | `osal-adapter` |
| [`rtos_usb_mutex_delete`](../ai/contracts_services_usb.md#api-rtos_usb_mutex_delete) | `osal-adapter` |
| [`rtos_usb_mutex_give`](../ai/contracts_services_usb.md#api-rtos_usb_mutex_give) | `osal-adapter` |
| [`rtos_usb_mutex_take`](../ai/contracts_services_usb.md#api-rtos_usb_mutex_take) | `osal-adapter` |
| [`rtos_usb_register_isr`](../ai/contracts_services_usb.md#api-rtos_usb_register_isr) | `application` |
| [`rtos_usb_sem_create`](../ai/contracts_services_usb.md#api-rtos_usb_sem_create) | `osal-adapter` |
| [`rtos_usb_sem_delete`](../ai/contracts_services_usb.md#api-rtos_usb_sem_delete) | `osal-adapter` |
| [`rtos_usb_sem_give`](../ai/contracts_services_usb.md#api-rtos_usb_sem_give) | `osal-adapter` |
| [`rtos_usb_sem_reset`](../ai/contracts_services_usb.md#api-rtos_usb_sem_reset) | `osal-adapter` |
| [`rtos_usb_sem_take`](../ai/contracts_services_usb.md#api-rtos_usb_sem_take) | `osal-adapter` |
| [`rtos_usb_thread_create`](../ai/contracts_services_usb.md#api-rtos_usb_thread_create) | `osal-adapter` |
| [`rtos_usb_thread_delete`](../ai/contracts_services_usb.md#api-rtos_usb_thread_delete) | `osal-adapter` |
| [`rtos_usb_thread_schedule_other`](../ai/contracts_services_usb.md#api-rtos_usb_thread_schedule_other) | `osal-adapter` |
| [`rtos_usb_timeout_ticks`](../ai/contracts_services_usb.md#api-rtos_usb_timeout_ticks) | `conversion-inline` |
| [`rtos_usb_timer_create`](../ai/contracts_services_usb.md#api-rtos_usb_timer_create) | `osal-adapter` |
| [`rtos_usb_timer_delete`](../ai/contracts_services_usb.md#api-rtos_usb_timer_delete) | `osal-adapter` |
| [`rtos_usb_timer_delete_checked`](../ai/contracts_services_usb.md#api-rtos_usb_timer_delete_checked) | `osal-adapter` |
| [`rtos_usb_timer_start`](../ai/contracts_services_usb.md#api-rtos_usb_timer_start) | `osal-adapter` |
| [`rtos_usb_timer_stop`](../ai/contracts_services_usb.md#api-rtos_usb_timer_stop) | `osal-adapter` |

## 内核配置函数式宏

头文件 [rtos_config.h](../../RTOS/Core/Inc/rtos_config.h)。

| 符号 | 分类 |
|---|---|
| [`RTOS_ASSERT`](../ai/contracts_kernel.md#api-RTOS_ASSERT) | `macro` |
| [`RTOS_ASSERT_ISR_OK`](../ai/contracts_kernel.md#api-RTOS_ASSERT_ISR_OK) | `macro` |
| [`RTOS_ASSERT_ISR_STATE_OK`](../ai/contracts_kernel.md#api-RTOS_ASSERT_ISR_STATE_OK) | `macro` |

## USB 配置函数式宏

头文件 [usb_config.h](../../RTOS/Core/Inc/usb_config.h)。

| 符号 | 分类 |
|---|---|
| [`CONFIG_USB_PRINTF`](../ai/contracts_services_usb.md#api-CONFIG_USB_PRINTF) | `configuration-macro` |

## CherryUSB OSAL 桥接

头文件 [usb_osal.h](../../RTOS/lib/third/CherryUSB/common/usb_osal.h)。

| 符号 | 分类 |
|---|---|
| [`usb_osal_enter_critical_section`](../ai/contracts_services_usb.md#api-usb_osal_enter_critical_section) | `third-party-bridge` |
| [`usb_osal_free`](../ai/contracts_services_usb.md#api-usb_osal_free) | `third-party-bridge` |
| [`usb_osal_leave_critical_section`](../ai/contracts_services_usb.md#api-usb_osal_leave_critical_section) | `third-party-bridge` |
| [`usb_osal_malloc`](../ai/contracts_services_usb.md#api-usb_osal_malloc) | `third-party-bridge` |
| [`usb_osal_mq_create`](../ai/contracts_services_usb.md#api-usb_osal_mq_create) | `third-party-bridge` |
| [`usb_osal_mq_delete`](../ai/contracts_services_usb.md#api-usb_osal_mq_delete) | `third-party-bridge` |
| [`usb_osal_mq_recv`](../ai/contracts_services_usb.md#api-usb_osal_mq_recv) | `third-party-bridge` |
| [`usb_osal_mq_send`](../ai/contracts_services_usb.md#api-usb_osal_mq_send) | `third-party-bridge` |
| [`usb_osal_msleep`](../ai/contracts_services_usb.md#api-usb_osal_msleep) | `third-party-bridge` |
| [`usb_osal_mutex_create`](../ai/contracts_services_usb.md#api-usb_osal_mutex_create) | `third-party-bridge` |
| [`usb_osal_mutex_delete`](../ai/contracts_services_usb.md#api-usb_osal_mutex_delete) | `third-party-bridge` |
| [`usb_osal_mutex_give`](../ai/contracts_services_usb.md#api-usb_osal_mutex_give) | `third-party-bridge` |
| [`usb_osal_mutex_take`](../ai/contracts_services_usb.md#api-usb_osal_mutex_take) | `third-party-bridge` |
| [`usb_osal_sem_create`](../ai/contracts_services_usb.md#api-usb_osal_sem_create) | `third-party-bridge` |
| [`usb_osal_sem_create_counting`](../ai/contracts_services_usb.md#api-usb_osal_sem_create_counting) | `third-party-bridge` |
| [`usb_osal_sem_delete`](../ai/contracts_services_usb.md#api-usb_osal_sem_delete) | `third-party-bridge` |
| [`usb_osal_sem_give`](../ai/contracts_services_usb.md#api-usb_osal_sem_give) | `third-party-bridge` |
| [`usb_osal_sem_reset`](../ai/contracts_services_usb.md#api-usb_osal_sem_reset) | `third-party-bridge` |
| [`usb_osal_sem_take`](../ai/contracts_services_usb.md#api-usb_osal_sem_take) | `third-party-bridge` |
| [`usb_osal_thread_create`](../ai/contracts_services_usb.md#api-usb_osal_thread_create) | `third-party-bridge` |
| [`usb_osal_thread_delete`](../ai/contracts_services_usb.md#api-usb_osal_thread_delete) | `third-party-bridge` |
| [`usb_osal_thread_schedule_other`](../ai/contracts_services_usb.md#api-usb_osal_thread_schedule_other) | `third-party-bridge` |
| [`usb_osal_timer_create`](../ai/contracts_services_usb.md#api-usb_osal_timer_create) | `third-party-bridge` |
| [`usb_osal_timer_delete`](../ai/contracts_services_usb.md#api-usb_osal_timer_delete) | `third-party-bridge` |
| [`usb_osal_timer_start`](../ai/contracts_services_usb.md#api-usb_osal_timer_start) | `third-party-bridge` |
| [`usb_osal_timer_stop`](../ai/contracts_services_usb.md#api-usb_osal_timer_stop) | `third-party-bridge` |

## MSC 介质回调

头文件 [usbd_msc.h](../../RTOS/lib/third/CherryUSB/class/msc/usbd_msc.h)。

| 符号 | 分类 |
|---|---|
| [`usbd_msc_get_cap`](../ai/contracts_services_usb.md#api-usbd_msc_get_cap) | `driver-callback` |
| [`usbd_msc_sector_read`](../ai/contracts_services_usb.md#api-usbd_msc_sector_read) | `driver-callback` |
| [`usbd_msc_sector_write`](../ai/contracts_services_usb.md#api-usbd_msc_sector_write) | `driver-callback` |

## DWC2 端口参数回调

头文件 [usb_dwc2_param.h](../../RTOS/lib/third/CherryUSB/port/dwc2/usb_dwc2_param.h)。

| 符号 | 分类 |
|---|---|
| [`dwc2_get_user_fifo_config`](../ai/contracts_services_usb.md#api-dwc2_get_user_fifo_config) | `driver-callback` |
