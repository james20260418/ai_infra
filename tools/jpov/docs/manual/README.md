# JPOV 用户手册 · 编写手册

> **这份文件给谁看**：给**写手册的人 / agent**，不是给用户。用户只读 `index.html`（以及后续章节页）。
> 它不随 dist 发布：当前 `package/export_dist.sh` 根本不拷 `docs/`；将来发布包里放的是由 `index.html`
> 汇总出来的 `jpov_reference.html`（用户读的正文），不是这份 README。
> 目的只有一个：**让第 1–5 章能保持序章的质量**，而不是每次从零试错。

---

## 0. 一句话总结这套做法

手写单文件 HTML + 内联 SVG + **用 headless Chromium 实渲染后逐图看图** + **用 DOM 测量复核视觉判断**。
前两条保证「能配图、跟主题、单文件双击即开」；后两条保证「不靠感觉交付」。

---

## 1. 产物与目录

| 文件 | 作用 | 给谁 |
|---|---|---|
| `index.html` | 第 0 章正文（序章） | 用户 |
| `README.md` | 本文：怎么写、怎么画、怎么自检 | 写手册的人 / agent |
| `../reference/index.md` | 目录与每章写作边界（不写正文） | 写手册的人 |

发布形态：各章节页由脚本汇总成单文件 `jpov_reference.html`（脚本另开 PR）。
**汇总脚本还没写之前，不要引入跨页依赖**（不要 `<link rel=stylesheet>` 互引、不要共享图片目录），
否则汇总时会踩一堆路径问题。当前约定：**每一页自包含**。

---

## 2. 页面骨架（照抄 `index.html`）

```
<head>
  meta charset / viewport
  <title>  章节号 + 标题
  <style>  :root 变量 → 浅色；@media (prefers-color-scheme: dark) → 深色；@media print → 打印
<body>
  header.topbar      品牌 + 章节/口径/形态（sticky）
  div.layout         grid: 236px 目录 + minmax(0,1fr) 正文
    nav.toc          锚点目录（含「后续章节」灰条目）
    main             h1 → section#x.y … → footer
```

### 2.1 关键样式 token（不要另造一套）

| 变量 | 浅色 | 深色 | 用途 |
|---|---|---|---|
| `--bg` / `--panel` | `#fbfbfa` / `#fff` | `#15181d` / `#1b1f26` | 页面 / 卡片、图底 |
| `--fg` / `--muted` | `#1b1f24` / `#5a6472` | `#e5e9ef` / `#9ba5b3` | 正文 / 次级文字 |
| `--line` / `--line-strong` | `#d9dee4` / `#b3bcc7` | `#2c333d` / `#3f4854` | 分隔 / 边框 |
| `--accent` / `--accent-soft` | `#2f6fd0` / `#eaf1fb` | `#7aa7ff` / `#1d2837` | 强调、主链路 |
| `--chip` | `#f3f6f9` | `#20262e` | 代码块、表头 |
| `--ok` / `--no` / `--warn`（各带 `-soft`） | 绿 / 灰 / 棕橙 | 亮绿 / 亮灰 / 暖橙 | 图里的「是 / 否 / 部分」 |

- 字号阶梯：`h1 27` / `h2 20` / `h3 15.5` / 正文 `15`（行高 1.72）/ 表 `13.8` / 图注 `13` / SVG 内 `13` + `11.5`。
- 正文行宽 **78ch**，lead 72ch：宽屏下也不要让一行超过 80 个汉字。
- 每节 `h2` 有 `scroll-margin-top: 72px`（否则固定页头会盖住跳转锚点）。
- 卡片/提示框圆角 10，内边距 12–15；不要加阴影（打印会脏）。

---

## 3. 正文写法（序章验证过的四条）

1. **每节先回答一个问题，再给材料。** 序章每节开头一句就是「这节回答什么」，
   末尾用 `callout` 或一句话收边界（「本节不写 API 参数」）。
2. **矩阵信息用表格，不用段落。** 定位（4 职责 × 3 类）、pass（12 趟 × 4 列）、API 分层（3 层 × 4 列）都是表。
   表格同时是图的**文字等价物**（照无障碍要求：新信息不能只存在于图里）。
