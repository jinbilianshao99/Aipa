# AIPA 本地文件操作与 AI 协同指南 / Local Filesystem Operations & AI Collaboration Guide

**适用版本 / Version:** AIPA `0.2.7-M4.7`  
**适用平台 / Platform:** Linux x86_64 (Manjaro / Ubuntu / Debian and compatible distributions)

---

## 1. AIPA 能做什么 / What AIPA Can Do

### 中文

AIPA 是运行在本地项目目录中的文件操作与 AI 协作工具。AI 模型仍在 ChatGPT、Gemini、Claude 等网页聊天中运行；你通过 `/go`、`/back` 把任务、项目上下文和 AI 回复在网页与终端之间传递。AIPA 真正执行本地读取和经过批准的写入。

| 本地操作 | AI 协同操作 | 人工终端操作 |
|---|---|---|
| 浏览目录 | AI 根据项目清单选择文件 | `aipa fs ls [目录]` |
| 读取文件 | `aipa-request` | `aipa fs read <文件>` |
| 创建目录（支持多级） | `aipa-patch` 的 `create_directory` | `aipa fs mkdir <目录>` |
| 创建文件 | `aipa-patch` 的 `create_file` | `aipa fs create <文件>` |
| 完整写入/覆盖文件 | `aipa-patch` 的 `write_file` | `aipa fs write <文件>` |
| 局部修改文件 | `replace` / `insert_after` | 由 AI 生成补丁后人工审批 |

AIPA 不会把 AI 返回的 shell 命令直接交给终端执行；AI 通过受限协议提出文件操作，AIPA 对路径、文件状态、哈希和操作数量进行校验。所有项目写入都经过 Diff 预览和人工批准。

### English

AIPA is a local project filesystem and AI-collaboration tool. The model still runs in a browser-based chat such as ChatGPT, Gemini, or Claude. You relay goals, project context, and AI responses between the browser and terminal with `/go` and `/back`. AIPA performs the local reads and approved writes.

| Local operation | AI-assisted operation | Human CLI operation |
|---|---|---|
| Browse directories | AI selects files from the project inventory | `aipa fs ls [directory]` |
| Read files | `aipa-request` | `aipa fs read <file>` |
| Create directories (including nested paths) | `create_directory` in `aipa-patch` | `aipa fs mkdir <directory>` |
| Create files | `create_file` in `aipa-patch` | `aipa fs create <file>` |
| Write/replace complete file content | `write_file` in `aipa-patch` | `aipa fs write <file>` |
| Edit selected file regions | `replace` / `insert_after` | Review and approve an AI-generated patch |

AIPA never pipes AI-generated shell commands into the terminal. The AI proposes filesystem actions through a constrained protocol; AIPA validates paths, file state, hashes, and operation limits. Every project write is previewed as a diff and requires human approval.

---

## 2. 编译和启动 / Build and Start

### 中文

在项目根目录中编译：

```bash
cmake --preset release
cmake --build --preset release --parallel "$(nproc)"
ctest --preset release --output-on-failure
```

开发期间可直接使用构建产物：

```bash
./build-release/src/aipa --version
./build-release/src/aipa --help
```

安装到系统：

```bash
sudo cmake --install build-release
rehash
```

### English

Build from the project root:

```bash
cmake --preset release
cmake --build --preset release --parallel "$(nproc)"
ctest --preset release --output-on-failure
```

During development, invoke the build-tree executable directly:

```bash
./build-release/src/aipa --version
./build-release/src/aipa --help
```

Install system-wide:

```bash
sudo cmake --install build-release
rehash
```

---

## 3. 直接操作本地文件 / Work with Local Files Directly

> 以下命令都应在已初始化的 AIPA 项目内执行，或通过 `--root <项目目录>` 指定项目。路径始终相对于项目根目录。
>
> Run these commands inside an initialized AIPA project, or pass `--root <project-directory>`. Paths are always relative to the project root.

### 3.1 浏览目录 / List a Directory

```bash
# 项目根目录 / project root
aipa fs ls

# 指定目录 / selected directory
aipa fs ls src
```

列表会区分目录、普通文件和符号链接。隐藏目录、`.aipa` 和 `.git` 不会展示；符号链接不会被跟随。

The listing distinguishes directories, regular files, and symbolic links. Hidden entries, `.aipa`, and `.git` are omitted; symbolic links are never traversed.

### 3.2 读取文件 / Read a File

