# 独立第三方依赖

spdlog 1.12.0（MIT，含自带fmt）保存在spdlog/include和spdlog/LICENSE中。

上游：<https://github.com/gabime/spdlog/tree/v1.12.0>。

2026-12-26从本机已存在的sv_hal第三方副本复制上游头文件与许可证到本工程，未复制sv_hal日志封装，未修改上游文件。工程构建仅使用当前目录，不引用来源路径、不创建符号链接，移出SDK后仍可独立构建。不执行联网下载或运行其他应用。
