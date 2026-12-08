# AIPA v0.1.1 — M3.1 版本设计

**版本代号：** M3.1 — AI Exchange Workspace & Performance Optimization  
**建议发布版本：** `0.1.1`  
**基线：** AIPA v0.1.0-M3  
**当前文档状态：** 设计规格（非实现报告）  
**目标平台：** Linux 优先（Manjaro / Arch 系），C++ CLI  
**交互方式：** 本地文件与网页端 Chat 手动交换，不接入模型 API

---

## 1. 版本目标

M3.1 在不改变 AIPA Protocol v1 语义、不破坏 M0–M3 已有命令和配置的前提下，完成两个目标：

1. **统一交接工作区（AI Exchange Workspace）**：用户只需要访问项目中的 `.aipa/chat-exchange/`，就能找到需要提交给 AI 的资料，以及 AI 返回、等待本地处理的请求。
2. **性能优化（Performance Optimization）**：消除可避免的重复扫描、重复解析和重复复制；对多文件读取提供受限并发；控制内存、IO 和输出上限；提供可重复的基准测试。

### 1.1 非目标

M3.1 不实现以下内容：

- 不连接 ChatGPT、Claude、Gemini 或其他模型 API。
- 不自动登录网页、读取浏览器会话或自动上传附件。
- 不执行 AI 返回的 Shell 命令。
- 不实现文件写入、代码补丁应用或自动修改项目（属于 M4）。
- 不替换现有 M3 的 Protocol v1、SafeFileReader、ResponseBuilder 和请求幂等语义。
- 不引入数据库或大型运行时依赖。

## 2. 核心用户体验

### 2.1 首次建立会话

```bash
aipa exchange init
```

在项目 `.aipa/` 下初始化统一交接工作区。

```bash
aipa exchange new --name "xiangqi-refactor"
```

创建新会话，并将它设为当前活动会话。

```bash
aipa exchange prepare --preset overview
```

生成第一次交给 AI 的材料。用户只需把 `to-ai/current/` 中的 Markdown 文件提供给网页端 AI。

### 2.2 AI 请求读取源码

AI 根据项目材料输出一个 `aipa-request` Markdown fenced block。用户把 AI 的完整请求保存到：

```text
.aipa/chat-exchange/sessions/<session-id>/from-ai/pending/request-0001.md
```

验证与执行：

```bash
aipa exchange validate request-0001.md
aipa exchange execute request-0001.md
```

AIPA 执行后，将读取结果整理成新一轮交接包，放入 `to-ai/current/`；上一轮的 `current/` 快照归档到 `to-ai/history/turn-XXXX/`。

用户再次把 `to-ai/current/` 提交给 AI，完成下一轮交互。

### 2.3 日常使用原则

- 用户主要只认识 `chat-exchange` 一个目录。
- `to-ai/current/` 是当前唯一推荐上传的交接包。
- `from-ai/pending/` 是等待本地执行的请求收件箱。
- 执行成功后请求从 `pending/` 移到 `processed/`，或在不支持安全移动时复制并校验后再删除源文件。
- 每轮输入与输出都能追溯到 session、turn 和 request ID。
- 不自动删除用户放入 `pending/` 的文件。

## 3. 统一目录结构

推荐结构：

```text
<project-root>/
└── .aipa/
    ├── chat-exchange/
    │   ├── workspace.json
    │   ├── active-session.json
    │   └── sessions/
    │       └── 20261202-001/
    │           ├── session.json
    │           ├── to-ai/
    │           │   ├── current/
    │           │   │   ├── 00-README.md
    │           │   │   ├── aipa-instructions.md
    │           │   │   ├── overview.md
    │           │   │   ├── project-map.md
    │           │   │   ├── file-list.md
    │           │   │   └── response-001.md
    │           │   └── history/
    │           │       ├── turn-0001/
    │           │       └── turn-0002/
    │           └── from-ai/
    │               ├── pending/
    │               │   └── request-0001.md
    │               └── processed/
    │                   └── request-0001.md
    ├── exports/       # M3 兼容保留
    ├── requests/      # 若当前 M3 使用则兼容保留
    └── responses/     # M3 原始执行结果与审计记录，继续作为事实来源
```

### 3.1 目录语义

| 路径 | 用途 | 是否提交给 AI |
|---|---|---|
| `to-ai/current/` | 最新上下文或本轮代码响应 | 是 |
| `to-ai/history/` | 历史上传包快照 | 仅按需 |
| `from-ai/pending/` | AI 新返回、待验证/执行请求 | 否 |
| `from-ai/processed/` | 已处理请求原件 | 否 |
| `.aipa/responses/` | M3 响应原始记录和机器可读数据 | 通常否 |