```bash
aipa fs read src/main.cpp
```

输出包括相对路径、SHA-256、字节数和带行号的内容。读取只针对当前索引中的 UTF-8 文本文件，并受 `reader.max_file_bytes` 限制。

The output includes the relative path, SHA-256, byte count, and line-numbered content. Reads are limited to indexed UTF-8 text files and bounded by `reader.max_file_bytes`.

### 3.3 创建多级目录 / Create Nested Directories

```bash
aipa fs mkdir src/generated/api/v1
```

默认交互模式会显示操作预览，并要求输入完整确认短语：

```text
APPLY <operation-id>
```

无交互脚本可显式传入 `--yes`：

```bash
aipa fs mkdir src/generated/api/v1 --yes
```

`mkdir` 可以创建路径中缺失的多个目录层级。新目录以父目录优先的顺序创建；发生中断时，AIPA 会尝试按子目录优先的顺序回滚本次新建的空目录。

Interactive mode displays a preview and requires the exact confirmation phrase shown by AIPA. Non-interactive scripts must explicitly pass `--yes`. `mkdir` creates all missing path components. Directories are created parent-first and rolled back child-first if the transaction is interrupted, provided they remain empty.

### 3.4 创建文件 / Create a File

内容通过标准输入传入，结束输入使用 `Ctrl+D`：

```bash
cat <<'EOF' | aipa fs create src/generated/api/v1/client.hpp --yes
#pragma once

class ApiClient {
public:
    void connect();
};
EOF
```

上面的 heredoc 通过管道输入，因此需要显式批准。脚本/管道中可明确批准：

```bash
printf '#pragma once\n' | aipa fs create include/generated.hpp --yes
```

目标文件必须不存在。AIPA 不会覆盖已存在文件；如需写入现有文件，使用 `fs write`。

Content is read from standard input; press `Ctrl+D` to finish when typing interactively. The target must not already exist. AIPA will not overwrite an existing file with `fs create`; use `fs write` for an existing file. The heredoc example is a non-interactive pipe, so it explicitly includes `--yes`.

### 3.5 完整写入现有文件 / Replace a File's Complete Content

```bash
cat <<'EOF' | aipa fs write src/generated/api/v1/client.hpp --yes
#pragma once

class ApiClient {
public:
    bool connect();
};
EOF
```

`fs write` 仅允许写入当前索引中可读取的 UTF-8 文本文件。AIPA 使用当前 SHA-256 作为写入前置条件，保存旧文件备份，并通过事务式文件替换完成写入。

For an existing file, `fs write` requires the file to be an indexed UTF-8 text file. AIPA uses the current SHA-256 as a precondition, saves the old content as a backup, and commits through the transactional writer. The example uses `--yes` because the content arrives through a pipe; when entering content directly in a terminal, omit `--yes`, finish with `Ctrl+D`, and then confirm on the controlling terminal.

Non-interactive example:

```bash
printf 'new content\n' | aipa fs write README.md --yes
```

`--yes` 会跳过终端确认，只应在你已经检查过将要写入的内容时使用。交互模式建议省略该选项。

`--yes` bypasses the interactive confirmation prompt. Use it only when the content has already been reviewed. Omit it for normal interactive work.

---

## 4. 让 AI 协同操作本地项目 / Let AI Collaborate on the Local Project

### 4.1 标准协作循环 / Standard Collaboration Loop

```text
/go <你要完成的任务 / task goal>
        |
        v
将剪贴板内容粘贴到网页 AI / Paste into web AI
        |
        v
AI 返回 aipa-request 或 aipa-patch / AI returns a protocol block
        |
        v
复制完整 AI 回复 / Copy the complete AI reply
        |
        v
/back
        |
        +--> aipa-request: AIPA 本地读取并返回文件内容 / AIPA reads files locally
        |
        +--> aipa-patch: AIPA 校验并展示 Diff / AIPA validates and previews Diff
        |
        v
/approve -> 检查 Diff -> 输入 APPLY <patch-id>
/approve -> review Diff -> enter APPLY <patch-id>
        |
        v
AIPA 写入本地文件并保存备份 / AIPA writes files and saves backups
```

### 4.2 让 AI 读取文件 / Ask AI to Read Files

告诉 AI 先检查相关文件。AI 应返回一个 `aipa-request`，例如：

Ask AI to inspect specific project files first. It should return one `aipa-request` block, for example:

