# tools/jpov/fonts — demo 字体

开发期 viewer 用完整 `NotoSansCJK-Regular.ttc`（19.5 MB）。release demo 用子集：
`NotoSansCJK-DemoSubset.otf`（约 1.9 MB），`build_demo.sh` 会把它复制成
`fonts/NotoSansCJK-Regular.otf` 放到 exe 同级。

## 字符集（与 demo 源码解耦）

- **《通用规范汉字表》(2013) 8105 字**：数据文件 `togscc-8105.txt`，
  来源 <https://github.com/jaywcjlove/table-of-general-standard-chinese-characters>
  （`data/characters.txt`，MIT，许可证见 `togscc-LICENSE.txt`）。
- ASCII / Latin-1。
- 常用符号块：箭头、数学运算符、带圈数字、制表符、几何图形、CJK 标点、全角字符。
- **不扫描 demo 源码/README**；所有 demo（含 `sp_ui` 的文本输入）共用同一份。
  覆盖范围 = 通用规范汉字表 8105 + 上述符号；Ext-B 以外的常用/次常用/人名地名科技用字都在。

## 重新生成

```bash
tools/jpov/fonts/make_demo_font.sh
```

依赖：`fonttools`（`pip install fonttools`，仅生成时用；构建 demo 不需要）。
脚本取 `NotoSansCJK-Regular.ttc` 的 **face 2 = Noto Sans CJK SC**，输出 CFF OTF；
`stb_truetype` 可以直接读取（已验证中文 UI 无 tofu）。