### 3.2 current 目录的防陈旧策略

每次生成新交接包时：

1. 生成到同一文件系统下的临时目录，例如 `.staging-turn-0003/`。
2. 完成全部文件写入、SHA-256、manifest 和大小校验。
3. 将旧 `current/` 原子归档到 `history/turn-XXXX/`。
4. 将 staging 原子改名为 `current/`。
5. 更新 `session.json` 和 workspace 索引。
6. 任一步失败时，保留旧 `current/`，清理 staging，不出现半成品 current。

禁止在旧 `current/` 上逐个覆盖文件，否则可能出现新旧材料混杂。

## 4. CLI 命令设计

命令名称是新增设计，正式实现时必须适配 M3 现有 CLI parser，不得假设其使用特定命令行库。

### 4.1 命令表

| 命令 | 功能 |
|---|---|
| `aipa exchange init` | 初始化工作区 |
| `aipa exchange new [--name NAME]` | 创建并切换到新会话 |
| `aipa exchange list` | 列出会话 |
| `aipa exchange use SESSION_ID` | 切换活动会话 |
| `aipa exchange status` | 显示当前会话、待处理请求、最新交接包 |
| `aipa exchange prepare [--preset overview]` | 生成初始项目概况和 AI 指令 |
| `aipa exchange validate [FILE]` | 验证请求；不指定文件时检查 pending 收件箱 |
| `aipa exchange execute [FILE]` | 执行一个请求；不指定文件时处理唯一 pending 请求 |
| `aipa exchange history` | 显示本会话交互历史 |
| `aipa exchange show [TURN_OR_REQUEST_ID]` | 查看某轮或某请求详情 |
| `aipa exchange pack` | 将当前 `to-ai/current/` 打包为单个 ZIP（可选功能） |

### 4.2 路径解析规则

- 默认使用活动 session。
- 用户提供相对文件名时，优先在当前 session 的 `from-ai/pending/` 中查找。
- 用户提供绝对路径时，只允许读取普通文件；导入工作区前仍需校验文件大小和格式。
- 路径不得穿越 session 根目录，不允许符号链接作为请求文件入口。
- 当 pending 中有多个请求而用户没有指定文件时，拒绝自动选择，列出候选文件，避免执行歧义请求。
- M3 原有 `aipa request validate/execute/history/show` 命令继续有效。

### 4.3 兼容映射

初期新命令只作为统一前端，复用 M3 现有服务层：

- `exchange prepare` 调用 ContextBuilder / instruction exporter。
- `exchange validate` 调用既有 RequestParser / RequestValidator。
- `exchange execute` 调用既有 ReadService / ResponseBuilder / RequestStore。
- 执行结束后由 ExchangeService 组装面向用户的交接包。

不复制或重写协议解析、文件读取和哈希逻辑。

## 5. 交接包规范

### 5.1 首次上下文包

推荐 `to-ai/current/` 包含：

| 文件 | 必要性 | 内容 |
|---|---|---|
| `00-README.md` | 必需 | 本次上传包目录、项目 ID、文件清单、建议阅读顺序 |
| `aipa-instructions.md` | 必需 | AIPA Protocol、请求模板和模型行为约束 |
| `overview.md` | 必需 | 项目目标、构建方式、模块概况 |
| `project-map.md` | 推荐 | 目录结构和模块关系 |
| `file-list.md` | 推荐 | 可读文件清单、文件类型和大小 |
| `manifest.json` | 必需但通常不提交 | 每个导出文件的类型、字节数、SHA-256、生成时间 |

### 5.2 读取响应包

后续 `to-ai/current/` 应包含：

- `00-README.md`：请求 ID、读取状态、文件数、上传说明。
- `summary.md`：本轮读取摘要、成功/失败文件清单。
- `response-001.md`、`response-002.md`：实际源码范围。
- `manifest.json`：原始请求摘要、文件 SHA-256、返回范围、响应分块校验值。

`manifest.json` 是本地管理元数据。除非模型需要核对响应来源，不要求用户每轮上传它。

### 5.3 文件分块

