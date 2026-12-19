# LiteText

> 面向中文写作的小型桌面文本编辑器（Windows / C++20 / Qt 6 + Scintilla）。
> 设计取舍只有一条主线：**宁可拒绝打开，也不悄悄改坏用户文件。**

---

## 目录

- [特性](#特性)
- [安全与数据保护约定](#安全与数据保护约定)
- [快速开始](#快速开始)
- [目录结构](#目录结构)
- [架构分层](#架构分层)
- [测试](#测试)
- [性能基准](#性能基准)
- [配置与数据文件](#配置与数据文件)
- [命令行参数](#命令行参数)
- [快捷键](#快捷键)
- [开发约定](#开发约定)
- [已知限制](#已知限制)

---

## 特性

**编辑**

- 多标签、可拖动排序、自动换行（仅显示，不改换行符）、每文档独立只读开关
- 字节级无损编辑：BOM 保留、LF / CRLF / CR / 混合换行原样往返、无末尾换行也不擅自补
- 完整的 UTF-8 + 中文 / 扩展 B / Emoji 处理（字素感知的光标列与选区度量）
- 大选区字符数与长行光标列采用分片快照、后台精确统计和缓存；统计期间显示「正在统计」，过期结果不会覆盖当前选区
- 中文输入法友好：预编辑期间不打断组合，不与 AI 补全抢占按键

**文本格式识别与语法高亮**

- 支持纯文本、JSON、YAML（含 `.yml`）、XML、Java、C / C++、JavaScript、TypeScript、Python、SQL、HTML、CSS、Markdown
- 默认自动识别：优先使用已知扩展名；未知扩展名或 `.txt` 文件再分析前 64 KiB 内容。编辑停顿 300 ms 后重新判定，不确定时保留纯文本
- 点击右下角语言按钮（如「自动 · JSON」）手动选择格式；手动选择优先于自动检测，选择「自动识别」可恢复检测，选择「纯文本」可关闭语法高亮
- 语言选择按文档独立保存，切换标签互不影响；未命名草稿恢复时保留手动选择，同一文件重新加载时也保留手动选择
- 通过 Lexilla 5.5.2 增量着色，适配浅色 / 深色主题；切换格式保留正文、选区、撤销历史和保存状态

**查找与替换**

- 查找栏 + 仅选区范围查找 / 替换
- 搜索范围 ≤ 256 KiB 时同步计数，更大范围转后台计数并显示「正在统计」状态
- 修改「替换为」文本框**不会触发全文重扫**，只刷新预览
- 同步搜索与后台计数共用 Scintilla 的 Unicode 大小写折叠规则，支持 `ß` 与 `ss` 等一对多折叠，替换区间始终使用原始 UTF-8 字节偏移
- 后台搜索只保留正在执行和最新待执行的请求，及时释放被替代的快照；扫描支持协作式取消，长关键字采用线性匹配
- 大范围替换由独立的 `ReplaceOrchestrator` 按 3 ms 预算分片执行，显式区分快照、规划、提交和回滚阶段；支持取消，按 Scintilla Tentative 机制回滚，不将半批修改留在重做栈中

**文件可靠性**

- 原子保存：同目录临时文件 → `FlushFileBuffers` → `ReplaceFileW`（失败回退 `MoveFileExW`）
- 正式保存与另存为按 256 KiB、3 ms 预算分片采集快照，后台原子写盘；采集期间发生编辑时重新采集，写盘期间的新编辑继续保留未保存标记
- 保存开始前及原子提交前双重比对磁盘元数据（含 100 ns 精度 `FILETIME`），检测目标被外部创建、修改或删除的冲突并提示，**不静默覆盖**
- 关闭标签或窗口会等待进行中的正式保存；保存失败保持文档打开，取消关闭后晚到的保存结果不会自动关闭窗口
- 打开前流式预检：文件大小、单行长度、BOM、换行风格、严格 UTF-8、二进制嗅探，可中途取消
- 外部修改监听：文件被其他程序改动时顶部横幅提示，可一键重新载入

**临时草稿**

- 无标题文档自动暂存，下次启动恢复；草稿按 256 KiB 分块、3 ms 预算收集快照，大小草稿均在后台落盘
- 跨窗口 / 跨进程互斥：草稿目录用独占句柄租约，多个实例不会互相抢写
- 关闭窗口前异步等待保存，可点击「取消关闭」；刷新请求默认 10 秒超时，等待超时保持窗口打开，保存失败时提示用户处理
- 超时或取消关闭不会强行中断已提交的磁盘写入；晚到的完成结果不会自动关闭窗口
- 保存为正式文件后在后台释放草稿所有权并清理；另存为草稿自身路径时保留该文件，并等待旧快照写完再继续保存

**AI（默认关闭）**

- OpenAI 兼容协议（`/v1/chat/completions`），可对接本地模型（默认 `http://127.0.0.1:1234/v1/chat/completions`）或任意兼容服务
- 选区命令：校对 / 改写 / 翻译 / 摘要 / 解释代码 / 生成正则，模板可自定义（支持 `{{selection}}`、`{{current_line}}`、`{{filename}}`、`{{cursor_context}}`）
- 行内灰字补全：`Ctrl+Space` 请求，`Tab` 接受，`Esc` 取消
- 侧栏对话、发送前请求预览、逐字段授权、按服务地址隔离的 API Key

**其他**

- 浅色 / 深色两套主题，工具栏与图标随主题重绘
- 便携模式（`--portable-dir`），配置与草稿跟随程序目录
- `IEditorView` / `IDocument` 抽象层，高层控件通过接口操作正文；`SCI_*` 调用封装在 `ui/editor` 适配层

---

## 安全与数据保护约定

这一节是项目的行为契约，改动相关代码前请先读完。

| 约定 | 行为 | 位置 |
|---|---|---|
| 非法 UTF-8 | 拒绝打开并给出首个非法字节偏移，**不做替换字符容错** | `FileIO::preflightCheck` |
| 二进制文件 | 按 NUL / 控制字符比例嗅探后拒绝打开 | 同上 |
| 文件大小上限 | 100,000,000 字节（十进制 100 MB） | `FileLimits::maxFileBytes` |
| 单行长度上限 | 1,000,000 字节 | `FileLimits::maxSingleLineBytes` |
| 保存时的外部修改 | 返回 `ExternallyModified`，由 UI 询问「重新载入 / 另存为 / 覆盖」 | `FileIO::atomicSave` |
| 目标是只读属性文件 | 返回 `ReadOnlyTarget`，不强行改属性覆盖 | `AtomicFileWriter` |
| 草稿目录所有权 | 只有持有实例锁的进程才能接管草稿；清单提交成功前不改动旧草稿 | `DraftStore::claimRecoverableSession` |
| AI API Key | DPAPI 加密存储，按规范化后的服务地址隔离，切换地址即失效 | `CredentialProtector` / `AiSettings` |
| AI 发送范围 | 只发送显式选中的文本或经授权的上下文窗口；行内补全的上下文需逐字段授权 | `AiRequestBuilder` |
| AI 回复落地 | 需用户确认才写入正文；过期 / 截断的回复禁止插入 | `AiProposalPane` |

> 一句话原则：任何「可能改变用户磁盘内容」的操作，都必须先让用户看见、或可撤销。

---

## 快速开始

### 环境要求

| 依赖 | 版本 | 说明 |
|---|---|---|
| Windows | 10 / 11 x64 | 当前仅支持 Windows（依赖 `ReplaceFileW`、`GetFileAttributesExW`、DPAPI、独占文件句柄等 Win32 能力） |
| C++ 编译器 | MSVC VS 2022（v143）或 MinGW 13.1 | 需 C++20，必须与 Qt 开发包的编译器匹配；MSVC 保留 `/utf-8 /permissive- /W4` |
| CMake | ≥ 3.24 | 配合 Ninja 使用 |
| Qt | 6.8.3 `msvc2022_64` 或 `mingw_64` | 组件：Core / Gui / Widgets / Network / Core5Compat / Test |
| Scintilla | 5.7.0 | 存放于 `third_party/scintilla` |
| Lexilla | 5.5.2 | 语法高亮词法模块，静态链接；可预置于 `third_party/lexilla`，缺失时由 CMake 下载固定版本并校验 SHA-256 |

`third_party/` 已被 `.gitignore` 排除。Qt 与 Scintilla 需自行准备，Lexilla 可预置以供离线构建：

```
third_party/
├── qt/
│   ├── 6.8.3/
│   │   ├── msvc2022_64/      # 使用 MSVC 时准备
│   │   └── mingw_64/         # 使用 MinGW 时准备
│   └── Tools/mingw1310_64/bin/  # 可选，也可用 -CompilerDir 指定编译器
├── scintilla/                 # 需包含 src/ 与 qt/ScintillaEditBase/
└── lexilla/                   # 可选；5.5.2 源码，含 version.txt / include / lexlib / lexers
```

未预置 Lexilla 时，首次 CMake 配置需要联网下载 [官方源码包](https://www.scintilla.org/lexilla552.zip)，源码放入构建目录。版本和下载校验值固定在 `cmake/lexilla.cmake`；本地预置版本不匹配时会停止配置。运行时无需额外的 Lexilla DLL，构建目录会包含 `Lexilla-LICENSE.txt`。

### 一键构建（推荐）

```powershell
# Release 构建 + windeployqt 部署（含 Schannel TLS 后端，HTTPS AI 接口必需）
.\build.ps1

# 构建并跑全量测试（CTest 使用 offscreen 平台）
.\build.ps1 -RunTests

# 本次已验证的 MinGW 构建，产物写入 build\Review
.\build.ps1 -Toolchain MinGW -OutSubDir Review -RunTests

# 构建并跑性能基准（需 LiteText.exe 与基准程序同目录）
.\build.ps1 -RunBench

# 清理重建 / 自定义输出子目录
.\build.ps1 -Clean -Config Release -OutSubDir custom
```

产物位于 `build\<Config>\`，主程序 `LiteText.exe`。

脚本根据 Qt 包自动选择 MSVC / MinGW，也可用 `-Toolchain` 指定。CMake / Ninja 优先从 PATH 查找，再尝试项目内 `third_party/test-tools/Scripts`；MSVC 环境脚本优先通过 `vswhere` 查找，再回退到标准安装路径。无需修改脚本中的路径，可用参数覆盖：

| 参数 | 用途 |
|---|---|
| `-QtDir` | Qt 开发包根目录，如 `C:\Qt\6.8.3\mingw_64` |
| `-CompilerDir` | MinGW 的 `bin` 目录 |
| `-Vcvars` | MSVC 的 `vcvars64.bat` 路径 |
| `-CMake` / `-Ninja` | 对应工具的完整可执行文件路径 |
| `-OutSubDir` | `build` 内的输出子目录；`-Clean` 只清理该子目录 |
| `-SkipDeploy` | 跳过运行时部署，运行时需由开发环境提供 Qt DLL 与插件 |

默认部署包含 Schannel TLS 后端、测试所需的 Qt Test DLL，以及 `qwindows` / `qoffscreen` 平台插件。运行时请保留 DLL 和插件目录，不能只复制 EXE；分发时同时保留 `Lexilla-LICENSE.txt`。

### 手动 CMake 构建

在已初始化 MSVC 环境、且 CMake / Ninja 均在 PATH 中的开发者命令提示符中执行：

```cmd
cmake -S . -B build/Release -G Ninja ^
      -DCMAKE_BUILD_TYPE=Release ^
      -DCMAKE_PREFIX_PATH="<path-to-Qt>/6.8.3/msvc2022_64"

cmake --build build/Release --parallel
```

若 `third_party/qt/6.8.3/msvc2022_64` 存在，`CMakeLists.txt` 会自动把它加入 `CMAKE_PREFIX_PATH`，此时可省略 `-DCMAKE_PREFIX_PATH`。

---

## 目录结构

```
LiteText/
├── CMakeLists.txt          # 分层库与三个可执行目标的构建定义
├── build.ps1               # Windows 一键构建 / 测试 / 基准
├── .clang-format           # 格式约定，未对历史代码全量重排
├── cmake/
│   ├── scintilla.cmake     # Scintilla 5.7.0 + ScintillaEditBase、共用 Unicode 折叠表
│   └── lexilla.cmake       # Lexilla 5.5.2 固定版本获取与所需词法模块静态库
├── include/litetext/
│   └── PluginApi.h         # 插件 ABI v1.0 二进制契约（仅声明，加载器未实现）
├── src/
│   ├── main.cpp            # 入口：QApplication、字体、便携模式、命令行
│   ├── LiteText.rc
│   ├── bootstrap/          # CliOptions（参数解析）、BenchHooks（基准钩子）
│   ├── core/               # L1：零 GUI 纯核心
│   │   ├── async/          #   SerialTaskQueue（QThread + QObject 串行任务队列）
│   │   ├── document/       #   IDocument / ISearchableDocument / IEditorView / EOL / 文件元数据
│   │   ├── io/             #   FileIO、AtomicFileWriter、Utf8Validator
│   │   ├── storage/        #   AppPaths、JsonConfigStore、AppSettings、DraftStore
│   │   ├── text/           #   LanguageDetector / TextLanguage、LiteralMatcher、AsyncMatchCounter
│   │   │                   #   ReplaceOrchestrator、DiffEngine、GraphemeUtils
│   │   └── platform/       #   ProcessMetrics、CredentialProtector（DPAPI）
│   ├── ai/                 # L2：AI 域（无 Widgets）
│   │   ├── AiTypes / AiSettings / AiTemplates / AiRequestBuilder
│   │   ├── provider/       #   IAiProvider、OpenAiCompatibleProvider
│   │   └── client/         #   AiService、AiRequestSession（SSE 流式与会话）
│   ├── app/                # L3：无界面控制器
│   │   ├── DocumentManager         # 打开 / 保存 / 关闭 / 外部修改 / 标签标题
│   │   ├── SaveController          # 正式保存的分片快照与后台原子写盘
│   │   ├── DraftSessionController  # 草稿调度、后台落盘、会话恢复
│   │   └── AiController            # AI 请求编排、权限、过期校验
│   └── ui/                 # L4：Qt Widgets + Scintilla
│       ├── MainWindow      # 装配各控制器，实现 IEditorHost
│       ├── editor/         # ScintillaDocument、ScintillaEditorView、SyntaxHighlighter
│       │                   # FileOpenQueue、GhostOverlayRenderer
│       ├── widgets/        # FindReplaceBar、StatusBarController、ExternalChangeBanner、QtUserInteraction
│       ├── ai/             # AiSidebar、AiChatPane、AiProposalPane
│       ├── dialogs/        # 偏好设置（分页）、AI 设置、请求预览、模板管理
│       ├── commands/       # CommandRegistry（菜单 / 工具栏 / 右键菜单的唯一真源）
│       ├── theme/          # ThemeManager、ThemePalette、DiffHtmlRenderer
│       └── icons/          # 代码绘制的矢量图标与 AppIcons
├── tests/
│   ├── TestMain.cpp        # 支持 --suite core|ai|integration|priority|language
│   ├── CoreUnitTests.h     # 核心逻辑与 IO
│   ├── AiUnitTests.h       # AI 域与协议
│   ├── IntegrationTests.h  # 含 E/A/D 编号的功能与回归
│   ├── PriorityRegressionTests.h  # Unicode 搜索、统计、异步保存与关闭保护
│   ├── LanguageTests.h     # 格式识别、真实高亮、手动切换与主题 / 草稿恢复
│   └── MockAiServer.*      # 本地 HTTP / SSE 模拟服务
└── bench/
    └── BenchMain.cpp       # P01–P09 性能基准与发布门禁
```

---

## 架构分层

```
LiteText.exe                       仅 bootstrap + main
      ↓
litetext_ui      (L4)  Qt6::Widgets + scintilla_qt + lexilla
      ↓
litetext_app     (L3)  无界面控制器  —— 零 Widgets / 零 Scintilla
      ↓
litetext_ai      (L2)  AI 域         —— 零 Widgets / 零 Scintilla
      ↓
litetext_core    (L1)  纯核心        —— Qt6::Core + Win32 + scintilla_unicode（纯 C++）
```

- **接口定义在低层，实现放在高层**：`IDocument` / `IEditorView` / `IEditorHost` / `IUserInteraction` 都在下层声明，Scintilla 与 QMessageBox 只出现在 `ui` 层。这使得 `app` 层以上的逻辑可在无窗口环境下测试。
- **命令单一真源**：菜单项、工具栏按钮、右键菜单、快捷键全部由 `CommandRegistry::registerCommand` 注册；`stableKey`（如 `file.save`）为未来的命令面板与插件保留。
- **控制器不持有控件**：`DocumentManager`、`DraftSessionController`、`AiController` 通过接口、回调及信号槽与 UI 协作。
- **语言状态属于文档**：`IDocument` 保存自动 / 手动选择和当前有效语言；`LanguageDetector` 在核心层识别有界样本，`SyntaxHighlighter` 在编辑器适配层应用词法模块与主题，状态栏只负责选择和显示。
- **保存请求与完成结果分开**：`DocumentManager` / `MainWindow` 保存入口返回 `true` 表示请求已开始受理，实际结果通过 `DocumentManager::saveFinished(docId, ok)` 通知。另存为等待旧草稿写完时会返回 `false` 并发出 `saveDeferred`，此时 `isSaving()` 仍为 `true`，调用方也需要等待完成信号。

改代码时请守住这条边界：**在 `ui` 层写业务逻辑 = 走错层**。

---

## 测试

测试基于 Qt Test，使用 `QApplication`。通过 CTest 执行时固定使用 `offscreen` 平台，并指定 Qt 开发包中的平台插件目录，不弹出测试窗口；大量用例使用 `QTemporaryDir` 做真实磁盘 IO。部署时同时复制 `qoffscreen` 插件，避免仅有 `windows` 插件时无法启动无窗口测试。

下列路径使用默认的 `build\Release`。若构建时指定 `-OutSubDir Review`，请将其替换为 `build\Review`。CMake / CTest 不在 PATH 时，也可使用工具的完整路径或直接运行 `build.ps1 -RunTests`。

```powershell
# 全量
.\build\Release\LiteText_tests.exe

# 按套件
.\build\Release\LiteText_tests.exe --suite core
.\build\Release\LiteText_tests.exe --suite ai
.\build\Release\LiteText_tests.exe --suite integration
.\build\Release\LiteText_tests.exe --suite priority
.\build\Release\LiteText_tests.exe --suite language

# 单个用例（其余参数透传给 Qt Test）
.\build\Release\LiteText_tests.exe --suite integration test_bulk_rollback_cannot_redo_partial_edit
.\build\Release\LiteText_tests.exe --suite language test_live_detection_and_multiline_comment_recolor_without_forced_full_scan

# 或经 ctest
ctest --test-dir build\Release --output-on-failure
```

| 套件 | 覆盖内容 |
|---|---|
| `core` | 原子写、预检、UTF-8 校验、EOL、草稿存储、匹配计数、字素、Diff、任务顺序与异常、队列销毁 |
| `ai` | 请求构建、模板、凭据隔离、SSE 解析、过期快照 |
| `integration` | 文件可靠性、AI 授权、草稿恢复与隔离、慢 IO 与超时、异步析构、大草稿、另存为顺序保护、替换状态机与回滚 |
| `priority` | Unicode 命中区间一致性、旧搜索快照释放、大选区统计、异步保存的新编辑 / 冲突 / 取消关闭 / 草稿路径竞争 |
| `language` | 扩展名与内容检测、各语言词法样式、手动覆盖、标签隔离、实时重判、多行注释重着色、主题、草稿恢复、大文件增量高亮 |

`language` 包含数据驱动用例，Qt Test 会逐行展开检测样本与词法样式样本；实际用例数以运行输出为准。

用例命名即回归点，例如 `test_bulk_rollback_cannot_redo_partial_edit`、`test_redirect_never_forwards_selection_or_credentials`。**修一个缺陷，就补一个这么命名的用例。**

---

## 性能基准

`LiteText_bench` 是一套带数值门禁的基准，任一门禁不达标即以非零码退出，可直接用于发布前检查。

```powershell
.\build.ps1 -RunBench
# 或
.\build\Release\LiteText_bench.exe

# 开发阶段快速验证（缩短空闲与循环等待）
.\build\Release\LiteText_bench.exe --quick
```

`P01` 会启动真实进程测量首次启动与热启动，因此 `LiteText.exe` 必须与基准程序在同一目录。只有外部确保了冷启动条件，才能用 `--cold-startup` 将首次结果标记为冷启动；该参数本身不清理系统缓存。

| 编号 | 项目 | 门禁 |
|---|---|---|
| P01 | 首次启动 / 热启动（3 次中位数）/ 空白工作集 | ≤ 600 ms / ≤ 250 ms / ≤ 80 MB |
| P02 | AI 流式期间打字延迟、停止延迟、无迟到写入 | 最大 ≤ 16 ms / 停止 ≤ 100 ms |
| P03 | 打开 10 MB / 100 MB（中位数）、100 MB 加载峰值工作集 | ≤ 200 ms / ≤ 1500 ms / ≤ 250 MB |
| P04 | 100 MB 后台任务下的 ASCII / 中文输入法打字、快速滚动、切标签、后台取消 | 各 ≤ 16 ms；取消 ≤ 200 ms |
| P05 | 100 MB 文件查找（头 / 中 / 尾 / 未命中）、1 万次替换、单步撤销 | 首部查找 ≤ 150 ms，并核对其余查找结果；替换 ≤ 1500 ms；撤销 ≤ 500 ms 且 SHA-256 一致 |
| P06 | 空闲 CPU、磁盘写入与网络连接 | CPU ≤ 1%；磁盘写入为 0、活动 TCP 连接为 0 |
| P07 | 内存回收、句柄稳定性（多轮循环） | 工作集净增及中期到末期增长均 ≤ 20 MB；句柄数 ≤ 初始值 + 20 |
| P08 | 100 万处异步计数、编辑替换文本不重扫、批量替换撤销 | 计数精确；替换文本编辑 ≤ 5 ms 且 0 次重扫；批量替换派发 ≤ 16 ms 且可撤销 |
| P09 | 100 MB 正式保存全过程的事件循环响应、落盘内容与保存点 | 请求派发与最大事件循环间隔均 ≤ 16 ms；SHA-256 一致且保存状态正确 |

当前实现已在 Windows x64 / Qt 6.8.3 / MinGW 13.1 / Release 下通过构建、全量 CTest 回归和 `offscreen` 平台 `--quick` 的 26/26 项门禁。最近一次本机快速验证：100 MB 打开约 320 ms、加载峰值工作集约 240.8 MB；100 MB 保存约 116 ms、最大事件循环间隔约 4.0 ms。语言专项测试中，10.8 MB 代码增量高亮约 121 ms、最大事件循环间隔约 2.8 ms。

高亮需要为正文分配样式缓冲，会增加内存占用。普通文件使用标准索引，超过 2 GiB 才选择宽索引；当前默认打开上限仍为 100 MB。MSVC 构建与完整发布验收未在本次验证；快速验证不等于完整验收。

> 基准值与机器强相关。换机器后请重新建立基线，不要为了「让它通过」而压低门禁数值。

---

## 配置与数据文件

| 文件 | 默认路径 | 便携模式路径 |
|---|---|---|
| 应用设置 | `<配置目录>\app_settings.json` | `<portable-dir>\config\app_settings.json` |
| AI 设置 | `<配置目录>\ai_settings.json` | `<portable-dir>\config\ai_settings.json` |
| AI 模板 | `<配置目录>\ai_templates.json` | `<portable-dir>\config\ai_templates.json` |
| 草稿目录 | `<本地数据目录>\temp_drafts\` | `<portable-dir>\data\temp_drafts\` |

路径统一由 `AppPaths` 给出：`<配置目录>` 为 `QStandardPaths::AppConfigLocation`，`<本地数据目录>` 为 `QStandardPaths::AppLocalDataLocation`。Qt 根据组织名、应用名和运行环境解析路径，沙箱或打包环境可能重定向目录，不固定拼接 `%APPDATA%`。

**草稿目录内容**

```
temp_drafts/
├── litetext_drafts.lock             # 目录级锁
├── litetext_inst_<instanceId>.lock  # 实例锁（独占句柄，进程退出即释放）
├── litetext_draft_session.json      # 清单（schemaVersion=2）：草稿列表、光标、活动标签、语言选择
└── draft_<id>.ltdraft              # 草稿正文（UTF-8 原始字节，与清单同目录）
```

仅在确认属于 LiteText v1 格式并成功提交新版清单后，才清理已迁移的 `session.json` 和旧 `.txt` 草稿；第三方 `session.json` 与其他活动实例的草稿不会被该迁移清理。删除草稿目录等于丢弃所有未保存内容，请先确认程序已退出。

草稿清单的 `language` 字段保存语言选择（如 `auto`、`json`、`java`）；旧清单缺失此字段时使用自动识别。已命名文件的手动语言选择保留在当前文档中，尚无跨启动的文件语言偏好记录。

`app_settings.json` 可手工编辑，主要字段：

| 字段 | 默认值 | 说明 |
|---|---|---|
| `defaultSaveDir` | 空（用户「文档」目录） | 无标题文档另存为的默认目录 |
| `defaultNewFileEol` | `CRLF` | 新建文件换行风格（`LF` / `CRLF` / `CR`） |
| `draftAutoSaveEnabled` | `true` | 是否启用草稿自动暂存 |
| `customDraftDir` | 空（默认草稿目录） | 自定义草稿目录 |
| `fontFamily` / `fontSizePt` | 系统默认 / 11 | 编辑器字体，字号范围 7–48 |
| `tabWidth` / `useSpacesForTab` | 4 / `true` | 缩进宽度 1–16 |
| `defaultWordWrap` / `showLineNumbers` / `highlightCurrentLine` | `false` / `true` / `true` | 编辑器显示选项 |
| `showToolbarLabels` | `false` | 工具栏是否显示文字 |
| `themeId` | `light` | `light` 或 `dark` |

---

## 命令行参数

| 参数 | 说明 |
|---|---|
| `LiteText.exe <文件> [文件...]` | 打开一个或多个文件；已打开的标签会被复用 |
| `--portable-dir <目录>` | 便携模式：配置与草稿存放在指定目录下 |
| `--screenshot <路径>` | 启动后截图到指定路径（自动化用，不加载持久配置） |
| `--bench-startup` | 启动耗时基准钩子（不加载持久配置） |
| `--bench-idle <秒>` | 空闲资源基准钩子，持续指定秒数（不加载持久配置） |

未识别的 `--xxx` 参数会被忽略；不带 `--` 前缀的实参一律按文件路径处理。

---

## 快捷键

| 操作 | 快捷键 |
|---|---|
| 新建 / 打开 / 保存 / 另存为 | `Ctrl+N` / `Ctrl+O` / `Ctrl+S` / `Ctrl+Shift+S` |
| 关闭标签 / 退出 | `Ctrl+W` / `Ctrl+Q` |
| 撤销 / 重做 | `Ctrl+Z` / `Ctrl+Y` |
| 剪切 / 复制 / 粘贴 / 全选 | `Ctrl+X` / `Ctrl+C` / `Ctrl+V` / `Ctrl+A` |
| 查找 / 替换 | `Ctrl+F` / `Ctrl+H` |
| 查找下一个 / 上一个 | `F3` / `Shift+F3` |
| 关闭查找栏 | `Esc`（焦点在查找栏内时） |
| 配置 | `Ctrl+,` |
| AI 行内补全（发起） | `Ctrl+Space`（可在 AI 设置中修改） |
| AI 行内补全（接受 / 取消） | `Tab` / `Esc` |

自动换行、只读模式、AI 侧栏、工具栏文字标签无默认快捷键，从「视图」菜单切换。

文本格式无默认快捷键，点击右下角语言按钮切换。

---

## 开发约定

1. **新增第三方依赖前先说明用途和现有能力的不足**。当前依赖为 Qt、Scintilla 和 Lexilla；Lexilla 提供 Scintilla 5 独立拆分的词法模块，版本与下载校验固定在 `cmake/lexilla.cmake`。
2. **`core` 层不出现 `QWidget` / `QMessageBox` / `SCI_*`，`app` 层不出现 `QWidget`**。这是分层可测试的前提。
3. **用户可见错误用中文，并说清「发生了什么 + 用户能做什么」**。错误判定走 `OpenError` / `SaveError` 枚举，不要用字符串比对。
4. **新增的磁盘写入路径必须走 `AtomicFileWriter`**，不要直接用 `QFile::write` 覆盖正式文件。
5. **新的串行后台任务优先复用 `SerialTaskQueue`**（`QThread` + `QObject` worker + 队列连接）。正式保存、草稿保存、后台计数和大范围字素统计已接入；`FileOpenQueue` 仍使用独立的 `std::thread`。工作任务持有独立资源，完成回调在队列对象所属线程执行。
6. **改动 `IDocument` / `IEditorView` / `PluginApi.h` 视为破坏性变更**，需同步更新所有实现与测试。
7. **源文件统一 UTF-8，MSVC 必须保留 `/utf-8`**，否则中文字面量会乱码；格式约定见根目录 `.clang-format`。
8. **不要提交 `third_party/` 与 `build/`**，已由 `.gitignore` 排除。

### 关键常量速查

| 常量 | 值 | 位置 |
|---|---|---|
| 同步 / 异步查找计数分界 | 256 KiB | `FindReplaceBar.cpp` `kSyncCountMaxBytes` |
| 异步计数 / 替换快照分片 | 512 KiB | `ReplaceOrchestrator.cpp` `kSnapshotChunkBytes` |
| 替换时间片预算 | 3 ms | `ReplaceOrchestrator.cpp` `kSliceBudgetMs` |
| 格式检测样本上限 / 编辑防抖 | 64 KiB / 300 ms | `LanguageDetector::kSampleBytes` / `ScintillaDocument` |
| 选区与光标列同步统计上限 | 各 64 KiB | `ScintillaDocument::selection` `syncLimit` |
| 正式保存快照切片 / 时间片预算 | 256 KiB / 3 ms | `SaveController::advanceSnapshot` |
| 草稿快照切片 / 时间片预算 | 256 KiB / 3 ms | `DraftSessionController.cpp` `kSnapshotSliceBytes` / `kSnapshotBudgetMs` |
| 草稿防抖 | 150 ms | `DraftSessionController.cpp` `kFastDebounceMs` |
| 草稿显式刷新默认超时 | 10 秒 | `DraftSessionController::requestFlush`；关闭窗口使用该默认值 |
| 预检流式块大小 | 2 MB | `FileIO::kStreamChunkSize` |
| 文件大小 / 单行上限 | 100 MB / 1 MB | `FileLimits` |
| 行内补全默认上下文 | 前 400 字 / 后 200 字 | `AiTypes.h` 中的 `AiSettings` |

---

## 已知限制

- **仅支持 Windows**：原子替换、DPAPI、文件锁、磁盘元数据精度均依赖 Win32。
- **自动格式识别采用启发式规则**：仅分析有界样本，无法保证识别所有片段或混合语言；可手动指定格式。高亮属于词法显示，不提供编译、语法诊断或格式化功能。
- **无代码折叠 / 无正则查找**：查找为字面量匹配（区分 / 不区分大小写两种模式）。
- **仅读写 UTF-8**（含或不含 BOM）。GBK 等其它编码会被预检拒绝，需先用其它工具转码。
- **AI 依赖外部服务**：默认关闭、默认指向本地地址；不内置任何厂商密钥，也不会静默回退到云端。
- **插件接口仅声明**：`include/litetext/PluginApi.h` 是 ABI v1.0 契约，插件加载与管理 UI 尚未实现。
- **界面目前为中文**：查找替换等部分文案已使用 `tr()` / `translate()`；尚无 `QTranslator` 加载、`.ts` 翻译资源与语言切换流程。
- **工具链需与 Qt 匹配**：脚本支持自动发现与路径参数，但仍需自行准备完整的 Qt、编译器、CMake / Ninja 和 Scintilla。

---

## 许可证

仓库当前未包含项目自身的 `LICENSE`。第三方依赖的许可证分别以 Qt、Scintilla 与 Lexilla 源码包为准；Lexilla 的许可证在构建时复制为 `Lexilla-LICENSE.txt`，分发时应一并保留。项目自身的分发与开源许可证仍需单独明确。
