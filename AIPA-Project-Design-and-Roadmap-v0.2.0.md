# AIPA 项目总体设计、当前进度与后续开发路线图

**文档版本：** 1.0  
**评估基线：** AIPA `v0.2.0-M4-fix1` 源码包  
**评估日期：** 2026-12-02  
**主要开发环境：** Manjaro Linux x86_64、XFCE + X11、zsh、GCC 16.2.1  
**当前产品形态：** C++20 本地 CLI；网页端 AI 通过 Markdown/JSON 文件与本地 AIPA 人工交换  
**文档性质：** 工程状态盘点 + 目标架构 + 后续版本设计；不是“所有功能均已在用户机器验收”的声明。

---

## 0. 阅读说明与状态定义

本说明将进度分为三个不同维度，避免把“代码已经写入发布包”误认为“已在目标机器完成验收”。

| 状态 | 含义 |
|---|---|
| **已实现** | 在当前 M4-fix1 源码包中能找到对应模块、命令或设计实现。 |
| **已在目标环境验证** | 用户在自己的 Manjaro / GCC 16.2.1 环境中实际运行成功，并在对话中提供了输出。 |
| **待验收 / 计划中** | 有设计或实现，但用户目标机尚未验证；或尚未开发。 |

本文依据：

1. 当前 `AIPA-v0.2.0-M4-fix1.zip` 中的 `README.md`、`CHANGELOG.md`、`RELEASE.md`、M0–M4 设计文档、M3.1/M4 实现说明、CMake 配置、测试脚本和源码目录。
2. 用户提供的 Manjaro 实际终端日志，包括 M3.1 Exchange 初始化、Gemini 读取请求验证、M4 GCC 16.2.1 构建及 CLI 测试超时、补丁请求误用读取命令的记录。
3. 尚未由用户实际运行的项目能力，均明确标为待验收，不根据设计文档推断为已在用户机器成功。

特别说明：当前 M4-fix1 包内 `CMakeLists.txt` 的项目版本为 `0.2.0`，编译目标定义的应用版本为 `0.2.0-M4`，`RELEASE.md` 也说明它是 M4；但该包 `README.md` 顶部仍残留 `0.1.1-M3.1-fix1` 的版本/阶段文字。这是当前发布文档一致性问题，应该在下一次修订中统一，不影响这份文档对实际代码版本的判断。

## 1. 项目定位与最终目标

### 1.1 AIPA 是什么

AIPA（AI Project Assistant）是一个本地优先、模型厂商无关的 C++ 项目协作工具。它不负责训练模型，也不要求项目把源码上传到某个云端服务。它在用户本机扫描、索引和读取项目文件，并把 AI 的请求与结果转换成受约束的文件协议。

核心模式是：

- 网页端 ChatGPT、Gemini、Claude 或其他能处理文本与 JSON 的模型负责理解需求、推理、设计和生成建议。
- 本地 AIPA 负责提供真实项目上下文、验证模型请求、保护文件边界、生成 Diff、备份和执行经用户确认的修改。
- 用户负责把 AIPA 导出的材料上传给网页端 AI、把 AI 生成的请求放回本地，并对最终 Diff 承担批准责任。

AIPA 与模型之间目前没有 API 直连、浏览器自动化或后台代理。模型不持有本地文件系统权限；模型只能通过 AIPA 规定的 JSON/Markdown 协议提出读取或修改请求。

### 1.2 要解决的问题

普通网页 AI 对本地项目存在几个天然限制：

1. 它无法直接看到用户磁盘上的完整项目目录。
2. 用户手动挑文件、复制代码容易遗漏依赖、行号和版本信息。
3. 模型可能根据过期上下文生成补丁，覆盖用户后来修改的代码。
4. 把完整项目一次性上传会造成上下文过大，也可能暴露不必要的信息。
5. AI 给出的代码不能直接视为已经修改本地文件，必须经过本地验证、预览和批准。

AIPA 通过项目索引、按需读取、SHA-256 前置条件、受限 Patch Protocol、Diff 审查和事务日志解决这些问题。

### 1.3 长期体验目标

```text
用户提出研发任务
      |
      v
网页端 AI 阅读项目概况
      |
      v
AI 提出 aipa-request（需要哪些真实文件/行范围）
      |
      v
本地 AIPA 校验并读取，生成 Markdown 响应
      |
      v
AI 根据真实源码完成分析和设计
      |
      v
AI 提出 aipa-patch（修改哪些文件、如何修改）
      |
      v
本地 AIPA 校验 SHA-256、路径、锚点和预算
      |
      v
生成 Diff / 备份计划，用户审查并明确确认
      |
      v
AIPA 执行受控事务、写入文件并记录结果
      |
      v
AI 读取 apply-result，检查修改是否达到目标
      |
      v
用户运行构建与测试，进入下一轮
```

最终产品不是“让 AI 随意操作终端”，而是“让 AI 提出结构化的研发意图，本地工具在明确边界内执行”。

### 1.4 非目标

现阶段以及近期版本不应做：

- 自动登录网页 Chat 或获取浏览器 Cookie。
- 自动向模型厂商上传项目文件。
- 执行 AI 任意生成的 Shell 命令、脚本或二进制程序。
- 默认允许 AI 删除/重命名文件或写入项目外部路径。
- 把模型响应视为可信指令。
- 让 GUI 重新实现一套与 CLI 不同的读写业务逻辑。

---

## 2. 当前项目进度总览

### 2.1 里程碑状态

| 里程碑 | 主要目标 | 当前源码状态 | 用户 Manjaro 验证状态 | 判断 |
|---|---|---|---|---|
| M0 | C++20/CMake 基础、配置、项目根目录、CLI | 已实现 | 用户此前已完成基础编译、安装和命令使用 | 完成 |
| M1 | 目录扫描、忽略规则、文件分类、SHA-256 索引 | 已实现 | 随后版本持续使用；当前对话未重新执行全量专项验收 | 实现完成，回归可复测 |
| M2 | Context Builder、选择器、字节预算、Markdown 分块 | 已实现 | 用户此前已使用 Context 生成流程 | 实现完成，回归可复测 |
| M3 | AIPA/1 读取协议、SafeFileReader、响应包 | 已实现 | Gemini 生成的读取请求已通过验证；本次对话未确认该请求最终执行成功 | 实现完成，端到端待读取执行验收 |
| M3.1 | Exchange Workspace、Session、统一交接包、并发读取 | 已实现 | 用户实际完成 `exchange init/new/prepare/status`；初始包生成成功；Gemini 请求验证成功 | 主流程部分实测，读取执行/多轮归档待验收 |
| M4 | Patch Protocol、Diff、人工确认、备份、事务恢复 | 已实现于 M4-fix1 源码包 | 原 M4 包在 GCC 16.2.1 下 Release 编译成功、单元测试通过；CLI CTest 超时。fix1 本地重测尚未得到确认；尚未报告真实 Patch 成功应用 | 代码已交付，目标机验收未完成 |
| M4.1 | 收件箱协议自动识别、可恢复性加强、用户体验修整 | 尚未作为独立版本实现 | 未验证 | 待开发 |
| M5 | Qt 6 图形界面 | 尚未实现 | 未验证 | 待设计/开发 |
| M6 | 受控构建、测试、Git 工作流整合 | 尚未实现 | 未验证 | 待设计/开发 |
| M7 | 增量扫描、语言/符号索引、依赖关系分析 | 尚未实现 | 未验证 | 后续增强 |
| M8 | 发布、安装、升级、跨平台支持 | Linux CLI 已有基础；完整发布体系尚未完成 | Manjaro 需完成持续验收 | 后续增强 |