- 继续使用 M3 的动态 Markdown fence，避免源码中的反引号破坏代码块。
- 按 UTF-8 实际字节数而不是字符数计算 chunk 大小。
- 不切断 UTF-8 多字节序列。
- 不切断源码逻辑行；单行超过单 chunk 上限时明确报错，不静默截断。
- 分块顺序稳定，按请求文件顺序、文件内范围顺序输出。
- 不把绝对路径、用户目录名或系统敏感路径写进上传材料。

## 6. 数据模型

所有 JSON 文件必须带 schema version；未知版本应拒绝或只读兼容，不允许静默猜测。

### 6.1 workspace.json

建议字段：

```json
{
  "schema_version": 1,
  "workspace_id": "exchange-<random-id>",
  "project_id": "aipa-<project-id>",
  "created_at": "2026-12-02T00:00:00Z",
  "active_session_id": "20261202-001"
}
```

### 6.2 session.json

建议字段：

```json
{
  "schema_version": 1,
  "session_id": "20261202-001",
  "name": "xiangqi-refactor",
  "project_id": "aipa-<project-id>",
  "created_at": "2026-12-02T00:00:00Z",
  "updated_at": "2026-12-02T00:00:00Z",
  "next_turn": 2,
  "status": "active"
}
```

### 6.3 manifest.json

至少包含：

- schema_version、protocol、project_id、session_id、turn_id。
- bundle_kind（initial_context / read_response）。
- generated_at、status。
- files 数组：相对路径、用途、字节数、SHA-256、是否建议上传。
- source_request_id（若来自读取请求）。
- limits：本次实际生效的字节上限和分块上限。

禁止存储 API key、Cookie、浏览器令牌或其他凭据。

## 7. 性能优化设计

性能目标必须以可重复 benchmark 验证，不以“理论上更快”作为验收。

### 7.1 总体原则

1. **一次读取，多处复用**：文件内容、SHA-256、行数、换行信息和 range 提取必须来自同一个不可变 FileSnapshot。
2. **按需扫描**：`exchange status/list/history/show` 不触发项目全量扫描。
3. **幂等请求先检查**：先计算请求原文哈希并查询 RequestStore；相同 request_id + 相同请求内容且已有成功结果时直接复用，不重新打开项目文件。
4. **只生成需要的材料**：不为每次 status/validate 重新构建 Context Bundle。
5. **输出原子发布**：新包先在 staging 生成并验证，再切换 current。
6. **所有缓存都有明确失效条件**：缓存不能绕过文件权限、索引资格和哈希验证。

### 7.2 文件读取性能

建议配置新增或明确以下项目：

```toml
[reader]
# 现有设置保留
max_file_bytes = 1048576
max_output_bytes = 50000
max_chunk_bytes = 40000
max_files = 100
max_ranges = 50
max_total_lines = 20000
max_request_bytes = 262144

# M3.1 新增/明确
max_total_read_bytes = 16777216
workers = 2
```

含义：

- `max_total_read_bytes`：一次请求实际读取文件快照的总字节硬上限，防止 100 个文件各接近单文件上限时形成过大内存峰值。
- `workers`：文件读取工作线程数；合法范围建议 1–4，默认 2。用户可根据 SSD/HDD 和 CPU 调整。
- CLI 参数只能进一步收紧本地限制，不能提高配置文件的安全上限。

建议预算有效值：

```text
effective_output_budget = min(request_budget, local_max_output_bytes)
effective_file_limit     = local_max_file_bytes
effective_total_read     = local_max_total_read_bytes
```

预检查优先使用 ProjectIndex 的文件大小估算总量；实际 open/fstat 后再次检查真实文件大小。索引估算只是快速拒绝，不是安全依据。

### 7.3 有界并发

- 使用固定大小 worker pool，不为每个文件创建一个线程。
- 每个 worker 独立使用项目根目录 dirfd 和逐级 `openat(O_NOFOLLOW)`。
- 先做请求级预验证和预算预检查，再调度文件任务。
- 实际读取期间由线程安全的总字节预算器记账；发现实际大小超过预算时停止后续任务，最终不发布不完整的成功包。
- 并发结果按请求原始顺序汇总，不能按线程完成顺序输出。
- `workers=1` 必须始终可用，作为调试和低速存储设备的安全模式。
- 不允许线程数随文件数量线性增长。

### 7.4 缓存策略

**允许的缓存：**

- 解析后的 workspace/session 元数据，按 manifest 修改时间或显式刷新失效。
- 同一命令生命周期中的 ProjectIndex 快照。
- 已成功请求的 request_id + request hash → response location 映射。
- 已生成交接包的 manifest 和校验信息。

