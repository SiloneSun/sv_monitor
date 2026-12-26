# MONITOR/1 日志协议

创建日期：2026-12-26。

## 1. 文件与公共字段

UTF-8/ASCII文本，逗号分隔，每条含换行最多4096字节。不存在“超长后截断继续当正常记录”的行为：拒绝并增加rejected计数。配置限制目标16个、指定线程16个、MMA池8个、CPU编号0..255。

每份文件开头具有完整协议头；追加新进程会话时再写一次头。头部以#开头，不参与数据序号。#MONITOR,1表明协议版本；#target、#thread、#pool给出ID映射；阈值和周期随头保存。配置固定，修改参数需要停止并重启monitor。

公共字段依次是：记录类型、session、seq、mono_ms。session由boot_id前8字符、monitor PID和启动时单调毫秒组成，后两项用十六进制缩短记录；完整boot_id保存在头部，跨板合并时应同时核验。seq在当前会话内递增，跨routine/warning共享。mono_ms使用CLOCK_MONOTONIC，与系统墙钟调整无关，不跨重启直接比较；头部同时保存epoch_s作近似时间关联。若boot_id不可读则标记unknown，跨重启归并需额外核验。CLOCK_MONOTONIC不计系统休眠时间；首版不是STR唤醒性能计时器。

seq缺口可能由未提供另一类日志、轮转、丢失记录或队列覆盖造成，不能直接解释成采样失败。提取分析时应尽量提供全部五份日志和本文。

## 2. 数值和统计

数值保留一位小数。百分比单位为0..100%，不是0..1；内存RSS和Linux available为KiB，MMA容量为bytes，时间为毫秒。NA表示不可用，不等于零或正常。

统计值统一为valid_count:mean:min:max。均值是有效采样值的算术均值，不是严格按时间加权的利用率；调度抖动、错过采样和不同窗口样本数必须结合samples及window_ms理解。没有有效样本时为0:NA:NA:NA。

例如2:50.0:40.0:60.0表示两个有效样本，均值50、最小40、最大60。小数四舍五入，不能从日志还原逐秒原始值。

## 3. S：系统汇总

```text
S,session,seq,mono_ms,window_ms,samples,cpu,core_max,mem_used,bw,mem_available_kib,iowait,steal,self_cpu,self_rss_kib
```

最后9列都是统计值。core_max是每个采样时刻最忙核心的占用，汇总期间峰值可能来自不同核心，不代表固定某核。cpu和self_cpu为整机归一化口径；self_rss是监测程序自身RSS估计，不含内核page cache或MIU测量缓冲，也不代表PSS。

CPU：busy=user+nice+system+irq+softirq，total=busy+idle+iowait+steal，取相邻计数差；guest不再次累加。iowait和steal单列，不归入busy。内核iowait可能倒退，遇任何计数倒退或总增量为零，本区间CPU相关量标NA。首次采样也没有CPU增量。

Linux内存使用率=(MemTotal-MemAvailable)/MemTotal。MemAvailable缺失时不使用MemFree或简单缓存相减替代，使用率为NA。不是总物理DDR使用率，不能涵盖SDK保留区。

## 4. P：目标进程汇总

```text
P,session,seq,mono_ms,target_id,pid,start_ticks,cpu,rss_kib,S_seq
```

cpu和rss_kib为统计值；start_ticks是/proc/PID/stat的第22字段原始值；S_seq指向同一窗口的S记录序号。进程CPU=(delta utime+delta stime)/delta整机总CPU时间，因此双核机器占满一个核约50%，与top常见的单核100%口径不同。

进程RSS来源于stat的页数乘实际系统页大小，Linux文档指出此值可能存在精度限制；不每秒解析smaps。不能将各进程RSS相加作为系统真实占用，共享页会重复计算。

## 5. M：MMA池汇总

```text
M,session,seq,mono_ms,pool_id,used_pct,available_bytes,total_bytes,S_seq
```