````markdown
```aipa-request
{
  "protocol": "AIPA/1",
  "kind": "read",
  "request_id": "read-auth-001",
  "project_id": "<project-id-from-AIPA-context>",
  "files": [
    {
      "path": "src/auth.cpp",
      "ranges": [
        {"start_line": 1, "end_line": 160}
      ]
    }
  ]
}
```
````

复制 AI 回复后执行 `/back`。AIPA 会校验项目 ID、路径、文件索引、行范围和读取预算，然后本地读取；AI 不会凭空获得未被提供的源代码。

Copy the response and run `/back`. AIPA validates project identity, paths, file inventory, line ranges, and read budgets before reading locally. The AI does not gain implicit access to source code that AIPA has not returned.

### 4.3 让 AI 创建目录和新文件 / Ask AI to Create Directories and Files

例如让 AI 在 `src/modules/network/v2/` 下创建目录和接口文件。AI 可以在同一个 `aipa-patch` 中先声明目录，再创建该目录中的文件：

For example, ask AI to create a module directory and its interface file. A single `aipa-patch` can create the directory tree first and then create a file inside it:

````markdown
```aipa-patch
{
  "protocol": "AIPA/1",
  "kind": "patch",
  "patch_id": "network-v2-skeleton-001",
  "project_id": "<project-id-from-AIPA-context>",
  "summary": "Create the network v2 module skeleton",
  "operations": [
    {
      "op": "create_directory",
      "path": "src/modules/network/v2",
      "expected_absent": true
    },
    {
      "op": "create_file",
      "path": "src/modules/network/v2/client.hpp",
      "expected_absent": true,
      "content": "#pragma once\n\nnamespace network::v2 {\nclass Client {};\n}\n"
    }
  ]
}
```
````

`create_directory` 会递归创建缺失的父级目录；`create_file` 可以使用同一补丁中刚创建的目录。整组操作共享一个事务和一次审批，不要求你手工逐级 `mkdir`。

`create_directory` creates all missing parent components; `create_file` can target a directory created by the same patch. The complete operation set shares one transaction and one approval, so you do not need to create each folder manually.

### 4.4 让 AI 修改已有文件 / Ask AI to Modify Existing Files

对局部变更，优先使用 `replace` 或 `insert_after`，它们要求完整文件 SHA-256，并校验目标文本或锚点唯一存在。对需要重写整个文件的情况，可以使用 `write_file`：

For focused edits, prefer `replace` or `insert_after`. Both require the current full-file SHA-256 and verify that the target text or anchor is unique. For a complete file rewrite, use `write_file`:

````markdown
```aipa-patch
{
  "protocol": "AIPA/1",
  "kind": "patch",
  "patch_id": "rewrite-config-001",
  "project_id": "<project-id-from-AIPA-context>",
  "summary": "Rewrite the configuration helper",
  "operations": [
    {
      "op": "write_file",
      "path": "src/config.cpp",
      "expected_sha256": "<exact-current-sha256-from-AIPA-read-response>",
      "content": "// complete new file content goes here\n"
    }
  ]
}
```
````

`write_file` 不是无条件覆盖：如果你或其他程序在预览后修改了文件，SHA-256 不匹配，AIPA 会拒绝应用补丁。旧内容会保存在 `.aipa/backups/<patch-id>/`。

`write_file` is not an unconditional overwrite. If you or another process changes the file after the proposal was prepared, the SHA-256 precondition fails and AIPA rejects the patch. Previous content is stored under `.aipa/backups/<patch-id>/`.

### 4.5 审批和验证 / Approval and Verification

```text
/back
/approve
# 检查 Diff 后输入 AIPA 显示的完整确认短语
# Review the diff, then enter the exact confirmation phrase shown by AIPA
```

AIPA 应报告成功的 Patch ID、改变的条目数和备份目录。之后让 AI 根据 AIPA 返回的结果继续工作，并由你执行构建和测试。AI 不得仅凭自己生成了补丁就宣称修改已成功。

AIPA reports the Patch ID, changed entry count, and backup directory on success. Continue by giving that result back to the AI, then run the required build and tests yourself. The AI must not claim that a patch was applied merely because it generated a proposal.

---

## 5. 安全边界 / Safety Boundaries

### 中文

