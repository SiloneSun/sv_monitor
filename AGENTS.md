# sv_monitor开发规则

- 工程独立，不引用hal_demo2/sv_hal或其他应用的源码、头文件、库。spdlog随本工程保存。
- 当前位于see0115 SDK中，禁止宿主机编译（包括测试及syntax-only）；由用户在Docker执行。允许静态解析、Python离线测试和差异检查。
- 不git add/commit/push，不修改其他应用或demo.sh，不创建额外worktree。
- 改接口和采集/日志时序前先讨论；void函数显式return。
- 常态内存预算4MiB为待板端验收目标；所有队列、输入长度、目标数、文件容量必须有界。
- 不以读取失败代替零，不把目标存在等同业务健康，不根据阈值自行宣称根因。
- MIU主动测量不可默认开启；轮询sysfs前检查是否会申请内核内存或影响业务。
- 修改日志字段必须更新docs/log-format.md和tools/analyze.py及测试，不能静默改变版本1含义。
- 先读docs/2026-12-26-design.md、docs/2026-12-26-plan.md和README.md。
