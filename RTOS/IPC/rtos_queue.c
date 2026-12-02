/**
 * @file    rtos_queue.c
 * @brief   消息队列实现
 *
 * @details 基于环形缓冲区的定长消息队列。
 *            发送: 写入 tail 槽位，tail = (tail+1) % capacity，count++。
 *            接收: 读取 head 槽位，head = (head+1) % capacity，count--。
 *          队列满时发送者阻塞(挂入 send_wait_head)；队列空时接收者阻塞
 *          (挂入 recv_wait_head)。
 *
 *          等待接收者直传，省去经过环形缓冲的第二次复制:
 *            - 接收者阻塞时，其接收缓冲指针存入 wait_node.transfer_buf。
 *            - 发送者直接复制到接收缓冲，再唤醒接收者。
 *            - 阻塞发送者保存源指针；接收者腾出槽位时代其入队并唤醒它。
 *          单字节消息用字符读写，其他定长消息用 memcpy。
 *
 *          支持插队发送(to_front=TRUE)，用于紧急消息(写入 head 前一格)。
 *          接收者阻塞时队列必为空, to_front 对该条消息的顺序没有影响,
 *          两种发送模式均可直传。
 *
 *          ISR 中调用必须 timeout=RTOS_NO_WAIT。
 */
#include "rtos_queue.h"
#include "rtos_internal.h"
#include "rtos_sched.h"
#include "rtos_task.h" /* rtos_tcb_t 完整定义(访问 node->tcb->blocked_on/wait_result) */
#include <string.h>

rtos_status_t rtos_queue_init(rtos_queue_t *queue, void *storage, uint32_t item_size,
                              uint32_t capacity)
{
    if ((queue == NULL) || (storage == NULL) || (item_size == 0U) || (capacity == 0U) ||
        (capacity > UINT32_MAX / item_size)) {
        return RTOS_ERR_PARAM;
    }

    const uintptr_t data = (uintptr_t)storage;
    const uintptr_t control = (uintptr_t)queue;
    const uintptr_t span = (uintptr_t)(item_size * capacity);
    /* Compare distances so rejecting overlap never requires adding two addresses. */
    if ((data > UINTPTR_MAX - span) ||
        ((data <= control) ? ((control - data) < span) :
                            ((data - control) < sizeof(*queue)))) {
        return RTOS_ERR_PARAM;
    }

    RTOS_ASSERT_ISR_OK();
    RTOS_PORT_ENTER_CRITICAL();
    if (rtos_internal_object_has_waiters((void *)queue)) {
        RTOS_PORT_EXIT_CRITICAL();
        return RTOS_ERR_ALREADY;
    }
    memset(queue, 0, sizeof(*queue));
    queue->storage = (uint8_t *)storage;
    queue->item_size = item_size;
    queue->capacity = capacity;
    queue->count = 0U;
    queue->head = 0U;
    queue->tail = 0U;
    queue->send_wait_head = NULL;
    queue->recv_wait_head = NULL;
    queue->is_initialized = 1U;
    RTOS_PORT_EXIT_CRITICAL();
    return RTOS_OK;
}

/** @brief 计算环形缓冲区下一索引。 */
static inline uint32_t queue_next_index(uint32_t idx, uint32_t capacity)
{
    return (idx + 1U) >= capacity ? 0U : (idx + 1U);
}

/** @brief 队首插入位置(head 前一格, 环形回绕)。 */
static inline uint32_t queue_prev_index(uint32_t head, uint32_t capacity)
{
    return (head == 0U) ? (capacity - 1U) : (head - 1U);
}

/* Byte streams need only one load and store, including in debug builds. */
#if defined(__GNUC__)
__attribute__((always_inline))
#endif
static inline void queue_copy_item(void *destination, const void *source, uint32_t item_size)
{
    if (item_size == 1U) {
        *(unsigned char *)destination = *(const unsigned char *)source;
    } else {
        (void)memcpy(destination, source, item_size);
    }
}

/**
 * @brief 把一条消息写入环形缓冲(队尾追加, 或按 to_front 插到队首)。
 * @param queue    队列(调用方需保证有空位)。
 * @param item     源数据。
 * @param to_front 非 0 表示插队首。
 * @note  仅在临界区内调用; 调用方负责 count 的增减。
 */