后三个量是统计值，使用率=(length-avail)/length。首版适配SigmaStar表头包含length、avail、行顺序为heap_name、pa_start、length、avail的十六进制字节表。未知布局或非法容量为NA，不推测其他SDK格式。

## 6. E：事件

```text
E,session,seq,mono_ms,event,detail...
```

| event | detail字段和含义 | 文件 |
| --- | --- | --- |
| START / STOP | monitor启动/正常收到退出信号 | routine |
| WAIT | missing_mask，目标未就绪；只在进入等待时记一次 | routine |
| READY | 首次全部目标达到ready_samples次连续就绪 | routine |
| TARGET | target_id,pid,start_ticks | routine |
| TARGET_LOST | missing_mask；记录一次后暂停采集，不能直接认定OOM | warning |
| TARGET_RESTART | missing_mask；身份变化，需要重建基线 | warning |
| TARGET_RESTORED | 全部目标恢复稳定，开始新采集区间 | warning |
| HIGH / HOLD / RECOVER | metric,value,threshold,duration_ms,peak；首次超限/持续汇总/恢复 | warning |
| NA | 与阈值事件相同字段，表示读取不可用；不等于恢复 | routine |
| CONTEXT | 按S最后9列顺序的单次数值，而非统计值 | warning |
| TARGET_CONTEXT | target_id,pid,start_ticks,rss_kib；最近一次目标信息 | warning |
| LOG | routine_dropped,warning_dropped,io_errors,rejected，累计值 | routine |
| LOG_IO | io_errors累计值；某输出失败后禁用该输出 | warning（若仍可写） |
| SLOW | 当前采集步骤耗时ms超过采样周期一半，每60秒最多一次 | routine |

metric取cpu、core、mem、bw、mma0..mma7。HIGH在value>threshold时发生；HOLD默认60秒一次；低于threshold减2个百分点才RECOVER。阈值不超过2时，零值允许恢复。NA不结束已经活动的告警，目标丢失则结束整个采集区间并重置阈值状态，不伪报RECOVER。CONTEXT在同一采样周期最多一组；TARGET_CONTEXT在阈值检查时可能是上一采样，目标丢失时是最后一次已知值，不能当成退出瞬间值。

missing_mask按#target的ID设置对应bit。目标缺失、重名歧义、指定线程缺失、权限不足或读取失败均可能导致未就绪；结合目标映射和实际进程状态排查。

## 7. 可选带宽快照协议

--bandwidth-snapshot指定普通文件，内容必须为：

```text
BW1 <CLOCK_MONOTONIC毫秒> <0..1000的利用率整数>
```

例如BW1 123456 950表示在单调时间123456ms采集的95.0%。文件不超过256字节，不允许额外字段、未来时间或超过5秒的旧值。拒绝直接读取procfs/sysfs、设备文件及最终路径符号链接。生产者使用同一系统单调时钟，采用临时文件rename原子发布；利用率分母由平台生产者核实，本工程不生成或假造MIU利用率。

## 8. 离线分析

```sh
python3 -B tools/analyze.py '/path/to/export/monitor_*.log' --records > report.json
```

只匹配monitor_前缀，避免混入sv_hal等其他日志。脚本保留格式头，按session/seq排序去重，输出系统指标有效样本数、峰值、最低值、均值、事件、坏行、序号缺口和缺少S记录的P/M记录数。--records同时输出全部解码记录供AI继续分析。

跨窗口均值按有效样本数合并，受记录一位小数的舍入影响。未提供的轮转历史无法重建；脚本不根据资源相关性自动下根因结论。

## 9. 图表查看

电脑端使用`python3 -B tools/plot_monitor.py /path/to/log`。文件参数分别支持routine和warning；目录参数合并两类轮转文件。每个会话独立输出PNG，均值曲线/最小最大阴影属于routine汇总，叉形散点属于warning上下文，菱形属于阈值事件；warning事件另有独立时间轨道。缺失数据不填零，不从离散快照重建连续轨迹。具体用法见README“性能趋势绘图”。
