# 同步、通信与内存管理

本章面向在 MCU 上拆分中断和任务、设计缓冲所有权以及定位实时性问题的工程师。接口声明和实现可按下文的 API 名称检索。结构体定义公开是为了让应用能提供控制块存储，字段由内核维护。

## 选择机制

| 场景 | 接口 | 状态和代价 |
|---|---|---|
| 中断通知任务处理一次工作，或限制同类资源的并发数 | `rtos_sem_*` | 计数或直接授予一个等待者。令牌不附带数据和拥有者 |
| 任务之间串行访问同一设备或数据结构 | `rtos_mutex_*` | 跟踪拥有者、递归次数和优先级继承，获取和释放仅限任务 |
| 传递有顺序的采样、控制命令或描述符 | `rtos_queue_*` | 固定容量、固定消息长度，复制消息。满和空分别支持等待 |
| 等待多个模块就绪，或观察一组故障状态 | `rtos_event_*` | 每一位保存状态。支持任一或全部条件，可选择在满足时消费 |
| 反复借用等长的采样包或协议块 | `rtos_mempool_*` | 应用自备固定大小缓存，分配取链首，释放扫描空闲链以拒绝重复归还 |
| 分配不同大小的任务资源或工作缓冲 | `rtos_heap_*` | 单个按地址 first-fit 堆，检查点减少重复扫描，分配最坏线性、释放固定步数 |

先明确跨上下文传递的内容。ADC 每次中断产生一条带序号的数据，用队列保留顺序。若设备寄存器本身提供待处理状态，任务收到提示后能排空设备缓冲，用二值信号量表示“有工作”。若两个任务要共用同一条 I²C 总线，用互斥锁保护一次完整的设备事务。校准完成、探头在线等持续条件，可用事件组集中表达。

同一条链路可以组合这些对象。例如 ISR 向采样队列送入短描述符，采样任务从队列接收并计算，输出任务使用互斥锁访问共享总线，控制任务等待初始化事件。为每个对象写清生产者、消费者、容量、超时以及过载动作。队列送达一条消息本身就可以唤醒接收任务，只有另有明确的通知目的时才叠加信号量。

## 共同规则

### 初始化和存储

信号量、互斥锁、消息队列和事件组均由调用者提供自然对齐的控制块。队列还需要由调用者提供数据区。第一次 `init` 可以传入内容未初始化的可写控制块。其余操作要求控制块具有已初始化的结构和有效的生命周期。裸指针不能用于检查对象是否已释放或在同址重建。`rtos_mempool_init` 同样接受应用提供的控制块和缓存，通用堆则使用内核自己的静态区。

信号量、队列和事件组在初始化时检查任务登记表，仍存在登记等待者时返回 `RTOS_ERR_ALREADY` 并保留状态。无等待者时，重新初始化可以清除计数、丢弃队列消息或重置事件位。互斥锁另有登记表和所有权检查。`RTOS_CONFIG_MAX_SEMAPHORES`、`RTOS_CONFIG_MAX_QUEUES` 和 `RTOS_CONFIG_MAX_EVENT_GROUPS` 当前不限制各自 `init` 接受多少调用方提供的对象。`RTOS_CONFIG_MAX_MUTEXES` 实际限制已登记的互斥锁数量。运行时堆与静态创建接口均可用。

应用应显式完成关闭协议。先停止生产者或关闭对应中断事件源，阻止新访问，再通知仍运行的使用者退出。需要解除阻塞时调用对象的 `deinit`，等待旧调用退出后才能重用存储。队列中的指针消息要按应用协议排空或回收。已经完成交付的信号量/队列操作，或已记录到等待任务的事件位快照，仍可正常返回。销毁互斥锁还会撤销已授予但未由 `take` 确认的交接。

### 启动和关闭顺序

1. 为控制块、队列存储和池缓存分配与使用周期匹配的内存。模块长期运行时，文件作用域的静态对象便于明确生存期；短命模块由其管理任务持有资源，直到所有访问者退出。
2. 在可能使用对象的任务运行和外设 IRQ 启用之前完成 `init` 并检查结果。初始化互斥锁收到 `RTOS_ERR_NO_MEM` 时先查登记表上限。队列初始化成功只能证明传入尺寸和地址区间通过了参数校验，实际缓冲长度仍由调用者保证。
3. 关闭时先禁止新的业务入口，包括任务请求和中断生产。等待已进入的生产路径退出，排空或显式回收尚未处理的指针消息。需要通知仍在等待的任务离开时，使用业务退出消息、有限等待或对象 `deinit`，并处理各自的返回约定。
4. 收到全部使用者已退出的确认，再释放控制块、队列缓存或重新初始化对象。若新实例会占用旧地址，应用可在跨周期描述符中携带实例编号，并在消费前核对所属实例。地址相同只说明存储位置相同。

`deinit` 取消的是内核中尚在登记的等待。比如一个任务的接收缓冲已经被 ISR 填满、任务还未运行，这次调用仍可能返回 `RTOS_OK`。关停协议要让任务有机会处理或归还该缓冲，再报告退出。事件组的关闭位也只会满足掩码包含该位的等待条件。正在等待队列的任务需要通过队列或取消路径退出。

### 任务、ISR 与超时

| 操作 | 调用上下文 |
|---|---|
| `sem_give`、`event_set`、`event_clear` | 任务、启动或合法 ISR。可请求 PendSV，调用本身不等待 |
| `sem_take`、`queue_send`、`queue_recv`、`event_wait` | 任务可等待。启动阶段仅能走立即完成的路径。合法 ISR 必须传 `RTOS_NO_WAIT` |
| `mutex_take`、`mutex_give` | 需要当前任务作为拥有者。已初始化对象从 ISR 调用会收到 `RTOS_ERR_ISR` |
| 信号量、队列、事件组和互斥锁的 `init`、`deinit` | 启动、任务或合法 ISR。可能遍历任务表、锁登记表或唤醒全部等待者 |
| `mempool_init`、`mempool_alloc`、`mempool_free` | 启动、任务或合法 ISR。`init` 和 `free` 的屏蔽窗口随块数增长 |
| `heap_alloc`、`heap_free`、`heap_get_max_alloc` | 堆初始化后可在任务或合法 ISR 使用。`alloc` 和最大连续容量查询可能扫描物理块 |
| 对象计数、事件位和堆轻量查询 | 在控制块仍有效的任务或合法 ISR 使用，仅作为观察值 |