static void queue_storage_push(rtos_queue_t *queue, const void *item, uint8_t to_front)
{
    if (to_front == 0U) {
        queue_copy_item(queue->storage + queue->tail * queue->item_size, item, queue->item_size);
        queue->tail = queue_next_index(queue->tail, queue->capacity);
    } else {
        const uint32_t new_head = queue_prev_index(queue->head, queue->capacity);
        queue_copy_item(queue->storage + new_head * queue->item_size, item, queue->item_size);
        queue->head = new_head;
    }
}

/**
 * @brief 从环形缓冲取走一条消息(队首)。
 * @param queue 队列(调用方需保证 count > 0)。
 * @param item  接收缓冲。
 * @note  仅在临界区内调用; 调用方负责 count 的增减。
 */
static void queue_storage_pop(rtos_queue_t *queue, void *item)
{
    queue_copy_item(item, queue->storage + queue->head * queue->item_size, queue->item_size);
    queue->head = queue_next_index(queue->head, queue->capacity);
}

/* A mismatched buffer is not safe to copy. Abort that wait and leave the
 * message/slot available for a valid waiter. Normal callers never hit this:
 * item_size stays fixed while tasks wait, and every block records that size. */
static void queue_reject_waiter(rtos_wait_node_t **head, rtos_wait_node_t *node)
{
    rtos_internal_wait_remove(head, node);
    node->transfer_buf = NULL;
    node->list_head = NULL;
    node->tcb->blocked_on = NULL;
    node->tcb->wait_result = RTOS_ERR_PARAM;
    rtos_sched_unblock(node->tcb);
}

/**
 * @brief 出队腾出空位后, 唤醒一个阻塞发送者并代其入队。
 * @param queue 队列(调用方刚完成一次出队, 必有空位)。
 * @note  仅在临界区内调用。
 * @note  代办写入位置按发送者阻塞时记录的 to_front 意图: 若无条件写队尾,
 *        to_front 的紧急消息会被排到全部旧消息之后, 插队语义在阻塞路径丢失。
 *        发送者的 transfer_buf 置 NULL 表示"已代办, 无需重试"。
 */
static void queue_wake_sender_on_free_slot(rtos_queue_t *queue)
{
    while (queue->send_wait_head != NULL) {
        rtos_wait_node_t *node = queue->send_wait_head;
        if ((node->transfer_buf == NULL) || (node->transfer_size != queue->item_size)) {
            queue_reject_waiter(&queue->send_wait_head, node);
            continue;
        }
        rtos_internal_wait_remove(&queue->send_wait_head, node);
        queue_storage_push(queue, node->transfer_buf, node->to_front);
        queue->count++; /* 刚腾出的空位被重新填入 */
        node->transfer_buf = NULL;
        node->list_head = NULL;
        node->tcb->blocked_on = NULL;
        node->tcb->wait_result = RTOS_OK;
        rtos_sched_unblock(node->tcb);
        return;
    }
}

