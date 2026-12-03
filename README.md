# Aipa — AI 项目助手源码仓库

这里放的是 AIPA（AI Project Assistant）的源码快照。AIPA 是一个 local-first 的 C++20 工具，
用于在本地项目和网页 AI 聊天之间交换项目上下文，不依赖特定模型厂商，也不做浏览器自动化。

## 当前版本

- 最新版：`AIPA-v0.2.7-M4.7/`（0.2.7-M4.7，2026-12-03）。
- 历史版本清理策略：只保留最新版；更早的里程碑快照（M0～M4.6）已移除。
- 另存两份设计文档：`AIPA-M3.1-Design.md`、`AIPA-Project-Design-and-Roadmap-v0.2.0.md`。

详细的版本说明、功能清单和使用手册在最新版目录的 `README.md` 与 `docs/` 里，
其中 `docs/LOCAL_OPERATIONS_GUIDE_ZH_EN.md` 是中英双语操作手册。

## 构建

```bash
cd AIPA-v0.2.7-M4.7
cmake --preset release
cmake --build --preset release --parallel "$(nproc)"
ctest --preset release --output-on-failure
```

已在本机验证：configure 与 build 均通过，33 个目标全部构建成功。

## 说明

这是个源码归档仓库，不是持续开发的 git 历史库——每个版本原本是独立快照，
整理时把它们收进 git 以便追溯。构建产物（build-*、cmake-build-*）已在 .gitignore 中排除。
