# AI 调试指南入口

为固件开发者和代码助手共用的排障步骤见[开发手册的编码、审查与排障](../developer/engineering.md)。开始修改前，用[公共 API 索引](api_index.json)定位逐项契约，再对照实际参与编译的声明与实现。

## 1. 先确认分析对象

记录镜像、符号、配置、硬件和出错条件。见[建立排障现场](../developer/engineering.md#建立排障现场)。

## 2. 最小决策流程

根据当前症状选择最先采集的信号。见[按症状选择第一条检查路径](../developer/engineering.md#按症状选择第一条检查路径)。

## 3. 构建成功但运行不是预期版本

检查实际构建、烧录、符号和采集结束标记。见[构建成功但运行了错误版本](../developer/engineering.md#构建成功但运行了错误版本)。

## 4. 程序仍运行，但中断或业务没有进展

沿外设、IRQ、调度和消费依次关联现场。见[静默错误的定位](../developer/engineering.md#静默错误的定位)。

## 5. 任务阻塞、优先级异常和消息错误

核对等待对象、唤醒原因及实际返回。见[任务阻塞和消息结果的判读](../developer/engineering.md#任务阻塞和消息结果的判读)。

## 6. HardFault和异常返回

以实际镜像解码现场帧、故障地址与中断屏蔽。见[任务切换或首次启动出现异常](../developer/engineering.md#任务切换或首次启动出现异常)。

## 7. USB、性能与时间判断

见[核对 USB 数据与调试串口](../developer/engineering.md#核对-usb-数据与调试串口)和[性能现场的读数规则](../developer/engineering.md#性能现场的读数规则)。

## 8. 复现与交付清单

见[复现与交付](../developer/engineering.md#复现与交付)和[审查代码助手生成的固件](../developer/engineering.md#让代码助手安全地修改固件)。