**禁止的安全捷径：**

- 不能仅凭 mtime/size 相同就跳过当前文件读取并声称当前内容 SHA-256 已验证。
- 不能用旧 ProjectIndex 代替实际 open/fstat 和敏感路径检查。
- 不能缓存“允许读取”状态而不重新检查当前配置和路径安全。
- 不能为追求速度而去掉 `O_NOFOLLOW`、文件类型检查或读取前后状态检查。

幂等缓存只复用已经完成并持久化的同一请求结果；用户显式 `--rerun` 时必须重新获取文件快照，并创建新的 attempt 记录。

### 7.5 降低内存和复制开销

- 先校验请求文件大小，再解析 JSON；请求上限保持有限（默认 256 KiB）。
- 对数组和输出缓冲区按预估大小 reserve，减少重复分配。
- 文件读取仍以单一不可变快照为安全基础；总快照内存由 `max_total_read_bytes` 限制。
- Markdown 响应按 chunk 写入 staging 文件，不在内存中保留完整 bundle 的多份字符串副本。
- manifest 只保存相对路径、哈希、尺寸和元数据，不复制源码正文。
- 交接包文件只复制一次；如现有服务支持目标目录参数，优先直接写入 staging，避免先写旧目录再二次复制。
- 不采用硬链接作为用户可编辑交接文件的默认方式，避免修改上传文件反向改变审计原件。

### 7.6 扫描优化边界

- `exchange status`、`exchange history`、`exchange show` 只读取小型索引和 manifest。
- `exchange prepare` 才调用 ProjectIndex/Scanner；若现有索引可验证为当前版本则复用，否则按明确策略刷新。
- M3.1 不实现复杂的文件系统 watcher，也不依赖常驻后台进程。
- 增量扫描可作为后续版本候选，必须先有 benchmark 证明全量扫描是实际瓶颈。

## 8. 安全、完整性与并发

### 8.1 目录安全

- `.aipa/chat-exchange` 及其子目录应限制为普通目录，拒绝不可信符号链接替代关键目录。
- 创建文件时使用安全权限，建议文件 `0600`、目录 `0700`（受 umask 和平台能力约束）。
- 所有工作区内部路径使用相对路径和受控文件名。
- request_id/session_id 只接受受限 ASCII 字符集，不能作为任意路径片段。
- 不允许 AI 请求读取 `.aipa/` 管理文件、凭据文件、ignore 文件或项目外路径。

### 8.2 原子写入

- JSON/Markdown 文件先写同目录临时文件，flush/fsync 策略由可靠性配置定义，再 rename 发布。
- 多文件交接包使用 staging 目录整体发布。
- 进程异常退出后，旧 current 仍然有效；下次启动识别并清理过期 staging，但不能自动清理用户 pending 请求。

### 8.3 多进程锁

- 对同一 workspace 修改 `active-session.json`、session 索引或 `to-ai/current` 时，需要进程间锁。
- 锁必须有超时和 stale lock 处理策略，不可永久死锁。
- 只读的 history/show 可以不持有全局写锁。
- 一个 session 同一时间只允许一个 execute；不同 session 可并行，但总 worker 数仍受本地限制。

### 8.4 数据保留

- 默认不删除 session、processed 请求和历史交接包。
- 可提供显式 `aipa exchange prune` 作为后续可选命令，必须 dry-run 默认、显示将删除对象并要求用户确认；不纳入 M3.1 必需范围。

## 9. 错误处理

新增错误代码建议：

| 错误代码 | 含义 |
|---|---|
| `EXCHANGE_NOT_INITIALIZED` | 工作区未初始化 |
| `SESSION_NOT_FOUND` | 会话不存在 |
| `SESSION_ID_INVALID` | 会话 ID 非法 |
| `PENDING_REQUEST_AMBIGUOUS` | 有多个待处理请求，无法自动选择 |
| `PENDING_REQUEST_NOT_FOUND` | 待处理请求不存在 |
| `EXCHANGE_LOCKED` | 工作区/会话正在被其他进程修改 |
| `EXCHANGE_PUBLISH_FAILED` | 交接包原子发布失败 |
| `EXCHANGE_MANIFEST_INVALID` | 交接包 manifest 损坏 |
| `EXCHANGE_PACKAGE_TOO_LARGE` | 交接包超出本地限制 |
| `EXCHANGE_SCHEMA_UNSUPPORTED` | 不支持的工作区 schema 版本 |
| `TOTAL_READ_BUDGET_EXCEEDED` | 本次快照读取量超过总预算 |
| `WORKER_COUNT_INVALID` | 并发配置超出允许范围 |

