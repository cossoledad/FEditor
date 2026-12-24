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
| 查找 / 替换 | `Ctrl+F` / `Ctrl+H` |
| 缩放编辑区 / 重置 | `Ctrl+滚轮` / `Ctrl+0` |
| 跳转 / 打印 | `Ctrl+G` / `Ctrl+P` |
| 格式化 | `Shift+Alt+F` |

- **文件**提供打开历史、文件信息、所在文件夹、完整路径、编码和打印选区。Windows 打印界面内可预览，预览和输出使用同一套分页并保留编辑区软折行。
- **标签**中键关闭，双击空白处新建。可拖到同一进程的其他窗口标签栏。批量关闭会跳过固定标签。
- **编辑 → 行操作**按实际行处理。未选中文本时，排序、去重和清理空白作用于全文。
- **搜索 → 书签**可标记匹配行、复制书签行。点击行号旁的空白栏也能切换书签。书签保留到关闭标签。
- **视图**控制软折行、行号和不可见字符。大文件支持全文滚动、编辑、撤销和保存。
- **选词**在中日韩文字和其他文字的交界处分段。例如双击「一种新的idea」中的英文会选中 `idea`。
- **二进制**可连续滚动查看。通过「以编码打开 / 重新打开 → UTF-8（保留原始字节）」查看和编辑混合内容。
- **查找**默认在独立窗口显示，可在设置中切换为内嵌。大文件支持字面、通配符和跨行正则。匹配列表可连续滚动，并按行跳转。
- **格式化**内置 JSON，随包提供 clang-format。Python 和 Shell 分别使用 Ruff 和 shfmt。
- **设置**可分别选中英文字体，默认使用微软雅黑和 Consolas。支持切换语言和经典右键菜单。
- **保存**在后台写入，写入期间当前文档暂时只读，可切换标签。
- **工作区**可在退出时暂存。重启后恢复已暂存或异常退出前已写入草稿的文档、选区和阅读位置。大文档独立保存快照。
- **帮助 → 检查更新**从 GitHub 获取新版。安装时会暂存工作区，重启后恢复标签和未保存的修改。

## 构建

需要 MSVC（C++20）、Windows SDK 和 CMake 3.24+。

```powershell
cmake -S . -B build/vs -A x64
cmake --build build/vs --config Release --parallel
ctest --test-dir build/vs -C Release --output-on-failure
cpack --config build/vs/CPackConfig.cmake -C Release -B build/dist
```

离线构建可指定 `-DFEDITOR_DEPENDENCY_ARCHIVES=<目录>`。VS Code 按 `F5` 调试。推送与 CMake 版本一致的 `vX.Y.Z` 标签会自动发布 ZIP 和 SHA-256。