### 2.2 “完成了多少”应如何理解

按核心 CLI 里程碑计算，M0、M1、M2、M3、M3.1、M4 这 6 个阶段都已经有源码实现和相应工程文件。也就是说，**AIPA 的本地 CLI 核心能力链已经搭起来了**。

但这不等于整个产品已经完成：

- M4-fix1 尚未在你的 Manjaro GCC 16.2.1 环境得到一份完整、可重复的 Release/Debug/ASan/UBSan 结果。
- M3.1 的 Gemini 读取请求已经验证，但需要确认 `exchange execute` 的读取执行和响应回传。
- M4 尚未在你的真实象棋项目中完成一次“生成补丁 → 预览 → 确认 → 写入 → 备份 → Gemini 核验”的完整人工验收。
- 当前 CLI 的读取请求和补丁请求使用相同 pending 收件箱，但命令入口不同，已造成一次真实使用混淆。
- 多文件事务的中途进程崩溃、断电和外部并发修改场景还需要专项故障注入测试。
- GUI、受控构建/测试整合、语言级代码理解和完整发行体系仍未开发。

因此本项目当前最准确的状态是：**CLI 核心功能已覆盖 M0–M4；M4 目标机验收和真实写入闭环尚未通过；图形化及研发自动化仍在后续路线图中。**

不建议目前给出一个貌似精确的“项目完成百分比”。如果把“有源码实现”“通过 CI/容器测试”“在目标机通过”“真实项目用户验收”“完整桌面产品”混成同一个百分比，会误导开发判断。

### 2.3 目前已经由用户实际证明的关键步骤

**已在 Manjaro 上观察到成功输出：**

1. `/home/lsx/Code/xiangqi-desktop` 已经有有效的 `aipa.toml`，AIPA 能识别该项目。
2. `aipa exchange init` 成功创建 `.aipa/chat-exchange/`。
3. `aipa exchange new --name "xiangqi-refactor"` 成功创建并激活 Session `20261202-001`。
4. `aipa exchange prepare --preset overview` 成功生成初始 AI 上下文包，日志显示 4 个文件（含 README 和 manifest）。
5. `aipa exchange status` 能显示 Project ID `aipa-d29a48d50d0479f4`、活动会话和当前 turn。
6. Gemini 生成的 AIPA/1 读取请求已通过 `aipa exchange validate`。

**尚未由用户日志证明：**

1. 上述读取请求是否已经通过正确的 `aipa exchange execute <file>` 执行并成功生成响应。
2. 新响应是否成功上传 Gemini 并被模型基于真实源码继续分析。
3. M4-fix1 是否在用户主机重新构建并通过两个 CTest。
4. `aipa exchange patch validate`、`preview`、`apply` 是否已对一份真实补丁全部成功。

### 2.4 M4 本机测试记录与最近错误的解释

用户在旧的 `AIPA-v0.2.0-M4` 目录中提供过以下结果：

- GCC 16.2.1 CMake 配置成功。
- Release 编译到 28/28 并成功链接。
- `aipa_tests` 通过。
- `aipa_exchange_cli` 因等待交互输入而在 60 秒后超时。

M4-fix1 的测试脚本在“确认缺失时必须拒绝应用”这个用例中加入 `</dev/null`，避免 CTest 继承交互式终端后让 AIPA 等待人工输入。这个修正只改变测试 harness，不改变真实补丁应用的确认语义。

最近用户执行：

```bash
aipa exchange validate
aipa exchange execute 1.md
```

并收到：

```text
INVALID_PROTOCOL: Unknown field 'operations' in root object
```

这不是 Patch Parser 失败。`aipa exchange validate/execute` 是 **M3 读取请求入口**，它解析 `aipa-request`，根对象中不认识 Patch 的 `operations` 字段。补丁必须使用：

```bash
aipa exchange patch validate 1.md
aipa exchange patch preview 1.md
aipa exchange patch apply 1.md
```

这次错误暴露出 M4 的一个真实 UX 问题：同一个 `from-ai/pending/` 收件箱允许放两种协议，但入口仍要求用户记住两套命令。M4.1 应优先优化这一点。

---

## 3. 产品交互模型与核心工作流

### 3.1 两个方向的交互

| 方向 | 来源 | 目标 | 内容 |
|---|---|---|---|
| `to-ai` | 本地 AIPA | 网页端 AI | 项目概况、指令、代码读取响应、补丁执行结果 |
| `from-ai` | 网页端 AI | 本地 AIPA | 读取请求 `aipa-request`、修改请求 `aipa-patch` |

用户应主要只处理当前 Session 的两个目录：

```text
.aipa/chat-exchange/sessions/<session-id>/
├── to-ai/
│   ├── current/       # 当前推荐提交给 AI 的包
│   └── history/       # 历史轮次，不自动上传
└── from-ai/
    ├── pending/       # AI 新返回的请求
    └── processed/     # 已完成请求的原件归档
```

### 3.2 读取流程

1. AIPA 扫描项目，生成索引。
2. AIPA 输出 `00-README.md`、`aipa-instructions.md`、`overview.md`、项目地图和 manifest。
3. 用户把 `to-ai/current/` 中 README 指定的 Markdown 材料发给 Gemini/其他网页 AI。
4. AI 根据材料生成 `aipa-request`。
5. 用户保存到 `from-ai/pending/`。
6. AIPA 校验协议、项目 ID、路径、索引资格、文件类型、行范围和预算。
7. AIPA 安全读取当前快照，计算 SHA-256，并生成 `summary.md`、`response-NNN.md`、`manifest.json`。
8. Exchange 把结果发布成新的 `to-ai/current/`，旧包进入 history，成功请求进入 processed。
9. 用户把新 current 提交给 AI，进入下一轮。

### 3.3 修改流程