rtos_status_t rtos_queue_send(rtos_queue_t *queue, const void *item, rtos_tick_t timeout,
                              rtos_bool_t to_front)
{
    if ((queue == NULL) || (item == NULL)) {
        return RTOS_ERR_NULL;
    }
    const rtos_bool_t is_in_isr =
        ((RTOS_CONFIG_ASSERT_ENABLED != 0) || (timeout != RTOS_NO_WAIT))
        ? RTOS_PORT_IN_ISR() : RTOS_FALSE;
    RTOS_ASSERT_ISR_STATE_OK(is_in_isr);
    if (queue->is_initialized == 0U) {
        return RTOS_ERR_PARAM;
    }

    if ((is_in_isr != RTOS_FALSE) && (timeout != RTOS_NO_WAIT)) {
        return RTOS_ERR_ISR;
    }

    RTOS_INTERNAL_OBJECT_ACCESS_HOOK(queue, 3U);
    RTOS_PORT_ENTER_CRITICAL();
    /* An allowed ISR may deinitialize the still-live storage after the fast
     * precheck. Revalidate with exclusion before any state access or wait. */
    if (queue->is_initialized == 0U) {
        RTOS_PORT_EXIT_CRITICAL();
        return RTOS_ERR_PARAM;
    }

    /* 情况1: 队列有接收等待者 -> 直接交付(跳过入队，仅 1 次复制)
     * 接收者仅在队列空时阻塞，故 recv_wait_head!=NULL 必有 count==0，
     * to_front 在空队列无意义，统一走直传(修复 to_front+等待者死锁)。 */
    while (queue->recv_wait_head != NULL) {
        rtos_wait_node_t *node = queue->recv_wait_head;
        if ((node->transfer_buf == NULL) || (node->transfer_size != queue->item_size)) {
            queue_reject_waiter(&queue->recv_wait_head, node);
            continue;
        }
        rtos_internal_wait_remove(&queue->recv_wait_head, node);
        void *recv_buf = node->transfer_buf; /* 接收者阻塞前存入的接收缓冲 */
        node->transfer_buf = NULL; /* 标记已被直传取走 */
        node->list_head = NULL;
        /* 先拷贝再唤醒: 保证接收者运行时数据已就绪(临界区保证接收者未运行) */
        queue_copy_item(recv_buf, item, queue->item_size);
        node->tcb->blocked_on = NULL;
        node->tcb->wait_result = RTOS_OK;
        rtos_sched_unblock(node->tcb);
        RTOS_PORT_EXIT_CRITICAL();
        return RTOS_OK;
    }

    /* 情况2: 队列未满 -> 直接入队 */
    if (queue->count < queue->capacity) {
        queue_storage_push(queue, item, (uint8_t)to_front);
        queue->count++;
        RTOS_PORT_EXIT_CRITICAL();
        return RTOS_OK;
    }

    /* 情况3: 队列满且不等待 */
    if (timeout == RTOS_NO_WAIT) {
        RTOS_PORT_EXIT_CRITICAL();
        return RTOS_ERR_TIMEOUT;
    }

    /* [缺陷修复 SD-1] 挂起期间禁止阻塞(详见 rtos_internal.h 的守卫说明) */
    if (rtos_internal_block_permitted() != RTOS_OK) {
        RTOS_PORT_EXIT_CRITICAL();
        return RTOS_ERR_SCHED;
    }

    /* 情况4: 队列满 -> 阻塞发送者(保留源缓冲以供代办入队) */
    rtos_tcb_t *cur = rtos_kernel.current_tcb;
    cur->wait_node.transfer_buf = (void *)item; /* 存发送缓冲指针 */
    cur->wait_node.transfer_size = queue->item_size;
    cur->wait_node.to_front = (uint8_t)to_front; /* [bug fix BUG-6] 记录插队意图 */
    if (rtos_internal_block_current_on((void *)queue, &queue->send_wait_head, timeout) !=
        RTOS_OK) {
        RTOS_PORT_EXIT_CRITICAL();
        return RTOS_ERR_SCHED; /* 未入链, 无需清理 */
    }
    RTOS_PORT_EXIT_CRITICAL();

    /* 被唤醒: 检查结果
     * - transfer_buf==NULL: 消息已被接收者直传拷贝走，直接返回成功。
     * - wait_result!=OK: 超时或对象删除，返回错误。
     * - 否则: 队列腾出空间，重试入队。 */
    cur = rtos_kernel.current_tcb;
    if (cur->wait_result != RTOS_OK) {
        return cur->wait_result;
    }
    if (cur->wait_node.transfer_buf == NULL) {
        return RTOS_OK; /* 消息已被接收者直传取走 */
    }

    /* 重试入队: 若槽位被其他任务/ISR 偷走则重新阻塞, 而非返回错误。
     * 注: 重新阻塞使用原始 timeout, 多次被偷时总等待时间可能超预期。
     *     这优于错误返回 RTOS_ERR_TIMEOUT(任务并未超时, 只是槽位被偷)。 */
    for (;;) {
        RTOS_PORT_ENTER_CRITICAL();
        if (queue->is_initialized == 0U) {
            RTOS_PORT_EXIT_CRITICAL();
            return RTOS_ERR_PARAM;
        }
        if (queue->count < queue->capacity) {
            queue_storage_push(queue, item, (uint8_t)to_front);
            queue->count++;
            RTOS_PORT_EXIT_CRITICAL();
            return RTOS_OK;
        }
        cur = rtos_kernel.current_tcb;
        cur->wait_node.transfer_buf = (void *)item;
        cur->wait_node.transfer_size = queue->item_size;
        cur->wait_node.to_front = (uint8_t)to_front;
        if (rtos_internal_block_current_on((void *)queue, &queue->send_wait_head, timeout) !=
            RTOS_OK) {
            RTOS_PORT_EXIT_CRITICAL();
            return RTOS_ERR_SCHED; /* 未入链, 无需清理 */
        }
        RTOS_PORT_EXIT_CRITICAL();

        cur = rtos_kernel.current_tcb;
        if (cur->wait_result != RTOS_OK) {
            return cur->wait_result;
        }
        if (cur->wait_node.transfer_buf == NULL) {
            return RTOS_OK; /* 消息已被接收者直传取走 */
        }
    }
}

