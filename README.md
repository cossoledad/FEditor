# FEditor

<img src="assets/feditor.png" alt="FEditor" width="48">

Windows x64 便携文本编辑器。支持中英文。

[下载](https://github.com/cossoledad/FEditor/releases/latest) · [构建记录](https://github.com/cossoledad/FEditor/actions)

## 使用

解压到可写目录，运行 `FEditor.exe`。设置、历史和草稿保存在同目录的 `FEditorData`。

| 操作 | 快捷键 |
| --- | --- |
| 新建 / 打开 / 保存 | `Ctrl+N` / `Ctrl+O` / `Ctrl+S` |
| 全部保存 / 重新加载 | `Ctrl+Alt+S` / `F5` |
| 重新打开已关闭文件 | `Ctrl+Shift+T` |
| 复制行 / 删除行 | `Ctrl+D` / `Ctrl+Shift+K` |
| 上下移动行 / 切换行注释 | `Alt+↑↓` / `Ctrl+/` |
| 切换书签 / 下一个 / 上一个 | `Ctrl+F2` / `F2` / `Shift+F2` |
| 跟踪文件末尾 / 筛选行 | `Ctrl+Shift+L` / `Ctrl+Shift+F` |
| 查找 / 替换 | `Ctrl+F` / `Ctrl+H` |
| 多文件查找 | `Ctrl+Alt+F` |
| 下一处 / 上一处多文件匹配 | `F4` / `Shift+F4` |
| 缩放编辑区 / 重置 | `Ctrl+滚轮` / `Ctrl+0` |
| 快速切换标签 | `Ctrl+Shift+A` |
| 后退 / 前进 | `Alt+←` / `Alt+→` |
| 跳转 / 打印 | `Ctrl+G` / `Ctrl+P` |
| 打开链接 | `Ctrl+单击` |
| Markdown 预览 | `Ctrl+Shift+V` |
| 折叠 / 展开当前块 | `Ctrl+Shift+[` / `Ctrl+Shift+]` |
| 格式化 | `Shift+Alt+F` |

- **状态栏**点击语言、行列、编码或换行符可直接操作。跳转支持 `行号,列号`。每个标签可以返回编辑位置、查找结果和书签跳转前的位置。
- **临时只读**在视图菜单开启，保留日志跟踪。点击状态栏左侧的“只读”解除。
- **文件**提供打开历史、文件信息、所在文件夹、完整路径、编码和打印选区。Windows 打印界面内可预览，预览和输出使用同一套分页并保留编辑区软折行。
- **标签**按 `Ctrl+Shift+A` 输入文件名或路径切换当前窗口的标签。新建时显示 `*`，空白未命名页可直接关闭。中键关闭，双击空白处新建。可拖到同一进程的其他窗口标签栏。批量关闭会跳过固定标签。
- **语言识别**未命名、纯文本和未知扩展名文档会随输入或粘贴自动识别格式。手动指定语言后优先使用所选语言。支持 TypeScript、C#、Go、Rust、CSS、YAML、TOML 和 INI 等。
- **编辑 → 行操作**按实际行处理。未选中文本时，排序、去重和清理空白作用于全文。
- **搜索 → 书签**可标记匹配行、复制书签行。点击行号旁的空白栏也能切换书签。书签保留到关闭标签。
- **视图**控制软折行、行号和不可见字符。大文件按可见区域高亮语法，支持转换 CRLF、LF 和 CR。
- **选词**在中日韩文字和其他文字的交界处分段。例如双击「一种新的idea」中的英文会选中 `idea`。
- **[代码折叠](docs/folding.md)** 点击行号旁的箭头，或在“视图 → 代码折叠”操作当前块和全部层级。查找、书签和跳转会展开目标所在的块。仅用于开启语法高亮的普通文本视图。
- **二进制**可连续滚动查看。通过「以编码打开 / 重新打开 → UTF-8（保留原始字节）」查看和编辑混合内容。
- **查找**默认在独立窗口显示，可在设置中切换为内嵌。大文件也能在全文或选区内查找、替换，支持通配符和跨行正则。全部替换可一次撤销。查找和替换框各限 1024 个 UTF-16 单元，粘贴超限会整次拒绝，修改对应输入后才能继续替换。匹配列表可连续滚动，并按行跳转。
- **格式化**内置 HTML、SQL、CSS、YAML、TOML、INI、JSON 和 XML。C、C++、JavaScript、TypeScript、Java 和 C# 使用随包提供的 clang-format，优先读取项目配置。
- **帮助 → 组件管理**可按需下载 Python 的 Ruff、Shell 的 shfmt、Go 的 gofmt 和 Rust 的 rustfmt（2021 版语法）。使用 Windows 自带的 `curl.exe` 和 `tar.exe` 获取官方文件并校验 SHA-256。工具和临时文件均在 `FEditorData\Tools`，无需安装开发环境或配置 PATH。优先使用便携工具，其次查找程序同目录和已有 PATH。
- “检查更新”查询官方稳定版。可单独更新、卸载，或批量更新已安装组件。未安装或无法识别的工具不会被批量修改。MD4C 和 clang-format 随 FEditor 更新。
- **历史**在“设置 → 历史”分别管理打开和查找记录，可筛选、删除单条、清空或暂停记录。工作区和恢复草稿独立保存。
- **新建文档**可在设置中选择默认编码、换行、缩进宽度及空格缩进。仅应用于以后新建的文档，JSON 默认使用空格。
- **设置**可分别选中英文字体，默认使用微软雅黑和 Consolas。支持切换语言和经典右键菜单。
- **保存**在后台写入，写入期间当前文档暂时只读，可切换标签。
- **工作区**可在退出时暂存。重启后恢复已暂存或异常退出前已写入草稿的文档、选区和阅读位置。大文档独立保存快照。
- **帮助 → 检查更新**从 GitHub 获取新版。安装时会暂存工作区，重启后恢复标签和未保存的修改。

## 多文件查找

按 `Ctrl+Alt+F` 搜索当前窗口的全部标签（含未保存内容），或指定文件夹。支持普通文本、通配符和跨行正则。

- 文件名留空查找全部，或用 `*.log;*.txt` 筛选。排除目录可填 `.git;.svn;build*;out/cache`。支持 `*` 和 `?`，忽略文件名大小写。
- 文件夹默认包含子目录。已打开的文件优先使用编辑内容。磁盘文件按 UTF-8 或带 BOM 的 UTF-16 读取，跳过二进制、目录联接和无法读取的文件。
- 每行结果显示文件名、行号、匹配数、摘要和完整路径。双击或回车跳转，`F4` / `Shift+F4` 逐处切换。内容变更后请重新查找。
- 查找在后台执行，可随时取消。大文件快照和超出内存预算的结果摘要使用自动清理的临时文件。

## 文件比较

**文件 → 与磁盘版本比较**可核对当前编辑内容和磁盘版本。保存冲突时也可先比较，再决定是否覆盖。比较期间磁盘再次变化会重新提示。

**文件 → 比较文件**。选择两个文本文件，或只选一个与当前文件的磁盘版本比较。只读并排显示，红色表示删除，绿色表示新增。用 F7 / Shift+F7 跳转，左右键横向滚动，Esc 关闭。换行符和编码差异也会标出。差异过多时可能合并为较大的区块。

~~~powershell
.\FEditor.exe --diff "旧版.txt" "新版.txt"
Start-Process .\FEditor.exe -ArgumentList '--diff --quiet "旧版.txt" "新版.txt"' -Wait -PassThru | Select-Object ExitCode
svn diff --diff-cmd "C:\Tools\FEditor\FEditor.exe" working.txt
~~~

比较窗口关闭后返回退出码。0 相同，1 不同，2 出错或比较未完成。`--quiet` 不打开窗口。可在文件名前用 `--left-title` 和 `--right-title` 指定标题。直接传两个文件名仍按两个标签打开。

[TortoiseSVN](https://tortoisesvn.net/docs/release/TortoiseSVN_en/tsvn-dug-settings.html) 在「设置 → 差异查看器」中选择外部程序，将下方路径改为实际路径。

~~~text
"C:\Tools\FEditor\FEditor.exe" --diff %base %mine
~~~

[Subversion 命令行](https://svnbook.red-bean.com/en/1.8/svn.advanced.externaldifftools.html)支持默认的双标签参数。仅用于查看差异，不生成补丁或执行三方合并。

## 日志分析

- **视图 → 自动重新加载**保留阅读位置。**跟踪文件末尾**自动滚到底部。上滚暂停滚屏，回到底部恢复。编辑文档会停止跟踪。
- **视图 → 日志高亮**标出级别、时间和线程 ID。`.log`、`.trace`、`.out` 和具有日志特征的纯文本自动启用。
- **搜索 → 筛选行**支持包含、排除、区分大小写和二次筛选。勾选正则表达式，包含填 `ERROR|WARN`，排除填 `Heartbeat|Retry`。双击跳回原行，`Esc` 退出。
- **查找 → 匹配列表**可设置前后各 0～999 行上下文，重叠区间自动合并。可复制匹配内容、复制结果行、导出 UTF-8 或在新标签打开完整结果行。

仅当前标签自动刷新。筛选和匹配列表打开时暂停刷新，关闭后继续。文件被删除时保留已读内容，恢复后继续检查。未保存的修改不会被自动重载覆盖。

## 格式化

按 `Shift+Alt+F` 格式化当前文档，`Ctrl+Z` 一次撤销。识别有误时，点击状态栏的语言名手动选择。

- HTML 整理块级标签，保留行内文本、预格式文本及脚本和样式内容。CSS 整理选择器、嵌套规则和声明。
- SQL 按子句和子查询换行，保留大小写、引号和注释。特殊方言及模板语法可能无法识别。
- YAML 整理映射、列表和行内集合。含块标量时保留原缩进。TOML 和 INI 规范键值间距。
- XML 保留混合文本、CDATA 和 `xml:space` 区域，不处理 DTD。

内置排版规则不做完整语法校验。大文件模式下，HTML、SQL、CSS、YAML、TOML、INI 和 JSON 可**格式化到副本**。前六种格式按块读取，大型快照使用自动清理的临时文件。原文不变。

## 链接

编辑区和 Markdown 预览以蓝色下划线标出可点击的链接。按住 Ctrl 悬停查看目标，单击打开。普通单击仍可定位和选择文字。大文件仅标记当前视图。

- HTTP、HTTPS、FTP、`www.` 地址和邮件交给系统默认应用。其他自定义协议不会启动。
- 本机文件由 FEditor 打开。Markdown 相对路径以已保存文档的目录为准，支持 `%20` 空格。
- `[章节](#章节)` 跳到当前文档的井号标题。用 `Alt+←` 返回。引用式链接可在预览中点击。

## Markdown 预览

未命名或纯文本文档出现标题加正文、代码围栏、链接、表格等特征时自动展开预览。单独一行标题或简单列表只高亮。设置中可改为仅手动开启。手动关闭后，当前标签不再自动展开。打开 .md 文件可用**视图 → Markdown 预览**开启左右分栏。左侧编辑并高亮 Markdown 源码，右侧自动刷新，滚动任一侧即可联动。拖动分隔条调宽，双击恢复等宽。查找面板关闭时按 F6 切换焦点。

默认采用 [Folio Research](https://github.com/cossoledad/FolioResearch) 排版，支持本地图片、三线表和带语言标记的代码块高亮。大文档按阅读位置分段预览，跨区保留代码围栏状态。不下载网络图片。[实现与限制](docs/markdown-preview.md)

**导出 PDF** 选择 **文件 → 导出 Markdown 为 PDF…**，或右击预览区。可设置纸张、四边页边距、页眉页脚及页码。长表重复表头，代码按行分页，图表采用矢量输出。普通正文使用 Microsoft Print to PDF，增强排版和自定义尺寸按需使用 WebView2。

**图表**可在**帮助 → 组件管理**按需下载 Mermaid 或 PlantUML（含 Graphviz），然后用 `Ctrl+Shift+V` 打开预览。代码围栏使用 `mermaid`、`plantuml` 或 `dot`。在**视图 → 渲染 Markdown 图表**切换源码与图像。已有系统 WebView2 时无需额外下载运行时。图表在本机生成。

## 构建

需要 MSVC（C++20）、Windows SDK 和 CMake 3.24+。

```powershell
cmake -S . -B build/vs -A x64
cmake --build build/vs --config Release --parallel
ctest --test-dir build/vs -C Release --output-on-failure
cpack --config build/vs/CPackConfig.cmake -C Release -B build/dist
```

离线构建可指定 `-DFEDITOR_DEPENDENCY_ARCHIVES=<目录>`，目录中需包含 `scintilla569.zip`、`lexilla555.zip`、`pcre2-10.49.zip`、`md4c-0.6.0.zip`、`clang_format-23.1.5-py2.py3-none-win_amd64.whl` 和 [WebView2 SDK](https://www.nuget.org/packages/Microsoft.Web.WebView2/1.0.3650.58)（将 nupkg 命名为 `webview2-1.0.3650.58.zip`）。VS Code 按 `F5` 调试。推送与 CMake 版本一致的 `vX.Y.Z` 标签会自动发布 ZIP 和 SHA-256。