1. AI 必须先取得目标文件当前内容和完整 SHA-256。
2. AI 生成一份 `aipa-patch`，声明操作、目标路径、原文/锚点和新内容。
3. 用户保存到 pending。
4. AIPA 使用 Patch Parser 解析，使用 PatchService 生成不可写入的 PatchPlan 和 Diff。
5. 用户审查目标文件、旧内容、新内容、Diff 和操作数量。
6. AIPA 再次读取目标文件并校验 SHA-256，避免预览后文件已变化。
7. 用户明确确认后，AIPA 写事务日志、备份、临时文件，再提交修改。
8. AIPA 记录 apply result，并通过 Exchange 发布结果包。
9. AI 只能在收到 `Status: SUCCESS` 的结果包后，才认为修改实际完成。
10. 用户运行项目构建和测试，确认功能级结果。

### 3.4 研发 Session 的管理原则

- 一个 Session 对应一个具体研发任务，例如 `xiangqi-refactor`、`fix-network-timeout`。
- 同一任务的多轮读取和补丁持续使用同一个 Session。
- 只有开始另一个独立研发任务时才创建新 Session。
- 历史轮次默认保留，不自动清理。
- 不同 Session 的 current、pending、processed 不应混淆。

---

## 4. 总体技术架构

### 4.1 分层架构

```text
┌───────────────────────────────────────────────────────────┐
│                    User Interaction                       │
│        Web Chat (manual)        CLI (current) / Qt GUI     │
└──────────────────────┬────────────────────────────────────┘
                       │ commands / files
┌──────────────────────▼────────────────────────────────────┐
│                    Application Layer                      │
│  ScanService   ContextService   ReadService               │
│  ExchangeService              PatchService                │
│  (future) BuildProfileService / ProjectInsightService     │
└──────────────┬──────────────────────────────┬──────────────┘
               │                              │
┌──────────────▼────────────┐  ┌──────────────▼─────────────┐
│       Domain / Protocol   │  │     Infrastructure        │
│ ProjectConfig             │  │ ProjectRoot / filesystem  │
│ ProjectIndex              │  │ openat / O_NOFOLLOW       │
│ ReadRequest / PatchRequest│  │ SHA-256 / JSON / TOML     │
│ validators / plans        │  │ flock / fsync / rename    │
└──────────────┬────────────┘  └──────────────┬─────────────┘
               │                              │
┌──────────────▼──────────────────────────────▼─────────────┐
│                     Local Project Data                    │
│ aipa.toml  .aipa/index  exports  contexts  responses       │
│ chat-exchange  patches  backups  transactions              │
└───────────────────────────────────────────────────────────┘
```

### 4.2 核心架构原则

1. **业务逻辑不能堆在 CLI。** CLI 只负责参数解析、显示和确认；扫描、读取、打补丁必须在 Application Service 中实现。
2. **GUI 与 CLI 共用 Service。** M5 GUI 只调用 `ScanService`、`ContextService`、`ReadService`、`ExchangeService` 和 `PatchService`，不能复制读写逻辑。
3. **协议输入全部不可信。** JSON 字段、路径、文件名、范围、哈希、操作数量和内容大小必须逐项验证。
4. **文件路径必须相对项目根。** 不允许依赖字符串拼接后的绝对路径作为安全检查。
5. **读取与写入都要重新检查文件。** ProjectIndex 是资格和元数据参考，不是文件内容真相。
6. **写入前必须有明确用户批准。** AI 无权绕过本地确认。
7. **输出采用可审计的文件记录。** 每轮请求、响应、Diff、哈希和执行状态必须能追溯。
8. **可恢复优先于“看起来自动化”。** 写事务发生异常时，宁愿进入待人工恢复状态，也不能猜测目标文件并覆盖。

### 4.3 当前主要源码模块

| 层 | 主要模块 | 当前职责 |
|---|---|---|
| Core | `Error`、`Result<T>` | 明确错误传递，避免用异常作为正常业务分支 |
| Project | `ProjectRoot`、`ProjectConfig` | 项目识别、配置装载、默认值、项目根目录 |
| Scanner | `Scanner`、`ScanService` | 递归枚举、忽略规则、文件分类和索引 |
| Index | `ProjectIndex`、`ProjectIndexStore`、`hash` | 项目文件元数据、索引持久化、SHA-256 |
| Context | `ContextBuilder`、`MarkdownExporter`、`ContextService` | 生成概况、文件列表、源码上下文和分块 |
| Protocol | `JsonValue`、`MarkdownExtractor`、`RequestParser`、`RequestValidator` | 读取协议 JSON 与 Markdown 解析及验证 |
| Reader | `SafeFileReader`、`ReadResult` | 安全读取当前文件快照和指定行范围 |
| Response | `ResponseBuilder`、`ResponseStore` | 响应 Markdown、manifest、请求去重及历史 |
| Exchange | `ExchangeWorkspace`、`ExchangeService` | Session、pending/processed、to-ai/current/history 和发布 |
| Performance | `BoundedExecutor` | 有界并发，保持结果顺序 |
| Patch | `PatchRequestParser`、`PatchService` | 补丁解析、校验、Diff、事务写入、恢复 |
| CLI | `src/main.cpp` | 参数解析、调用 Application Service、交互式确认和输出 |

---

## 5. 各里程碑的设计与实现状态

## 5.1 M0 — 工程基础

**目标：** 建立可编译、可测试、可扩展的 C++20 基础工程。

已实现：

- CMake 项目和 Release/Debug 构建基础。
- `Error` / `Result<T>` 结果模型。
- `ProjectConfig` 配置读取和默认值。
- `ProjectRoot` 初始化、发现和打开项目。
- CLI 的 `init`、`info`、`config` 等基础命令。
- 轻量 TOML 子集解析，不引入大型运行时依赖。

边界：当前 TOML parser 只支持项目明确使用的 TOML 子集，不应对外宣称完整 TOML 1.0 兼容。

**状态：已实现。** 后续应保持配置兼容，新增配置项必须有安全默认值。

## 5.2 M1 — Project Scanner

**目标：** 可靠发现项目文件并建立机器可读的项目索引。

已实现：

- 递归扫描项目文件。
- 按类型识别文本、二进制、UTF-8、过大文件等。
- 应用硬排除、隐藏文件和 `.gitignore` 子集规则。
- 不跟随符号链接。
- 对可读文件计算 SHA-256。
- 生成 `.aipa/index/project-index.json`。
- 生成 `project-map.md` 和 `file-list.md`。

已知边界：

- 不支持完整 Git ignore 语义，例如嵌套 `.gitignore` 等。
- 暂无增量扫描和文件系统 watcher。
- 扫描不是整个文件系统的原子时间点快照。
- 大文件可能只记录 metadata，不生成内容哈希。

**状态：已实现。** 增量扫描属于后续性能优化，不应在没有 benchmark 证据时盲目增加复杂度。