static inline rtos_tick_t queue_remaining_until(rtos_tick_t deadline)
{
    /* Unsigned subtraction preserves deadlines that cross the tick rollover. */
    const rtos_tick_t remaining = deadline - rtos_kernel.tick_count;
    return (remaining <= (rtos_tick_t)INT32_MAX) ? remaining : RTOS_NO_WAIT;
}

static rtos_status_t queue_recv(rtos_queue_t *queue, void *item, rtos_tick_t timeout,
                                const rtos_tick_t *deadline)
{
    if ((queue == NULL) || (item == NULL)) {
        return RTOS_ERR_NULL;
    }
    const rtos_bool_t is_in_isr =
        ((RTOS_CONFIG_ASSERT_ENABLED != 0) || (timeout != RTOS_NO_WAIT))
        ? RTOS_PORT_IN_ISR() : RTOS_FALSE;
    RTOS_ASSERT_ISR_STATE_OK(is_in_isr);
    if (queue->is_initialized == 0U) {
        return RTOS_ERR_PARAM;
    }

    if ((is_in_isr != RTOS_FALSE) && (timeout != RTOS_NO_WAIT)) {
        return RTOS_ERR_ISR;
    }

    RTOS_INTERNAL_OBJECT_ACCESS_HOOK(queue, 4U);
    RTOS_PORT_ENTER_CRITICAL();
    /* An allowed ISR may deinitialize the still-live storage after the fast
     * precheck. Revalidate with exclusion before any state access or wait. */
    if (queue->is_initialized == 0U) {
        RTOS_PORT_EXIT_CRITICAL();
        return RTOS_ERR_PARAM;
    }

    /* 情况1: 队列有消息 -> 直接出队 */
    if (queue->count > 0U) {
        queue_storage_pop(queue, item);
        queue->count--;
        /* 出队后腾出空位: 若有发送等待者, 直接把其消息拷入环形缓冲(代入队),
         * 唤醒发送者(其 transfer_buf 置 NULL 表示已代办, 无需重试)。 */
        queue_wake_sender_on_free_slot(queue);
        RTOS_PORT_EXIT_CRITICAL();
        return RTOS_OK;
    }

    /* 情况2: 队列空且不等待 */
    if (deadline != NULL) {
        timeout = queue_remaining_until(*deadline);
    }
    if (timeout == RTOS_NO_WAIT) {
        RTOS_PORT_EXIT_CRITICAL();
        return RTOS_ERR_TIMEOUT;
    }

    /* [缺陷修复 SD-1] 挂起期间禁止阻塞(详见 rtos_internal.h 的守卫说明) */
    if (rtos_internal_block_permitted() != RTOS_OK) {
        RTOS_PORT_EXIT_CRITICAL();
        return RTOS_ERR_SCHED;
    }

    /* 情况3: 队列空 -> 阻塞接收者(保留接收缓冲以供直接交付) */
    rtos_tcb_t *cur = rtos_kernel.current_tcb;
    cur->wait_node.transfer_buf = item; /* 存接收缓冲指针 */
    cur->wait_node.transfer_size = queue->item_size;
    if (rtos_internal_block_current_on((void *)queue, &queue->recv_wait_head, timeout) !=
        RTOS_OK) {
        RTOS_PORT_EXIT_CRITICAL();
        return RTOS_ERR_SCHED; /* 未入链, 无需清理 */
    }
    RTOS_PORT_EXIT_CRITICAL();

    /* 被唤醒:
     * - transfer_buf==NULL: 发送者已直传拷贝到 item，直接返回成功。
     * - wait_result!=OK: 超时或对象删除，返回错误。
     * - 否则: 消息可能被其他任务偷走, 重试出队, 若仍空则重新阻塞。 */
    cur = rtos_kernel.current_tcb;
    if (cur->wait_result != RTOS_OK) {
        return cur->wait_result;
    }
    if (cur->wait_node.transfer_buf == NULL) {
        return RTOS_OK; /* 消息已由发送者直传到 item */
    }

    /* 重试出队: 若消息被偷则重新阻塞, 而非返回错误 */
    for (;;) {
        RTOS_PORT_ENTER_CRITICAL();
        if (queue->is_initialized == 0U) {
            RTOS_PORT_EXIT_CRITICAL();
            return RTOS_ERR_PARAM;
        }
        if (queue->count > 0U) {
            queue_storage_pop(queue, item);
            queue->count--;
            /* 出队腾出的空位交给阻塞中的发送者(按 to_front 意图代办入队) */
            queue_wake_sender_on_free_slot(queue);
            RTOS_PORT_EXIT_CRITICAL();
            return RTOS_OK;
        }
        if (deadline != NULL) {
            timeout = queue_remaining_until(*deadline);
            if (timeout == RTOS_NO_WAIT) {
                RTOS_PORT_EXIT_CRITICAL();
                return RTOS_ERR_TIMEOUT;
            }
        }
        cur = rtos_kernel.current_tcb;
        cur->wait_node.transfer_buf = item;
        cur->wait_node.transfer_size = queue->item_size;
        if (rtos_internal_block_current_on((void *)queue, &queue->recv_wait_head, timeout) !=
            RTOS_OK) {
            RTOS_PORT_EXIT_CRITICAL();
            return RTOS_ERR_SCHED; /* 未入链, 无需清理 */
        }
        RTOS_PORT_EXIT_CRITICAL();

        cur = rtos_kernel.current_tcb;
        if (cur->wait_result != RTOS_OK) {
            return cur->wait_result;
        }
        if (cur->wait_node.transfer_buf == NULL) {
            return RTOS_OK; /* 消息已由发送者直传到 item */
        }
    }
}

