# FEditor

<img src="assets/feditor.png" alt="FEditor 像素图标" width="72">

FEditor 是一个 Windows x64 多标签便携文本编辑器。普通源码和日志可编辑，文件读取和解码在后台分块进行。

顶部使用 Windows 原生菜单，底部状态栏显示文件类型、光标位置、编码和换行格式。界面默认跟随 Windows 语言，支持简体中文和英文，可从 **设置 → 界面语言** 即时切换。菜单和控件采用系统字体，编辑区默认使用 Consolas 11 磅，可从 **设置 → 编辑器字体** 更改。

| 操作 | 快捷键 |
| --- | --- |
| 新建标签、打开 | `Ctrl+N` 或 `Ctrl+T`、`Ctrl+O`，也可拖放多个文件 |
| 关闭、切换标签 | `Ctrl+W`、`Ctrl+Tab`、`Ctrl+Shift+Tab` |
| 保存、另存为 | `Ctrl+S`、`Ctrl+Shift+S` |
| 打印 | `Ctrl+P` |
| 撤销、重做 | `Ctrl+Z`、`Ctrl+Y` 或 `Ctrl+Shift+Z` |
| 格式化文档 | `Shift+Alt+F` |
| 查找、下一处、上一处 | `Ctrl+F`、`F3`、`Shift+F3` |
| 替换 | `Ctrl+H` |
| 跳转到行、文件首尾 | `Ctrl+G`、`Ctrl+Home`、`Ctrl+End` |
| 大文件分段浏览 | `Ctrl+Page Up`、`Ctrl+Page Down`，也可用滚轮跨过分段边界 |

- 单个文档也显示标签栏。点击末尾的 `+` 新建，点击对应标签上的 `×` 关闭。过长的标题会省略，完整文件名显示在窗口标题中。标签溢出时，`+` 保留在滚动按钮旁。**Tabs** 菜单可调整标签栏位置或移动当前标签。
- 再次打开同一文件会切回已有标签。通过 **Open with Encoding** 或 **Open as Hexadecimal** 指定模式时，会在已有标签中重新打开，并先确认未保存的修改。
- 保存时会核对磁盘上的文件版本。检测到外部修改或删除时，默认可取消并继续编辑，也可重新加载、另存为或明确覆盖。如果确认覆盖后磁盘版本又有变化，编辑器会再次提示。另存为时，请选择未在其他标签中打开的文件。
- **View** 菜单控制窗口内软折行、行号、行结束符、空格和制表符。默认启用窗口宽度软折行和不可见标记。CRLF 显示为 ↵，CR 显示为 ←，LF 显示为 ↓。软折行只改变显示。标签栏和视图选项随便携目录保存。
- 自动识别 UTF-8、UTF-8 BOM 和带 BOM 的 UTF-16 LE/BE。**File → Open with Encoding** 和 **Reopen with Encoding** 可指定 UTF-8、UTF-16 LE/BE、GB18030、Big5、Shift-JIS、CP949、Windows-1252 或 Windows-1251。普通保存保留原编码和 BOM，**Save with Encoding** 可直接转换编码。若目标编码无法表示某个字符，原文件会保留。
- **Edit → Convert Line Endings** 可将文档统一为 CRLF、LF 或 CR，同时更新新插入行采用的换行格式。可一次撤销。
- 以 **File → Open as Hexadecimal** 打开任意文件。自动模式下，若首个读取块含 NUL 且无 Unicode BOM，也会进入十六进制只读视图。用 `Ctrl+G` 按十进制或 `0x` 十六进制偏移跳转，或用 `Ctrl+Page Up` / `Ctrl+Page Down` 翻页。查找按 UTF-8 字节匹配，勾选 **Hex bytes** 可输入 `00 FF` 这类字节对。查找和计数覆盖整个文件。
- 新文档首次保存默认使用 `Untitled.txt`。没有已知扩展名时，编辑器根据文档开头最多 8 KiB 的内容推测 C、C++、Python、Bash、JavaScript、JSON 或 XML，自动选择语法着色和可用的格式器。状态栏会标记推测出的语言。打开的可编辑文件有一行达到 256 KiB 时默认关闭语法着色，可从 View 菜单手动启用。
- **View → Language** 可为当前标签手动选择语言，或恢复自动判断。语法高亮和格式化共用这个语言选项。
- 查找和替换的 **Mode** 菜单可选择字面、通配符或正则。三种模式均可限定大小写和选区。字面模式还支持全词。
- 通配符 `*` 匹配当前行内任意长度的文本，`?` 匹配一个字符，`[a-z]` 匹配范围内的一个字符，`[!0-9]` 匹配非数字字符。反斜杠可转义通配符。只有星号的查询匹配非空行。通配符模式的替换内容按字面插入。
- 正则可跨行匹配。`\R` 匹配 CRLF、LF 或 CR，`(?s)` 可让 `.` 匹配换行。`^` 和 `$` 匹配行首和行尾。替换时可用 `$1` 或 `\1` 引用捕获组，用 `$&` 或 `\0` 引用整个匹配。
- 可直接粘贴多行文字，或用 `Ctrl+Enter` 在查找或替换框中插入换行。输入框里的实际换行采用当前文档的换行格式。字面模式勾选 **Escapes** 可用 `\r\n`、`\n`、`\r` 指定确切的换行，正则模式直接支持这些转义。
- 选中文本后按 `Ctrl+F` 或 `Ctrl+H`，会带入选区内容。包含多种换行的选区会保留各行原有的换行类型。查找栏中的 **替换…** 会保留当前查询并展开替换框。**历史** 在所有标签共享，恢复查找文本和模式。关闭查找栏会清除查找高亮。全部替换分批准备，应用前可取消，应用后可一次撤销。
- 连续输入按词和停顿分组，移动光标会结束当前分组。换行、选区编辑、剪切粘贴、格式化和批量替换各自占一个撤销步骤。撤销和重做会恢复相应的选区和视图位置。
- **文件 → 最近文件** 可打开最近用过的文件，**恢复上次会话** 会恢复上次正常退出时的文件标签和活动标签。编辑中的草稿约每 5 秒保存在本机，每个窗口合计最多 64 MiB。异常退出后，下次启动可将草稿恢复到独立标签。
- **文件 → 打印预览** 按默认打印机设置显示纸张、页边距和分页，可逐页浏览，再打开 Windows 打印对话框。更改打印机、纸张或打印范围会影响实际输出。无默认打印机时使用 Letter 纸张预览。**文件 → 打印** 可直接打印全文、选区，或十六进制视图的当前页，也可选择 Microsoft Print to PDF。
- **帮助 → 关于 FEditor** 中可以打开 GitHub 项目页和当前便携版可执行程序所在目录。
- 字体、界面语言、显示偏好、查找历史、最近文件、会话和草稿都保存在 `FEditor.exe` 同目录的 `FEditorData` 中。请将便携版解压到可写目录。
- **设置** 提供添加和移除当前用户的资源管理器右键菜单，重复操作结果一致。经典菜单入口在 Windows 11 的 **显示更多选项** 中。带有可信签名的 `FEditor.ContextMenu.msix` 随包分发时，同一个命令还会注册 Windows 11 新菜单。移动便携版后重新添加可更新路径。资源管理器可能需要重新加载菜单注册。
- 解码后达到 8 MiB、达到 10 万行或含至少 1 MiB 的单行时，自动使用只读分段视图。后台线程读取和解码，编辑区每次只排版约 32 KiB。段边界尽量落在完整换行处，超长行按完整字符分段。字面查找、计数和跳转仍覆盖全文。