## 5.3 M2 — Context Builder

**目标：** 从 M1 索引中选取项目文件，构造受预算限制的 AI 可读 Markdown 上下文。

已实现：

- `overview`、`source`、`all-text` 预设。
- `--file`、`--directory`、`--kind` 选择器。
- 总输出、单文件、单 chunk 限制。
- 按行边界切分，保留源行号。
- 读取时验证索引 SHA-256，避免扫描后文件变化造成静默不一致。
- 输出 manifest。
- 可选导出 `aipa-instructions.md`。

**状态：已实现。** 后续需要为大项目和大文件继续做测量，不在 M2 中引入语义索引的复杂性。

## 5.4 M3 — AIPA Read Protocol

**目标：** 让 AI 能够指定它需要的本地代码文件和行范围，而不是由用户手工反复挑选源码。

读取请求主要字段：

- `protocol`：必须是 `AIPA/1`。
- `kind`：必须是 `read`。
- `request_id`：受限字符集的请求 ID。
- `project_id`：必须匹配当前项目。
- `budget`：AI 提出的输出预算，不能放宽本地限制。
- `files`：项目相对路径、行范围和可选的 `expected_sha256`。

安全策略：

- 文件必须在索引中并符合可读资格。
- 不允许绝对路径、`..`、`.aipa`、`.git` 和敏感文件。
- 通过 Linux `openat()`、`O_NOFOLLOW` 和 `fstat()` 打开文件。
- 读取前后比较 metadata，发现并发变化则失败。
- 读取快照、SHA-256、行号和 range 提取必须来自同一份内容。
- 文件数、总读取字节、总行数、输出字节均有限制。
- 读取失败按文件给出明确状态；不允许伪装成完整内容。

响应结构：

```text
.aipa/responses/<request-id>/
├── request.md
├── summary.md
├── response-001.md
├── response-002.md
└── manifest.json
```

**状态：实现完成；用户已用 Gemini 生成读取请求并成功完成 validate。实际 execute 和 AI 回传闭环仍需确认。**

## 5.5 M3.1 — AI Exchange Workspace 与性能优化

**目标：** 将原来分散的 exports/requests/responses 变成按 Session 组织的统一交接工作区。

核心目录：

```text
.aipa/chat-exchange/
├── workspace.json
├── active-session.json
└── sessions/
    └── <session-id>/
        ├── session.json
        ├── to-ai/
        │   ├── current/
        │   └── history/
        └── from-ai/
            ├── pending/
            └── processed/
```

已实现：

- workspace 初始化、Session 创建、切换、列表、状态和历史。
- `to-ai/current/` 作为唯一推荐上传目录。
- 每个新 turn 归档前一个 current。
- `from-ai/pending/` 收件箱与 `processed/` 请求归档。
- staging + rename 发布新交接包，避免出现半成品 current。
- 进程间 `flock` 锁及 metadata 临时文件、fsync、rename。
- Reader Worker Pool 固定 1–4，默认 2。
- `reader.max_total_read_bytes` 默认 16 MiB。
- 幂等请求快速路径。
- benchmark fixture 工具。
- 对合法 `aipa.toml` 存在但 `.aipa/` 缺失的项目安全补齐固定 metadata 目录；拒绝 `.aipa` 符号链接。

M3.1 的已知未实现项：

- `exchange pack` 可选 ZIP 打包功能未实现。
- 没有 filesystem watcher 和自动增量扫描。
- 没有自动 prune；Session/turn 默认保留。

**状态：实现完成；用户在象棋项目中完成 init/new/prepare/status；读取请求 validate 成功。建议下一步补做真实 execute 和二轮回传验收。**

## 5.6 M4 — Structured Patch Protocol & Transactional Writer

**目标：** 让 AI 从“提出读取请求”扩展到“提出结构化修改建议”，并由 AIPA 本地安全应用。

### AIPA/1 Patch 请求结构

通用字段：

- `protocol = "AIPA/1"`
- `kind = "patch"`
- `patch_id`
- `project_id`
- 可选 `summary`
- 非空 `operations`

### 当前支持的操作

| 操作 | 字段 | 行为 |
|---|---|---|
| `replace` | `path`、`expected_sha256`、`expected_text`、`replacement` | 要求旧文本非空且唯一匹配，精确替换 |
| `insert_after` | `path`、`expected_sha256`、`anchor`、`content` | 要求锚点非空且唯一匹配，在锚点后插入 |
| `create_file` | `path`、`expected_absent: true`、`content` | 目标必须不存在，父目录必须已存在 |

一份请求中同一个路径只能操作一次。现有文件必须是索引中允许的 UTF-8 文本文件。对现有文件的修改必须包含由 AIPA 当前响应提供的全文件 SHA-256。

### 写入保护

- 项目相对路径；拒绝绝对路径、`..`、隐藏路径组件、`.aipa`、`.git` 和根目录 `aipa.toml`。
- 忽略目录、敏感文件和符号链接拒绝。
- 使用 descriptor-relative `openat()` / `O_NOFOLLOW` / `fstat()`。
- 写入前重新扫描和读取，校验当前内容哈希。
- 默认必须人工确认；非交互环境无 `--yes` 时拒绝写入。
- 不支持 delete、rename、项目外写入和任意二进制修改。

### Patch 命令

```bash
# 直接以项目为根
 aipa patch validate patch.md
 aipa patch preview patch.md
 aipa patch apply patch.md
 aipa patch history
 aipa patch show <patch-id>
 aipa patch recover [patch-id]

# 从当前 Exchange Session 的 pending 收件箱处理
 aipa exchange patch validate patch-0001.md
 aipa exchange patch preview patch-0001.md
 aipa exchange patch apply patch-0001.md
```

交互式 apply 默认要求输入精确确认文本：`APPLY <patch_id>`。在非交互模式中必须使用 `--yes`，但只能在已经审查 Diff 后使用。

### 当前默认限制

```toml
[writer]
require_confirmation = true
create_backup = true
allow_create = true
allow_delete = false
allow_rename = false
allow_outside_project = false

[writer.limits]
max_single_file_bytes = 5242880
max_transaction_files = 20
max_total_transaction_bytes = 16777216
```

### 事务流程

1. 获取 workspace 写锁。
2. 处理旧的未完成事务并重新验证新 Patch。
3. 存储请求归档、Diff 和 manifest。
4. 创建 `.aipa/transactions/<patch-id>.txn` 日志。
5. 写入回滚材料；启用用户备份时写入 `.aipa/backups/<patch-id>/`。
6. 在目标目录创建临时同级文件并 fsync。
7. 提交文件替换；Linux 支持时使用 `renameat2(RENAME_EXCHANGE)`，并检查交换出来的旧文件哈希；不支持时走 compare-then-rename 兼容路径。
8. 同步父目录并更新事务状态。
9. 生成 apply result，清理临时事务材料，保留备份和审计记录。

