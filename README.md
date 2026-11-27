# FEditor

<img src="assets/feditor.png" alt="FEditor 像素图标" width="72">

FEditor 是一个 Windows x64 单文档便携文本编辑器。普通源码和日志可编辑，文件读取和解码在后台分块进行。

顶部使用 Windows 原生菜单，底部状态栏显示文件类型、光标位置、编码和换行格式。查找栏按需打开，可用 `F6` 在编辑区和查找栏之间切换焦点。

| 操作 | 快捷键 |
| --- | --- |
| 新建、打开 | `Ctrl+N`、`Ctrl+O`，也可拖放文件 |
| 保存、另存为 | `Ctrl+S`、`Ctrl+Shift+S` |
| 撤销、重做 | `Ctrl+Z`、`Ctrl+Y` |
| 格式化文档 | `Shift+Alt+F` |
| 查找、下一处、上一处 | `Ctrl+F`、`F3`、`Shift+F3` |
| 跳转到行、文件首尾 | `Ctrl+G`、`Ctrl+Home`、`Ctrl+End` |
| 长行分段浏览 | `Ctrl+Page Up`、`Ctrl+Page Down` |

- 自动识别 UTF-8、UTF-8 BOM 和带 BOM 的 UTF-16 LE/BE。可在 File 菜单中选择 **Reopen as GB18030**。保存时保留原编码、BOM 和文本中现有的换行字节。新插入的换行采用文件第一个换行的格式。
- 语法着色支持 C、C++、Python、Bash、JavaScript、JSON 和 XML。文档达到 16 MiB 或有一行达到 256 KiB 时默认关闭语法着色，可从 View 菜单手动启用。
- 查找支持字面匹配、区分大小写、可见区高亮和可取消的全文件计数。关键词或文档改动后，之前的计数结果会清除。
- 在编辑区选中单行文字后按 `Ctrl+F`，会将选区带入查找框。没有可用选区时沿用已有关键词。
- 文件中有一行达到 1 MiB 时，自动进入 32 KiB 分段的只读视图。查找和计数仍覆盖整个文件。

## 格式化

选择 **Edit → Format Document** 或按 `Shift+Alt+F`。格式化在后台执行，结果保留文档编码，并使用状态栏显示的换行格式。可一次撤销普通文档的格式化。若格式化期间继续编辑或切换文件，旧结果会被丢弃。

| 文件类型 | 格式器 |
| --- | --- |
| JSON、未保存的 JSON 文档 | 内置，四空格缩进，展开对象和数组，保留空容器、键顺序、重复键和数字原文 |
| C、C++ | `clang-format.exe`，优先读取项目的 `.clang-format`，默认四空格和独立行大括号 |
| JavaScript | `clang-format.exe`，优先读取项目的 `.clang-format`，默认四空格 |
| Python | `ruff.exe` |
| Shell | `shfmt.exe` |

JSON 的布局与 VS Code 内置格式器在四空格配置下的输出一致。空容器写成 `{}` 或 `[]`，文末的空白会移除。分段只读模式下，可用 **Edit → Format to Copy…** 生成格式化副本并打开查看。[VS Code JSON 格式化](https://code.visualstudio.com/docs/languages/json)

外部格式器可放在 `FEditor.exe` 同目录，或加入 `PATH` 后重启 FEditor。也可以使用 VS Code C/C++ 扩展附带的 clang-format。XML 支持语法高亮。[clang-format](https://clang.llvm.org/docs/ClangFormat.html) · [Ruff](https://docs.astral.sh/ruff/formatter/) · [shfmt](https://github.com/mvdan/sh)

## 构建与打包

需要支持 C++20 的 Visual Studio Build Tools、Windows SDK 和 CMake 3.24 或更新版本。使用 Visual Studio 2026 时，CMake 需要支持对应的生成器。

```powershell
cmake -S . -B build/vs -A x64
cmake --build build/vs --config Release --parallel
ctest --test-dir build/vs -C Release --output-on-failure
cpack --config build/vs/CPackConfig.cmake -C Release -B build/dist
```

首次配置时，CMake 下载固定版本的源码包并校验 SHA-256。离线构建时，可将 `scintilla569.zip` 与 `lexilla555.zip` 放入同一目录，并在配置命令中加上 `-DFEDITOR_DEPENDENCY_ARCHIVES=C:/path/to/archives`。[Scintilla 下载页](https://www.scintilla.org/ScintillaDownload.html) · [Lexilla 下载页](https://www.scintilla.org/LexillaDownload.html)

Release 静态链接 Scintilla、使用到的 Lexilla 词法器和 MSVC 运行库。解压 `build/dist/FEditor-0.3.0-win-x64.zip` 后运行 `FEditor.exe`，包内附上游许可证。

## CI 与发布

GitHub Actions 会为拉取请求和推送到 `main` 的提交构建 Windows x64 Release、运行 CTest，并上传便携 ZIP 和 SHA-256 校验文件。发布时先推送分支，再推送与 `CMakeLists.txt` 版本一致的 `v主版本.次版本.修订版本` 标签，测试通过后自动发布到 GitHub Releases。需要重试已存在的标签时，在 Actions 中从 `main` 手动运行 **Windows build and release** 并输入标签。[GitHub Actions](https://github.com/cossoledad/FEditor/actions) · [GitHub Releases](https://github.com/cossoledad/FEditor/releases)

## VS Code 调试

用 VS Code 打开仓库目录，安装推荐的 Microsoft C/C++ 扩展，在 **运行和调试** 中选 **FEditor (Debug x64)** 并按 `F5`。启动任务会在 `build/vscode` 配置和编译 x64 Debug 版本，并加载对应的 PDB。可在 `src/editor.cpp` 的 `wWinMain` 或 `BeginFormat` 中设断点。[Microsoft C++ 调试配置](https://code.visualstudio.com/docs/cpp/config-msvc)

## 本机性能基线

0.1.0 的 Windows x64 Release 对每个约 97–98 MiB 的合成样本启动新进程测试五次。表内是本机观测范围，未控制系统磁盘缓存。

| 样本 | 打开至首屏 | 可见区高亮 | 查找到文件尾 | 峰值工作集 |
| --- | ---: | ---: | ---: | ---: |
| 约 102 万行日志 | 196–238 ms | 50–64 ms | 290–357 ms | 248–255 MiB |
| 约 312 万行 C++ 源码 | 218–256 ms | 42–74 ms | 350–425 ms | 约 265 MiB |
| 单行 JSON，分段只读 | 162–204 ms | 61–79 ms | 237–285 ms | 248–252 MiB |
