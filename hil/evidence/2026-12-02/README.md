# F446 RTOS 源码审查证据

记录来自 STM32F446 的 ST-LINK 烧录及 USART2 COM3 输出。宿主用例使用本机 GCC。ARM 工具链使用 STM32CubeIDE GNU Arm 11.3，所有板上构建使用独立目录。

| 证据 | 来源 |
|---|---|
| 栈巡检与性能快照基线、修复及异常跳板 | [基线 O2](raw/log_stack_wrapped_before_O2.txt)、[修复 O2](raw/log_stack_wrapped_after_O2.txt)、[修复 O0](raw/log_stack_wrapped_after_O0.txt) |
| 综合审计 | [基线 O2](raw/log_audit_full_before_O2.txt)、[修复 O2 BASEPRI](raw/log_audit_final_after_O2.txt)、[修复 O3 PRIMASK](raw/log_audit_final_after_O3.txt) |
| 定时器命令和真实 IRQ | [定时器串口](raw/log_timer_full_after_O2.txt) |
| 45 秒并发业务压力 | [压力串口](raw/log_stress_final_after_O2.txt) |
| USB 与内存宿主对照 | [结果摘录](raw/host_results.txt) |
| 编译与文档、完整 Flash 回读 | [汇总](raw/verification_summary.json) |
| 初轮夹具问题 | [USB 合成设备异常](raw/diagnostic/log_audit_full_after_O2.txt)、[未链接栈钩子包装](raw/diagnostic/log_stack_full_after_O0.txt) |

## 重跑入口

在独立工作树中运行 [F446 HIL 工具](../../README.md)。以下 Git 版本固定了各个测试阶段的输入。跨目录重建时，以原变体、结束标记和断言作行为对照，并为重建的 ELF 重新记录身份。路径、工具链或换行差异可能改变 ELF 字节。

| 用途 | Git 版本 |
|---|---|
| 缺陷修复前基线 | `7c87537e63b5843ad7b459211e282c2e1e4a8668` |
| 缺陷修复后、架构重构前 | `869be7daebbc8ccbcc65f049929cbfc2095ebea4` |
| 架构重构后 | `a1652d60e4630c2762c1216293b80b1d34206f26` |
| 综合长压 | `b464fa24bdf1083360709ab400426f20d67c62bf` |

以下命令在仓库根目录执行，选择尚未使用的批次目录。

```powershell
$replay = Join-Path (Get-Location).Path 'hil/logs/f446_release_replay_01'
New-Item -ItemType Directory -Path $replay
git worktree add --detach "$replay/legacy" 7c87537e63b5843ad7b459211e282c2e1e4a8668
git worktree add --detach "$replay/fix" 869be7daebbc8ccbcc65f049929cbfc2095ebea4
Copy-Item -LiteralPath "$replay/fix/hil/fw/Src/audit_ipc.c" -Destination "$replay/legacy/hil/fw/Src/"
Copy-Item -LiteralPath "$replay/fix/hil/fw/Src/f446_stack_hook_irq.c" `
    -Destination "$replay/legacy/hil/fw/Src/"