多文件事务如果中途失败会尝试按事务日志逆序恢复。恢复只允许处理仍符合事务预期哈希的目标；如果文件已被外部编辑，AIPA 应保留文件并标记需要人工处理。

**重要边界：** 多文件写入是“带日志和回滚的事务式流程”，不是整个项目目录对外同时可见的单一原子切换。多个文件提交期间，外部进程可能短暂观察到部分文件已经更新。后续需要用故障注入测试验证崩溃恢复和状态判定。

### M4 当前状态判断

- 源码包包含 Patch Parser、PatchService、CLI 入口、事务/备份路径、Exchange patch 集成和测试。
- 包内实现说明报告：Linux x86_64 / GCC 14.2.0 下 Release、Debug、ASan、UBSan 均 2/2 CTest 通过，单元测试为 196 项断言。
- 用户旧 M4 目录在 GCC 16.2.1 下 Release 编译成功、单元测试通过，但 CLI CTest 超时。
- fix1 已修复该测试脚本的非交互输入问题；用户尚未提供 fix1 的本机 CTest 结果。
- 用户最近一次错误是把 `aipa-patch` 文件送入 `aipa exchange validate` 的读取验证入口；正确命令为 `aipa exchange patch validate/preview/apply`。
- 尚无用户终端输出证明某个实际补丁已经成功写入真实项目并由 Gemini 核验。

**状态：实现已交付，真实目标机和实际写入验收未完成。**

---

## 6. 当前数据目录与文件责任

```text
<project-root>/
├── aipa.toml
└── .aipa/
    ├── index/
    │   └── project-index.json
    ├── exports/
    │   ├── project-map.md
    │   └── file-list.md
    ├── contexts/
    │   └── ...
    ├── responses/
    │   └── <request-id>/
    │       ├── request.md
    │       ├── summary.md
    │       ├── response-001.md
    │       └── manifest.json
    ├── chat-exchange/
    │   ├── workspace.json
    │   ├── active-session.json
    │   └── sessions/<session-id>/
    │       ├── session.json
    │       ├── to-ai/current/
    │       ├── to-ai/history/turn-NNNN/
    │       └── from-ai/
    │           ├── pending/
    │           └── processed/
    ├── patches/
    │   └── <patch-id>/
    │       ├── request.md
    │       ├── request.sha256
    │       ├── preview.diff
    │       ├── manifest.json
    │       ├── apply-result.txt
    │       └── apply-result.md
    ├── backups/
    │   └── <patch-id>/
    │       └── 0001.before
    └── transactions/
        ├── <patch-id>.txn
        └── <patch-id>/
            └── rollback/staging material
```

数据职责：

| 目录 | 权威用途 | 是否建议直接上传 AI |
|---|---|---|
| `index/` | 本地机器可读项目索引 | 否 |
| `exports/` | M1 导出的项目地图、文件清单 | 按需 |
| `contexts/` | M2 上下文生成记录 | 按需 |
| `responses/` | M3 原始读取结果与审计依据 | 通常只上传 Markdown 响应 |
| `chat-exchange/` | 用户与网页 AI 的会话交换层 | 只上传 current 中 README 指定的文件 |
| `patches/` | Patch 原文、Diff、manifest 和应用结果审计 | 结果包中的指定文件可上传 |
| `backups/` | 修改前文件副本 | 不上传，除非专门审查 |
| `transactions/` | 写入过程日志和恢复材料 | 不上传 |

`.aipa/` 仍然属于本地管理数据，不能因为有了 Exchange 目录就将整个 `.aipa/` 上传给模型。

---

## 7. 当前最优先的未完成事项

以下按优先级排序。P0 是确认现有核心功能可靠；P1 是修复高频使用体验和加强安全测试；P2 才是新增产品能力。

## 7.1 P0 — 完成 M4-fix1 的 Manjaro 实机验收

**原因：** 当前旧 M4 版本曾在 GCC 16.2.1 下编译成功，但 CLI 集成测试超时。fix1 已修改测试脚本，必须由用户实际重新构建和测试，不能只引用 GCC 14.2.0 构建容器结果。

验收步骤：

1. 确认使用 `AIPA-v0.2.0-M4-fix1.zip`，不要在旧的 `AIPA-v0.2.0-M4/` 目录内混合文件。
2. 检查 `aipa --version` 是否显示 `0.2.0-M4`。
3. Release：configure、build、CTest。
4. Debug：configure、build、CTest。
5. ASan：configure、build、CTest。
6. UBSan：configure、build、CTest。
7. 将日志归档，确认所有失败/警告都已分类。

Release 命令：

```bash
cd ~/work/Aipa/AIPA-v0.2.0-M4-fix1
cmake --preset release
cmake --build --preset release --parallel 4
ctest --preset release --output-on-failure
```

单独定位集成测试：

```bash
ctest --test-dir build-release \
  -R aipa_exchange_cli --output-on-failure -VV
```

Debug / ASan / UBSan：

```bash
cmake --preset debug
cmake --build --preset debug --parallel 4
ctest --preset debug --output-on-failure

cmake --preset asan
cmake --build --preset asan --parallel 2
ASAN_OPTIONS=detect_leaks=1 ctest --preset asan --output-on-failure

cmake --preset ubsan
cmake --build --preset ubsan --parallel 2
UBSAN_OPTIONS=print_stacktrace=1:halt_on_error=1 \
  ctest --preset ubsan --output-on-failure
```

验收标准：每个 test preset 的 `aipa_tests`、`aipa_exchange_cli` 都通过；不能再出现 60 秒等待确认。

## 7.2 P0 — 完成 Gemini → AIPA → Gemini 读取闭环

用户已完成 Exchange 初始化、初始上下文生成和请求 validate，但还需要确认执行。

当前象棋项目会话：

- Project：`/home/lsx/Code/xiangqi-desktop`
- Project ID：`aipa-d29a48d50d0479f4`
- Session：`20261202-001`
- Session name：`xiangqi-refactor`

建议步骤：

```bash
cd /home/lsx/Code/xiangqi-desktop

aipa exchange status
aipa exchange validate
```

确认 pending 里这次确实是 `aipa-request`，再执行：

```bash
aipa exchange execute request-0001.md
```

检查：

```bash
aipa exchange status
aipa exchange history
find .aipa/chat-exchange/sessions/20261202-001/to-ai/current \
  -maxdepth 1 -type f -printf '%f (%s bytes)\\n'
```

验收标准：请求进入 processed；生成新的 current；summary 和 response 内容与实际文件相符；Gemini 能够基于读取内容继续分析。

## 7.3 P0 — 完成三种 Patch 操作的人工验收

