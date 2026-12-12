# 汉字数据来源与许可证

本目录下的 `hanzi_strokes.bin`、`hanzi_dict.bin` 由 `tools/hanzi/build_hanzi_data.py`
生成，存放的是**数据**，不含代码；运行时通过 assets 分区按需加载（PC 端从
`simulator/assets/` 读取同样的文件）。

## 1. 笔顺数据（hanzi_strokes.bin）

- 来源：<https://github.com/chanind/hanzi-writer-data>（版本 2.0.1，通过 jsDelivr 获取）
- 上游：该数据集派生自 **Make Me a Hanzi** <https://github.com/skishore/makemeahanzi>
- 许可证：**ARPHIC PUBLIC LICENSE**（Arphic 公共许可证，要求衍生数据同样以该许可证
  分发，并保留出处）。上游 `hanzi-writer` 代码为 MIT，但**字形数据**适用 Arphic 许可证。
- 本项目对数据的处理：把 SVG path 展平为折线、坐标统一缩放到 0..1000（y 轴翻转、
  按单字外框居中），打包为紧凑二进制；不做任何字形重绘或伪造。
- 分发要求：以本项目分发的固件包含该衍生数据时，需同时提供 Arphic 许可证全文
  （见 <https://github.com/skishore/makemeahanzi> 仓库内 `ARPHICPL.TXT`）与本说明。

## 2. 字典数据（hanzi_dict.bin）

- 基础释义/组词：**CC-CEDICT** <https://cc-cedict.org/>，许可证 **CC BY-SA 3.0**
  （署名 + 相同方式共享）。本工具只提取单字条目与以该字开头的两字词，并保留
  `source` 字段标注「CC-CEDICT」。
- 例句、易错点、记忆方法：**本项目人工撰写**（`tools/hanzi/curated.py`），
  未从网络抓取，标注为「CC-CEDICT + 人工整理」。
- 未收录例句的字，界面会显示「暂时没有例句」，不会用机器翻译凑数。

## 3. 重新生成

```bat
cd tools\hanzi
py -3 build_hanzi_data.py --fetch   :: 首次会下载笔顺 JSON（缓存到 data/strokes/）
py -3 build_hanzi_data.py           :: 之后只重新打包
```

生成后会同时写入 `main/hanzi/`（固件 assets 分区）与 `simulator/assets/`（PC 端）。

## 4. 体积

- 100 字：笔顺约 175 KB，字典约 60 KB（合计 ≈ 235 KB）
- 线性外推 1000 字：笔顺 ≈ 1.7 MB，字典 ≈ 0.6 MB（≈ 2.3 MB）
- 当前 `assets` 分区为 8 MB，同时放着语音模型与字体，**扩容前需实测剩余空间**，
  不能默认整本字典都能塞进去。

## 5. UI 字库（font_noto_sans_common_16_4.bin）

- 来源：`managed_components/78__xiaozhi-fonts/cbin/`（Noto Sans SC，SIL Open Font
  License 1.1），由项目自带的 `noto-fonts` 组件按 `common` 字符集（6845 字）生成。
- 用途：内置 16px 字库（`font_noto_sans_basic_16_4`）只覆盖 300 余字，缺字时 LVGL
  不绘制字形，文案会掉字。UI 正文统一改用它，运行时由 `AppUi::InitUiFonts()` 复制到
  PSRAM 后再建字体（避免 assets 重载导致字体悬空指针）。
- 体积：约 866 KB，放在 assets 分区，不占用 app 分区。

