# sv_monitor

独立Linux性能监测应用，输出程序为prog_monitor。源码、日志封装和spdlog依赖均在本目录，构建及运行不依赖hal_demo2、sv_hal、sv_stream_demo或MI SDK库。当前放在see0115的applications/sv_monitor以便使用Docker工具链；以后可以将整个目录单独纳入GitHub仓库。

## 当前实现与验证边界

- 已写入：CPU/最忙核心、Linux内存、关注进程CPU/RSS、可选指定线程的存活检查、可选SigmaStar MMA池、被动带宽快照、有界双队列日志、独立轮转、阈值去重/恢复、目标退出暂停及恢复、离线解析工具。
- 未执行SDK/CMake编译或C++测试，未部署、未上板。C++静态解析不检查类型/链接/ABI，不能等同编译通过。
- 4MiB常态物理内存、低CPU/带宽和12小时日志覆盖是验收目标，尚未实测。VSZ不作为物理内存指标。仅开启必要采集项；首版不常驻perf、BWLA，不采集视频帧。
- 本次没有实现主动MIU测量、VENC码率/掉帧分析、USB主机端到端丢帧定位或OOM归因。目标消失只报告TARGET_LOST，不能判断一定被OOM杀死。

## 构建

本项目位于公司SDK目录，按用户规则由用户在规定Docker内编译；助手不在宿主执行编译，包括测试编译和syntax-only。

SDK入口，在sample_code目录运行：

```sh
make applications/sv_monitor
```

SDK自动发现sv_monitor.mk。EXEFILE固定为prog_monitor，产物路径由SDK架构配置决定，通常位于out/<ARCH>/app。dep.mk没有外部模块依赖，不改SDK顶层构建文件或其他应用。

独立CMake入口（也在允许的Docker环境内执行）：

```sh
cmake -S . -B build/native -DBUILD_TESTING=ON
cmake --build build/native --parallel
ctest --test-dir build/native --output-on-failure
```

交叉编译时通过CMAKE_TOOLCHAIN_FILE使用项目匹配工具链，不能在x86主机直接运行ARM测试。C++17、pthread、Linux procfs为必要条件，不要求Python在板端运行。

## 运行

最简单的关注单个应用：

```sh
./prog_monitor --watch prog_hal_demo2
```

同时关注多个应用，所有目标就绪才开始采集：

```sh
./prog_monitor --watch prog_camera --watch prog_ui \
  --cpu-threshold 95 --core-threshold 95 --memory-threshold 95
```

这里的名称是示例，按实际可执行文件基名填写，不是Git仓库名或完整命令行。匹配/proc/PID/exe的基名；无法读取exe时仅允许用不超过15字节的comm完整匹配，不使用子串grep。发现同名多个存活实例时暂停，避免统计错对象。完整进程发现默认每5秒一次，已发现目标每个采样周期检查；启动/新实例发现可能有约5秒延迟。

可选关注进程内部线程：

```sh
./prog_monitor --watch prog_camera --watch-thread prog_camera:capture
```

线程名按/proc/PID/task/TID/stat中的comm精确匹配，最长15字节；线程必须属于对应进程。每个配置线程名至少存在一个非僵尸线程才满足条件，不能仅凭该名称确认业务正常或没有死锁。线程检查是可选项，不扫描未配置应用的全部线程。

MMA显式启用，按实际平台路径和池名填写，可重复指定最多8个池：

```sh
./prog_monitor --watch prog_hal_demo2 \
  --mma /proc/mi_modules/mi_sys_mma/mma_heap_name0:mma_heap_name0 \
  --mma-threshold 95
```

读取已知十六进制表格布局，未知输出或读取失败标NA。本工程没有包含、转发或链接任何其他应用源码。

可选带宽快照：--bandwidth-snapshot /run/monitor_bw.snapshot。仅消费普通文件中的BW1协议，详见[日志格式](docs/log-format.md)。文件由独立平台提供者生成；当前不附带提供者，不将该参数指向/sys/.../miu0/bw。

### 参数默认值