3. **定位类内容用「一句话 / 不是什么 / 三种使用者」三段式**，这是序章被认可的结构，后面章节别自创。
4. **术语只解释一次**：第 1 章 Tutorial 是唯一解释处，其它章节写「见 Tutorial §x」。
   同一概念两处解释，半年后必然互相矛盾。

写法上的硬约束：
- 不写「旧实现是…」「已删除」「MVP 边界」这类迭代痕迹（读者不关心我们的版本史）。
- 限制就直述：「背景面是斜壁/竖壁时偏差约 18%/38%，这是模型的固有限制」。
- 不承诺未实现的能力：没做的写进「待办」，不写成既成事实。

---

## 4. 图画法（内联 SVG 配方）

### 4.1 为什么必须内联

| 需求 | 内联 SVG | PNG 贴图 |
|---|---|---|
| 深色主题下不变白底 | ✅ 颜色走 CSS 变量 | ❌ 固定白底 |
| 放大/高分屏不糊 | ✅ 矢量 | ❌ 糊 |
| PR 里能 review | ✅ 文本 diff | ❌ 二进制 |
| 文字可搜索/可朗读 | ✅ 真文本 | ❌ 图片 |
| 单文件双击即开 | ✅ 同文件 | ❌ 多文件依赖 |

### 4.2 画布与栅格

- `viewBox` 宽度取 **760 / 980 / 1080** 三档（对应：矩阵图 / 双栏泳道 / 三列流程）。
  正文最大 1040px，缩放比 ≈ 0.96–1.0，所以 **SVG 内 11.5px 的字在屏幕上就是 11–12px**，别再往下压。
- 三列流程（图 4）用固定栅格，改图时只改行不改列：

  | 列 | x 范围 | 宽 | 内容 |
  |---|---|---|---|
  | 任务列 | 40–400 | 360 | pass 盒（标题 + 1~2 行副标）|
  | 产出列 | 444–784 | 340 | 纹理/缓冲 chip |
  | 说明列 | 804–1040 | 236 | 「谁读它」 |

- 盒规格：`pass 360×54`（三行文字用 66）/ `chip 340×46~58` / 圆角 8 / **文字左内边距 16**。
- 行间距：盒间 24–44（含箭头），同类行保持一致；阶段之间加 `11px` 的分组标签 + 1px 分隔线。
- 画布上下左右留 **≥ 20px** 余量。序章踩过：注释基线压在 `viewBox` 底边 → 下缘被裁。

### 4.3 文字预算（防溢出，先算再写）

> **一行最多字数 ≈ (盒宽 − 32) / 字号**

- chip 宽 340、字号 11.5 → 约 **26–28 个汉字**。
- pass 盒宽 360、副标 11.5 → 同样约 28 字。
- 超了就**换行**（另起一个 `<text>`，y 加 18–19），或者**删字**，绝不要把字号往下调。
- 每张图至少留一条「最长行」自检：把最长的那句在浏览器里量一遍（见 §5.3 脚本会直接报越界）。

### 4.4 配色语义（不要彩虹）

| 角色 | 用色 | 例 |
|---|---|---|
| 普通节点 | `--panel` 底 + `--line-strong` 边 | 图 4 的 4/5/6 趟 |
| 产出/数据 | `--chip` 底 + `--line-strong` 边 | 所有纹理 chip |
| 主链路/主角 | `--accent-soft` 底 + `--accent` 边 | 主 3D、合成、单频泳道 |
| 禁止/危险 | `--warn-soft` 底 + `--warn` 边 | 图 3 底部硬禁令 |
| 强调一整列 | **只上底色，不描边** | 图 1 的 JPOV 列 |

**教训（图 1）**：一开始给 JPOV 列标题加了「圆角 + 描边」的框，被读成 tab/按钮，
还让表头分隔线在该列断开。改成纯底色条后一次过。**强调用底色，不要用外框。**

### 4.5 连接线与标记

- **先画线，后画盒**，箭头才不会压在盒子上。
- 每个 `<svg>` 自己一组 marker，id 加图前缀（`m1` / `m2` / `m3` / `m4`）：
  同一页面多个 SVG 共用 `#arrow` 会静默串用别人的定义（id 是全局的）。
- 主线用 `--accent`，旁路/可选流程用**虚线** `stroke-dasharray="6 4"`；图例只写这两句就够。
- 箭头端点留 6px 空隙到盒子边缘，别贴着描边。

### 4.6 文字与无障碍

