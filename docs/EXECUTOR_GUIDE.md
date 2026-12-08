# AIPA 0.3.0 执行器

AIPA 在本地项目中生成上下文、读取索引中的文本文件并预览补丁。模型适配器可以把 AIPA 作为子进程调用。AIPA 的执行器命令本身无需网络或模型服务。原有 `chat`、`exchange`、`request`、`fs` 和 `patch` 命令仍可使用。

## 在 Linux 或 WSL 2 中运行

下载与 Linux 环境架构匹配的 `aipa-0.3.0-linux-<arch>.tar.gz` 和对应的 `.sha256` 文件，在同一目录下运行：

```bash
sha256sum -c aipa-0.3.0-linux-x86_64.tar.gz.sha256
tar -xzf aipa-0.3.0-linux-x86_64.tar.gz
install -Dm755 aipa-0.3.0-linux-x86_64/bin/aipa "$HOME/.local/bin/aipa"
"$HOME/.local/bin/aipa" --version
```

归档中的静态可执行文件适用于 Linux 和 Windows 上的 WSL 2。Windows 用户可在 PowerShell 中运行 `wsl --list --verbose`，确认所选发行版使用 WSL 2，再通过 `wsl -d Ubuntu` 进入对应发行版（将 `Ubuntu` 换成实际名称）。如果归档下载到了 Windows，在 WSL 内用 `wslpath -u 'C:\Users\你的用户名\Downloads'` 获取下载目录。建议把项目及其 `.aipa` 数据保存在发行版内的 Linux 文件系统，例如 `~/projects`，以保留文件锁、权限和原子重命名语义。可在 WSL 中运行 `explorer.exe .` 从 Windows 访问当前目录。

从 PowerShell 调用 `wsl -d Ubuntu --exec /home/<linux-user>/.local/bin/aipa executor describe` 也可获取能力信息。涉及项目路径的参数使用 WSL 路径。命令行集成可全程使用 JSON 和 stdin，无需剪贴板；交互聊天还支持 `/send --stdout` 与 `/back --paste`。

如果 `aipa` 已加入 PATH，在项目中执行：

```bash
aipa init --no-exchange
aipa executor describe
aipa executor context
```

已有 `aipa.toml` 的项目可以直接调用执行器。

## 子进程契约

| 命令 | 输入 | 成功结果 |
| --- | --- | --- |
| `aipa executor describe` | 无，任何目录可调用 | 运行时版本、请求协议和支持的操作 |
| `aipa executor context [--preset overview\|source\|all-text]` | 无，默认 `overview` | `project_id`、`directory`、`manifest` 和 `instructions` |
| `aipa executor search` | stdin 上的 JSON 对象，例如 `{"query":"关键字"}` | 项目 ID、匹配的路径、行号和文本片段 |
| `aipa executor read` | stdin 上的一个 UTF-8 AIPA/1 `read` JSON 对象，写完后关闭 stdin | `request_id`、`status`、`directory` 和 `manifest` |
| `aipa executor preview` | stdin 上的一个 UTF-8 AIPA/1 `patch` JSON 对象，写完后关闭 stdin | `patch_id`、`PREVIEWED` 状态、`directory`、`manifest`、`diff` 和 `request` |

除 `describe` 外，命令都接受 `--root <project>`。适配器应传入明确的项目根目录；省略后，AIPA 从当前目录向上查找 `aipa.toml`。返回的产物路径相对于项目根目录，使用 `/`。上下文和读取命令会生成 `.aipa` 下的索引和构建产物，预览命令另保存补丁请求与 diff。输入上限遵循 `reader.max_request_bytes`，上下文、读取和补丁也分别受项目配置中的限制约束。

stdout 每次返回一行 JSON。成功时退出码为 `0`，`ok` 为 `true`，结果包含 `schema_version: 1` 与 `operation`。失败时退出码为 `1`，命令行用法错误退出码为 `2`，两者均返回 `ok: false` 和 `error.code`、`error.message`。例如：

```json
{"schema_version":1,"ok":false,"error":{"code":"PROJECT_ID_MISMATCH","message":"Request project_id does not match the current project"}}
```

`read` 的 `ok: true` 表示响应产物已生成或已存在。适配器应检查响应清单中的 `status`（`SUCCESS`、`PARTIAL` 或 `FAILED`）和文件结果。相同 `request_id` 与相同原始请求字节会复用之前的结果，此时外层状态为 `ALREADY_EXECUTED`。源文件变化后需要重新读取时，请使用新的 ID。补丁 ID 与原始请求同样绑定，重试应复用原始输入。

例如读取 `src/example.cpp` 的第 1 至 10 行，把项目 ID 替换为 `executor context` 返回的值，并将 JSON 保存为 `request.json`：

```json
{
  "protocol": "AIPA/1",
  "kind": "read",
  "request_id": "read-0001",
  "project_id": "<project_id>",
  "files": [{"path": "src/example.cpp", "ranges": [{"start_line": 1, "end_line": 10}]}]
}
```

```bash
aipa executor read < request.json
aipa executor preview < proposal.json
```

补丁 JSON 使用 `kind: "patch"`、`patch_id`、`project_id` 和 `operations`。支持的操作、SHA-256 前置条件及示例见[本地操作指南](LOCAL_OPERATIONS_GUIDE_ZH_EN.md)。人工审阅返回的 `diff` 后，可以在项目目录中把返回的 `request` 路径交给原有命令 `aipa patch apply <request>`。默认配置要求输入 `APPLY <patch_id>`，正式写入时会重新校验项目状态。

## 接入 Ollama 等本地模型

适配器先调用 `context`，按清单读取需要的文本，将用户任务和选定内容交给模型。对于模型返回的 AIPA/1 JSON，适配器可以按明确列出的操作调用 `read` 或 `preview`。读取结果可以交回模型，补丁预览交给用户。调用时使用参数数组和 stdin，避免把模型输出拼入 shell 命令。项目根目录、预设和每轮预算由调用方控制。模型服务的连接、对话和循环控制由适配器负责。

搜索使用区分大小写的逐行字面匹配，读取范围受项目读取限额约束。最多返回 100 条结果和约 48 KiB 的匹配内容，长行返回匹配附近的片段。`truncated` 表示结果达到上限，`files_skipped` 表示因文件类型、大小、读取预算或读取错误而跳过的文件数。每次搜索会刷新项目索引。