必须先在 `/tmp` 独立测试项目或 Git 测试分支内进行，不应直接对主工作区做首次补丁试验。

最小验收顺序：

1. `replace`：唯一旧文本 → 新文本。
2. `insert_after`：唯一锚点 → 插入内容。
3. `create_file`：在已有父目录中创建新文件。
4. `validate` 和 `preview` 不得改变原文件。
5. 未确认的 apply 必须拒绝写入。
6. 确认后文件内容、备份、apply-result 和 Exchange current 一致。
7. 过期 SHA-256 必须拒绝。
8. 文件外部修改或锚点不唯一必须拒绝。

正确命令是：

```bash
aipa exchange patch validate patch-0001.md
aipa exchange patch preview patch-0001.md
aipa exchange patch apply patch-0001.md
```

不要用 `aipa exchange validate` 验证 `aipa-patch`；该命令只解析读取请求。

## 7.4 P1 — M4.1：协议自动识别与收件箱体验优化

这是由实际使用错误直接暴露出来的高优先级 UX 工作。

### 现状问题

- `aipa-request` 和 `aipa-patch` 都放在 `from-ai/pending/`。
- `aipa exchange validate` 只处理 Read Request。
- `aipa exchange execute` 只处理 Read Request。
- Patch 使用另一套 `aipa exchange patch validate/preview/apply` 命令。
- 用户容易把 patch 文件送入 read parser，得到 `Unknown field 'operations'`。

### 设计建议

增加一个协议路由层 `ExchangeRequestDispatcher`：

```text
pending/<file>
     |
     v
bounded read + Markdown fence detection
     |
     v
identify kind
  /          \\
read         patch
 |             |
ReadParser   PatchParser
 |             |
ReadValidator PatchService::prepare
```

建议 CLI 行为：

| 命令 | M4.1 建议行为 |
|---|---|
| `aipa exchange validate [file]` | 自动识别 read/patch，分别调用验证器；只校验，不写文件 |
| `aipa exchange execute [file]` | 仍然只执行 read；检测到 patch 时给出明确指引，绝不能自动应用 |
| `aipa exchange patch preview [file]` | 保留显式 Patch 预览命令 |
| `aipa exchange patch apply [file]` | 保留显式人工批准写入命令 |
| `aipa exchange status` | 显示 pending read 数量、pending patch 数量、无效数量 |
| `aipa exchange help` 或 `aipa --help` | 显示两类协议的完整示例和区别 |

原则：**可以自动识别协议，但绝不能自动批准补丁。** 自动路由只负责选择正确的 Parser/Validator；修改仍必须由用户执行明确的 `patch apply`。

可考虑未来增加 `pending/read/`、`pending/patch/` 子目录，但迁移需要兼容现有平铺 pending 目录，不能直接改变用户已有文件结构。

### 必须测试

- 单个 read 请求被自动识别为 read。
- 单个 patch 请求被自动识别为 patch。
- 混合 inbox 验证时分别报告结果。
- 未知 fence、原始 JSON 无法识别、双协议块等情况给出明确错误。
- `exchange execute` 绝不会应用 patch。
- `exchange validate` 无文件写入副作用。

## 7.5 P1 — 事务恢复与故障注入专项

现有测试包含正常 apply、备份和 `recover` 命令的正常状态检查。下一步需要补上故障注入，不应把“没有待恢复事务”误认为“所有崩溃路径都经过验证”。

建议增加仅供测试构建启用的故障注入接口，例如：

```text
AIPA_TEST_FAILPOINT=after_journal
AIPA_TEST_FAILPOINT=after_backup
AIPA_TEST_FAILPOINT=after_first_commit
AIPA_TEST_FAILPOINT=before_commit_marker
AIPA_TEST_FAILPOINT=before_result_publish
```

生产构建必须默认移除或禁用这些 failpoint，不能让外部 AI 通过协议选择 failpoint。

测试矩阵：

| 中断位置 | 重启后应有行为 |
|---|---|
| 创建日志后 | 识别未提交事务，不改变源文件 |
| 备份后、提交前 | 保留原文件，允许安全清理/恢复 |
| 单文件提交后 | 能根据 old/new hash 决定回滚或人工介入 |
| 多文件第一项提交后 | 尝试回滚已经提交的项，未提交项保持原样 |
| 原子交换之后 | 检查 displaced file 哈希，防止覆盖并发外部修改 |
| 结果发布前 | 不得报告完整 SUCCESS；可重建或标记待发布 |
| 恢复时目标文件被外部改动 | 不覆盖，标记 manual recovery |

还需要明确“事务恢复”和“业务回滚”的区别：恢复是按日志恢复未完成事务；用户要撤销一个已经完全提交的 Patch，则应设计新的、反向且有哈希前置条件的补丁，不能简单把旧备份盲目覆盖回去。

## 7.6 P1 — 发布元数据、文档和 CLI 帮助统一

当前 M4-fix1 的 README 顶部版本仍写着 `0.1.1-M3.1-fix1`，但 CMake / RELEASE 文档表明实际代码为 `0.2.0-M4`。下一修订要统一：

- README version/stage。
- CMake project version。
- `AIPA_VERSION` 编译定义。
- `aipa --version`。
- ZIP/TAR 文件名。
- CHANGELOG、RELEASE、SHA-256 文件。
- 文档中 CLI 命令与实际帮助输出。

建议引入单一版本源，例如由 CMake 版本自动生成 `version.hpp`，避免 `main.cpp` fallback、README 和 release 文档分散写版本。

## 7.7 P2 — M5：Qt 6 桌面图形界面

**目标：** 把当前可用 CLI 能力包装成直观的本地研发工作台，同时保持 CLI 完全可用。

### 技术方案

- Qt 6 Widgets 作为第一版 GUI 框架，避免一开始引入复杂 QML/混合架构。
- 新增独立可选目标 `aipa-gui`。
- `AIPA_BUILD_GUI=ON` 时才查找和链接 Qt6；纯 CLI 构建不依赖 Qt。
- GUI 只调用现有 Application Service；不直接实现扫描、协议解析、路径安全和文件写入。
- 长时间扫描、读取、Diff 计算和 Patch 应用放在后台任务中，通过 Qt 信号/槽返回结果，避免 UI 卡顿。
- 不嵌入模型 API 或浏览器登录。第一版继续采用用户手动把文件拖入网页 Chat 的方式。

### GUI 页面设计