已有 M3 错误代码继续沿用，不创建同义重复错误。

## 10. 配置兼容

旧配置必须可以直接打开。新增配置采用默认值，不要求用户手动迁移。

```toml
[exchange]
enabled = true
root = ".aipa/chat-exchange"
keep_history = true
max_sessions = 100
max_bundle_bytes = 200000

[reader]
max_total_read_bytes = 16777216
workers = 2
```

实现时必须先核对 M3 实际 `aipa.toml` schema，若已有同名字段则复用，不得重复定义。`exchange.root` 必须限制在项目管理目录允许范围内；M3.1 初期建议只支持项目内相对路径。

## 11. 模块设计

新增模块建议：

```text
include/aipa/
  exchange/
    exchange_workspace.hpp
    exchange_session.hpp
    exchange_service.hpp
    exchange_manifest.hpp
    exchange_package_builder.hpp
    exchange_store.hpp
    exchange_lock.hpp
  performance/
    bounded_executor.hpp
    read_budget.hpp
    benchmark_metrics.hpp

src/
  exchange/
    exchange_workspace.cpp
    exchange_session.cpp
    exchange_service.cpp
    exchange_manifest.cpp
    exchange_package_builder.cpp
    exchange_store.cpp
    exchange_lock.cpp
  performance/
    bounded_executor.cpp
    read_budget.cpp
```

职责：

- `ExchangeWorkspace`：工作区初始化、路径与索引。
- `ExchangeSession`：会话创建、选择、状态与历史。
- `ExchangeService`：将现有 M3 服务组合为用户交互流程。
- `ExchangePackageBuilder`：从 Context Bundle 或 Read Response 构建 `to-ai/current`。
- `ExchangeManifest`：文件元数据、哈希与交接包一致性。
- `ExchangeStore`：工作区和 session 的 JSON 持久化。
- `ExchangeLock`：跨进程写锁。
- `BoundedExecutor`：固定线程数任务调度。
- `ReadBudget`：请求级实际读取字节总预算。

**架构约束：** Exchange 层只能调用 M2/M3 的既有服务，不得复制 Scanner、ProtocolParser、SafeFileReader、SHA-256 或 ResponseBuilder 的实现。

## 12. 性能基准与目标

### 12.1 基准场景

至少提供三类固定测试数据集：

1. 小型项目：1,000 个文件、总量约 20 MiB。
2. 中型项目：10,000 个文件、总量约 250 MiB。
3. 大型项目：50,000 个文件、总量约 1 GiB。

文件数和总量由 benchmark fixture 生成，实际字节以工具报告为准。

### 12.2 必须记录的指标

- wall-clock time（总耗时）。
- peak RSS（峰值常驻内存）。
- files enumerated / files opened。
- bytes read / bytes written。
- SHA-256 计算耗时。
- worker count。
- cache hit / miss（仅对真实存在的缓存计数）。
- bundle file count 和总字节数。

### 12.3 性能验收方向

- `exchange status/list/history/show` 不扫描项目源目录，耗时随 session/manifest 元数据量增长，而不随项目文件总数增长。
- 同一 request_id + 相同 request hash 的重复 execute 不重新读取项目源码。
- 一次 execute 中，每个文件最多读取一次快照；哈希和代码范围从同一快照产生。
- 多文件读取线程数始终不超过配置值。
- `workers=1` 和 `workers=2/4` 的输出内容、manifest 文件排序和 SHA-256 必须一致。
- 峰值内存受 `max_total_read_bytes` 和 chunk 缓冲区限制，不随项目总规模无界增长。
- 性能报告必须提供优化前后对比；如果并发在 HDD 或小请求场景没有收益，应保留 `workers=1` 并如实报告，不强行宣称加速。

初步性能目标（需要在实际 Manjaro 机器上建立基线后确认）：

- 状态/历史命令不触发全量项目扫描。
- 重复请求路径只进行 request store/manifest 校验，不重新读取目标源码。
- 并发读取在中大型、多文件工作负载中应优于单线程；不能以牺牲确定性和安全检查为代价。

## 13. 测试与验收

### 13.1 Workspace 测试

- 初始化、重复初始化、损坏 workspace.json。
- 新建 session、切换 session、列出 session。
- active session 缺失或指向不存在 session。
- 非法 session_id、路径穿越、符号链接目录。
- 两个进程同时创建 session / 发布 current。
- staging 发布失败后旧 current 保持完整。
- 历史交接包不可被后续生成覆盖。