| 参数 | 默认值/限制 |
| --- | --- |
| --watch EXE | 必需，可重复，最多16个不同进程名 |
| --watch-thread EXE:COMM | 可选，最多16项，所属进程也必须--watch |
| --log-dir | /userdata/log |
| --sample-ms | 1000，允许200..60000 |
| --routine-seconds | 10，允许1..3600，不能小于采样周期 |
| --repeat-seconds | 60，允许5..86400 |
| --ready-samples | 2，允许1..60次连续就绪 |
| --cpu-threshold / --core-threshold | 95%，整机与最忙核心分别判断 |
| --memory-threshold / --mma-threshold / --bandwidth-threshold | 各95%，允许(0,100] |
| --file-kib | 1024，每份文件上限，允许16..65536 KiB |
| --routine-files / --warning-files | 2 / 3，包含当前文件，允许1..16 |
| --proc-root | /proc，仅用于测试或明确指定其他procfs挂载 |

超过阈值立即警告；持续超限默认每60秒一次，记录期间峰值；低于阈值减2个百分点才恢复。初始等待不重复警告；目标消失记一次warning后暂停性能采集，只继续必要的存活检查。发现新实例后重新建立CPU基线，不能将重启前后的计数相减。

## 日志和资源控制

```text
/userdata/log/monitor_routine.log
/userdata/log/monitor_routine.1.log
/userdata/log/monitor_warning.log
/userdata/log/monitor_warning.1.log
/userdata/log/monitor_warning.2.log
/userdata/log/monitor.lock
```

routine每10秒记录采样统计；warning记录超限、恢复、目标变化及必要上下文。每份轮转文件具有格式头和本会话配置，便于单独提取给AI。不会按启动强制清空warning；文件到上限才轮转。2MiB routine和约12小时覆盖是默认优化方向，关注对象增多时按实测调整文件容量/份数或输出周期。

一个采集主线程和一个日志工作线程。日志线程使用256KiB预设栈，两个固定队列分别为64/32条，每条最多4096字节，排队载荷上限约384KiB。队列满时只覆盖该队列最旧项，记录计数；routine不能挤掉warning。主线程不等待磁盘IO完成，但仍有短暂锁、格式化及有限分配开销，不承诺硬实时。

两份routine默认最多2MiB，三份warning默认最多3MiB；这是逻辑文件大小，不含文件系统元数据、page cache和闪存写放大。进程自身PSS也不包含内核page cache，板端应同时观察系统内存。

routine默认每5秒fflush；warning写入后立即fflush，关键事件触发fsync请求，重复同步合并且至多每5秒一次。轮转目录变更同步由输出线程处理。正常SIGTERM/SIGINT退出排空队列并同步两个输出；存储IO卡住时退出可能等待，不承诺有界退出时间。SIGKILL、内核崩溃或断电仍可能丢失最近未同步的数据，底层存储行为须实测。

日志写入失败停用对应输出并增加io_errors，不每条重试、不递归打印、不调用全系统sync；另一输出继续。如果两个输出都不可写，进程可能继续运行但没有可靠日志，应在验收时验证。常态只在启动失败时输出一次stderr，不配置串口日志sink。

同一日志目录只允许一个实例，通过flock检查；不会自动启动/重启/杀死被关注应用，不改oom_score_adj，不调整频率、队列或寄存器。用户自行通过各项目demo.sh接入启动，本项目不更改启动文件。

## 提取并分析

复制monitor_*.log五份文件到电脑，保留[MONITOR/1格式说明](docs/log-format.md)，执行：

```sh
python3 -B tools/analyze.py '/path/to/export/monitor_*.log' --records > report.json
```

分析器验证字段、合并乱序轮转文件、去重并输出峰值/有效样本/事件/缺口及原始解码记录。命令不访问板端；纯Python标准库，不需要安装依赖。警告是观测证据，不自动认定CPU、带宽或OOM根因。

## 性能趋势绘图（电脑端）

新增tools/plot_monitor.py，复用analyze.py解码MONITOR/1，不修改板端日志格式。在电脑安装matplotlib后运行：

```sh
python3 -m pip install matplotlib
python3 -B tools/plot_monitor.py /path/to/monitor_routine.log
python3 -B tools/plot_monitor.py /path/to/monitor_warning.log
python3 -B tools/plot_monitor.py /path/to/exported_logs -o /path/to/charts
```

传入单个文件时只分析该文件；传目录时合并其中monitor_routine/monitor_warning及编号轮转日志，去重后每个monitor运行会话输出一张PNG。默认输出到输入所在目录的monitor_charts子目录，不覆盖源日志。routine、events和combined图文件后缀区分，避免单独绘制warning时覆盖routine图。