## 格式化

选择 **Edit → Format Document** 或按 `Shift+Alt+F`。格式化在后台执行，结果保留文档编码，并使用状态栏显示的换行格式。可一次撤销普通文档的格式化。若在同一标签中继续编辑或重新打开文件，旧结果会被丢弃。

| 文件类型 | 格式器 |
| --- | --- |
| JSON、未保存的 JSON 文档 | 内置，四空格缩进，展开对象和数组，保留空容器、键顺序、重复键和数字原文 |
| C、C++ | 随包的 `clang-format.exe`，优先读取项目的 `.clang-format`，默认四空格和独立行大括号 |
| JavaScript | 随包的 `clang-format.exe`，优先读取项目的 `.clang-format`，默认四空格 |
| Python | `ruff.exe` |
| Shell | `shfmt.exe` |

JSON 的布局与 VS Code 内置格式器在四空格配置下的输出一致。空容器写成 `{}` 或 `[]`，文末的空白会移除。分段只读模式下，可用 **Edit → Format to Copy…** 生成格式化副本并打开查看。[VS Code JSON 格式化](https://code.visualstudio.com/docs/languages/json)

Python 和 Shell 的格式器可放在 `FEditor.exe` 同目录，或加入 `PATH` 后重启 FEditor。XML 支持语法高亮。[clang-format](https://clang.llvm.org/docs/ClangFormat.html) · [Ruff](https://docs.astral.sh/ruff/formatter/) · [shfmt](https://github.com/mvdan/sh)

## 构建与打包

需要支持 C++20 的 Visual Studio Build Tools、Windows SDK 和 CMake 3.24 或更新版本。使用 Visual Studio 2026 时，CMake 需要支持对应的生成器。

```powershell
cmake -S . -B build/vs -A x64
cmake --build build/vs --config Release --parallel
ctest --test-dir build/vs -C Release --output-on-failure
cpack --config build/vs/CPackConfig.cmake -C Release -B build/dist
```

首次配置时，CMake 下载固定版本的依赖并校验 SHA-256。离线构建时，将 `scintilla569.zip`、`lexilla555.zip`、`pcre2-10.49.zip` 和 `clang_format-23.1.5-py2.py3-none-win_amd64.whl` 放入同一目录，并传入 `-DFEDITOR_DEPENDENCY_ARCHIVES=C:/path/to/archives`。[Scintilla 下载页](https://www.scintilla.org/ScintillaDownload.html) · [Lexilla 下载页](https://www.scintilla.org/LexillaDownload.html) · [PCRE2 10.49](https://github.com/PCRE2Project/pcre2/releases/tag/pcre2-10.49) · [clang-format 分发包](https://pypi.org/project/clang-format/23.1.5/#files)

FEditor 主程序静态链接 Scintilla、使用到的 Lexilla 词法器和 MSVC 运行库。解压 `build/dist/FEditor-0.6.0-win-x64.zip` 后运行 `FEditor.exe`，包内另附 clang-format、它使用的应用本地 CRT 文件及上游许可证。[Microsoft VC++ 分发说明](https://learn.microsoft.com/cpp/windows/redistributing-visual-cpp-files)

Windows 11 新右键菜单使用独立的稀疏 MSIX，便携程序仍从解压目录运行。Windows SDK 的 `explorer_package` 构建目标生成未签名的身份包以供检查。正式分发时，在 CMake 配置中将 `FEDITOR_MSIX_PUBLISHER` 设为代码签名证书的完整 Subject，将 `FEDITOR_MSIX_SIGNER` 设为当前构建账户证书存储中的证书指纹。Release 构建会签名并将 `FEditor.ContextMenu.msix` 纳入 ZIP。目标电脑需要信任签名证书。[Microsoft 稀疏打包说明](https://learn.microsoft.com/en-us/windows/apps/desktop/modernize/grant-identity-to-nonpackaged-apps)

## 代码分层

- `workspace.cpp` 管理主窗口、菜单、标签栏、命令分发和关闭流程。每个标签使用独立的编辑窗口。
- `editor.cpp` 管理单标签的 Scintilla 文档、查找、状态和异步操作。
- `document_file.cpp` 管理文件身份、磁盘版本和当前文档的编码等状态。`file_version.cpp` 负责从 Windows 文件句柄读取版本信息。
- `session_store.cpp` 管理最近文件、窗口会话和可恢复草稿。
- `localization.cpp` 按界面语言选择翻译表，字符串以英文为查找键，缺失的翻译回退到英文。新增语言时可添加对应的翻译表并在界面语言菜单中注册。
- `text_io.cpp`、`binary_view.cpp` 和 `document_format.cpp` 分别处理文本编码、十六进制分页和格式化。偏好由 `editor_settings.cpp` 读写，工具打包由 `cmake/BundleClangFormat.cmake` 管理。

## CI 与发布

GitHub Actions 会为拉取请求和推送到 `main` 的提交构建 Windows x64 Release、运行 CTest，并上传便携 ZIP 和 SHA-256 校验文件。发布时先推送分支，再推送与 `CMakeLists.txt` 版本一致的 `v主版本.次版本.修订版本` 标签，测试通过后自动发布到 GitHub Releases。需要重试已存在的标签时，在 Actions 中从 `main` 手动运行 **Windows build and release** 并输入标签。[GitHub Actions](https://github.com/cossoledad/FEditor/actions) · [GitHub Releases](https://github.com/cossoledad/FEditor/releases)

## VS Code 调试

用 VS Code 打开仓库目录，安装推荐的 Microsoft C/C++ 扩展，在 **运行和调试** 中选 **FEditor (Debug x64)** 并按 `F5`。启动任务会在 `build/vscode` 配置和编译 x64 Debug 版本，并加载对应的 PDB。可在 `src/workspace.cpp` 的 `wWinMain` 或 `src/editor.cpp` 的 `BeginFormat` 中设断点。[Microsoft C++ 调试配置](https://code.visualstudio.com/docs/cpp/config-msvc)

## 本机性能基线

0.1.0 的 Windows x64 Release 对每个约 97–98 MiB 的合成样本启动新进程测试五次。表内是本机观测范围，未控制系统磁盘缓存。

| 样本 | 打开至首屏 | 可见区高亮 | 查找到文件尾 | 峰值工作集 |
| --- | ---: | ---: | ---: | ---: |
| 约 102 万行日志 | 196–238 ms | 50–64 ms | 290–357 ms | 248–255 MiB |
| 约 312 万行 C++ 源码 | 218–256 ms | 42–74 ms | 350–425 ms | 约 265 MiB |
| 单行 JSON，分段只读 | 162–204 ms | 61–79 ms | 237–285 ms | 248–252 MiB |