### 13.2 Exchange 流程测试

- 首次 prepare 包含指令和项目概况。
- 用户放入 pending 的 Markdown request 可校验和执行。
- pending 中只有一个请求时可默认执行。
- pending 中多个请求时必须提示歧义。
- 成功执行后请求转入 processed，响应进入新的 to-ai/current。
- 请求执行失败时原请求保留在 pending 或被标注失败，不得丢失。
- to-ai/current 不存在过期文件或新旧混合文件。
- 老版 `aipa request` 和 `aipa context` 命令继续通过原有测试。

### 13.3 性能测试

- worker=1/2/4 的一致性。
- worker 上限和非法值测试。
- 总快照读取预算超限。
- 文件在索引后变大。
- 重复请求缓存命中，确认不打开源码。
- history/status 不触发 Scanner。
- 10k/50k 文件 fixture 的时间与 peak RSS 报告。
- chunk 边界、超长单行、UTF-8 多字节字符和 CRLF。

### 13.4 构建验证

- Release。
- Debug。
- AddressSanitizer + UndefinedBehaviorSanitizer。
- CTest。
- GCC 版本：项目当前支持版本和用户 Manjaro GCC 16.2.1。
- 独立解压 ZIP 后，从干净目录重新配置、编译、测试。

## 14. 分阶段实施

### M3.1-A：Exchange Workspace 基础

- workspace/session 数据结构。
- init/new/list/use/status。
- 安全目录创建、manifest、锁。

### M3.1-B：统一交接包

- prepare 首次上下文包。
- pending 请求导入、validate、execute。
- 响应进入 to-ai/current。
- current 原子替换和 history 归档。

### M3.1-C：性能优化

- 幂等结果快速路径。
- status/history 元数据快速路径。
- 总读取字节预算。
- 有界 worker pool。
- chunk 流式生成和内存复用。

### M3.1-D：基准、兼容与发布

- 性能 benchmark。
- M3 命令回归。
- ASan/UBSan。
- Manjaro GCC 16.2.1 实测。
- 发布说明、配置迁移说明和升级指南。

## 15. 发布验收标准

M3.1 只有满足以下条件才能标记完成：

1. 用户只需进入 `.aipa/chat-exchange/` 就能完成日常文件交接。
2. `to-ai/current/` 仅含本轮有效上传材料；历史轮次独立保留。
3. AI 请求从 `from-ai/pending/` 验证、执行，并归档到 `processed/`。
4. M3 原有 `aipa request`、`aipa context` 流程继续工作。
5. 失败的交接包生成不会破坏上一个 current。
6. 重复请求不重复读取项目源文件；显式 rerun 保留新的 attempt。
7. 多文件并发受限、输出顺序稳定、结果哈希稳定。
8. 实际读取量、输出量、文件数和并发数均受本地硬上限约束。
9. 无安全回归：路径穿越、符号链接、敏感文件、TOCTOU、越界预算均有测试。
10. Release/Debug/ASan/UBSan 和 CTest 通过，并提供实际 benchmark 报告。

## 16. 设计决策摘要

| 决策 | M3.1 结论 |
|---|---|
| 用户入口 | `.aipa/chat-exchange/` |
| 上传目录 | `sessions/<id>/to-ai/current/` |
| AI 请求目录 | `sessions/<id>/from-ai/pending/` |
| 历史策略 | 每个 session 保留 turn history |
| M3 原有目录 | 保留，作为内部记录和兼容层 |
| 协议 | 延续 AIPA/1，不改变 read 请求 schema |
| 执行实现 | 复用 M3 服务层，不复制业务逻辑 |
| 文件缓存 | 不允许仅凭 mtime/size 跳过当前内容哈希 |
| 并发 | 固定大小 worker pool，默认 2，范围 1–4 |
| 总读取硬上限 | 默认 16 MiB，可由本地配置收紧/调整 |
| 输出发布 | staging + 原子 rename |
| 数据库 | 不引入 |
| 自动网络交互 | 不实现 |
| 写文件/应用 patch | 留给 M4 |

---

**下一步实施原则：** 编码前必须以实际 M3 源码为基线检查目录结构、CLI parser、配置 schema、RequestStore 和 ContextBuilder 接口。不得根据本设计文档臆造已有类名或文件路径；必要时先补齐适配层，再实现 ExchangeService。
