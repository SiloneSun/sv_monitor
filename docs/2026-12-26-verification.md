# sv_monitor首版实现与验证记录

创建日期：2026-12-26。

## 1. 背景和实现结果

用户要求独立的长期性能监测应用，常态物理内存预算4MiB，双日志保存在/userdata/log，routine默认1MiB两份、warning默认1MiB三份，监控多个项目进程并支持独立资源阈值。routine最近12小时约2MiB是优化目标，不是必须截断数据的硬限制。

本轮从零建立applications/sv_monitor，程序名prog_monitor；不修改hal_demo2、公共库、SDK顶层构建或demo.sh。工程自带CMake及SDK mk，spdlog 1.12.0独立保存并保留许可证，便于用户以后自行建立GitHub仓库。

本次不是已复现性能故障的修复，未获得目标板性能日志，没有可确认的OOM、掉帧或带宽故障根因。

## 2. 方案演进与关键决定

- 从“资源异常自动分析”收敛为“低开销采集＋阈值观测＋AI离线分析”，不自动改变业务或宣称根因。
- 确认4MiB常态预算，日志放/userdata/log，使用spdlog，关注对象全部就绪才采集。
- 为减少写入，采用每秒采样、每10秒紧凑汇总，包含有效样本数、均值、最小、最大；异常及时单独写warning。
- 重复警告默认60秒限频，恢复记录一次；目标丢失记一次后暂停，恢复时重建CPU计数基线。
- 核对SDK内核源码后发现MIU bw读取会启动测量并申请内核缓冲，不能作为默认每秒只读计数。首版仅提供严格、限长、检查时效的被动快照接口，原生MIU提供者仍待适配和开销评估。
- 日志采用独立固定队列和专用256KiB栈写线程，不让routine队列覆盖warning。fsync仅在后台执行并限频，不能以fflush代替断电持久化。

## 3. 代码目录、接口和状态

| 文件 | 职责和关键对象 |
| --- | --- |
| src/config.h/.cpp | Config、parse_config、usage；严格参数范围、目标上限与路径长度 |
| src/metrics.h/.cpp | CpuSnapshot、CpuDelta、ProcessInfo、Summary；read_text、cpu_delta、parse_memory、parse_process、parse_pool、read_bandwidth |
| src/watch.h/.cpp | WatchSet::poll/discover/inspect/required_threads；Gate::update，实现关注对象和启动/暂停/恢复 |
| src/alert.h | Alert::update，HIGH/HOLD/RECOVER/NA与持续时间、峰值 |
| src/logging.h/.cpp | Logs、Implementation、RotatingSink；固定队列、轮转、刷新、失败隔离、单实例flock |
| src/runtime.h/.cpp | Runner、Window、step、emit_window、check_alert；连接采样/阈值/日志，保留recent上下文 |
| src/main.cpp | 参数解析、入口与异常退出码 |
| tools/analyze.py | MONITOR/1离线解析、去重、汇总、坏行与缺口报告 |
| tests/ | C++解析/关注/阈值/日志测试，Python运行集成测试源码和离线解析测试 |

控制顺序：main解析Config→Logs初始化并启动工作线程→WatchSet轮询→Gate全部稳定就绪→采集CPU/内存/进程/可选池及带宽→Alert判断→Window汇总→队列交付日志线程。主线程不等待后台写盘，短暂持日志队列锁；日志线程独自访问spdlog sink及文件。

关键状态：Gate的active_/consecutive_、WatchSet的cached_/ambiguous_/next_discovery_、Alert的active_/missing_/first_/last_/peak_、Runner的previous_cpu_/previous_processes_/window_/was_lost_、日志的stopping/closed及错误和覆盖计数。

没有与被监控应用新增IPC；通过Linux procfs只读观察。带宽可选普通文件BW1与离线MONITOR/1格式见docs/log-format.md，不包含音视频数据流。

## 4. 已执行验证

