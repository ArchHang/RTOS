# 快速开始与平台集成

[开发手册](README.md) · [采样实战](workflow.md) · [API 参考](api-reference.md)

## 建立固件

1. 在目标 SDK 保留复位入口、异常表、RAM/Flash 区域和时钟初始化。将 MCU 器件头、CMSIS 和处理器 ABI 配置统一到所有 C 与汇编编译单元。
2. 增加应用可见的 `RTOS/Core/Inc`。内核编译单元同时使用 `RTOS/Core/Private`。从 `RTOS/Core/Src`、`RTOS/IPC`、`RTOS/Memory`、`RTOS/Services` 与 `RTOS/Port/GCC/ARM_CM4F_CM7F` 收集相应实现。
3. 需要 USB 时加入 `RTOS/USB` 和目标控制器所需的 CherryUSB 设备源，给该模块配置设备模式、类、控制器、MSP、FIFO 和端点。核对独立 USB 堆及 RAM 盘的链接占用。
4. 选择单一的 SVC、PendSV 和 SysTick 路由。直接向量或已支持的封装入口均需保留端口规定的异常入口 ABI。确认时钟更新后的 `SystemCoreClock` 与实际 CPU 时钟一致。
5. 完成 MCU 时钟与外设的前置初始化，调用 `rtos_init()`。按顺序构造 IPC、任务、固定池和可选设备。使能会调用 RTOS 的 IRQ 前，确认它依赖的对象已经有效。
6. 检查每次初始化、任务创建和启动的返回值。成功进入 `rtos_start()` 后由首任务接管，返回路径按启动失败处理。

路径和模块边界见 [源码导览](../../RTOS/README.md)、[F446 启动逻辑](../../Core/Src/main.c)、[处理器端口](../../RTOS/Port/GCC/ARM_CM4F_CM7F/port.c)。

### 检查异常向量和 Tick 的所有者

| 入口 | F446 工程的连接方式 | 移植时的检查 |
|---|---|---|
| SVC | 向量默认直连 `rtos_port_svc_handler` | 首任务启动时 SVC 须能通过 BASEPRI 屏蔽门槛。保留入口的 MSP 和异常返回信息。 |
| PendSV | 向量默认直连 `rtos_port_pend_sv_handler` | 使用最低可配置优先级。若使用包装入口，检查最终 ELF，确认跳转前没有编译器生成的栈序言。 |
| SysTick | 普通 C 包装函数调用 RTOS Tick，并调用一次 `HAL_IncTick()` | 明确谁配置重载、谁处理 RTOS 节拍、谁维护 HAL 毫秒时基。保持时基计算一致。 |

HIL 变体以汇编符号 `RTOS_HIL_VECTOR_WRAPPERS` 选择另一条路径，向量经 `SVC_Handler` 和 `PendSV_Handler` 两个裸函数尾跳到端口。移植到新板时按最终 ELF 核对所选路径。

在当前 F446 工程，`HAL_MspInit()` 把 PendSV 设为 15，HAL 配置头将 SysTick 优先级设为 15。RTOS 端口准备调度器时基于 `SystemCoreClock / RTOS_CONFIG_TICK_RATE_HZ` 更新 SysTick 重载，计数值须介于 1 和 `0x01000000` 之间。当前桥接每次异常调用一次 HAL 自增。如果把 RTOS Tick 从 1000 Hz 改为其他值，保持这段桥接会改变默认 HAL 时基的速度。此类项目应让 HAL 使用独立时基，或为其实现匹配真实时间的桥接。

[启动向量](../../Core/Startup/startup_stm32f446retx.s) · [异常处理函数](../../Core/Src/stm32f4xx_it.c) · [PendSV 优先级配置](../../Core/Src/stm32f4xx_hal_msp.c) · [HAL 配置](../../Core/Inc/stm32f4xx_hal_conf.h)

## 最小静态任务

下面的函数由板级 `main` 在时钟和 GPIO 初始化后调用。调用方提供 `toggle`，它在普通任务上下文中运行。编译单元可与目标的默认钩子共存。

```c
#include <stddef.h>
#include "rtos.h"

rtos_status_t app_start(void (*toggle)(void));

static rtos_tcb_t heartbeat_tcb;
static _Alignas(8) rtos_stack_t heartbeat_stack[RTOS_CONFIG_MINIMAL_STACK_SIZE];
static void (*heartbeat_toggle)(void);

static void heartbeat_task(void *arg)
{
    (void)arg;
    for (;;) {
        heartbeat_toggle();
        rtos_task_delay(RTOS_CONFIG_TICK_RATE_HZ);
    }
}

rtos_status_t app_start(void (*toggle)(void))
{
    if (toggle == NULL) {
        return RTOS_ERR_NULL;
    }

    rtos_status_t status = rtos_init();
    if (status != RTOS_OK) {
        return status;
    }

    heartbeat_toggle = toggle;
    status = rtos_task_create_static(&heartbeat_tcb, heartbeat_stack,
                                     RTOS_CONFIG_MINIMAL_STACK_SIZE,
                                     heartbeat_task, NULL, 1U, "heartbeat");
    if (status != RTOS_OK) {
        return status;
    }

    return rtos_start();
}
```

`heartbeat_stack` 和 `heartbeat_tcb` 的存储覆盖整个任务生命周期。例程用相对延时说明阻塞，包含执行时间的循环周期会随负载变化。需要固定周期相位时见 [绝对周期与错过截止点的处理](kernel.md)。