- 根节点：`role="img"` + `aria-labelledby="figN-title figN-desc"`，内部第一个子元素是 `<title>` 与 `<desc>`。
- 用 `<text>` 排版，不要用 `<foreignObject>`（打印与旧浏览器行为不一致）。
- SVG 里**不要用 `<b>` / `<strong>`**（不生效），要用 `<tspan font-weight="600">`。
- **不要用 ⑪⑫ 这类圈数字**：本机只有 `Droid Sans Fallback` 一个中文字体，⑪⑫ 直接缺字变豆腐块。
  编号一律用普通数字 `1 阴影` / `11 高亮 → …`（序章因此全改过一遍）。
- 图注 `figcaption` 写「图 N　标题。」+ 一句读图指引（「实线=执行顺序，虚线=旁路」）。

---

## 5. 自检工具链（照抄可跑）

### 5.1 装环境（一次；容器重置后要重跑）

```bash
python3 -m pip install --break-system-packages playwright
python3 -m playwright install chromium        # 约 131 MB；启动失败再补 --with-deps
```

> 浏览器缓存在 `~/.cache/ms-playwright/`。容器重建/环境重置后，包和浏览器都可能没了
> （踩过一次：上午能用、下午 `ModuleNotFoundError: playwright`）——重跑上面两条即可，
> 别以为是文档里的脚本写错了。

### 5.2 出图（浅色 / 深色 / 窄屏）

```bash
cd tools/jpov/docs/manual && python3 - <<'PY'
from playwright.sync_api import sync_playwright
import pathlib
url = pathlib.Path("index.html").resolve().as_uri()
with sync_playwright() as p:
    b = p.chromium.launch()
    for scheme, w in (("light", 1440), ("dark", 1440), ("light", 900)):
        tag = f"{scheme}{w}"
        pg = b.new_page(viewport={"width": w, "height": 1000},
                        color_scheme=scheme, device_scale_factor=2)
        pg.goto(url); pg.wait_for_timeout(250)
        pg.screenshot(path=f"/tmp/m_{tag}.png", full_page=True)
        # ⚠️ 元素截图前必须隐藏 sticky 页头，否则它会盖住 figure 顶部（见 §7 第 1 条）
        pg.evaluate("document.querySelector('.topbar').style.display='none'")
        for i, fig in enumerate(pg.query_selector_all("figure"), 1):
            fig.screenshot(path=f"/tmp/m_{tag}_fig{i}.png")
        pg.close()
    b.close()
PY
```

截图只落 `/tmp`，**不要提交**（手册页是手写文本，不存任何位图产物）。

看图判定：**只认四类缺陷** —— 文字越界/贴边、缺字（豆腐块）、线与文字相交、标签重叠。
「留白偏多」「间距略紧」这类主观项，先量（§5.3）再决定改不改。

### 5.3 DOM 测量（比肉眼和视觉模型可靠）

一次报出：文字出画布、文字超出所属盒子、文字互相重叠。**改动后必跑。**

