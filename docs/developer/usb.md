# USB 设备与 CherryUSB 移植

本工程在 STM32F446 的 USB OTG FS 上集成 CherryUSB 设备栈。默认设备同时提供 CDC ACM 字节流、厂商自定义 HID 报告和 MSC RAM 盘。三个类共享控制端点 EP0 和同一 USB 地址，CDC 与 HID 各自维护收发缓冲与同步对象。设备连接使用目标 MCU 的 USB D+/D−。开发板的 ST-LINK 调试口和它提供的虚拟串口分别承担烧录和日志采集。

- 应用接口声明和配置默认值在 [rtos_usb.h](../../RTOS/Core/Inc/rtos_usb.h) 与 [rtos_config.h](../../RTOS/Core/Inc/rtos_config.h)。
- 设备描述符及 CDC/HID 在 [rtos_usb_device.c](../../RTOS/USB/rtos_usb_device.c)。USB OSAL 和 RAM 盘分别在 [rtos_usb_osal.c](../../RTOS/USB/rtos_usb_osal.c) 与 [rtos_usb_msc.c](../../RTOS/USB/rtos_usb_msc.c)。
- 配置、调用上下文和返回码可按符号查阅 [USB 逐项契约](../ai/contracts_services_usb.md#usb逐项契约)、[CherryUSB OSAL](../ai/contracts_services_usb.md#cherryusb-osal桥接补充契约) 与 [驱动及介质回调](../ai/contracts_services_usb.md#usb驱动和介质回调补充)。

## 选择主机与 MCU 之间的数据通道

| 传输方式 | 适合的应用 | 先确定的协议规则 |
| --- | --- | --- |
| CDC ACM | 命令行、文本日志、连续二进制流 | 定义帧长、分隔符或长度字段。一次写入可以分多次读出，一次读取也可以跨越多个发送动作。 |
| 自定义 HID | 上位机轮询的状态、按键或长度固定的命令 | 定义报告版本、序号、有效载荷长度和应答。默认只有一个未读 OUT 报告槽。 |
| MSC | 让主机将设备作为可读写的块存储访问 | 定义介质所有权、读写权限、缓存刷写和安全退出方式。默认介质是易失 RAM。 |

第一次接入时，先通过板载 ST-LINK 虚拟串口输出 USB 初始化状态，再把第二条数据链路接到目标 MCU 的 USB 接口。宿主机应能看到一个复合 USB 设备。默认描述符使用 VID `0x0483`、PID `0x5740`，CDC 控制与数据各占一个接口，MSC 和 HID 各占一个接口。可以先只打开 CDC，验证主机枚举和业务收发，再按产品行为接入 HID、MSC。移植时按照本页的构建裁剪步骤进行，禁用 MSC 后 HID 接口编号会从 3 变为 2，主机脚本应按实际描述符选择接口。描述符见 [rtos_usb_device.c](../../RTOS/USB/rtos_usb_device.c)。

## 注册、枚举与运行路径

1. 启动代码完成系统时钟和基础外设初始化，再调用 `rtos_init()`。在启动上下文依次调用 `rtos_usb_init()` 和 `rtos_usb_cdc_init(0U, (uintptr_t)USB_OTG_FS)`，检查两个返回值。先完成 USB 初始化，再发布依赖 USB 的任务并启动调度器。F446 启动流程见 [main.c](../../Core/Src/main.c)。
2. `rtos_usb_init()` 清理静态对象池与 IRQ 映射并初始化 USB 专用内存池。`rtos_usb_cdc_init()` 创建接收信号量、发送完成信号量和发送互斥锁，注册设备与配置描述符、类接口和各数据端点回调。默认复合设备使用 4 个信号量、2 个互斥锁、1 个 MSC 队列和 1 个 MSC 线程。
3. CherryUSB 启动 DWC2 控制器并经 `HAL_PCD_MspInit()` 配置 MCU 板级资源。任何启动资源耗尽先回收本次创建的资源，控制器启动失败时执行反初始化。MSC 的服务任务在队列释放之前停止。重复初始化返回 `RTOS_ERR_ALREADY`。
4. 主机复位总线后，DWC2 和设备核心准备 EP0，处理描述符、地址及配置请求。主机选择有效配置时，核心打开各数据端点，MSC 开始接收命令块，CDC/HID 提交首个 OUT 读，连接状态变为真。选择配置值 0 时关闭非控制端点，结束当前会话并保留 EP0。再次选择有效配置时按新的会话重建传输状态，重复选择同一配置值也会重开数据端点。
5. OUT 传输由主机发起，USB IRQ 将数据交给类处理并通知任务。IN 传输由任务或类处理提交，主机读取完成后由 USB IRQ 通知。默认 EP0 请求在 USB IRQ 中处理。MSC 通过单独任务执行扇区读写和分块传输处理。

预置复合设备的接口均只有默认 alternate setting。收到 `SET_INTERFACE` 时通过 EP0 返回 STALL，保留现有数据端点及待处理请求，`GET_INTERFACE` 仍返回 0。若移植者为自定义接口提供多个 alternate setting，设备核心校验目标后重配该接口的端点，并通过 `USBD_EVENT_SET_INTERFACE` 通知对应的类。类负责重新提交所需传输。规范允许仅支持默认设置的接口返回 STALL。见 [USB 2.0 规范第 9.4.10 节](https://www.usb.org/document-library/usb-20-specification)。

### 把启动状态、枚举状态和业务会话分开

| 所处阶段 | 设备侧可以看到什么 | 应用可以做什么 |
| --- | --- | --- |
| 端口初始化完成 | 两次初始化分别返回 `RTOS_OK`，控制器可以等待主机发起复位 | 创建应用工作任务，继续保留独立的 UART 诊断出口。 |
| 主机正在枚举 | 设备核心处理总线复位、描述符读取和设置地址，此时还没有选定有效配置 | 等待主机配置。需要定位枚举卡点时，从主机控制传输或板上 IRQ 观察所到阶段。 |
| 端点已配置 | `rtos_usb_cdc_is_connected(0U)` 为真，默认 CDC/HID 已请求首个 OUT 传输 | 使用有限超时收发。需要确认主机应用在线时，由应用协议建立会话，例如启动请求和应答。 |
| 主机复位、取消配置或重配置 | 内部会话序号更新，旧等待退出，端点随当前配置重建 | 在业务会话重建后重新握手。按协议丢弃陈旧分片，记录和去重超时前已提交的命令。 |
| 设备独立供电时拔线 | F446 路径可能收不到断开事件，已配置标志可能继续保持 | 用有界的收发等待及无应答退出，若产品必须检测物理连接，另验证板级 VBUS 状态源。 |

初始化要有单一的责任者。若返回 `RTOS_ERR_NO_MEM`，先核对 OSAL 静态槽位，增加通用 RTOS 堆不会增加这些槽位。若收到 `RTOS_ERR_ALREADY`，沿启动路径检查重复初始化。只有成功完成初始化的总线才应发布给 CDC/HID 应用任务。设备核心的配置状态与类封装的会话更新分别见 [usbd_core.c](../../RTOS/lib/third/CherryUSB/core/usbd_core.c) 和 [rtos_usb_device.c](../../RTOS/USB/rtos_usb_device.c)。

### F446 引脚、中断与 FIFO

板级 `HAL_PCD_MspInit()` 选择 PLLQ 提供 48 MHz USB 时钟，配置 `PA11` 为 DM、`PA12` 为 DP，并以抢占优先级 6、中断子优先级 0 启用 `OTG_FS_IRQn`。`usb_glue_st.c` 注册 `USBD_IRQHandler` 及总线号，并提供 `OTG_FS_IRQHandler`。STM32 的 `HAL_NVIC_SetPriority()` 接受逻辑优先级 6。内核的 `RTOS_CONFIG_MAX_SYSCALL_INTERRUPT_PRIORITY` 存储编码值 `0x50`，表示默认允许逻辑优先级 5～15 的 IRQ 调用受保护的 RTOS API。配置与代码见 [usb_otg.c](../../Core/Src/usb_otg.c)、[ST glue](../../RTOS/lib/third/CherryUSB/port/dwc2/usb_glue_st.c) 和 [BASEPRI 配置](../../RTOS/Core/Inc/rtos_config.h)。

F446 的 USB 配置由 CherryUSB DWC2 持有。集成时跳过 `MX_USB_OTG_FS_PCD_Init()` / `HAL_PCD_Init()`，只通过 glue 复用 HAL 的 MSP 层。成功建立 IRQ 映射后使能对应向量，向量到控制器的路径采用一次分发。若替换 ST glue，可在合法的自定义 IRQ 向量中调用 `rtos_usb_cdc_isr(busid)`，或将自定义回调注册到 `rtos_usb_register_isr()` 并从向量调用 `rtos_usb_irq_dispatch()`。

| 功能 | 端点 | 类型 | 全速最大包长 |
| --- | --- | --- | --- |
| 控制 | `0x00` OUT、`0x80` IN | 控制 | 64 字节 |
| CDC 数据 | `0x02` OUT、`0x81` IN | Bulk | 64 字节 |
| CDC 通知 | `0x83` IN | Interrupt | 8 字节 |
| MSC 数据 | `0x05` OUT、`0x84` IN | Bulk | 64 字节 |
| HID 报告 | `0x01` OUT、`0x85` IN | Interrupt | 64 字节 |

`dwc2_get_user_fifo_config()` 以 32 位字为单位配置 176 字 RX FIFO，并给 TX0～TX5 配置 16、64、16、16、16、16 字，总计 320 字。IN/OUT 方向可以共用端点编号，EP2 当前只有 OUT，TX2 保留。F446 OTG FS 使用寄存器 FIFO 访问，CDC 的应用缓冲仍先复制到专用端点缓冲。上述 FIFO、寄存器基址、EP 数量和 PHY 参数属于 F446 板级配置。移植时核对目标控制器容量及每个 IN 最大包长。对启用 DMA 的目标，另外核对 RAM 对 DMA 的可达性、缓冲对齐、cache line 边界，以及 clean/invalidate 的时机。

## 应用接口

### 初始化、观察与中断接口

| 接口 | 上下文和结果 |
| --- | --- |
| `rtos_usb_init()` | 启动或线程上下文，准备静态池和 IRQ 表。首次成功返回 `RTOS_OK`，再次调用返回 `RTOS_ERR_ALREADY`，ISR 返回 `RTOS_ERR_ISR`，内存池错误原样返回。 |
| `rtos_usb_cdc_init(busid, reg_base)` | 启动时调用。`busid` 默认仅 0 有效，`reg_base` 为真实控制器基址。`RTOS_ERR_PARAM` 表示总线号无效或控制器启动失败，`RTOS_ERR_NO_MEM` 指对象池资源不足，`RTOS_ERR_ALREADY` 表示该总线已初始化。没有对应用公开的设备关闭接口。 |
| `rtos_usb_cdc_is_connected(busid)` | 读取已配置标志，越界返回 `false`。主机是否已打开 CDC 端口、DTR 是否断言、下一次传输能否结束，需要应用另行判断。 |
| `rtos_usb_register_isr(irqn, handler, arg)` | 注册或覆盖 IRQ 键对应的回调与参数。成功为 `RTOS_OK`，空回调为 `RTOS_ERR_NULL`，表满为 `RTOS_ERR_NO_MEM`。调用方管理参数有效期并配置 NVIC。 |
| `rtos_usb_irq_dispatch(irqn)` | 自定义 IRQ 向量的通用分发入口。短临界区内读出同一映射的回调与参数，退出临界区后调用。未找到对应键时直接返回。 |
| `rtos_usb_cdc_isr(busid)` | 自定义设备 IRQ 的 DWC2 专用入口。有效总线转发到 `USBD_IRQHandler`，越界直接返回。 |
| `rtos_usb_msc_get_stats(busid, reads, writes)` | 每个非空输出指针返回 32 位累计扇区数，一扇区 512 字节，允许模回绕。当前存储介质只有一份，`busid` 保留但不参与选择，两个字段独立采样。关闭 MSC 时输出 0。 |

`rtos_usb_timeout_ticks(ms)` 将有限毫秒向上取整为 tick，再钳到 `0x7FFFFFFF` tick。计算使用 64 位中间值。`0` 表示不等待，`UINT32_MAX` 表示永久等待，等价于 `USB_OSAL_WAITING_FOREVER`。基于 tick 的超时受节拍相位和任务调度延迟影响。

### CDC ACM 字节流

| 接口 | 参数与结果 |
| --- | --- |
| `rtos_usb_cdc_read(busid, buf, len, timeout_ms)` | 线程读取最多 `len` 字节，读到即返回并从环中消费。空数据、超时、参数无效或会话结束均返回 0。请求缓冲至少 `len` 字节。 |
| `rtos_usb_cdc_write(busid, data, len, timeout_ms)` | 线程发送，建议每次 `len <= INT_MAX`。返回确认完成的字节数，可短写。越界、空指针、零长度、ISR 或初始未连接返回 0。 |
| `rtos_usb_cdc_available(busid)` | 返回环形缓冲当前可读长度的快照。合法 syscall 优先级 ISR 可调用。并发的读者可能先消费对应字节。 |
| `rtos_usb_cdc_flush_rx(busid)` | 丢弃当前环中未消费字节，继续接收未来 OUT 数据。合法 syscall 优先级 ISR 可调用。 |

**接收路径。** OUT 回调将端点缓冲写入环，按需要在物理折返点拆成两段复制，随后重新提交 OUT。默认环容量 512 字节，其中保留一个位置区分满和空，最多缓存 511 字节。超出可用容量的部分丢弃，并在内部计数。二次幂容量使用计数掩码定位，其他容量使用有界物理位置。读者按字节流消费，多个读者竞争同一份数据。需要保持消息边界的协议可以让一个任务完成帧解析，再以队列分派完整消息。

**虚拟串口设置。** CherryUSB 提供 line coding、DTR、RTS 和 break 等弱回调。默认的 line coding 查询返回 2,000,000 bit/s、8 数据位、无校验、1 停止位，设置与控制线回调为空实现。主机设置的逻辑串口速率不会改变 USB Bulk 传输速率。应用若需控制线通知或桥接实际 UART，应实现自己的回调并遵守 EP0 中断上下文约束。入口见 [CDC 类实现](../../RTOS/lib/third/CherryUSB/class/cdc/usbd_cdc_acm.c)。

**发送路径。** 每总线一个 CDC TX 互斥锁，单次调用持锁分块。发送数据按默认 512 字节上限复制到内部端点缓冲。回调对长度为最大包长整数倍的非零传输提交 ZLP，收到 ZLP 完成后才确认该块。若驱动拒绝提交 ZLP，本块退出等待，返回值只包含此前已完成的块。总超时覆盖互斥锁、旧传输和本轮所有分块。返回后允许复用 `data`，超时前已提交的当前块仍可能到达主机。业务上的去重和恰好一次语义可由帧序列号与确认协议处理。

**会话边界。** 总线复位、取消配置、重配置和断开为独立的会话变化。读任务等待前在同一临界区校验会话并登记信号量等待，变化后旧读者退出，旧写者也无法向新会话提交传输。总线复位和取消配置清除旧 CDC 环数据。收到控制器上报的断开事件时，断开后的新读调用仍能消费已经入环的 CDC 字节。HID 待收报告在上述事件到来时清除。

F446 FS 配置强制 B-session 为有效，当前 DWC2 IRQ 处理未把会话结束上报为 `USBD_EVENT_DISCONNECTED`。设备独立供电、主机拔线时，应用不能依赖该事件立即取消永久等待。应用可选有限超时或独立的板级 VBUS 状态源。USB 总线挂起有正常的主机休眠用途，应与物理拔线区分。源码见 [DWC2 IRQ](../../RTOS/lib/third/CherryUSB/port/dwc2/usb_dc_dwc2.c) 与 [F446 PHY 配置](../../RTOS/lib/third/CherryUSB/port/dwc2/usb_glue_st.c)。

下面的服务代码在 USB 已初始化的任务中运行。接收量与本轮完成发送量都用返回值传递，调用者可根据业务协议决定如何记录、丢弃或确认一帧。

```c
#include <stdint.h>

#include "rtos_usb.h"

int usb_echo_once(void)
{
    uint8_t buffer[64];
    int received = rtos_usb_cdc_read(0U, buffer, sizeof(buffer), 100U);
    if (received <= 0) {
        return 0;
    }

    return rtos_usb_cdc_write(0U, buffer, (uint32_t)received, 100U);
}
```

可复用的参数检查示例见 [CDC API 示例](../ai/examples/usb.c)。

#### 设计能处理分片和超时的 CDC 协议

1. 让一个任务持有流解析状态。每次读取把实际接收长度附加到解析器，得到完整帧后再交给业务任务。如果帧前缀已经到达但长度字段尚未收齐，保留前缀等下次读取。
2. 传输二进制帧时验证长度上限、序号和校验。比如 50 字节的响应分两次返回 32、18 字节是正常字节流行为。应用层确认只能在解析和校验完整帧之后发出。
3. 写入返回值表示底层确认完成的字节数。比如以默认 512 字节分块发送 600 字节，若首块确认完成、后 88 字节等待超时，本次可以返回 512。后 88 字节可能已经提交到控制器，靠业务序号和对端确认决定是否重发。
4. 用有限超时和每帧序号区分业务无响应、超时重传和重复请求。默认 RX 环超过 511 字节的未消费数据可能丢弃。需要大批量上传时，先设计主机每批发送上限和设备确认，再依据实测峰值选择缓冲大小。

### HID 报告

默认报告描述符声明固定 64 字节 Input 和 Output 报告，使用厂商自定义 Usage Page。推荐发送完整 64 字节报告并在应用协议内标记有效载荷长度。`rtos_usb_hid_write(busid, data, len, timeout_ms)` 仅在任务上下文发送，单次最多 64 字节，成功返回完成字节数，超时或失败返回 0。已提交的报告在超时后仍可能到达主机。`rtos_usb_hid_read(busid, buf, len, timeout_ms)` 从单槽复制一个待收报告；只传入较小的缓冲时，复制前缀并消费整份报告。上一份仍待读时，后续报告会被丢弃。需要无损消息的应用应在主机与设备之间设计流控和确认。关闭 HID 后两接口固定返回 0。

读取单槽的数据来自 HID 中断 OUT 端点。CherryUSB 的 EP0 `SET_REPORT` 由独立的弱回调处理，默认忽略数据，`GET_REPORT` 默认返回一个 0 字节值。需要控制端点报告的应用要自行实现这两个回调。入口见 [HID 类实现](../../RTOS/lib/third/CherryUSB/class/hid/usbd_hid.c)。

### MSC 介质

默认实现为单 LUN、64 个 512 字节扇区的静态可写 RAM 盘。主机可按自己的驱动识别、格式化和挂载介质。断电或 MCU 重启会清除其内容，USB 总线复位只重置传输。`RTOS_CONFIG_USB_MSC_READONLY` 启用时对外宣告只读，写回调拒绝请求。接入真实 flash 或 SD 需要实现介质容量、读写三个回调，并处理写保护、介质移除、应用和主机独占访问以及持久化。应用访问挂载卷时需避免与主机并发修改同一个文件系统。

| 介质入口 | 契约 |
| --- | --- |
| `usbd_msc_get_cap(busid, lun, block_num, block_size)` | 类初始化时写扇区数和扇区大小，两个输出指针必须有效。 |
| `usbd_msc_sector_read(busid, lun, sector, buffer, length)` | 从 `sector` 开始读 `length` 字节；长度为扇区的整数倍，缓冲和范围必须有效。成功 0，非法 -1。 |
| `usbd_msc_sector_write(busid, lun, sector, buffer, length)` | 参数范围同读，数据方向相反。只读配置固定 -1，成功写后更新累计写扇区数。 |

内置 RAM 后端忽略 `busid` 和 `lun`。移植时逐项核对 CBW、数据、CSW 传输过程与介质服务任务生命周期，尤其是主机在进行中复位、取消配置或拔线的场景。自定义后端若允许长时间 I/O，必须独立设计介质请求取消或排空以及持久化协议。默认类驱动的复位边界会恢复 BOT 命令接收状态，正在执行的自定义介质回调需要由后端管理。

## OSAL 为协议栈提供的原语

`usb_osal_*` 来自 CherryUSB 公共头，返回的信号量、互斥锁、消息队列和线程句柄类型为 `void *`。只能把句柄传回相同对象族。`rtos_usb_*` OSAL 适配句柄包含真实 RTOS 对象和池占用标志。创建失败返回 `NULL`。协议栈包装的状态结果以 `0` 为成功，超时为 `-USB_ERR_TIMEOUT`，其他错误为 `-1`。应用通常直接用 RTOS 内核 IPC 实现业务并发。

| 对象 | `rtos_usb_*` 接口 | `usb_osal_*` 对应语义 |
| --- | --- | --- |
| 信号量 | `sem_create`、`sem_delete`、`sem_take`、`sem_give`、`sem_reset` | `sem_create(initial)` 默认上限 1，实际至少容纳初值。`sem_create_counting(max)` 初值 0。`take` 以毫秒转换到 tick，合法 syscall ISR 只用零超时。`give` 可从合法 ISR 调用。`reset` 清计数，等待者仍可等待。 |
| 互斥锁 | `mutex_create`、`mutex_delete`、`mutex_take`、`mutex_give` | 创建和销毁使用固定池。`take` 以永久等待申请有优先级继承的互斥锁。持有任务配对 `give`，两者都在任务上下文使用。 |
| 消息队列 | `mq_create`、`mq_delete`、`mq_send`、`mq_recv` | 队列拷贝 `uintptr_t`，可存事件号或指针数值。发送在线程中用永久等待，在合法 ISR 自动非阻塞。接收超时为毫秒；合法 ISR 只用零超时。所指数据的寿命由调用方管理。 |
| 任务 | `thread_create`、`thread_delete`、`thread_schedule_other` | CherryUSB 栈大小是字节，向上取整为 RTOS 的 32 位字。底层使用静态 TCB 和内嵌栈，栈范围钳至配置，低优先级数值表示高优先级。`thread_delete(NULL)` 请求当前任务自删除。让步接口暂时降低基础优先级，再恢复原值。优先级继承仍可使当前任务保持有效优先级。 |
| 软件定时器 | `timer_create`、`timer_start`、`timer_stop`、`timer_delete`、`timer_delete_checked` | 毫秒转换成 tick，支持单次和周期。外层 `struct usb_osal_timer` 来自 USB 内存池，内层 RTOS 定时器来自对象池。回调接收用户参数。启动和停止的 `void` 接口没有命令状态反馈，`timer_delete_checked` 可检查内核是否接受删除。 |
| USB 内存 | `malloc`、`free` | 申请 1～64 字节使用小池，65～512 字节使用大池。0、超过 512 或指定池耗尽返回 `NULL`。两档无回退，当前 4 字节对齐。只按配对接口释放有效块。 |
| 睡眠 | `msleep` | `rtos_usb_msleep(ms)` 转换成 tick 后调用 `rtos_task_delay`。线程使用，0 tick 触发让步。 |
| 临界区 | `RTOS_PORT_ENTER_CRITICAL`、`RTOS_PORT_EXIT_CRITICAL` | `usb_osal_enter_critical_section()` 返回占位值 0，`usb_osal_leave_critical_section(flag)` 通过端口的嵌套计数和最外层保存状态恢复屏蔽。逐层配对，临界区内禁止阻塞。 |

创建函数在失败时可能走 CherryUSB 日志路径，因此协议栈对象的创建、发布、销毁和重建推荐由启动上下文或任务协调。释放要求所有旧使用者结束访问，静态池复用可产生地址相同的新对象。`usb_osal_timer_delete()` 只在内核受理删除时释放外层对象，受理与回调完成之间仍需遵守内核定时器的异步寿命协议。具体参数和错误行为见 [OSAL 逐项契约](../ai/contracts_services_usb.md#cherryusb-osal桥接补充契约)。

## 构建与裁剪

1. 在 IDE 或构建脚本中纳入 `RTOS/USB` 的实现与 CherryUSB 的 `core/usbd_core.c`、CDC ACM、选用的 HID/MSC 类和对应控制器移植文件。DWC2/ST 需要 `port/dwc2/usb_dc_dwc2.c` 和 `port/dwc2/usb_glue_st.c`。把 RTOS 公共头、私有头、CherryUSB `common`、`core` 和对应类/移植层纳入头文件路径。工程的 `.cproject` 与 [usb_config.h](../../RTOS/Core/Inc/usb_config.h) 给出实际配置。
2. 从 `rtos_usb_osal.c` 链接所有 `usb_osal_*` 定义，每种 OSAL 函数只保留一个实现。`RTOS_CONFIG_USE_USB=0` 时 RTOS 的三个 USB 实现编译为空，应用同时裁掉 CherryUSB 源文件和板级调用。公共便利接口有部分空桩宏，`rtos_usb_init()` 的空桩会返回 `RTOS_OK`。留意宏参数可能不求值。
3. 用 `RTOS_CONFIG_USB_USE_HID` 和 `RTOS_CONFIG_USB_USE_MSC` 分别裁剪类，CDC 为当前预置设备的基础。`RTOS_CONFIG_USB_DEVICE_MODE` 可供调用者做条件编译，真正裁掉设备封装仍需 `RTOS_CONFIG_USE_USB` 和构建源清单配合。当前仓库提供设备集成，`RTOS_CONFIG_USB_HOST_MODE` 只提供相关参数，不能单独组成完整主机栈。维持默认 `CONFIG_USBDEV_MAX_BUS=1` 和关闭 EP0 线程选项，针对新配置另做控制传输和资源失败的验证。
4. 在链接映射中核对对象池、端点缓冲、线程栈和介质大小。默认 USB OSAL 分配 8 个信号量、8 个互斥锁、4 个队列、4 个线程和 8 个定时器槽。队列缓冲每槽预留 16 个 `uintptr_t`，线程每槽预留 512 个 32 位栈字。8 KiB USB 内存分为 64 个 64 字节块与 8 个 512 字节块。实际 RAM 还包括对象元数据、描述符使用的请求缓冲和 32 KiB RAM 盘。
5. 移植或发布产品时核对 VID/PID 的分配权限和主机驱动匹配，按需覆盖 `RTOS_CONFIG_USB_VID`、`RTOS_CONFIG_USB_PID`。高速设备需要对应 PHY、时钟和端点/FIFO 布局，单独打开 `CONFIG_USB_HS` 不足以完成平台移植。默认日志经 `CONFIG_USB_PRINTF` 调 `printf`，生产配置应监控或限制 IRQ 路径的日志耗时。

## 排查 USB 问题

| 现场症状 | 优先检查 |
| --- | --- |
| 主机没有发现设备 | 目标 MCU D+/D−、板级供电、48 MHz 时钟、GPIO 复用、OTG 事件日志与控制端点是否完成枚举。 |
| 有 ST-LINK 虚拟串口，找不到 CDC | 确认主机连接的是目标 USB 设备端。ST-LINK 的串口经板级 USART，应用 CDC 使用另一条数据路径。 |
| 连上后 CDC/HID 返回 0 | 检查设备是否已配置、会话是否变化、调用者是否为任务、总超时是否耗尽。区分零等待已提交数据与完成回调。 |
| CDC 字节缺失，HID 报告间隔不稳定 | CDC 核对环形容量和消费速度，HID 核对单槽覆盖边界。检查 USB IRQ 优先级、最大延迟和完成通知。 |
| MSC 能识别但读写失败 | 核对 LUN、容量、块长、只读标志与 MSC 线程运行状态。观察扇区计数、SCSI 状态和主机缓存行为。 |
| 更换芯片后只有 EP0 正常 | 核对端点编号、各 TX FIFO 是否容纳 MPS、RX FIFO 深度、PHY 类型、DWC2 时钟以及新平台缓存属性。 |

物理验证至少包括主机枚举、CDC 短包和整包回环、HID 带序号报告、MSC 扇区读写及复位或拔插后的重新枚举。宿主夹具和寄存器观察可检查软件路径，板上 IRQ 夹具可检查调度、唤醒与并发，目标 USB 线和真实主机用于验证总线互操作。可复现的测试入口见 [HIL 使用说明](../../hil/README.md)。

### 按阶段缩小问题范围

1. **主机未发现设备。** 在独立的串口上先确认实际镜像和两次初始化结果。确认线缆含数据线、连接目标 MCU 端口，并在主机上按 VID/PID 观察设备插入。仍未发现设备时检查 48 MHz 时钟、引脚复用和板级接线。
2. **主机反复尝试枚举。** 记录能否进入 `OTG_FS_IRQHandler`，以及总线复位、EP0 描述符请求和配置请求最后到哪一步。检查 NVIC 使能、有效优先级及屏蔽。USB 状态寄存器和 FIFO 可能带有读清或弹出副作用，优先保存驱动已有的事件和计数。
3. **主机显示 CDC 端口，应用发送无应答。** 检查上位机是否打开了目标 CDC，使用单个读任务、有限超时和带序号的短请求。从 OUT 回调、RX 环、任务解析、IN 提交、IN 完成逐段看进展。恰好发送 64 字节时再验证 ZLP 完成路径。
4. **空载正常，吞吐提高后丢数据。** 固定主机发送速率，分别统计收到的数据量、序号跳变、应用丢弃和读写超时。CDC 可查看 `rtos_usb_cdc_available()` 和调试器中的内部丢弃计数，HID 用连续报告序号判断单槽过载。先定位是任务饿死、缓冲压力还是主机读写节奏，再调整队列、优先级或批量大小。
5. **某类单独运行正常，三类并用异常。** 先核对主机报告的端点地址与描述符，再分别采集 CDC/HID 完成计数、MSC 扇区计数和任务进展。断开重连与主机取消配置也应单独检查，避免把旧会话的返回或数据归给新会话。

板上寄存器和 IRQ 采样可定位软件走到了哪里。要确认主机设备识别、实际传输的数据和注销后重建行为，分别记录两端的事件与业务序号，并将板上状态与同一次主机操作对应。复现路径见 [USB 会话夹具](../../hil/README.md)。