routine展示系统/进程CPU、Linux内存、进程RSS、monitor自身开销及可选带宽/MMA；曲线表示窗口均值，阴影为最小到最大范围。warning展示HIGH/HOLD/RECOVER及目标丢失/恢复等事件，CONTEXT与TARGET_CONTEXT只画离散快照，不伪装连续采样；不包含上下文的告警仍在事件轨道和对应指标上标记。阈值从文件头读取，NA留空，较长数据缺口及已记录的目标生命周期边界断线。

横轴为当前会话最早保留记录起算的分钟，不跨会话或跨进程实例连线。百分比统一整机口径，KiB/bytes转换为MiB。未启用的指标标注No valid data，warning只反映被记录的异常时刻，不能据此推断无记录期间正常。只有START/WAIT等事件时会输出无性能数据的图。所有面板使用英文标注以避免电脑缺少中文字体。

Python测试：`python3 -B -m unittest discover -s tests -p 'test_plot_monitor.py' -v`。脚本不在板端运行、不增加监测进程开销，不依赖pandas；坏行会报告，存在坏行时退出码2，参数/IO/依赖错误为1，成功为0。

## 验收步骤

1. 用户Docker编译，先修复当前版本的编译/链接反馈；原生Docker构建执行CTest四组测试，交叉构建则按架构安排测试。
2. 板端通过--watch确认实际进程名称，先只开CPU与Linux内存，确认WAIT→READY、routine产生及warning阈值。
3. 验证两个关注目标缺任一个时暂停；目标退出、PID重用、线程缺失和恢复后只记录对应事件，不重复刷warning。不允许为测试杀掉生产进程，使用专用测试应用。
4. 对照开启/关闭monitor的CPU、RSS/PSS、MemAvailable、磁盘写入量及业务帧率。读取smaps_rollup等较重统计仅用于低频验收，不纳入每秒常态采样。
5. 检查MMA表格，未知布局提供实际脱敏输出后扩展解析；MIU测量必须先评估内核分配与耗时，不能以主进程PSS代替系统开销。
6. 压测12小时，统计文件实际字节率与历史覆盖；增加目标和池后重新评估。测试日志轮转、存储写满、写失败、进程重启和正常退出。
7. 深入诊断的perf/BWLA作为另行启用工具，不计入常态4MiB预算，不在本版自动启动。

退出码：0为正常退出且未记录日志丢失；1为参数/初始化/运行异常；2为正常收尾但出现日志IO错误、拒绝记录或队列覆盖，不能视为日志完整。

## 容易疏漏的点与快速接手

- CPU时间、内存容量和DDR利用率的分母不同；不要将process CPU与top单核口径直接比较。
- alive不等于业务健康；TARGET_LOST不等于OOM；无有效数据不等于正常。
- 统计汇总保留均值、最小、最大和有效样本数，不保存全部逐秒原始值。
- 5份日志大小有界不代表写入总量有界；warning长期超限仍会轮转，不能保证保留所有异常。
- 已有日志超出新配置单文件大小会拒绝初始化，应先导出处理；不要通过缩小配置要求程序删除历史。减少文件份数前自行归档多出的旧备份，程序只轮转当前配置范围。
- 默认目标发现不是实时事件订阅，短于采样/发现间隔的退出或线程变化可能漏检。
- 第三方许可证见third_party/spdlog/LICENSE；不初始化Git、不add/commit/push。
- 接手先读本README、docs/2026-12-26-design.md、docs/log-format.md；代码从main.cpp→runtime.cpp→watch/metrics/alert→logging阅读，测试先看core_test和runtime_test。当前验证记录见docs/2026-12-26-verification.md。

## 资料来源

- [Linux procfs](https://docs.kernel.org/filesystems/proc.html)
- [proc_pid_stat](https://man7.org/linux/man-pages/man5/proc_pid_stat.5.html)
- [fflush](https://man7.org/linux/man-pages/man3/fflush.3.html)与[fsync](https://man7.org/linux/man-pages/man2/fsync.2.html)
- [SigmaStar Linux Debug SOP](https://doc.comake.online/d2_sigdoc_zh/debugsop/iford/System/Linux_DebugSop.html)
- [SigmaStar SYS Debug SOP](https://doc.comake.online/d2_sigdoc_zh/debugsop/iford/StreamPipe/SYS_DebugSop.html)

本机内核源码核对：drivers/sstar/miu/drv_miu_sysfs.c的miu_bw_show调用平台show回调；iford/hal_miu_if.c的hal_miu_bw_show在offset=0时调用hal_miu_bw_start，后者申请BWLA缓冲并启动测量。因此不将该节点当成低开销缓存统计默认轮询。