```

在 legacy 构建综合 audit 时仅覆盖队列夹具，沿用该版本的 USB 测试入口和 USB 端口夹具。采集该基线时可用 `-AllowFailures`，预期只有 `queue_storage_overlaps_control` 和 `queue_storage_address_wraps` 两项失败，并出现 `AT|DONE`。栈负控预期 `SGIR|DONE|pass=0|fail=1`，同时核对性能表外任务和无效快照的字段。这两组测试的修复版均从 fix 直接构建。USB 宿主负控使用 fix 的脚本和夹具，`--source-root` 指向 legacy。

| 变体 | 参数和结束标记 |
|---|---|
| 栈检查 | `-Variant portable_fixture -FixtureSource hil/fw/Src/f446_stack_hook_irq.c -FixtureEntry f446_stack_hook_irq_run -FixturePriority 4 -FixtureWrap rtos_stack_overflow_hook`，`SGIR\|DONE`。另用 `-Optimization O0 -UseVectorWrappers` 重跑修复版。 |
| 综合审计 | `-Variant audit`，分别用 `-Optimization O2 -CriticalMask basepri`、`-Optimization O3 -CriticalMask primask`，`AT\|DONE`。核对四组 SUMMARY 的失败数。 |
| 定时器 | `-Variant portable_fixture -FixtureSource hil/fw/Src/f446_timer_command_order.c -FixtureEntry f446_timer_command_order_run -FixturePriority 4`，`F4TI\|DONE`。 |
| 并发压力 | `-Variant production_stress -StressSeed 173 -StressSeconds 45 -StressQueueCapacity 8 -Optimization O2`，`STRESS\|DONE\|status=0`。 |
| 宿主 | [USB](../../run_usb_device_host.py) 用 `--opt O0/O2/O3`、`--readonly` 与基线 `--source-root`。 [内存](../../run_memory_host.py) 用 `--opt O0/O2/O3` 及 `--heap-configurations`。 |
| 文档 | [契约校验和示例编译](../../ai_docs/README.md)。 |

完整构建日志、ELF、SWD 日志、原始板端备份和初轮调试输出保存在本机忽略目录 `hil/logs/f446_developer_audit_20261202/`。审查结果及边界见 [当日记录](../../../docs/logs/2026-12-02.md#developer-audit)。

<a id="architecture-refactor"></a>
## 架构重构对照

在上表的缺陷修复提交和架构重构提交分别运行相同夹具。每次实际构建的源文件清单和固件记录位于本机忽略目录 `hil/logs/f446_architecture_20261202/`。以下输出来自 F446 的 COM3。

| 项目 | 基线 | 重构 |
|---|---|---|
| 综合审计 | [O2](raw/architecture/log_audit_before_O2.txt) | [O0](raw/architecture/log_audit_direct_after_O0.txt)、[O2](raw/architecture/log_audit_after_O2.txt) |
| Tick 回绕与 IPC | [O2](raw/architecture/log_wrap_before_O2.txt) | [O2](raw/architecture/log_wrap_after_O2.txt)、[O3 PRIMASK](raw/architecture/log_wrap_after_O3.txt) |
| 队列拷贝 | [O2](raw/architecture/log_qcopy_before_O2.txt) | [O2](raw/architecture/log_qcopy_after_O2.txt) |
| 定时器命令 | [O2](raw/architecture/log_timer_before_O2.txt) | [O2](raw/architecture/log_timer_after_O2.txt) |
| SysTick 周期 | [O2](raw/architecture/log_systick_before_O2.txt) | [O2](raw/architecture/log_systick_after_O2.txt) |
| 并发压力 | — | [45 秒 O2](raw/architecture/log_stress_after_O2.txt) |
| 目标文件尺寸 | [前后数据](raw/architecture/arm_sizes.txt) | |

重跑使用 `audit`、`wrap_ipc_regression`、`queue_copy`、`systick_empty_bench` 及本页前述定时器和压力变体。O3 回绕组设置 `-CriticalMask primask -DisableAssertions`。综合 O0 使用常规异常向量。统计及覆盖范围见 [重构记录](../../../docs/logs/2026-12-02.md#architecture-refactor)。

<a id="production-soak"></a>
## 综合业务长压

F446 的正式 O2 长压连续运行 912.091 秒。以下保留原始串口、宿主记录和独立验收。

| 证据 | 文件 |
|---|---|
| 正式运行 | [串口原始输出](raw/production_soak/log_full912.txt)、[宿主采集记录](raw/production_soak/run_full912.json)、[独立验收结果](raw/production_soak/accepted_full912.json) |
| 板卡恢复与构建身份核对 | [构建参数及源码身份](raw/production_soak/inputs.json)、[时长、源文件及全片读回核对](raw/production_soak/verification_summary.json) |
| 原预检失败 | [原堆判据失败输出](raw/production_soak/log_smoke2.txt)、[配套宿主记录](raw/production_soak/run_smoke2.json) |
| 修订后预检 | [串口输出](raw/production_soak/log_smoke3.txt)、[配套宿主记录](raw/production_soak/run_smoke3.json)、[独立验收结果](raw/production_soak/accepted_smoke3.json) |

原始固件备份、编译清单和 SWD 的详细输出位于本机忽略目录 `hil/logs/f446_all_features_20261202/`。采集记录中的 ELF 路径用于定位本机构建。复跑按 [综合长压入口](../../README.md#production-soak) 操作，结果和适用范围见 [当日长压报告](../../../docs/logs/2026-12-02.md#production-soak)。
