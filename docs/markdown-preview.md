# Markdown 即时预览评估

v1.2.0 仅做技术验证。建议先做按需打开的右侧只读预览，沿用 FEditor 字体和系统配色。编辑区仍显示 Markdown 源文。关闭预览后释放解析结果和预览控件。

## 两条实现路径

| 方案 | 优点 | 主要工作 | 粗估 |
| --- | --- | --- | --- |
| MD4C + Windows Rich Edit | 适合便携版，启动时无需浏览器 | 将解析事件转换为段落和字符样式，处理嵌套、Unicode 和 RTF 转义 | 基础版 4～7 人日，中等难度 |
| MD4C + WebView2 | HTML 和 CSS 便于排版表格、引用、图片 | 按需检测运行时，管理浏览器进程、数据目录、资源权限与页面更新 | 基础版 6～10 人日，中高难度 |

工期按单人熟悉项目估算，含基本回归测试。两种方案都未计入精确双向滚动同步、公式、图表和完整 GitHub 样式。若首版必须支持复杂表格与图片，优先评估 WebView2。

[MD4C](https://github.com/mity/md4c/tree/release-0.5.2) 支持事件回调和 HTML 输出。原生方案可按需加载 [Msftedit.dll](https://learn.microsoft.com/en-us/windows/win32/controls/about-rich-edit-controls)，通过 [EM_STREAMIN](https://learn.microsoft.com/en-us/windows/win32/controls/em-streamin) 输入生成的 RTF。仅生成固定的格式控制字，正文中的反斜杠、大括号和非 ASCII 字符必须转义。

WebView2 方案建议复用 [Evergreen Runtime](https://learn.microsoft.com/en-us/microsoft-edge/webview2/concepts/distribution)，仅在用户打开预览时初始化。缺少运行时则提示，保留源码编辑。微软的 [本地内容说明](https://learn.microsoft.com/en-us/microsoft-edge/webview2/concepts/working-with-local-content) 给出的 NavigateToString 上限为 2 MB。较大文档可由受限虚拟源通过 WebResourceRequested 提供内存流，避免整页写入临时文件。按[安全建议](https://learn.microsoft.com/en-us/microsoft-edge/webview2/concepts/security)拦截页面和框架导航，不开放宿主对象，不执行文档脚本。

## 解析实测

Windows x64，MSVC /O2，MD4C 0.5.2。重复拼接本次开发前的 README，使用 md_html、MD_DIALECT_GITHUB 和 MD_FLAG_NOHTML，将输出追加到新字符串，每组 21 次。

| Markdown 字节 | HTML 字节 | 中位耗时 | P95 |
| ---: | ---: | ---: | ---: |
| 106,650 | 137,125 | 0.31 ms | 0.38 ms |
| 1,049,436 | 1,349,310 | 3.03 ms | 3.21 ms |
| 4,197,744 | 5,397,240 | 11.36 ms | 13.68 ms |

这组数据只包含解析和生成 HTML。文档快照、控件加载、排版、绘制、图片解码和进程内存仍需单独测量。重复文本的结果不能外推至所有 Markdown。

## 接入顺序

1. 先支持标题、段落、粗斜体、列表、引用和代码块。禁用原始 HTML，图片显示替代文字，默认不请求网络资源。后续本地图片须限制文件大小、像素数和可访问目录。
2. 编辑变更后延迟约 180 ms，再从原始文档分段读取。使用文档标识和修订号丢弃过期结果。切换标签或关闭预览时取消后台任务。不能使用带软折行的屏幕文本。
3. 先对普通文档全量重解析。大型文档改为手动刷新并给出大小提示。代码围栏和引用定义可能影响后续段落，单独解析屏幕范围容易产生错误。
4. 首版按段落锚点保持阅读位置。后续再补双向滚动同步，避免两侧反复触发滚动。
5. 验收覆盖中文输入法、撤销重做、崩溃恢复、深层嵌套、超长行、恶意链接、快速关页和高 DPI。分别测量首次打开、连续输入、关闭后的私有内存和子进程占用，再确定自动刷新上限。
