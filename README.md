# 星期八 EighthDay

> 让每一天，都多一点星期八。

孩子不知道玩什么？打开「灵感盲盒」抽一张绘本卡，还能让小智开口陪着玩。想学写字，喊一声「教我写智字」，田字格里一笔一笔演给你看。写作业要计时、早上出门要提醒、顺手听首歌看个天气，全都装进微雪这块 2.16 寸 AMOLED 桌面屏里。

**星期八 EighthDay** 基于开源项目 [小智（XiaoZhi）ESP32](https://github.com/78/xiaozhi-esp32) 二次开发，保留了原有的 AI 语音对话，面向书桌日常和儿童学习做了全套 480×480 触摸界面。

<p align="center">
  <img src="docs/images/home.png" width="210" alt="星期八首页" />
  <img src="docs/images/inspiration.png" width="210" alt="灵感盲盒" />
  <img src="docs/images/handwriting.png" width="210" alt="学写字" />
  <img src="docs/images/reminders-school.png" width="210" alt="日常提醒" />
</p>

- **适用开发板**：微雪 `Waveshare ESP32-S3-Touch-AMOLED-2.16`（480×480 触摸屏）
- **文档入口**：[功能介绍](docs/功能介绍.md) · [首次烧录与使用教程](docs/首次使用教程.md) · [在线音乐 MCP 配置](#在线音乐-mcp)

---

## 核心功能

### 学写字

对着设备说「教我写智字」，联网实时拉取拼音、部首、笔画和释义，在田字格里动态演笔顺，也能直接上手描红、自由写字、滑动查字典。支持 `0.5x / 1x / 2x` 调速和「上一笔 / 下一笔」逐笔回看，不局限内置字库，生僻字也能查。

<p align="center">
  <img src="docs/images/handwriting.png" width="240" alt="学写字实时演示智字" />
</p>

### 灵感盲盒

打开就抽一个儿童友好活动，配 3D 绘本插图，没有大段文字。内置 28 个画画、手工、猜谜、记忆、运动与亲子玩法（13 张本地插图），点「开始挑战」一屏一步带着做，点「陪我玩」让小智语音连续互动。抽卡、筛选和分步挑战**可离线玩**，语音讲解与陪玩需联网。

<p align="center">
  <img src="docs/images/inspiration.png" width="210" alt="灵感盲盒" />
  <img src="docs/images/inspiration-challenge.png" width="210" alt="分步挑战" />
  <img src="docs/images/inspiration-play.png" width="210" alt="小智陪我玩" />
  <img src="docs/images/inspiration-celebrate.png" width="210" alt="完成庆祝" />
</p>

### 计时器

点屏幕 `1 / 3 / 5 / 10 分钟` 或直接语音倒计时。离线能正常计时响铃；联网时剩 10% 会提前提醒，到点由小智播报并问要不要关闭或延长，没关的话每分钟提醒一次超时。

<p align="center">
  <img src="docs/images/timer.png" width="240" alt="计时器" />
</p>

### 日常提醒

自带 12 个生活习惯模板（起床、刷牙、喝水、检查书包、睡觉等），也支持自定义与夜间安静时段；内置可编辑的 5 步「上学准备」流程（周末自动暂停）和「喝水提醒」确认记录（仅记点击确认，不代表真实饮水量）。所有提醒保存在本机，**断网重启照常触发**；联网后可直接语音新建、修改和取消。

<p align="center">
  <img src="docs/images/reminders.png" width="210" alt="日常事项" />
  <img src="docs/images/reminders-school.png" width="210" alt="上学准备" />
  <img src="docs/images/reminders-water.png" width="210" alt="喝水提醒" />
</p>

---

## 6 套内置主题

点首页左上角彩色小圆点、进「设置 → 界面主题」，或直接对小智说「把主题换成暗黑活力橙 / 晨曦蜜桃杏」都能秒切，重启自动记住。

| 暗黑活力橙 | 鼠尾草浅绿（默认） | 晨曦蜜桃杏 |
| :---: | :---: | :---: |
| <img src="docs/images/theme-5-orange.png" width="210" alt="暗黑活力橙" /> | <img src="docs/images/theme-0-sage.png" width="210" alt="鼠尾草浅绿" /> | <img src="docs/images/theme-1-peach.png" width="210" alt="晨曦蜜桃杏" /> |
| `#000000 → #0A0A0C` · 强调 `#FF5500` | `#B2D0C0 → #F4F8F5` · 强调 `#539B79` | `#F2B99E → #FAF6F0` · 强调 `#E87A50` |

| 奶油暖阳黄 | 柔雾晴空蓝 | 极简高级灰 |
| :---: | :---: | :---: |
| <img src="docs/images/theme-2-butter.png" width="210" alt="奶油暖阳黄" /> | <img src="docs/images/theme-3-sky.png" width="210" alt="柔雾晴空蓝" /> | <img src="docs/images/theme-4-slate.png" width="210" alt="极简高级灰" /> |
| `#F4D799 → #FBF8F1` · 强调 `#E59A38` | `#B4D2EC → #F4F7FB` · 强调 `#4A90D9` | `#4A4E57 → #F2F3F5` · 强调 `#3B82F6` |

---

## 更多小应用

| AI 语音对话 | 闹钟 | 在线音乐 | 天气 | 设置 |
| :---: | :---: | :---: | :---: | :---: |
| <img src="docs/images/ai-chat.png" width="145" alt="AI 语音对话" /> | <img src="docs/images/alarm.png" width="145" alt="闹钟" /> | <img src="docs/images/music.png" width="145" alt="在线音乐" /> | <img src="docs/images/weather.png" width="145" alt="天气" /> | <img src="docs/images/settings.png" width="145" alt="设置" /> |
| 喊「你好小智」聊天控设备 | 离线响铃，联网小智语音叫醒 | 语音点歌，本机播 MP3 | 实时温度、逐小时与四天预报 | 主题、亮度、音量与配网 |

完整图文介绍见 [功能介绍](docs/功能介绍.md)。

---

## 烧录与第一次使用

仅适配 **Waveshare ESP32-S3-Touch-AMOLED-2.16**（16MB Flash / 8MB Octal PSRAM / 480×480 AMOLED），其他板型不可通刷。

1. 插上支持传数据的 Type-C 线，用 Chrome / Edge 打开 [esptool-js 网页烧录工具](https://espressif.github.io/esptool-js/)；
2. 首次刷机先点 `Erase Flash`，再将合并固件 `merged-binary.bin` 写入 **`0x0`**（分文件 5 个精确地址见教程）；
3. 重启后手机连 `Xiaozhi-XXXX` 热点（访问 `http://192.168.4.1`）配好 2.4GHz Wi-Fi，去 [xiaozhi.me](https://xiaozhi.me) 填屏幕 6 位码绑定即可开玩。

零基础完整步骤看 👉 [首次使用与烧录教程](docs/首次使用教程.md)。

---

## 在线音乐 MCP

固件不内置曲库，语音点歌需搭配第三方开源项目 **xiaozhi-mcp-music**：

- 项目地址：https://github.com/ABUGG-007/xiaozhi-mcp-music

在电脑或 NAS 上跑起 `python bridge.py`（Windows 双击 `run.bat`，需保持运行；`.env` 中 `LOCAL_PLAYER=none`、`AUTO_PLAY_LOCAL=false`），并在 `xiaozhi.me` 角色提示词中引导大模型：**先调音乐 MCP 拿到音频直链，再调设备端 `self.music.play_url` 播放**。受版权、VIP 和免费音源波动影响，部分歌曲可能无法播放。

详细配置和可直接复制的提示词见 [首次使用教程 · 第 6 节](docs/首次使用教程.md#6-在线音乐-mcp-配置)。

---

## 开源基础与致谢

星期八基于开源项目 **小智（XiaoZhi）ESP32** 二次开发：

- 上游仓库：https://github.com/78/xiaozhi-esp32

感谢小智原作者（[78](https://github.com/78)）及开源社区贡献者。本项目为社区二次开发，**非小智官方产品或官方分支**。

- **源自上游小智**：ESP-IDF 底层框架、音频与回声消除管线、唤醒词、WebSocket / MQTT+UDP、Wi-Fi 配网与 OTA、MCP 协议框架及小智云端接入。
- **星期八新增**：480×480 双页桌面 UI 与 6 套 NVS 持久化主题、学写字、灵感盲盒（28 活动 + 13 本地插图）、语音提醒计时器、日常提醒（12 模板 + 上学准备 + 喝水确认）、闹钟语音播报、设备端流式 MP3 播放器（`self.music.*`）与天气页。

完整保留上游 **MIT License** 及原有版权声明，详见 [LICENSE](LICENSE)。