```bash
cd tools/jpov/docs/manual && python3 - <<'PY'
from playwright.sync_api import sync_playwright
import pathlib, json
url = pathlib.Path("index.html").resolve().as_uri()
JS = r"""
() => {
  const out = [];
  document.querySelectorAll('figure svg').forEach((svg, si) => {
    const vb = svg.viewBox.baseVal;
    const rects = [...svg.querySelectorAll('rect')].map(r => {
      const b = r.getBBox(); return {x:b.x, y:b.y, w:b.width, h:b.height, area:b.width*b.height};
    });
    const texts = [...svg.querySelectorAll('text')];
    texts.forEach(t => {
      const b = t.getBBox(), label = t.textContent.trim().slice(0, 44);
      if (b.x < vb.x-1 || b.y < vb.y-1 || b.x+b.width > vb.x+vb.width+1 || b.y+b.height > vb.y+vb.height+1)
        out.push({fig: si+1, kind: 'out-of-canvas', label,
                  bbox: [Math.round(b.x), Math.round(b.y), Math.round(b.width), Math.round(b.height)]});
      // 取「包含文字起点、面积最小」的盒子，量右侧/底部溢出
      const c = rects.filter(r => b.x >= r.x-1 && b.y >= r.y-1 && b.x <= r.x+r.w && b.y <= r.y+r.h)
                     .sort((a, q) => a.area - q.area);
      if (c.length) {
        const r = c[0];
        const oR = (b.x+b.width)-(r.x+r.w), oB = (b.y+b.height)-(r.y+r.h), oL = r.x-b.x;
        if (oR > 2 || oB > 2 || oL > 2)
          out.push({fig: si+1, kind: 'overflow', label, oR: Math.round(oR), oB: Math.round(oB), oL: Math.round(oL),
                    box: [Math.round(r.x), Math.round(r.y), Math.round(r.w), Math.round(r.h)]});
      }
    });
    const boxes = texts.map(t => ({label: t.textContent.trim().slice(0,30), b: t.getBBox()}));
    for (let i = 0; i < boxes.length; i++) for (let j = i+1; j < boxes.length; j++) {
      const a = boxes[i].b, d = boxes[j].b;
      const ix = Math.max(0, Math.min(a.x+a.width, d.x+d.width) - Math.max(a.x, d.x));
      const iy = Math.max(0, Math.min(a.y+a.height, d.y+d.height) - Math.max(a.y, d.y));
      const inter = ix*iy, smaller = Math.min(a.width*a.height, d.width*d.height);
      if (inter > 0.18*smaller)
        out.push({fig: si+1, kind: 'text-overlap', a: boxes[i].label, b: boxes[j].label,
                  frac: +(inter/smaller).toFixed(2)});
    }
  });
  return out;
}
"""
with sync_playwright() as p:
    b = p.chromium.launch(); pg = b.new_page(viewport={"width":1440,"height":1000})
    pg.goto(url); pg.wait_for_timeout(200)
    print(json.dumps(pg.evaluate(JS), ensure_ascii=False, indent=1))
    b.close()
PY
# 期望输出：[]（空数组）
```

顺带查**页面级**横向溢出（表格最容易犯）：

```bash
cd tools/jpov/docs/manual && python3 - <<'PY'
from playwright.sync_api import sync_playwright
import pathlib, json
url = pathlib.Path("index.html").resolve().as_uri()
JS = """() => {
  const bad = [];
  document.querySelectorAll('main table, main pre, main figure svg').forEach(el => {
    if (el.scrollWidth > el.clientWidth + 2)
      bad.push({tag: el.tagName, sw: el.scrollWidth, cw: el.clientWidth,
                text: (el.textContent||'').trim().slice(0,40)});
  });
  return {bad, scrollW: document.documentElement.scrollWidth, clientW: document.documentElement.clientWidth};
}"""
with sync_playwright() as p:
    b = p.chromium.launch()
    for w in (1440, 1100, 900, 700):
        pg = b.new_page(viewport={"width": w, "height": 900})
        pg.goto(url); pg.wait_for_timeout(200)
        print(w, json.dumps(pg.evaluate(JS), ensure_ascii=False)); pg.close()
    b.close()
PY
# 期望：每个宽度都是 {"bad": [], "scrollW": <w>, "clientW": <w>}
```

### 5.4 对比度（正文与图里的小字都要过 AA 4.5:1）

```bash
cd tools/jpov/docs/manual && python3 - <<'PY'
from playwright.sync_api import sync_playwright
import pathlib, json
url = pathlib.Path("index.html").resolve().as_uri()
JS = r"""
() => {
  const lum = c => { const [r,g,b] = c.match(/[\d.]+/g).slice(0,3).map(Number).map(v => {
      v /= 255; return v <= 0.03928 ? v/12.92 : Math.pow((v+0.055)/1.055, 2.4); });
    return 0.2126*r + 0.7152*g + 0.0722*b; };
  const ratio = (a,b) => { const l1 = lum(a), l2 = lum(b); const [h,l] = l1 > l2 ? [l1,l2] : [l2,l1];
    return +((h+0.05)/(l+0.05)).toFixed(2); };
  const cs = el => getComputedStyle(el);
  const fill = el => cs(el).fill;              // SVG 文字/矩形看 fill
  const color = el => cs(el).color;            // HTML 元素看 color
  const rows = [];
  const svg = document.querySelector('figure svg');
  ['c1-yes', 'c1-no', 'c1-part'].forEach(k => {
    const t = svg.querySelector('.' + k + '-t'), r = svg.querySelector('.' + k);
    rows.push({what: k, fg: fill(t), bg: fill(r), ratio: ratio(fill(t), fill(r))});
  });
  const note = svg.querySelector('.c1-note');
  rows.push({what: 'svg-note', fg: fill(note), bg: cs(svg).backgroundColor,
             ratio: ratio(fill(note), cs(svg).backgroundColor)});
  const cap = document.querySelector('figcaption');
  rows.push({what: 'figcaption', fg: color(cap), bg: cs(document.body).backgroundColor,
             ratio: ratio(color(cap), cs(document.body).backgroundColor)});
  return rows;
}
"""
with sync_playwright() as p:
    b = p.chromium.launch()
    for scheme in ("light", "dark"):
        pg = b.new_page(viewport={"width":1440,"height":900}, color_scheme=scheme)
        pg.goto(url); pg.wait_for_timeout(150)
        print(scheme, json.dumps(pg.evaluate(JS), ensure_ascii=False)); pg.close()
    b.close()
PY
```