1. **Project Dashboard**：项目路径、Project ID、扫描时间、索引文件数、被排除文件数、活动 Session。
2. **Project Explorer**：项目树、文件类型、是否可读、大小、SHA-256、扫描状态。
3. **Context Builder**：Overview/Source/All Text 预设、文件选择、预算设置、导出预览。
4. **Exchange Workspace**：Session 列表、to-ai/current 文件列表、pending 请求列表、processed 历史。
5. **Protocol Inspector**：展示请求识别类型、字段校验、项目 ID、文件范围、错误原因。
6. **Patch Review**：左右 Diff、行级差异、文件列表、SHA-256 状态、备份提示。
7. **Approval Dialog**：显示 Patch ID、涉及文件、预计变更字节、确认操作；确认按钮必须由用户主动点击。
8. **History & Recovery**：读取历史、Patch 历史、备份、未完成事务和恢复状态。
9. **Settings**：扫描忽略规则、Reader 预算/worker 数、Writer 限制、输出目录、主题和日志级别。

### GUI 设计约束

- Patch Review 不能使用“点击打开文件即修改”的隐式行为。
- GUI 显示的 Diff 必须来自 `PatchService::prepare()` 返回的同一份计划。
- 点击批准后，PatchService 仍然重新验证哈希。
- GUI 崩溃不能导致后台写入绕过事务日志。
- CLI 与 GUI 对相同请求必须生成一致的结果。

### M5 验收标准

- 不打开终端也能初始化项目、扫描、创建 Session、准备上下文。
- 能将 AI 请求保存到 pending 并自动识别 read/patch 类型。
- 能预览读取结果、Diff 和哈希。
- 只有明确批准才可应用 Patch。
- CLI 全部测试仍然通过，GUI 不改变协议格式。

## 7.8 P2 — M6：受控构建、测试与 Git 工作流

**目标：** 在安全边界内帮助 AI 验证修改，不把任意 Shell 执行权交给模型。

建议引入 `BuildProfile`：

```toml
[[build_profile]]
name = "release-build"
program = "cmake"
args = ["--build", "--preset", "release"]
working_directory = "."
timeout_seconds = 900
requires_confirmation = true
```

M6 的安全原则：

- 只能执行用户本地配置的白名单程序与参数模板。
- AI 可以建议选择哪个 profile，但不能传入任意 shell 字符串。
- 不经由 `/bin/sh -c` 执行拼接命令。
- 明确工作目录、超时、环境变量、最大输出和日志路径。
- 构建/测试需要用户确认，或者用户预先授权某个固定 profile。
- 默认不提供网络、sudo、系统服务控制和任意文件删除权限。
- 输出作为 build/test result bundle 回传 AI。

Git 集成可先做只读功能：查看 status、diff、branch、最近提交。提交、reset、checkout、clean 等具有破坏性的动作必须单独设计确认机制，不能由 AI 任意触发。

### M6 功能

- Build Profile 配置和执行。
- Test Profile 执行与结构化日志。
- 构建结果回传 Exchange。
- Git status/diff/log 只读面板。
- Patch 应用前自动提示工作区是否存在未提交修改。
- 可选创建 Git 分支，但必须由用户批准。

## 7.9 P2 — M7：项目理解与增量分析

**目标：** 从“文件级上下文工具”升级到“有结构信息的项目理解工具”。

建议按成本渐进实现：

1. **增量扫描**：基于文件 identity、mtime、size 等做候选变更检测，但只将其用于决定是否重新扫描；不能在需要安全哈希时仅凭 mtime/size 声称内容未变。
2. **语言识别**：识别 C/C++、Python、Rust、JavaScript/TypeScript、CMake、JSON、TOML 等文件。
3. **符号索引**：先支持 C/C++，抽取类、结构体、函数、声明/定义、include 关系。
4. **依赖图**：文件 include/模块依赖、CMake target 关系。
5. **选择器扩展**：按 symbol、class、function、dependency path 请求代码上下文。
6. **上下文压缩**：先发接口和调用关系，后发实现细节，减少 token/上传量。

建议使用可选的 Clang tooling 或 clangd 索引能力；必须保证没有 Clang 依赖时 M0–M4 CLI 仍能正常构建。

## 7.10 P2 — M8：发行、安装和平台扩展

当前工程明确 Linux 优先，CMake 当前也限制 Linux。后续工作：

- Arch/Manjaro：PKGBUILD、AUR 维护、卸载/升级脚本。
- 通用 Linux：AppImage 或 Flatpak；比较其文件权限和项目目录访问设计。
- Windows：路径/文件句柄/原子替换/锁机制适配；不能直接复用 Linux `openat` API。
- macOS：文件句柄、锁和原子替换的 POSIX 兼容层。
- CI：GCC/Clang 多版本、Debug/Release/Sanitizer、独立包安装测试。
- 发布签名、SHA-256、SBOM、变更日志、升级和数据迁移策略。

跨平台必须通过 `FilesystemBackend` 或类似基础设施接口隔离，不能把 Linux syscall 分散到业务层。

---

## 8. M4.1 之后建议的版本路线图

| 版本 | 建议名称 | 核心交付 | 优先级 | 依赖 |
|---|---|---|---|---|
| `0.2.0-M4-fix1` | 当前修正包 | Patch 功能 + 修正 CLI 集成测试 harness | 当前基线 | 已有 M4 |
| `0.2.1-M4.1` | Exchange Protocol Router & Reliability | pending 协议自动识别、状态分类、帮助优化、故障注入与恢复完善、版本文档统一 | P0/P1 | M4-fix1 实测 |
| `0.3.0-M5` | Qt Desktop Workbench | Qt 6 GUI、Session/Context/Read/Patch/History/Approval | P2 | Service API 稳定 |
| `0.4.0-M6` | Safe Build & Test Integration | 用户配置的构建/测试 profile、结果回传、只读 Git 信息 | P2 | M5 可并行，安全模型先定 |
| `0.5.0-M7` | Project Intelligence | 增量扫描、符号索引、依赖图、语义选择器 | P2 | M1/M2 数据模型演进 |
| `1.0.0` | AIPA Local AI Development Workbench | 稳定协议、CLI+GUI、完整回归、安全测试、发行和迁移机制 | 最终目标 | M4.1–M8 的必要子集 |

版本号只是建议，具体发布日期不在本设计中承诺。

---

## 9. 完整验收体系

### 9.1 构建验收

- Release / Debug / ASan / UBSan。
- GCC 16.2.1（目标机）和 GCC/Clang 支持版本。
- CTest 全通过。
- 独立 ZIP 解压构建。
- 安装后 `aipa --version` 与包版本一致。
- 卸载/升级不删除用户项目 `.aipa/` 数据。

### 9.2 协议验收

**Read Protocol：**

- 合法 Markdown fence、raw JSON。
- 未闭合/多个 fence、非法 JSON、重复 key、未知字段。
- 错误 project ID、非法 request ID、超大请求。
- 路径穿越、绝对路径、符号链接、敏感文件。
- 行范围为 1 起始、闭区间；重复、重叠、0、负值、反向范围拒绝。
- 读取期间文件变化拒绝。