- Python离线分析单元测试6项通过：NA与加权汇总、轮转乱序与去重、损坏记录、非法统计、冲突序号、MMA与多会话。
- 新增14个C++源码/头文件通过tree-sitter静态语法解析。该解析器不检查类型、链接、工具链或ABI，不能当作编译通过。已知解析器对成员小于比较有模板歧义，相关代码使用等价、可直接解析的比较写法，未调用编译器。
- Python源码通过AST解析；新编写文本的尾随空格、占位符、本地include路径、依赖独立性及Git差异空白检查完成。
- 第三方头文件与本地来源逐字核对，源码不引用hal_demo2/sv_hal等应用的构建路径，也没有依赖外部文件的符号链接。
- 未运行SDK Makefile、CMake编译、C++单元测试、运行集成测试或目标板命令；未初始化Git、未add/commit/push。

## 5. 测试源码与待验收内容

| 测试 | 覆盖内容 | 本轮状态 |
| --- | --- | --- |
| tests/core_test.cpp | guest不重复计数、计数倒退、MemAvailable缺失、stat括号/空格、MMA十六进制、带宽时效、阈值去重/恢复、关注身份变化、僵尸/重名/线程缺失、参数拒绝 | 只完成源码，未编译/执行 |
| tests/logging_test.cpp | 单实例、单行长度限制、routine不覆盖warning、文件数/大小/头、重启保留、某输出故障不影响另一输出 | 只完成源码，未编译/执行 |
| tests/runtime_test.py | 临时proc目录下等待→采集→目标退出暂停→warning内容不再变化→恢复→SIGTERM退出 | Python语法检查，需已编译程序，未执行 |
| tests/test_analyze.py | 离线协议与统计 | 6项通过 |

## 6. 遗留风险

1. C++类型、SDK链接和实际运行尚待Docker验证，不能承诺无编译问题。
2. 4MiB、CPU成本、MMA读取时延、日志字节率及12小时覆盖尚未板端测量。主线程默认栈的虚拟保留不等于实际RSS；内核page cache另计。
3. O_NONBLOCK不能保证所有procfs回调绝不阻塞，MMA也必须按平台实测；主动MIU测量尚未接入。
4. SDK输出未知布局会NA，不能默认所有SigmaStar芯片适配；RSS来源proc stat有统计精度限制。
5. 目标存在不是健康探针，短时退出、线程变化可能落在采样/发现间隔内。目标消失不推定为OOM，未读取内核日志归因。
6. 固定队列可能丢记录，轮转会覆盖早期异常；正常退出码2和LOG统计用于暴露不完整。SIGKILL/掉电不保证保存最近未同步数据。
7. 文件同步可能阻塞，后台线程减少对采样的直接影响，但正常收尾仍可能等待IO。磁盘满、掉电和闪存写放大仍需回归。
8. 程序不会自动清除超出新配置的旧备份；减少份数前先归档。现有单文件超过新配置上限则明确拒绝启动，不静默删除。

## 7. 容易疏漏的点

- 各百分比分母见格式文档；process CPU相对整机归一化，不能照搬top单核口径。
- NA不是0；告警不是根因；聚合记录不是逐秒完整轨迹。
- 首次等待、已运行后丢失、重新就绪分别处理，不能在暂停期间反复刷warning。
- 每份新文件带格式头，PID复用通过start_ticks识别；会话、时间和组序号不能丢。
- 不把日志文件容量等同每日写入量，也不把用户态PSS等同系统总开销。
- 本次未修改父仓库Git设置，后续独立GitHub管理由用户处理，不能自动提交到公司Gerrit。

## 8. 快速接手指南

先读README和docs/log-format.md，再看runtime.cpp的Runner::step、WatchSet::poll、cpu_delta和RotatingSink。用户在Docker运行make applications/sv_monitor；需要测试时在允许的Docker环境使用独立CMake/CTest。

板端优先只关注测试进程，核对WAIT/READY/TARGET_LOST/TARGET_RESTORED与两类日志。之后逐项开启MMA和平台带宽提供者，测量开启/关闭monitor的CPU、RSS/PSS、MemAvailable和业务帧率。最后做12小时轮转和存储故障验证。

新增文件完整列表保存在docs/files.txt；没有修改其他应用、SDK顶层文件或用户启动脚本。