序章实测基线（改完样式的对照值，别退化）：浅色 **4.65–6.0**、深色 **6.6–9.0**。

> ⚠️ 坑：`fill` 只对 SVG 元素有意义，对 HTML 元素拿到的是空值；根 `<svg>` 的颜色是
> CSS `background`，不是 `fill`。写检测脚本时这两处搞错会算出「黑底黑字 ratio=1」的假告警。

### 5.5 打印视图（PDF）

```bash
cd tools/jpov/docs/manual && python3 - <<'PY'
from playwright.sync_api import sync_playwright
import pathlib
url = pathlib.Path("index.html").resolve().as_uri()
with sync_playwright() as p:
    b = p.chromium.launch()
    pg = b.new_page(viewport={"width":1280,"height":900})
    pg.goto(url); pg.wait_for_timeout(200)
    pg.pdf(path="/tmp/manual.pdf", format="A4", print_background=True)
    # 也可以不打 PDF，只看打印样式：pg.emulate_media(media="print")
    b.close()
PY
python3 -m pip install --break-system-packages -q pypdf
python3 -c "from pypdf import PdfReader; print('pages', len(PdfReader('/tmp/manual.pdf').pages))"
```

打印必须满足：**页头与目录 `display:none`**、图表 `break-inside: avoid`、行不断在表格行中间
（`tr { break-inside: avoid }`）。序章基线：**A4 9 页**。

---

## 6. 提交前检查清单

- [ ] 结构：0 个 `<script>`、0 个 `src=`、0 个 `<img>`、无 `http(s)` 外链（`xmlns` 除外）
- [ ] 锚点：所有 `href="#x"` 的 `id` 存在；`aria-labelledby` 的目标存在
- [ ] 每节：开头一句「本节回答什么」，结尾一句边界
- [ ] 每张图：`role="img"` + `<title>` + `<desc>` + figcaption；正文有文字等价物
- [ ] 每张图：§5.3 的检测输出为 `[]`；最长那行离盒边 ≥ 4px
- [ ] 页面：1440/1100/900/700 宽下 `scrollWidth == clientWidth`
- [ ] 对比度：浅色/深色都 ≥ 4.5:1
- [ ] 深色：没有「深底 + 深灰字」，没有硬编码白色/黑色（一律走变量）
- [ ] 打印：页头/目录隐藏、图与表不被拦腰截断
- [ ] 事实：pass 顺序、CLI 参数、开关名逐条对过当前 `main`（§8 的方法）
- [ ] 没有迭代痕迹：不写「旧实现」「已删」「TODO」「本 PR」
- [ ] 文件末尾有换行；`git diff --stat` 里没有临时文件、没有 `output/` 产物

---

## 7. 踩坑记录（都是这次真踩的）