对第一个任务设置一次入口断点，继续运行后观察 GPIO 是否重复翻转。若入口从未命中，优先看启动 API 的返回值、SVC 向量和异常优先级。若只翻转一次，检查 SysTick 是否持续到来、任务是否被唤醒，以及 PendSV 是否能够执行。示例使用最小栈常量演示声明方式。加入打印、浮点计算或更深调用链后，重新估算任务栈并用水位和故障观测核对。

## 将中断接入任务流水线

以 UART 或 ADC 为例，启动阶段建立队列，任务通过队列接收固定大小的采样消息。允许调用 RTOS 的 IRQ 采样后立即执行零等待发送。队列已满时返回 `RTOS_ERR_TIMEOUT`，此时更新应用维护的丢样计数，结合业务选择丢弃新样本或按明确的覆盖策略处理。消费者在任务上下文完成解码、写盘和重试。

1. 队列内容包含时间戳、序号或序列长度时，接收者可检查连续性和过期数据。指针作 payload 时，明确交接所有权和失败回收。
2. 优先级分组应匹配端口对抢占优先级的假定。F446 当前阈值编码为 `0x50`，使用四个实现位和当前全抢占分组时，对应 NVIC 逻辑优先级 5 至 15 的允许区间。
3. 逻辑优先级 0 至 4 的高紧迫度 ISR 应只操作其独立外设或应用私有状态。若需唤醒任务，通过允许调用 RTOS 的较低紧迫度 IRQ 或板级安全交接。
4. 解除屏蔽可使待决异常立即运行。应用应在退出临界区前写完整共享状态，避免持有外层屏蔽调用会阻塞的 API。

队列接口、满队列策略和 ISR 样例见 [IPC 与内存管理](ipc-memory.md)。NVIC、PendSV 和 BASEPRI 详见 [内核与端口](kernel.md)。

希望逐步接入时，先在任务中用固定数据验证业务通路，再在 [采样实战](workflow.md) 中沿相同通路切换真实 IRQ。

## 从 F446 移植到 M4F 或 M7F

| 集成项 | 应核对的条件 |
|---|---|
| 异常与向量 | SVC、PendSV、SysTick 符号唯一。PendSV、SysTick 优先级符合端口。HAL 的节拍由实际桥接入口驱动一次。 |
| CPU、FPU 和 ABI | C 和汇编使用同一 CPU、Thumb、FPU 与 float ABI。首个任务和含浮点任务的异常返回分别确认。 |
| SysTick | 时钟分频、24 位 LOAD 和启动开关匹配配置频率。外部重设系统时钟或另一个库改写 SysTick 时需重新评估整个节拍路径。 |
| NVIC | 平台有足够优先级位，`RTOS_CONFIG_MAX_SYSCALL_INTERRUPT_PRIORITY` 按有效位左对齐。核对所有进入 RTOS 的 ISR，包括 HAL 回调间接路径。 |
| RAM、栈和链接 | 静态对象、任务栈和堆落在可访问且满足对齐的 RAM。MSP 单独留出异常嵌套、C 函数以及浮点栈帧空间。 |
| M7 缓存和总线主设备 | 驱动如使用 DMA，按芯片总线可达性、Cache line 对齐和所有权交接要求放置缓存并作维护。普通 RTOS 任务栈布局与外设 DMA 约束分别核对。 |
| 计数器 | 核对目标 DWT 或 tick 回退。运行中缩放系统时钟会改变时间换算前提，观测窗口从明确时点重新建立。 |
| USB | 从目标参考手册核对控制器、时钟、引脚、IRQ、FIFO 深度和端点能力。F446 的 FIFO 布局仅用于其当前板级集成。 |

当前 F446 工程的 USB 数据链路使用目标侧 USB 引脚。ST-LINK 的 USART2 虚拟串口是独立链路。更换芯片或调整外设后应根据相应目标的映射维护两条链路。

## 功能规模与裁剪

`rtos_config.h` 是所有编译单元共享的配置。只在声明被 `#ifndef` 保护时使用命令行覆盖，其他项目选项在统一配置头中维护。改变任务结构相关配置后全量重编 RTOS 与应用。

- 优先为每个任务明确优先级、栈字数、最大执行时间和超时。将定时器任务、idle、MSP、USB 工作者、控制块与对象数组分别预算。
- `RTOS_CONFIG_MAX_TASKS` 影响默认性能登记表大小。任务存活登记与性能登记各有用途，监控表容量应覆盖需要遍历统计的任务。
- `RTOS_CONFIG_USE_TIMERS` 控制内核是否自动初始化软件定时器。手工集成的定时服务须先有已初始化的调度器。
- `RTOS_CONFIG_PERF_HOTPATH_STATS` 控制运行周期及切换延时等热路径采样。开关选择会影响能解读的字段，参见 [性能监视](kernel.md)。
- USB 类、堆及任务栈的取舍见 [USB 的编译与资源](usb.md)。固定尺寸的 RAM 预算与 USB 接口实际运行时对象约束分别计算。

编译项的类型、默认值及有效性见 [内核配置](kernel.md)、[`rtos_config.h`](../../RTOS/Core/Inc/rtos_config.h)、[`usb_config.h`](../../RTOS/Core/Inc/usb_config.h)。
