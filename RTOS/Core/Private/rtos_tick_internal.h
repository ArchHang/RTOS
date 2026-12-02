/**
 * @file    rtos_tick_internal.h
 * @brief   调度器、定时器及队列共用的 32 位 Tick 回绕规则。
 *
 * 时钟按 2^32 循环。有限时长严格小于半圈，模减法的回绕是有意行为，
 * 用于保留跨过零点的距离。
 */
#ifndef RTOS_CORE_PRIVATE_RTOS_TICK_INTERNAL_H_
#define RTOS_CORE_PRIVATE_RTOS_TICK_INTERNAL_H_

#include <stdint.h>

#define RTOS_INTERNAL_TICK_MAX_FINITE ((uint32_t)INT32_MAX)
#define RTOS_INTERNAL_TICK_HALF_RANGE (RTOS_INTERNAL_TICK_MAX_FINITE + UINT32_C(1))

#define RTOS_INTERNAL_TICK_DISTANCE(tick, origin) ((uint32_t)((tick) - (origin)))

/* 半圈外不再解释为未来。比较反向距离，同时保留到期相等的行为。 */
#define RTOS_INTERNAL_TICK_IS_DUE(tick, now) \
    (RTOS_INTERNAL_TICK_DISTANCE((now), (tick)) <= RTOS_INTERNAL_TICK_HALF_RANGE)

/* 比较两个到期点时使用同一基准，确保过期节点排在未来节点前。 */
#define RTOS_INTERNAL_TICK_ORDER_KEY(tick, origin) \
    (RTOS_INTERNAL_TICK_DISTANCE((tick), (origin)) ^ RTOS_INTERNAL_TICK_HALF_RANGE)

#endif /* RTOS_CORE_PRIVATE_RTOS_TICK_INTERNAL_H_ */
