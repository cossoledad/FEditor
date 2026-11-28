# FEditor

<img src="assets/feditor.png" alt="FEditor" width="48">

Windows x64 便携文本编辑器。支持中英文。

[下载](https://github.com/cossoledad/FEditor/releases/latest) · [构建记录](https://github.com/cossoledad/FEditor/actions)

## 使用

解压到可写目录，运行 `FEditor.exe`。设置、历史和草稿保存在同目录的 `FEditorData`。

| 操作 | 快捷键 |
| --- | --- |
| 新建 / 打开 / 保存 | `Ctrl+N` / `Ctrl+O` / `Ctrl+S` |
| 查找 / 替换 | `Ctrl+F` / `Ctrl+H` |
| 跳转 / 打印 | `Ctrl+G` / `Ctrl+P` |
| 格式化 | `Shift+Alt+F` |

- **文件**提供编码、十六进制、会话恢复和打印预览。
- **视图**控制软折行、行号和不可见字符。大文件自动使用只读视图，支持全文滚动和字面查找。
- **查找**支持字面、通配符和跨行正则。格式化内置 JSON，随包提供 clang-format。Python 和 Shell 分别使用 Ruff 和 shfmt。
- **设置**可更改字体和语言，添加或移除经典右键菜单。Windows 11 从**显示更多选项**打开。

## 构建

需要 MSVC（C++20）、Windows SDK 和 CMake 3.24+。

```powershell
cmake -S . -B build/vs -A x64
cmake --build build/vs --config Release --parallel
ctest --test-dir build/vs -C Release --output-on-failure
cpack --config build/vs/CPackConfig.cmake -C Release -B build/dist
```

离线构建可指定 `-DFEDITOR_DEPENDENCY_ARCHIVES=<目录>`。VS Code 按 `F5` 调试。推送与 CMake 版本一致的 `vX.Y.Z` 标签会自动发布 ZIP 和 SHA-256。