F446 默认使用 `BASEPRI`，这里的合法 ISR 指系统调用级中断，默认 NVIC 逻辑优先级 5 至 15。数值更小、更紧急的 0 至 4，以及 NMI/HardFault，遵守端口的 API 禁用约束。关闭 `RTOS_CONFIG_ASSERT_ENABLED` 后仍须满足该约束。通过无锁 getter 得到空闲数量之后，下一次操作仍可能被其他任务或 ISR 抢先。

超时使用 `rtos_tick_t`，单位为内核 tick。`RTOS_NO_WAIT` 为 0，有限等待范围为 1 至 `0x7FFFFFFF`，`RTOS_WAIT_FOREVER` 为 `0xFFFFFFFF`。当前调度器把 `0x80000000` 至 `0xFFFFFFFE` 同样处理为永久等待，应用应显式使用 `RTOS_WAIT_FOREVER` 表达该意图。默认 tick 频率为 1000 Hz，工程可改 `RTOS_CONFIG_TICK_RATE_HZ`。

已有资源的路径可立即完成。资源不足且希望等待时，必须存在当前任务、调度器处于运行态，并且 API 退出自己的临界区后可以响应 PendSV。挂起调度器或从已有中断屏蔽的外层临界区要求阻塞时，状态型 API 返回 `RTOS_ERR_SCHED`，事件等待返回 0。一个等待者使用自己 TCB 上的节点，挂在对象优先级等待链上。有限等待还挂在独立的延时链上。交付或超时在临界区中摘除对应关系，恢复任务时读取登记好的结果。按生效优先级选择等待者，同优先级按在当前优先级链上的登记顺序选择。任务移到新的优先级时，入到该级原有等待者之后。

```mermaid
flowchart LR
    Call[任务请求资源] --> Ready{能否立即完成}
    Ready -->|能| Now[完成并返回]
    Ready -->|不能且不等待| Poll[返回空、满或未满足]
    Ready -->|不能且允许阻塞| Wait[通过任务的等待节点加入对象链]
    Wait -->|有限等待| Delay[任务同时登记到延时链]
    Wait --> Finish[交付、销毁或任务挂起]
    Delay --> Finish
    Delay --> Timeout[到期，记录超时并解除等待]
    Finish --> Resume[任务被调度后读取这次结果]
    Timeout --> Resume
```

以下返回表省略了违反存储生命周期和 ISR 优先级契约的情况。类型为 `rtos_status_t` 的调用应检查返回值，类型为指针或位掩码的调用应按各自的返回约定处理。

### 等待结果与后续动作

| 观察 | 先做什么 |
|---|---|
| `RTOS_ERR_TIMEOUT` | 检查传入的 timeout。`RTOS_NO_WAIT` 路径表示此刻满、空或资源被占用。有限等待路径表示等待到期，重新确认业务截止时间再决定是否重试 |
| `RTOS_ERR_SCHED` | 检查调用时是否已有当前任务、调度器是否挂起、调用者是否仍持有会阻止 PendSV 的屏蔽。把可能阻塞的操作移到可调度上下文 |
| `RTOS_ERR_DELETED` | 处理对象关闭或任务挂起导致的取消。对于发送失败，发送者仍负责原数据或块。等待期间被真正删除的任务不会再从调用点返回 |
| 事件等待返回 0 | 按等待掩码判断未满足，再用模块关闭状态和调用上下文区分到期、取消与参数问题。需要明确的错误码时选用有状态返回的对象 |

直接观察“谁先调用”不足以判断竞态结果。有限等待与资源交付由内核临界区确定次序，先完成的一方记录这次调用的结果。若一个接收等待已经超时并被移出队列，随后到达的消息可进入环形缓冲或交给其他等待者。原任务按本次返回值处理，重新发送或接收应当是明确的业务重试。

## 信号量

`rtos_sem_t` 保存可用令牌数、上限、等待链和等待优先级位图。等待链依据有效优先级排序，插入最坏随等待者增加。`give` 直接摘链首交付令牌，用原后继判断相应优先级的位是否仍应保留，正常情况下无需遍历等待链。链空时才给计数加一。上限为 1、初值为 0 时形成二值通知，多次 `give` 在计数已满时返回 `RTOS_ERR_OVERFLOW`。需要逐条保留信息时可以用消息队列。