**Patch Protocol：**

- 合法 `aipa-patch` fence 和 raw JSON。
- `replace`、`insert_after`、`create_file`。
- 不支持操作、未知字段、重复操作路径拒绝。
- 旧文件 SHA-256 不匹配拒绝。
- 旧文本/锚点不唯一拒绝。
- 创建已有路径拒绝。
- 敏感文件、隐藏路径、忽略目录、符号链接拒绝。
- 超出文件数量/单文件/事务总字节限制拒绝。

### 9.3 Exchange 验收

- 初始化、重复初始化、多个 Session、切换 Session。
- pending 只有一个请求时可以明确选择；多个请求时不自动挑选。
- Read/patch 识别和验证正确。
- 失败请求保留在 pending。
- 成功请求在完成执行/结果发布后进入 processed。
- 当前包原子替换；失败时旧 current 仍完整。
- 历史 turn 不覆盖。
- 两个进程同时修改时锁能防止交错写入。

### 9.4 Patch 写入验收

- validate/preview 不写源文件。
- 未确认 apply 不写源文件。
- 确认 apply 的内容与 Diff 一致。
- 备份可验证并与应用前 SHA-256 对应。
- 成功结果回传 Exchange。
- 过期文件/并发编辑时拒绝写入。
- 事务中断故障注入和 hash-guarded 恢复。
- 冲突恢复不会覆盖人工修改。

### 9.5 真实项目验收

至少在独立 Git 分支/测试副本中完成：

1. Gemini 读取项目概况。
2. Gemini 发起多文件读取请求。
3. AIPA 返回真实代码和 hash。
4. Gemini 给出项目分析和下一轮读取请求。
5. Gemini 生成一份小 Patch。
6. AIPA 校验、预览、用户确认、应用。
7. 检查备份与 Git Diff。
8. 重新构建项目并运行原有测试。
9. 将结果返回 Gemini，要求核验它自己的修改。

---

## 10. 风险清单与控制措施

| 风险 | 当前表现/根因 | 控制方案 |
|---|---|---|
| 协议入口混淆 | Read 与 Patch 共用 pending，但命令不同；用户已遇到 | M4.1 自动识别协议；execute 仍只读，apply 仍显式 |
| 旧上下文补丁 | AI 根据过期代码提出修改 | 全文件 SHA-256 前置条件；apply 时重新验证 |
| 文件系统竞态 | 预览后文件被外部修改 | commit 前复读/哈希；RENAME_EXCHANGE 能力检测；冲突不覆盖 |
| 多文件中途失败 | 事务不可能对目录整体瞬间原子可见 | journal、rollback material、reverse recovery、故障注入 |
| 敏感信息误上传 | current 中包含配置或个人环境路径 | 默认排除、上传 README 指引、上传前敏感信息扫描提示 |
| 测试脚本阻塞 | 测试继承 TTY 导致等待输入 | 测试明确 `/dev/null` 或 pseudo-terminal fixture |
| 文档版本不一致 | M4-fix1 README 头部仍是 M3.1 | 单一版本源、发布前一致性检查 |
| GCC 版本差异 | GCC 14 与 16 的 libstdc++ 诊断/行为差异 | 目标机 CI/验收；只对确认的误报做局部 suppression |
| GUI 重复实现业务 | GUI 绕开 Application Service | CLI/GUI 共用 Service 层；UI 不直接操作安全文件 API |
| AI 任意执行命令 | 工具把 AI 文本拼进 Shell | M6 白名单 profile、结构化 argv、显式授权，禁止 shell 拼接 |

---

## 11. 建议的工程开发规则

1. 每个里程碑先更新设计文档，再实现代码，再写验收测试。
2. 所有协议新增字段必须版本化；不允许静默接受未知关键字段。
3. 兼容旧配置：新增选项都必须有默认值和迁移测试。
4. 所有涉及源代码写入的功能都必须有“不写入”的 validate/preview 路径。
5. 所有写入都必须有用户确认、备份/事务日志和可审计结果。
6. 测试必须包括负面输入与故障路径，不能只测试成功 happy path。
7. 发布包必须从干净解压目录构建，不能依赖工作区里未打包的文件。
8. 测试脚本不得因为继承 TTY、Shell 环境或本机已有目录而产生非确定行为。
9. 版本号、README、CHANGELOG、RELEASE、`--version`、ZIP 文件名和 SHA-256 必须一致。
10. 每个完成声明必须写清楚运行环境、编译器版本、测试数和未覆盖范围。

---

## 12. 当前建议的执行计划

### 第一步：M4-fix1 目标机确认

先只做 Release/Debug/ASan/UBSan 构建测试，不改真实项目。

### 第二步：读取闭环确认

在 `xiangqi-desktop` 当前 Session 执行已经验证的 read request，确认新的 current 生成并被 Gemini 正确读取。

### 第三步：独立测试项目 Patch

完成 Replace、Insert After、Create File；验证 Diff、确认、备份、结果包和恢复。

### 第四步：真实象棋项目小补丁

新建 Git 分支或复制项目。选择一个小且容易验证的修改，完成应用和重新构建。

### 第五步：开发 M4.1

优先解决协议自动识别、帮助信息、状态显示、故障注入和发布元数据问题。

### 第六步：启动 M5 Qt 6 GUI 设计

在 Service API 稳定后再设计 UI，不要让 GUI 开发反过来迫使核心代码全部重写。

---

## 13. 最终判断

AIPA 已经从最初的项目初始化工具，演进到具备项目扫描、上下文构建、AI 请求读取、本地补丁预览和受控文件写入的 CLI 原型。它最重要的产品差异不是某个模型的智能程度，而是建立了**模型无关、文件协议驱动、本地受控、可审计**的研发协作边界。

现在最需要的不是立即增加更多功能，而是把 M4-fix1 在 Manjaro GCC 16.2.1 上完整验收，并完成一次真正的 Patch 写入闭环。此后优先做 M4.1 的协议路由与事务故障测试，再进入 Qt GUI。

按开发阶段划分：

- **已有源码：** M0、M1、M2、M3、M3.1、M4。
- **当前最高优先级未完成：** M4-fix1 目标机回归、M3 读取执行验收、M4 三种 Patch 的真实应用验收。
- **下一版本明确应做：** M4.1 协议自动识别、事务故障注入、版本/文档统一。
- **完整桌面产品仍需：** M5 GUI、M6 安全构建/测试流程、M7 项目语义理解、M8 发行与平台适配。

因此，AIPA 目前可以定义为：**核心 CLI 已具备完整的读写协作骨架，但仍处于目标机验收和可靠性收敛阶段；距离成熟的桌面 AI 研发工作台，主要还差 M4.1 稳定化和 M5 GUI 等产品化工作。**

