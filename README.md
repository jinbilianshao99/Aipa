# AIPA · AI Project Assistant

AIPA 是一个本地优先的 C++20 项目执行器。它提供版本化 JSON 接口，供模型适配器生成项目上下文、按关键词搜索、限额读取文件和预览补丁。项目写入通过人工确认的补丁流程执行。原有终端聊天和文件交换也可使用。

AIPA 支持 Linux 和 Windows WSL 2。安装方法、接口和示例见[执行器指南](docs/EXECUTOR_GUIDE.md)。终端操作见[本地操作手册](docs/LOCAL_OPERATIONS_GUIDE_ZH_EN.md)。

## 构建

在仓库根目录运行以下命令。需要 CMake 3.20 或更新版本、Ninja、C++20 编译器及用于接口测试的 Python 3。

```bash
cmake --preset release
cmake --build --preset release
ctest --preset release --output-on-failure
./build-release/src/aipa --version
```

打包步骤见[发布说明](RELEASE.md)，版本变化见[更新日志](CHANGELOG.md)。

## 项目目录

| 目录 | 内容 |
| --- | --- |
| `src/` | CLI、协议解析和执行服务 |
| `include/aipa/` | C++ 头文件 |
| `tests/` | 单元测试与 CLI 集成测试 |
| `benchmarks/` | 性能基准 |
| `docs/` | 当前使用指南 |
| `docs/history/` | 历史设计、路线图和里程碑记录 |

[旧版本的功能概览](docs/history/MILESTONE_OVERVIEW.md)记录了聊天、工作计划和补丁流程的演进。
