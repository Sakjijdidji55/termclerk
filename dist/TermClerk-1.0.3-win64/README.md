# TermClerk

终端 Coding Agent（Cpp）。默认 DeepSeek（含 thinking），兼容 OpenAI API。

```
╭────────────╮
│ > TermClerk │
╰────────────╯
```

## 快速开始（Windows）

### 分发安装包（推荐）

本机打一次包：

```bat
scripts\pack_installer.bat
```

产出（发给用户的就是这一个文件）：

- `dist\TermClerk-1.0.3-Setup.exe` — Inno 安装向导（可选加入 PATH、开始菜单、卸载）
- `dist\TermClerk-1.0.3-win64.zip` — 便携包（备用）

用户双击 **Setup.exe** → 选目录 → 勾选「加入用户 PATH」与「桌面快捷方式」→ 新开终端运行 `termclerk`。

桌面快捷方式使用 Logo 图标，点开后会打开终端（优先 Windows Terminal）并启动 TermClerk。运行中可用：

```
/cd                 查看当前工作区
/cd D:\my\project   切换工作区根路径
/workspace ~\code   同上（~ = 用户主目录）
```

需已安装 [Inno Setup 6+](https://jrsoftware.org/isinfo.php)（`winget install JRSoftware.InnoSetup`）。脚本会自动从常见路径/注册表找 `ISCC.exe`。

### 开发者本机构建

```bat
scripts\build_install.bat
set DEEPSEEK_API_KEY=sk-...
cd your\project
termclerk
```

或在 REPL 内 `/settings` 配置。

## 命令

见 `/help`：`/new` `/chats` `/goal` `/compact` `/stop` `/settings` `/delete` `/restore` …

## 测评

```bat
termclerk --eval "写一个 hello.cpp 并编译运行"
termclerk --eval-long "实现一个小 HTTP server"
```

评测题见 `eval/`。

## 文档

- [架构](docs/ARCHITECTURE.md)
- [API](docs/API.md)
- [Tools](docs/TOOLS.md)
- [Memory](docs/MEMORY.md)
- [Settings](docs/SETTINGS.md)
- [Build](docs/BUILD.md)