- 所有操作路径均为项目相对路径；拒绝绝对路径和 `..` 路径穿越。
- 不跟随符号链接，使用 `openat()`、`O_NOFOLLOW` 和目录文件描述符逐级访问。
- `.aipa`、`.git`、隐藏路径、`aipa.toml`、敏感文件和扫描排除项不可通过补丁写入。
- 读取只针对索引中的 UTF-8 文本文件，受单文件、总读取和输出预算限制。
- `write_file` 必须匹配当前 SHA-256；`replace` / `insert_after` 还要匹配唯一目标内容。
- 创建目录、创建文件、完整写入和局部编辑都经过同一个事务补丁服务。
- 对已有文件创建备份；事务日志使用新版本格式，仍可读取旧版本文件事务日志。
- 失败或中断时自动尝试回滚。若目标被外部程序修改、目录非空或回滚无法安全完成，会保留恢复信息并要求人工检查。
- 不提供文件删除、重命名、复制、符号链接创建、项目外写入或任意 shell/脚本执行。
- AI 不会直接控制鼠标、键盘或浏览器，也不会通过模型 API 直接连接本地 AIPA。

### English

- All operation paths are project-relative. Absolute paths and `..` traversal are rejected.
- Symbolic links are not followed. Path components are accessed with `openat()`, `O_NOFOLLOW`, and directory file descriptors.
- `.aipa`, `.git`, hidden paths, `aipa.toml`, sensitive files, and scanner-excluded targets cannot be modified through patches.
- Reads are limited to indexed UTF-8 text files and are bounded by per-file, total-read, and output budgets.
- `write_file` requires the current SHA-256; `replace` / `insert_after` also require a unique exact target.
- Directory creation, file creation, full-file writes, and focused edits use the same transactional patch service.
- Existing files are backed up. The transaction journal has a new format while retaining support for older file-only transaction journals.
- On failure or interruption, AIPA attempts rollback. If an external process changed a target, a directory is no longer empty, or safe rollback cannot be guaranteed, recovery information is retained for human inspection.
- File deletion, rename, copy, symbolic-link creation, project-external writes, and arbitrary shell/script execution are not supported.
- The AI does not directly control the mouse, keyboard, or browser, and no model API directly connects to local AIPA.

---

## 6. 故障排查 / Troubleshooting

| 问题 / Problem | 处理方法 / Resolution |
|---|---|
| `PROJECT_NOT_FOUND` | 在项目内运行，或通过 `--root <project>` 指定项目。 / Run inside the project or specify `--root`. |
| `FILE_NOT_FOUND` | 检查相对路径；运行 `aipa scan --full` 刷新索引。 / Check the relative path and refresh with `aipa scan --full`. |
| `FILE_EXCLUDED` | 目标可能是二进制、隐藏、敏感或扫描排除文件。 / The target may be binary, hidden, sensitive, or scanner-excluded. |
| `HASH_MISMATCH` | 文件在 AI 读取或补丁预览后发生变化；重新读取并生成新补丁。 / Re-read the file and request a fresh patch. |
| `SYMLINK_NOT_ALLOWED` | 移除或改用真实目录/文件，不要让 AIPA 跟随符号链接。 / Use a real path; AIPA intentionally refuses symlink traversal. |
| `CONFIRMATION_REQUIRED` | 在终端按要求确认，或在已人工检查内容后显式使用 `--yes`。 / Confirm interactively or explicitly pass `--yes` after reviewing the content. |
| `TRANSACTION_RECOVERY_REQUIRED` | 停止继续写入，先运行 `aipa patch recover` 并按提示检查。 / Stop further writes, run `aipa patch recover`, and inspect the reported target. |
| AI 返回普通文本而非协议块 | 明确要求它只返回一个 `aipa-request` 或 `aipa-patch`，不要让它伪造成功结果。 / Ask for exactly one protocol block and never accept an AI claim as proof of success. |

---

## 7. 当前限制和后续方向 / Current Limits and Future Work

### 中文

M4.7 重点提供本地项目内的文本文件与目录协作能力。当前仍不支持二进制文件写入、文件删除/重命名/复制、目录移动、外部项目写入、任意命令执行和无人值守 AI 自动批准。后续可在保持同一安全边界的前提下增加目录树差异视图、补丁撤销向导、批量只读搜索，以及 M5 Qt GUI。

### English

M4.7 focuses on collaborative operations over project-local directories and text files. Binary writes, delete/rename/copy, directory moves, external-project writes, arbitrary command execution, and unattended AI approval remain unsupported. Future work may add directory-tree diffs, guided patch undo, batch read-only search, and the M5 Qt GUI while preserving the same safety boundary.