| # | 现象 | 根因 | 对策 |
|---|---|---|---|
| 1 | 图 4 第一行「标题消失」，反复怀疑代码 | `element.screenshot()` 会滚动元素，**sticky 页头**压在元素顶部 | 元素截图前 `topbar.style.display='none'`；或先按 DOM 量 bbox 再下结论 |
| 2 | 表格在 1440 宽也被横向裁切 | `table { display:block; overflow-x:auto }` + 表头 `white-space:nowrap` ⇒ 内容宽度超出即滚动 | `display` 保持 table、`table-layout:auto`、去掉表头 nowrap、`overflow-wrap:break-word` |
| 3 | ⑪⑫ 显示成空心方块 | 容器只有 `Droid Sans Fallback`，无这些圈数字 | 编号一律用普通数字；「✕」这类符号先验证再用 |
| 4 | SVG 里加粗无效 | SVG 不认 `<b>` | `<tspan font-weight="600">` |
| 5 | 强调列像 tab/按钮，表头分隔线断开 | 用了圆角+描边的外框 | 只上底色条，不加框 |
| 6 | 视觉模型报「文字溢出/对比度低」，实际没问题 | 模型在缩略图上估算，易把滚动截断、视图边界当缺陷 | **先用 §5.3/§5.4 量**；量不出来再当缺陷处理 |
| 7 | 长句压在盒边上 | 凭感觉写标签 | 写之前按 §4.3 算字数预算 |
| 8 | 图注被画布切掉一半 | 最后一行基线 = `viewBox` 高度 | 图底部留 ≥ 20px |
| 9 | 打印出来图注/卡片被拦腰截断 | 没写分页规则 | `figure/table/blockquote/.callout/pre { break-inside: avoid }`、`tr { break-inside: avoid }` |
| 10 | 检测脚本报「黑底黑字 ratio=1」 | 对 HTML 元素取了 `fill`（空值）、对根 `<svg>` 取 `fill`（不是背景色） | HTML 用 `color`/`backgroundColor`，SVG 文字用 `fill`、画布用 `backgroundColor`（§5.4 已是修好的版本） |

---

## 8. 事实核对方法（写「管线 / 线程 / API」类章节必做）

```bash
cd tools/jpov

# 1) pass 顺序与触发条件：直接读 Renderer::Render 的函数体，按出现顺序抄
awk '/^void Renderer::Render/,/^}$/' src/renderer.cc \
  | grep -n "ScopedPass\|Draw[A-Za-z]*Pass\|Ensure[A-Za-z]*FBO\|glBindFramebuffer"

# 2) 中间纹理的格式与用途：看成员声明上的注释（比 shader 好读）
grep -n "RGBA16F\|R32F\|MRT\|ssr_attr\|scene_depth" src/renderer.h

# 3) 线程：库自身到底开不开线程（不要凭印象）
grep -rn "std::thread\|std::async\|pthread_create" src interface include

# 4) 一帧入口签名 / 授时
grep -n "OneIteration\|GetJPOVTime\|frame_index" include/jpov/jpov.h | head -20

# 5) 线程模型的口径（设计文档比代码注释更完整）
sed -n '1,60p' docs/jpov_engine_integration.md
```

规矩：**手册里的每条事实都要能追到行号或设计文档小节**。追不到的，不写。

---

## 9. 章节交接（第 1–5 章的图怎么安排）

| 章 | 图 | 说明 |
|---|---|---|
| 1 Tutorial | 1 张「一帧的三段」时序（输入 → 填命令 → 画完） | 概念章尽量少图，靠例子；沿用图 2 的左列节奏 |
| 2 运行模型 | **复用图 3**（单频/双频） | 不重画；正文引用 `#threads`，本章只讲「宿主职责边界」 |
| 3 管线 | **复用图 4**，另加一张「纹理尺寸与开关矩阵」 | 尺寸/格式类信息用表，不要塞进图 |
| 4 绘制入口 | 每类入口一张小表（签名/默认值/依赖） | 图只在「2D 与 3D 为什么不互相遮挡」处画一张叠层示意 |
| 5 工具 | 每个工具：命令块 + 参数表（先手工维护） | 若要真截图，需引 `manual/assets/*.png` —— **会破坏单文件性，先在 PR 里讨论** |

写作顺序建议：3 → 2 → 1 → 4 → 5。理由：3 章能直接复用图 4，先把「管线口径」钉死，
后面 Tutorial 解释概念时不容易跑偏。

---

## 10. 不做什么（边界）

- **不加 JavaScript**：目录用锚点，主题跟系统。scroll-spy 的代价（一屏 JS + 无障碍回归）不值。
- **不引外部字体 / CDN / 图标库**：一旦离线或 dist 里就废；字体走系统栈（含 `Droid Sans Fallback`）。
- **不引入构建步骤**：HTML 直接进 Git，改完刷新就能看。
- **不提前抽象**：出现第 2 页再抽 `manual.css`；现在一页，样式内联。
- **不在图里塞新信息**：图只用来加速理解，文字等价物必须完整。
