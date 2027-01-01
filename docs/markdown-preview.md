# Markdown 即时预览

编辑未命名、纯文本或未知扩展名的文档时，根据开头 8 KiB 识别 Markdown。单独一行标题或简单列表只高亮，标题加正文、代码围栏、表格、链接等可自动展开预览。可在设置中选择“仅手动开启 Markdown 预览”。打开 .md 文件时保留手动开关。按 Ctrl+Shift+V 开关，F6 切换焦点。拖动分隔条调宽，双击恢复等宽。切换到其他标签或关闭预览时，释放控件和索引。

## 样式

排版参考 [Folio Research](https://github.com/cossoledad/FolioResearch/blob/da74d74f6a6bc5b708e0bb01e708aeedceb6db51/folio-research.css)。采用居中首标题、蓝色链接、衬线正文和隔行底色的三线表。西文正文使用 Times New Roman，中文和代码分别沿用编辑器的中文字体和等宽字体。中文之间的软换行不加空格。未打包主题网页字体，行距和分页与 Typora 有差异。

- **链接**按住 Ctrl 悬停显示地址，单击打开。链接目标与 RTF 分开保存，每个目标最多 8 KiB，每个预览区合计最多 512 KiB。跨区的引用定义可能无法解析。文内跳转匹配第一个同名井号标题，跳过代码围栏。
- **图片**支持本地 PNG、JPEG、BMP 和 GIF 首帧。图片行按实际显示高度排版，段后间距不随图片放大。相对路径按文档目录解析，也可用本机绝对路径。未保存的新文档需要先保存才能解析相对路径。远程图片、重解析点、损坏或超限的图片显示替代文字。
- **表格**按内容分配列宽，支持列对齐与自动换行。超过 63 列时降为制表符分隔。
- **代码**在开头围栏注明语言，如 cpp、python、js、ts、csharp、go、rust、css、yaml、toml 或 ini。预览与编辑区共用 Lexilla 的词法规则和配色。未识别的语言保留等宽排版。
- **滚动**按 UTF-8 原文和 UTF-16 预览位置双向定位。表格控制字符与嵌入图片计入位置，折行与空白可能带来少量偏差。

## 离线图表

在**帮助 → 组件管理**中选择所需组件。下载完成后关闭组件窗口，当前预览自动刷新。**视图 → 渲染 Markdown 图表**默认开启，关闭后显示代码。

| 组件 | 下载大小 | 代码围栏 |
| --- | ---: | --- |
| Mermaid 13.0.0 | 4.77 MiB | `mermaid`、`mmd` |
| PlantUML 1.2026.10，含 Graphviz | 3.73 MiB | `plantuml`、`puml`、`dot`、`graphviz` |
| WebView2 159.0.4402.78 x64 | 417 MiB | 可选。已有系统运行时可跳过 |

```mermaid
flowchart LR
    A[编辑] --> B[预览] --> C[发布]
```

```plantuml
用户 -> FEditor : 打开文档
FEditor --> 用户 : 即时预览
```

```dot
digraph { rankdir=LR; Markdown -> Mermaid; Markdown -> PlantUML; }
```

- 组件位于 `FEditorData\Tools`。下载时校验 SHA-256，版本随 FEditor 固定。可验证、重新下载或卸载。便携 WebView2 安装后优先使用，解压和下载合计需约 1.4 GiB 可用空间。请使用本机磁盘。[微软运行时分发说明](https://learn.microsoft.com/microsoft-edge/webview2/concepts/distribution)
- [Mermaid](https://github.com/mermaid-js/mermaid) 和 [PlantUML](https://github.com/plantuml/plantuml/blob/master/PUBLISHING_NPM.md) 使用本地脚本。图表无需 Java、Node.js 或在线服务。禁止外部资源、PlantUML 预处理指令和 Mermaid 初始化指令。可用语法以浏览器版为准。高对比度、组件缺失、渲染失败或图表超限时保留源码。
- 普通文本及无图表的预览不启动 WebView2。同一编辑器进程共享一个按需启动的绘图进程，只传递图表内容和 PNG。关闭图表预览或空闲约 6 秒后释放。临时配置和缓存位于便携目录，正常关闭时清理。
- 每个预览区最多处理 12 个图表块，单块最多 32 KiB。相同内容复用结果，PNG 缓存合计最多 2 MiB。图表与普通图片共享下方像素预算。大文件窗口裁断的图表可能只显示源码。

## 刷新与内存

编辑停顿约 170 ms 后，后台使用 [MD4C](https://github.com/mity/md4c/tree/v0.6.0) 解析。每个活动预览最多一个解析任务。新编辑取消旧任务并丢弃过期结果。原始 HTML 作为文本显示，正文和字体名转义后写入 RTF。预览不修改文档或撤销历史。

超过 192 KiB 或 3,000 行时，仅取阅读位置前约 32 KiB / 400 行和后约 64 KiB / 800 行。按需每 256 KiB 记录围栏状态，编辑后从修改处失效。跳到反引号或波浪号围栏中间时，补入虚拟开头并校正位置。复杂嵌套引用、列表、跨区表格及跨区多行注释的着色仍可能缺少上下文。

图片由 Windows WIC 在后台缩放，使用内存中的静态位图。单个源文件限制为 8 MiB、约 1,678 万像素。单张缩放后最多 524,288 像素，每个预览区合计最多 1,048,576 像素，最多尝试 32 张。嵌套超过 128 层或 RTF 超过 4 MiB 时停止本次预览，原文仍可编辑。

## 本机验证

Windows x64 Release，隔离编辑器标签，连续开关 10 轮。耗时统计到控件出现目标内容，不包含最终屏幕绘制。内存为进程私有内存相对首轮打开前的变化，未测解码峰值。

| 样本 | 打开预览 | 第 10 轮关闭后 |
| --- | ---: | ---: |
| 24.3 MiB、160 万行标题和列表，每轮跳转首尾 | 31～63 ms | +876 KiB |
| 1600 × 900 本地 BMP 和 C++ 代码 | 31～47 ms | +200 KiB |

常规 CTest 不联网。需要验证真实图表时，在带有图表组件的独立测试目录中运行 `diagram_test.exe --live` 和 `markdown_test.exe --live`。在全新的测试目录中运行 `diagram_test.exe --download` 可验证下载、渲染、卸载和用户文件保留。

CTest 的 markdown_live_preview 覆盖分栏重绘、实际位图嵌入、表格后的定位、代码样式、远距离跳转、围栏失效、撤销和取消刷新。