rtos_status_t rtos_queue_recv(rtos_queue_t *queue, void *item, rtos_tick_t timeout)
{
    return queue_recv(queue, item, timeout, NULL);
}

rtos_status_t rtos_internal_queue_recv_until(rtos_queue_t *queue, void *item,
                                             rtos_tick_t deadline)
{
    return queue_recv(queue, item, RTOS_WAIT_FOREVER, &deadline);
}

uint32_t rtos_queue_get_count(const rtos_queue_t *queue)
{
    return (queue != NULL) ? queue->count : 0U;
}

uint32_t rtos_queue_get_free(const rtos_queue_t *queue)
{
    if (queue == NULL) {
        return 0U;
    }
    return (queue->capacity > queue->count) ? (queue->capacity - queue->count) : 0U;
}

rtos_status_t rtos_queue_deinit(rtos_queue_t *queue)
{
    if (queue == NULL) {
        return RTOS_ERR_NULL;
    }
    RTOS_ASSERT_ISR_OK();
    RTOS_PORT_ENTER_CRITICAL();
    rtos_internal_wake_all(&queue->send_wait_head, RTOS_ERR_DELETED);
    rtos_internal_wake_all(&queue->recv_wait_head, RTOS_ERR_DELETED);
    queue->is_initialized = 0U;
    RTOS_PORT_EXIT_CRITICAL();
    return RTOS_OK;
}