| API | 参数、返回和状态变化 |
|---|---|
| [`rtos_sem_init(sem, init_cnt, max_cnt)`](../ai/contracts_ipc_memory.md#api-rtos_sem_init) | 要求 `sem` 可写、`max_cnt > 0`、`init_cnt <= max_cnt`。无效参数为 `RTOS_ERR_PARAM`。有等待者为 `RTOS_ERR_ALREADY`。成功设计数、上限及空等待链，返回 `RTOS_OK` |
| [`rtos_sem_take(sem, timeout)`](../ai/contracts_ipc_memory.md#api-rtos_sem_take) | 成功提取或获得授予的一个令牌。`NULL` 为 `RTOS_ERR_NULL`，未初始化为 `RTOS_ERR_PARAM`，ISR 要求等待为 `RTOS_ERR_ISR`。无令牌且不等或实际到期为 `RTOS_ERR_TIMEOUT`。不能阻塞为 `RTOS_ERR_SCHED`。登记等待被销毁或任务挂起中止为 `RTOS_ERR_DELETED` |
| [`rtos_sem_give(sem)`](../ai/contracts_ipc_memory.md#api-rtos_sem_give) | 有等待者时直接授予，计数保持原值。否则计数加一，满时为 `RTOS_ERR_OVERFLOW`。`NULL` 为 `RTOS_ERR_NULL`，未初始化为 `RTOS_ERR_PARAM` |
| [`rtos_sem_get_count(sem)`](../ai/contracts_ipc_memory.md#api-rtos_sem_get_count) | 读取当前可用令牌数，`NULL` 返回 0。只提供快照，销毁后结构尚在时可能仍读到旧计数 |
| [`rtos_sem_deinit(sem)`](../ai/contracts_ipc_memory.md#api-rtos_sem_deinit) | `NULL` 为 `RTOS_ERR_NULL`，对有效对象返回 `RTOS_OK`，取消全部登记等待并清初始化标志及位图。保留计数字段和应用存储 |

计数信号量可作为同类资源的容量门禁。它不会给调用者记录哪一个实际资源，应用仍需管理资源编号和归还。任务删除时，已经获得的令牌由应用的生命周期协议处理。典型的 ISR 通知只在业务状态已更新后调用 `give`。

### 选择初值和上限

初值 0、上限 1 适合“有工作可处理”的提示。若任务尚未消费，第二次 `give` 可能返回 `RTOS_ERR_OVERFLOW`。消费者收到提示后，应按设备协议处理所有已发布工作，直到当前待处理状态归零。若一次 `give` 表示一项必须逐一处理的操作，用足够的计数上限并定义溢出动作，或让队列携带独立记录。

例如系统有 3 个并行工作槽，令牌初值和上限都设为 3。任务先 `take`，再从受保护的可用槽表领取编号。完成后先归还编号，再 `give`，因为 `give` 可能唤醒另一个正在等待槽位的任务。领取编号失败也要归还已取得的令牌，并报告账本状态异常。令牌计数为 0 还可能是上一枚令牌已直接授予等待任务的状态。

```c
#include "rtos.h"

static rtos_sem_t s_measurement_ready;

rtos_status_t measurement_signal_init(void)
{
    return rtos_sem_init(&s_measurement_ready, 0U, 1U);
}

/* Called after the device handler acknowledges the IRQ and publishes its data. */
rtos_status_t measurement_signal_from_isr(void)
{
    return rtos_sem_give(&s_measurement_ready);
}

rtos_status_t measurement_wait(void)
{
    return rtos_sem_take(&s_measurement_ready, 20U);
}
```

## 互斥锁

每把 `rtos_mutex_t` 记录一个拥有者和递归次数。任务可以重复获取同一把锁，每次成功都需要对应一次 `give`。在最后一次释放时，内核在同一临界区将所有权交给最高优先级等待者，然后允许其运行。其他任务无法在唤醒与获得所有权之间抢占这把锁。被授予的任务从 `take` 返回 `RTOS_OK` 后才可进入应用临界区。

互斥锁有全局活动登记表，默认 `RTOS_CONFIG_MAX_MUTEXES` 为 8。竞争导致高优先级等待者向低优先级拥有者捐赠优先级。若拥有者也在等待另一把锁，捐赠可以跨多把锁传播。需要撤销捐赠时，内核从各拥有者基础优先级重新计算并传播，如此可避免循环依赖保留已经不存在的优先级提升。优先级变化后重挂受影响的就绪项或对象等待节点。等待者超时、被挂起、删除、改优先级或锁交接时会重新评估相关依赖。无等待者的末次普通释放可以直接摘掉拥有者，其他锁产生的继承仍有效。

| API | 参数、返回和状态变化 |
|---|---|
| [`rtos_mutex_init(mutex)`](../ai/contracts_ipc_memory.md#api-rtos_mutex_init) | 首次清零合法可写对象并登记。`NULL` 为 `RTOS_ERR_NULL`，登记满为 `RTOS_ERR_NO_MEM`。同地址已登记且空闲为 `RTOS_OK`，仍有拥有者、等待者或非零递归计数为 `RTOS_ERR_ALREADY` |
| [`rtos_mutex_take(mutex, timeout)`](../ai/contracts_ipc_memory.md#api-rtos_mutex_take) | `RTOS_OK` 表示当前任务持锁，递归计数为 `UINT32_MAX` 时再取返回 `RTOS_ERR_OVERFLOW`。被其他任务占用且不等或实际到期返回 `RTOS_ERR_TIMEOUT`。不能阻塞为 `RTOS_ERR_SCHED`，等待中止或未确认交接被销毁为 `RTOS_ERR_DELETED`。`NULL`、未初始化、从 ISR 调用已初始化对象分别为 `RTOS_ERR_NULL`、`RTOS_ERR_PARAM`、`RTOS_ERR_ISR` |
| [`rtos_mutex_give(mutex)`](../ai/contracts_ipc_memory.md#api-rtos_mutex_give) | 拥有者释放一层，递归数归零后才释放或交接。成功 `RTOS_OK`。`NULL` 为 `RTOS_ERR_NULL`，未初始化、非拥有者或计数为零为 `RTOS_ERR_PARAM`，从 ISR 调用已初始化对象为 `RTOS_ERR_ISR` |
| [`rtos_mutex_deinit(mutex)`](../ai/contracts_ipc_memory.md#api-rtos_mutex_deinit) | `NULL` 为 `RTOS_ERR_NULL`。对有效对象从登记表移除，取消仍登记等待和未确认交接，重新计算旧拥有者的优先级，返回 `RTOS_OK`。调用前应通知已持锁的业务任务停止访问受保护资源 |

启动阶段应完成互斥锁初始化，再由运行中的任务获取。当前实现可能在无当前 TCB 的启动线程中退化为返回成功而没有拥有者，业务不依赖此路径。死锁仍需由统一锁顺序和有限等待处理。删除任务时，内核移交或释放该任务持有的锁，应用负责恢复可能只写了一半的业务状态。锁竞争后的继承计算使用登记表大小相关的栈上暂存，仅在需要时进行。提高 `RTOS_CONFIG_MAX_MUTEXES` 时应同时评估任务栈用量和临界区最长耗时。

### 锁住哪一段代码

例如两个任务都能修改同一个 I²C 设备的寄存器。一次“读取寄存器 → 改位 → 写回”的事务从读取前开始持锁，到设备驱动完成写回后释放。如果只在写操作外层加锁，另一个任务仍能在读和写之间修改同一寄存器，导致旧值覆盖新变化。已获取锁的每条错误路径同样要释放这层锁。若驱动内部再获取同一把锁，则内外层各自配对一次 `take` 和 `give`。

互斥锁只约束遵循同一把锁的任务。持锁任务仍可被调度，ISR 也能继续执行。如果外设完成中断负责报告结果，ISR 可发布状态或给出信号量，由持锁任务完成事务、检查设备结果并释放锁。硬件响应超时后，应用按驱动协议复位或取消事务，再让下一位持有者接手。

### 看懂优先级继承

设低优先级任务 L（优先级 12）持总线锁，高优先级任务 H（优先级 3）请求后阻塞。在默认抢占配置中，如果 H 是 L 收到的最高优先级等待者，L 的有效优先级提升到 3。只要 L 可运行，中优先级任务 M（优先级 7）就会排在它之后。`rtos_task_get_priority` 返回有效优先级。若 L 正在等待另一把锁，继承还可以传给那把锁的持有者。

检查死锁时先画“任务等待哪一把锁、谁持有这把锁”。例如两个任务分别持有配置锁和总线锁，再反向等待对方的锁，就形成了环。固定全模块的加锁顺序，尽量把格式化、日志和其他耗时工作放在锁外。优先级继承缩短可运行持有者被中间任务挤占的时间，依赖链仍须由应用推进。

```c
#include "rtos.h"

static rtos_mutex_t s_counter_lock;
static uint32_t s_counter;

rtos_status_t counter_init(void)
{
    return rtos_mutex_init(&s_counter_lock);
}

rtos_status_t counter_increment(uint32_t *value)
{
    if (value == NULL) {
        return RTOS_ERR_NULL;
    }

    rtos_status_t status = rtos_mutex_take(&s_counter_lock, 10U);
    if (status != RTOS_OK) {
        return status;
    }
    s_counter++;
    *value = s_counter;
    return rtos_mutex_give(&s_counter_lock);
}
```

## 消息队列

队列用调用者提供的连续缓冲构建环形槽位，每槽 `item_size` 字节。尾插按 FIFO 传递，头插把消息放在当前队头之前。连续头插的新消息会在早先的头插消息前面。队列容量固定，头插同样需要空槽。队列空时接收者等待，队列满时发送者等待，两侧各有独立的优先级等待链。

1. 若发送时已有接收等待者，直接复制到最高优先级接收者的目标缓冲，再唤醒它，不占环形槽位。
2. 若无人等待接收且有空槽，复制进环形缓冲，更新 `head` 或 `tail` 及消息数。
3. 若接收取走一条消息并腾出槽位，存在发送等待时，内核按等待者记录的头插或尾插意图写入该槽位，再唤醒发送者。

等待者的拷贝指针、长度和头插意图保存在 TCB 等待节点中，交付前核对记录长度。单字节使用一次字符读写，其余大小使用 `memcpy`。复制发生在内核临界区内。使用 ISR 发送时适合传递小尺寸业务值或短描述符，长数据的生产和消费可通过任务间管理固定块的归属完成。队列复制指针时，仅传递地址值，应用负责其指向数据的所有权与生存期。

| API | 参数、返回和状态变化 |
|---|---|
| [`rtos_queue_init(queue, storage, item_size, capacity)`](../ai/contracts_ipc_memory.md#api-rtos_queue_init) | 两个指针须有效，消息字节数和条数均须非零。乘积超出 `UINT32_MAX`、地址区间回绕、数据区与控制块重叠或空指针返回 `RTOS_ERR_PARAM`。两区可以相邻。接口不接收实际缓冲长度，调用者必须提供至少 `item_size * capacity` 字节。已有等待者返回 `RTOS_ERR_ALREADY`。成功重置索引及计数，保留缓存字节内容 |
| [`rtos_queue_send(queue, item, timeout, to_front)`](../ai/contracts_ipc_memory.md#api-rtos_queue_send) | `item` 指向至少 `item_size` 可读字节，内容稳定直到返回。`RTOS_FALSE` 尾插，`RTOS_TRUE` 头插。`RTOS_OK` 表示消息已复制进队列或直接交付接收缓冲 |
| [`rtos_queue_recv(queue, item, timeout)`](../ai/contracts_ipc_memory.md#api-rtos_queue_recv) | `item` 指向至少 `item_size` 可写字节，直到返回一直有效。`RTOS_OK` 表示目标缓冲已经填好，从当前队头领取一条消息 |
| [`rtos_queue_get_count(queue)`](../ai/contracts_ipc_memory.md#api-rtos_queue_get_count) | 读取当前消息数，`NULL` 返回 0。直接交付时可没有排队消息 |
| [`rtos_queue_get_free(queue)`](../ai/contracts_ipc_memory.md#api-rtos_queue_get_free) | 读取剩余槽位数，`NULL` 返回 0。使用该值进行遥测，避免用它代替发送或接收的返回值 |
| [`rtos_queue_deinit(queue)`](../ai/contracts_ipc_memory.md#api-rtos_queue_deinit) | `NULL` 返回 `RTOS_ERR_NULL`。对有效对象取消双方仍登记的等待并清初始化标志。应用保存和释放数据区，以及按协议回收尚未处理的指针消息 |

发送和接收共用错误语义。任一指针为 `NULL` 时返回 `RTOS_ERR_NULL`，对象未初始化或等待记录异常时返回 `RTOS_ERR_PARAM`，合法 ISR 指定非零等待时间时返回 `RTOS_ERR_ISR`。满/空且不等或实际到期返回 `RTOS_ERR_TIMEOUT`，要求阻塞但上下文不允许返回 `RTOS_ERR_SCHED`，销毁或任务挂起中止登记等待返回 `RTOS_ERR_DELETED`。发送源、接收目标及队列数据区均应避免重叠。由于内核可能正在为阻塞任务进行复制，应用应在发送或接收返回后再修改对应缓冲。

```c
#include "rtos.h"

typedef struct {
    uint32_t sequence;
    uint16_t raw_value;
} sample_notice_t;

static rtos_queue_t s_notices;
static uint8_t s_notice_storage[8U * sizeof(sample_notice_t)];

rtos_status_t sample_notice_init(void)
{
    return rtos_queue_init(&s_notices, s_notice_storage, sizeof(sample_notice_t), 8U);
}

rtos_status_t sample_notice_from_isr(uint32_t sequence, uint16_t raw_value)
{
    const sample_notice_t notice = { .sequence = sequence, .raw_value = raw_value };
    return rtos_queue_send(&s_notices, &notice, RTOS_NO_WAIT, RTOS_FALSE);
}

rtos_status_t sample_notice_wait(sample_notice_t *notice)
{
    return rtos_queue_recv(&s_notices, notice, 20U);
}
```

例如 ISR 推送失败且返回 `RTOS_ERR_TIMEOUT` 时，应用决定丢弃新样本、记录丢包并继续，或改变生产速率。用 `sequence` 可在消费者验证是否有采样缺口。复制 C 结构体用于本机任务通信时，与指针所指对象、源缓冲寿命按上述约定处理。跨硬件或协议发送应按协议格式编码字段。

### 估算队列容量与过载动作

按最坏积压安排容量。假设一次停止消费前已经排队 2 条，停止期间最多到达 6 条，并且没有直接交付，这一段需要至少 8 个槽。若实际 `sizeof` 为 12 字节，数组至少为 96 字节，另计 `sizeof(rtos_queue_t)` 与链接对齐。恢复后消费者平均处理能力必须能消化新增工作并消除积压。持续输入过快时，要限制输入、给上游回压或明确丢弃规则。

尾插用于顺序处理，连续头插会让最近的紧急消息先出队。头插在队满时同样不能立即成功。若控制命令在持续高负载时也须送达，应用可以把控制消息隔离到独立队列或预留发送机会，并在业务层指定控制和采样的处理顺序。这类隔离也便于单独统计两种消息的积压。

接收缓冲在 `rtos_queue_recv` 返回 `RTOS_OK` 后才进入解析路径。比如队列原有 `[A, B]`，阻塞发送者请求头插 `C`。一次接收取出 `A`，内核把 `C` 代办写到队头，队列成为 `[C, B]`。高优先级等待者优先获得腾出的槽位，已排队消息按当前环形顺序交付，这两种顺序各自生效。

## 事件组

`rtos_event_bits_t` 是 `uint32_t`。业务使用低 24 位，头文件保留高 8 位，当前实现未强制屏蔽。`mode` 独立于事件数据，`RTOS_EVENT_WAIT_ANY` 为 0，`RTOS_EVENT_WAIT_ALL` 为 1，可与 `RTOS_EVENT_CLEAR_ON_EXIT` 按位或。不同的业务事件用不同位，反复设置同一位只保留状态。对于逐次通知，可以用计数或消息交付机制。

置位沿有序等待链逐个求值。一个等待者满足后，先保存完整位快照，再按其模式选择清除整个等待掩码，后面的等待者看到的是更新后的状态。例中 A、B 都以清位模式等待同一位，A 排在 B 前，一次置位先满足 A，B 保持等待。都使用保持位模式时，一次置位可满足多个等待者。超时路径在锁内记录当时的位快照，等待者恢复后从 TCB 取回，避免回读可能已销毁的事件对象。

| API | 参数、返回和状态变化 |
|---|---|
| [`rtos_event_init(event)`](../ai/contracts_ipc_memory.md#api-rtos_event_init) | `NULL` 为 `RTOS_ERR_NULL`，有等待者为 `RTOS_ERR_ALREADY`。`RTOS_OK` 时位值归零并建立空链 |
| [`rtos_event_set(event, bits)`](../ai/contracts_ipc_memory.md#api-rtos_event_set) | 对当前位按位或，检查所有等待者，返回处理完消费清位后的完整标志位。传 `NULL` 或未初始化对象返回 0 |
| [`rtos_event_clear(event, bits)`](../ai/contracts_ipc_memory.md#api-rtos_event_clear) | 清除参数指定的位，返回操作后完整标志位。`NULL` 或未初始化返回 0 |
| [`rtos_event_wait(event, wait_bits, mode, timeout)`](../ai/contracts_ipc_memory.md#api-rtos_event_wait) | 满足时返回清位前完整位快照；不等待且条件不足时返回当时快照，超时返回到期时快照。参数非法、等待掩码为零、ISR 指定等待、不能阻塞、销毁或挂起中止均返回 0 |
| [`rtos_event_get(event)`](../ai/contracts_ipc_memory.md#api-rtos_event_get) | 读取当前位值。`NULL` 返回 0，控制块销毁后仍有效时可能保留旧值 |
| [`rtos_event_deinit(event)`](../ai/contracts_ipc_memory.md#api-rtos_event_deinit) | `NULL` 为 `RTOS_ERR_NULL`。销毁有效对象时清初始化标志并中止等待，等待者返回 0。应用保留控制块和同步生命周期的责任 |

等待的判断使用 `(snapshot & mask) != 0U`，或等待全部时使用 `(snapshot & mask) == mask`。这能避免把其他业务位误判为自己所需的事件。非零但不包含全部所需位，是等待 ALL 超时时可能出现的合法快照。需要区分关闭和超时时，在应用协议里保留关闭位并显式判断，或者使用有状态返回的同步机制。

### 持续状态和消费规则

把“板已校准”“接口在线”这样的持续状态交由状态的生产者置位和清位。观察者使用保持位等待，晚启动的任务也能看到当前状态。若任务因同一个持续状态已满足而立即返回，下一步应进入工作流程或等待另一个变化来源，避免在循环中反复读取已满足的条件而空转。

假设位 0 表示已校准，位 1 表示接口在线，位 2 表示业务故障，当前值是 `0x05`。等待掩码 `0x03` 时，ANY 可以成功并返回 `0x05`。ALL 尚未满足，立即查询或到期时仍可能返回 `0x05`。ANY 成功且指定清位时会清除等待掩码覆盖的位，剩余 `0x04`。如果要等待“已经就绪或模块关闭”，可用单独的就绪汇总位和关闭位做 ANY 等待，且先检查关闭位。将原来的 ALL 条件与关闭位一起等待会要求所有位同时成立。

`rtos_event_set` 一次可能扫描所有登记等待者并唤醒多个任务。用事件组表达低频状态变化时，可让同类观察者共享等待条件。若需要在高频中断中交给单个任务处理，可用信号量、队列或任务通知缩小涉及的等待者范围。状态因为自动清位被其他等待者先消费时，发送者看到的返回位值也可能已为 0。

```c
#include "rtos.h"

#define BOARD_CALIBRATED (1U << 0)
#define SENSOR_ONLINE (1U << 1)

static rtos_event_t s_ready;

rtos_status_t board_ready_init(void)
{
    return rtos_event_init(&s_ready);
}

void board_publish_calibrated(void)
{
    (void)rtos_event_set(&s_ready, BOARD_CALIBRATED);
}

void board_publish_sensor_online(void)
{
    (void)rtos_event_set(&s_ready, SENSOR_ONLINE);
}

rtos_bool_t board_wait_until_ready(void)
{
    const rtos_event_bits_t mask = BOARD_CALIBRATED | SENSOR_ONLINE;
    const rtos_event_bits_t snapshot = rtos_event_wait(&s_ready, mask, RTOS_EVENT_WAIT_ALL, 50U);
    return ((snapshot & mask) == mask) ? RTOS_TRUE : RTOS_FALSE;
}
```

## 固定块内存池

固定池的逻辑布局为等长块数组。实际步长是 `max(请求块长, sizeof(空闲节点))` 向上舍入到空闲节点的自然对齐。空闲节点只含下一个空闲块指针，F446 的指针大小和对齐为 4 字节。应用要求更强的对齐时，要同时确保缓存基址和每一块的步长满足约束。实际缓存容量至少为 `步长 × 块数`。空闲块内嵌链接，借出后全块可以供应用写入。初始化将所有块串起来，后续分配以链首形式取出，归还将块放回链首。池耗尽立即返回 `NULL`。

| API | 参数、返回和状态变化 |
|---|---|
| [`rtos_mempool_init(pool, base, block_size, block_count)`](../ai/contracts_ipc_memory.md#api-rtos_mempool_init) | 指针和尺寸均须有效。拒绝未对齐的基址、舍入或乘积溢出、地址区间回绕，以及实际写入区与池控制块重叠，返回 `RTOS_ERR_PARAM`。成功时重建空闲链，返回 `RTOS_OK` |
| [`rtos_mempool_alloc(pool)`](../ai/contracts_ipc_memory.md#api-rtos_mempool_alloc) | `NULL` 或池耗尽返回 `NULL`。成功返回完整块起点，空闲计数减一。块内容由应用自行填充 |
| [`rtos_mempool_free(pool, block)`](../ai/contracts_ipc_memory.md#api-rtos_mempool_free) | 同池、仍借出的一块完整起点才能归还。空指针返回 `RTOS_ERR_NULL`，越界、内部地址或非法状态为 `RTOS_ERR_PARAM`，当前空闲链已包含该块时为 `RTOS_ERR_ALREADY`。成功以该块存放空闲链接，返回 `RTOS_OK` |
| [`rtos_mempool_get_free(pool)`](../ai/contracts_ipc_memory.md#api-rtos_mempool_get_free) | 读取空闲块数，`NULL` 返回 0。查询无预留效果 |

池初始化最坏 O(块数)，分配 O(1)，释放为防重复归还扫描空闲链，最坏 O(块数)。大池在高频路径使用时，应按目标板实测最长内核中断屏蔽区间。应用需要显式管理借用归属和归还时机，避免同址重新分配后继续使用旧指针。“归还后还能从地址读取”属于生命周期错误，即使池恰好尚未重写载荷。

池控制块没有独立的注销 API。初始化时会尝试加入性能监视器的池登记表，表满仍可成功初始化和使用该池。启用 `RTOS_CONFIG_USE_PERF_MONITOR` 时，已登记控制块须保持有效直到登记表受控重置，通常使用静态存储。重建前要收回全部块并停止并发访问。`rtos_mempool_init` 不判断是否仍有外借块。初始化会改写每块前部，因此禁止把仍被业务使用的缓冲传入重新初始化。

```c
#include "rtos.h"

#define PACKET_BYTES 64U
#define PACKET_COUNT 8U

static rtos_mempool_t s_packet_pool;
_Alignas(void *) static uint8_t s_packets[PACKET_COUNT * PACKET_BYTES];

rtos_status_t packet_pool_init(void)
{
    return rtos_mempool_init(&s_packet_pool, s_packets, PACKET_BYTES, PACKET_COUNT);
}

uint8_t *packet_acquire(void)
{
    return rtos_mempool_alloc(&s_packet_pool);
}

rtos_status_t packet_release(uint8_t *packet)
{
    return rtos_mempool_free(&s_packet_pool, packet);
}
```

若借用块通过指针消息送给另一个任务，发送 `RTOS_OK` 后由接收任务负责归还。发送失败时所有权留在发送方。建议为池耗尽单独记录计数，避免把暂时无块与参数错误混为一种状态。队列关闭时，已经排队但无人消费的块依然需要由应用回收。

### 跟踪所有权和容量

1. 生产者成功借块后写入有效数据和长度。队列元素可定义为含块地址及长度的短描述符，创建队列时以描述符类型的 `sizeof` 为消息长度。
2. 生产者检查发送结果。成功后立即放弃自己的访问权，接收任务可能已经被唤醒并处理了这块。发送失败时由生产者选择按业务规则重试或归还。若两边都可能处理错误，明确只有持有所有权的一方调用 `free`。
3. 消费者在成功接收后按长度检查并处理。正常完成、数据校验失败和提前退出等路径最终都归还一次。多个消费者需要读取同一块时，应在应用中明确最后使用者或提供受同步保护的引用管理。

池容量覆盖同时在途的块。例如 8 条排队块、2 个消费者每人持有一块、1 个生产者正在填充一块，合计 11 块。若还允许其他生产者持块等待发送、其他任务跨周期保留数据或关闭时保留待收集对象，需要把对应数量计入预算。请求 61 字节在 F446 上按 4 字节步长对齐，实际每块 64 字节，11 块占 704 字节，另计池控制块和队列存储。计算时按“正在填充、已交付、正在处理、空闲”划分所有权，每块只归到一个状态。

测试耗尽时记录 `rtos_mempool_get_free()` 的低点，并让生产操作以 `alloc` 的真实结果判断成功。`rtos_perf_get_memory` 中的内存池字段仅汇总已登记的池，单池剩余块数更便于定位是哪条业务链未按时归还。启用统计期间，池控制块要保持可访问。

## 通用堆

堆由 `rtos_init` 在启动时初始化，使用 `RTOS_CONFIG_HEAP_SIZE` 字节的静态缓存，默认 32 KiB。有效容量向下对齐到 8 字节，初始化要求至少 24 字节且不超过块头大小字段可表示的范围。块头 8 字节，记录标记及含头总长度，尺寸字段的最高位标识空闲。物理后继由“当前地址加块长”得到。用户地址按 8 字节对齐，最小物理块长 16 字节。只有剩余物理空间至少 24 字节时，分配才保留独立的空闲尾块，否则将余量计入本次分配。

### 分配与释放

1. 分配把申请字节和块头一起按 8 字节向上对齐。按物理地址递增寻找首个能够容纳申请的空闲位置。若首块不足，则检查同一连续空闲段的后续块。
2. 找到足够的同段容量后，按需消除已吸收的块头，必要时在尾部拆出空闲块，更新空闲载荷总量及分配计数。完整失败扫描可以保存用于最大容量诊断的结果。失败不会为未来请求重排块布局。
3. 释放从有效的分配起点回推块头，复核范围、对齐和已分配标志。至多合并紧邻右侧的一个空闲块，因此释放为 O(1)。左边空闲或剩余的连续空闲块在后续分配时按需合并。

此设计使用三个 32 位状态字段减少扫描成本。`s_live_prefix_end` 记录已知全被占用的物理前缀边界。`s_scan_offset` 记录内部检查点或堆尾；`s_scan_prefix_max` 保存检查点之前已知最大连续空闲段的物理大小。当前申请的含头长度严格大于该前缀上界时可以跳过前缀，否则从已知占用前缀末尾重新搜索。内部检查点之前的连续段已有已分配块分隔，从后部扫描不会漏掉跨检查点的候选。低地址释放可能扩大原前缀的可用段，失效相应检查点并缩短已知占用前缀。堆尾检查点上的完整失败结果可供后续最大容量查询复用。

### 从一组小请求看碎片和合并

在一个 64 字节的示意堆中，连续三次申请 8 字节。前两次各取 16 字节，第三次从最后的 32 字节中获取整块，这是因为 16 字节尾余量达不到拆分门槛。现在按地址从低到高释放前两块。第一次释放时第二块仍被占用，第二次释放时右侧第三块仍被占用，因此前两块保持为两个相邻的空闲块。

这时申请 24 字节需要 32 字节物理空间。扫描从较低地址的空闲块开始，将两个 16 字节空闲块合为一个 32 字节块。新申请返回原第一块的用户起点。合并回收一个块头，这也解释了可用载荷合计一度只有 16 字节，但最大单次请求可以达到 24 字节。

估算预算时，普通请求的最低物理成本为 `align_up(申请字节 + 8, 8)`，例如申请 13 字节至少消耗 24 字节。还要考虑不能拆分的尾部余量、并发峰值以及已占用块隔开的空闲段。切换 `RTOS_CONFIG_HEAP_SIZE` 时结合链接映射检查静态区和任务栈的总 RAM 预算，再用业务请求序列确认最大连续容量。把寿命固定且贯穿整个系统的缓冲放入明确的静态存储，有助于让短期动态分配集中在剩余区域。

### 统计和接口

| API | 参数、返回和状态变化 |
|---|---|
| [`rtos_heap_init()`](../ai/contracts_ipc_memory.md#api-rtos_heap_init) | 启动阶段初始化，成功或已完成初始化返回 `RTOS_OK`，尺寸非法为 `RTOS_ERR_PARAM`。重复调用不会清除使用中的堆，不与运行时操作并发 |
| [`rtos_heap_alloc(size)`](../ai/contracts_ipc_memory.md#api-rtos_heap_alloc) | `size` 为申请字节。零、未初始化、超出范围或找不到合适连续区域，返回 `NULL`。成功返回可写、8 字节对齐的起始地址。内存未清零 |
| [`rtos_heap_free(ptr)`](../ai/contracts_ipc_memory.md#api-rtos_heap_free) | 归还仍有效的原始分配地址，`NULL` 无操作。返回类型为 `void`。只与紧邻右侧空闲块合并，更新容量和归还计数。应用保证释放后不再访问原借用 |
| [`rtos_heap_get_free()`](../ai/contracts_ipc_memory.md#api-rtos_heap_get_free) | 查询所有现存空闲块的载荷合计，单位字节，逐块扣除已有块头。返回的是观测值 |
| [`rtos_heap_get_max_alloc()`](../ai/contracts_ipc_memory.md#api-rtos_heap_get_max_alloc) | 查询当前最大连续空闲段合并后可提供的载荷字节，扣除一个块头。不修改块布局，未初始化或无可用段返回 0。可能续扫、全扫或复用已缓存的失败结果 |
| [`rtos_heap_get_alloc_count()`](../ai/contracts_ipc_memory.md#api-rtos_heap_get_alloc_count) | 成功分配的累计次数，32 位计数可回绕 |
| [`rtos_heap_get_free_count()`](../ai/contracts_ipc_memory.md#api-rtos_heap_get_free_count) | 成功归还的累计次数，32 位计数可回绕 |

两个容量查询回答的问题不同。比如两个连续空闲块的物理长度都是 16 字节，此时这两块的 `get_free` 贡献 `8 + 8 = 16` 字节。合并时释放一个块头，`get_max_alloc` 在这段能看到 `16 + 16 - 8 = 24` 字节。若中间有仍分配的块，两个 16 字节段就只能分别提供 8 字节。单次请求失败时，结合请求长度、分配统计和最大连续容量判断占用及连续空间约束。统计值跨调用可发生变化，诊断允许其他任务继续持有和归还堆块。

分配和最大连续容量查询的最坏耗时与物理块数相关。一次快速检查点命中不能代表最长中断屏蔽窗口。高频 ISR 优先使用调用方自备的固定存储或短消息。如果业务结构的对齐要求超过 8 字节，应另行提供满足该对齐的存储。通用堆与 C 库 `malloc/free` 为各自独立的分配器，释放时使用与申请配对的接口。

```c
#include "rtos.h"

typedef struct {
    uint32_t total_free;
    uint32_t largest_request;
} heap_failure_info_t;

void *work_buffer_alloc(uint32_t bytes, heap_failure_info_t *failure)
{
    void *buffer = rtos_heap_alloc(bytes);
    if ((buffer == NULL) && (failure != NULL) && (bytes != 0U)) {
        failure->total_free = rtos_heap_get_free();
        failure->largest_request = rtos_heap_get_max_alloc();
    }
    return buffer;
}

void work_buffer_free(void *buffer)
{
    rtos_heap_free(buffer);
}
```

## 运行时排查

在采样、协议收发和设备控制等链路上，使用应用计数跟踪输入、成功送达、容量不足、超时和完成。用可连续编号的消息定位缺口，用低优先级任务定期输出汇总，避免在 ISR 或持锁路径中同步打印。以下查询都用于观测，实际资源归属以操作本身的返回值为准。

| 症状 | 按顺序核对 |
|---|---|
| 中断仍触发，接收任务反复超时 | 比对 IRQ 入口次数与成功发送次数，记录 `rtos_queue_send` 的返回码。再看中断优先级、ISR 的 timeout、队列实例和消费者处理进度。队列计数为 0 也可能表示每条消息都已直接送达 |
| 系统忙时丢样，随后自动恢复 | 核对队列满返回和消息序号，结合消费者最坏暂停时间估算积压。若还用了内存池，区分“池没块”和“队列没槽”，这两种失败需要独立的计数 |
| 互斥锁迟迟不释放 | 记录 owner 对应的任务名、持锁时间与最新一次成功获取。检查递归配对、驱动等待和跨模块加锁顺序，再核对有效优先级，确认中间任务是否仍在占用处理时间 |
| 事件组偶尔只唤醒一个任务 | 对照各等待者的掩码、有效优先级和清位模式，记录 `event_wait` 返回的完整快照。自动清位发生在满足该等待者条件时，调试器后读的位值可能已变 |
| 池一直耗尽或出现 `RTOS_ERR_ALREADY` | 查每块签出、发送失败、接收和归还路径。检查关闭时是否遗留已排队指针，以及发送端在成功交付后是否还会释放。`RTOS_ERR_PARAM` 时核对归属池和原始块边界 |
| 堆申请 `NULL`，空闲字节看起来充足 | 先核对请求为非零、单位为字节且已完成堆初始化。记录请求字节、`rtos_heap_get_free()`、`rtos_heap_get_max_alloc()` 与分配和释放累计次数。区分总量不足、连续空间不足和当时状态已变化。正数请求在同时段连续容量充足却持续失败时，保留现场并进一步检查地址、链接配置与块元数据 |

排查关闭竞态时，在业务层记录 `请求退出 → 停止生产 → 通知等待者 → 全部退出 → 释放存储` 这几步及实例编号。接收已经交付的旧消息仍可能返回成功，重点检查它是否在旧实例退出前被处理或回收。为避免旧地址读取掩盖问题，调试器观察之外，还应使用任务退出确认和成对的申请、归还计数核对所有权。[工程排障流程](engineering.md)

## 源码查阅

- 信号量和互斥锁。[rtos_sem.h](../../RTOS/Core/Inc/rtos_sem.h) · [rtos_sem.c](../../RTOS/IPC/rtos_sem.c) · [rtos_mutex.h](../../RTOS/Core/Inc/rtos_mutex.h) · [rtos_mutex.c](../../RTOS/IPC/rtos_mutex.c)
- 消息队列和事件组。[rtos_queue.h](../../RTOS/Core/Inc/rtos_queue.h) · [rtos_queue.c](../../RTOS/IPC/rtos_queue.c) · [rtos_event.h](../../RTOS/Core/Inc/rtos_event.h) · [rtos_event.c](../../RTOS/IPC/rtos_event.c)
- 等待与调度。[rtos_wait.c](../../RTOS/Core/Src/rtos_wait.c) · [rtos_sched.c](../../RTOS/Core/Src/rtos_sched.c) · [rtos_task.c](../../RTOS/Core/Src/rtos_task.c)
- 内存和配置。[rtos_mem.h](../../RTOS/Core/Inc/rtos_mem.h) · [rtos_mempool.c](../../RTOS/Memory/rtos_mempool.c) · [rtos_heap.h](../../RTOS/Core/Inc/rtos_heap.h) · [rtos_heap.c](../../RTOS/Memory/rtos_heap.c) · [rtos_config.h](../../RTOS/Core/Inc/rtos_config.h)
- 按函数名索引的公共契约。[IPC 与内存 API 契约](../ai/contracts_ipc_memory.md)
