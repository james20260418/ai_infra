# JPOV 用户手册（HTML）

面向使用者的手册正文。第一章（序章）已按 HTML 成稿：`index.html`。

## 为什么是手写 HTML，而不是 Markdown 转出来

手册的读者需要**图**：pass 之间的数据流、宿主与 JPOV 的线程隔离、库在系统里的定位。
这些图用 Markdown 表达不了，用图床的 PNG 又会「深色主题下白底刺眼、放大糊、diff 看不出来」。
于是正文直接手写 HTML，配图用**内联 SVG**：

| 需求 | 内联 SVG 的做法 |
|---|---|
| 深/浅色主题跟随 | 颜色全走 CSS 变量（`var(--fg)` 等），图随页面变色，不另存一份 |
| 放大不糊 | 矢量；`viewBox` + `width:100%`，任意缩放 |
| 可搜索、可朗读 | 图里的文字是真实文本；根节点带 `role="img"` + `<title>` / `<desc>` |
| Git 里能 review | 纯 XML 文本，改一行看一行 diff |
| 双击即开、随 dist 分发 | 单文件、无 `<script>`、无外链字体/CSS/图片 |

代价是每个页面都要自己维护一份样式。当前只有一页，样式内联在 `<style>` 里；
**出现第 2 页时再把样式抽成 `manual.css`**，不要提前抽象。

## 页面约定（写新章节时照着做）

1. **单文件**：一个章节 = 一个 `.html`，不依赖任何外部资源（不起本地服务器也能看）。
2. **无 JavaScript**：目录是普通锚点；不做折叠、不做主题切换（跟系统 `prefers-color-scheme`）。
3. **图必须配文字等价物**：图里的信息在正文表格/列表里能读到。图是加速理解，不是唯一载体。
4. **编号与锚点**：章节号与 `docs/reference/index.md` 的目录一致；每节 `<section id="...">`，
   标题有 `scroll-margin-top`，锚点不会被固定页头挡住。
5. **打印友好**：`@media print` 里隐藏页头与导航、`break-inside: avoid` 保护图表；
   打印出来的 PDF 应当能独立阅读。
6. **口径以实现为准**：参数名、开关、pass 顺序按当前 `main` 的真实代码写。
   没实现的能力写成「待做」，不写成既成事实。

## 本地查看

直接双击 `index.html`，或：

```bash
cd tools/jpov/docs/manual && python3 -m http.server 8000
# 浏览器打开 http://localhost:8000/
```

## 自检（改完图之后跑一遍）

用 headless Chromium 出图，逐张确认**没有文字溢出、没有遮挡、深浅色都可读**：

```bash
cd tools/jpov/docs/manual
python3 - <<'PY'
from playwright.sync_api import sync_playwright
import pathlib
url = pathlib.Path("index.html").resolve().as_uri()
with sync_playwright() as p:
    b = p.chromium.launch()
    for scheme in ("light", "dark"):
        pg = b.new_page(viewport={"width": 1440, "height": 1000},
                        color_scheme=scheme, device_scale_factor=2)
        pg.goto(url)
        pg.screenshot(path=f"/tmp/manual_{scheme}.png", full_page=True)
        for i, fig in enumerate(pg.query_selector_all("figure"), 1):
            fig.screenshot(path=f"/tmp/manual_{scheme}_fig{i}.png")
        pg.close()
    b.close()
PY
```

窄屏（`width: 900`）也要出一张：导航会变成顶部横排，正文单栏，图会缩到 ~870px 宽 ——
检查图里的最小字号是否还能读。若不能，优先**缩短标签**，而不是把整张图做小。

## 与 `docs/reference/index.md` 的关系

- `docs/reference/index.md` = **目录与写作边界**（哪一章讲什么、不写什么），给写作者看。
- 本目录 = **正文**，给读者看。章节号一一对应。
- 两边不要复制同一段话：正文改了只改这边，索引只维护边界与状态。
