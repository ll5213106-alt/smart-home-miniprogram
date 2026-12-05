# 雅乐 · 智能家居微信小程序 + ESP8266

用微信小程序控制课程板上的继电器与触发式 MP3 模块：家居模式切换空调 / 风扇 / 电灯，音乐模式点选曲目并触发播放。板端与小程序通过公共 MQTT（默认 `broker.emqx.io`）通信。

**作者：姜乐（Jiang Le）**

效果预览见 [`screenshots/`](screenshots/)（界面 HTML 预览图，非开发者工具真机截图）。

## 目录结构

```
miniprogram/                 # 微信小程序（可直接用开发者工具导入）
  app.js / app.json / app.wxss
  project.config.json        # appid 默认为 touristappid，请自行替换
  pages/home/                # 「雅乐」音乐 / 控制页
  utils/mqtt.min.js          # mqtt.js 浏览器版（小程序用 wxs://）
board/smart_home_mqtt_v3/    # ESP8266 板端终版固件
  smart_home_mqtt_v3.ino
  u8g2_font_home_cn.h        # OLED 中文字库
  home_cn.map
  BUILD-LOG.txt
screenshots/                 # idle / playing 预览图
LICENSE
README.md
```

本仓库只保留**当前可运行的一套**小程序页面 + 对应板端 v3，不含历史实验稿与 UI 候选变体。

## 小程序如何导入

1. 安装[微信开发者工具](https://developers.weixin.qq.com/miniprogram/dev/devtools/download.html)。
2. 选择「导入项目」，目录选本仓库的 `miniprogram/`。
3. AppID：测试可用游客 `touristappid`；真机预览 / 发布请在 `project.config.json` 里改成你自己的 AppID（形如 `wxXXXXXXXXXXXXXXXX`），**不要**把 AppSecret 写进仓库。
4. 开发阶段：详情 → 本地设置 → 勾选「不校验合法域名…」（本项目 `urlCheck` 已为 `false`）。
5. 打开 `pages/home/home.js`，把顶部的 `TOPIC_PREFIX` 改成你自己的前缀（与板端一致）。
6. 真机发布时，在公众平台把 socket 合法域名加上你使用的 MQTT 服务（例如 `wss://broker.emqx.io`）。端口能否通过校验需自行实测。

## 板端如何配置

1. 用 Arduino IDE / `arduino-cli` 打开 `board/smart_home_mqtt_v3/`。
2. 安装库：**U8g2**、**PubSubClient**；开发板选 **NodeMCU 1.0 (ESP-12E)**。
3. 编辑 `smart_home_mqtt_v3.ino` 顶部宏：

| 宏 | 填写 |
|----|------|
| `WIFI_SSID` | `YOUR_WIFI_SSID`（仅 2.4 GHz） |
| `WIFI_PASS` | `YOUR_WIFI_PASSWORD` |
| `MQTT_HOST` / `MQTT_PORT` | 默认 `broker.emqx.io` / `1883`，可改自建 |
| `TOPIC_PREFIX` | 与小程序 `TOPIC_PREFIX` **完全一致** |

4. 烧录后串口 115200，应看到 Wi-Fi / MQTT 连接日志。
5. 可用 MQTT 客户端订阅 `<前缀>/#` 做联调。

### 模式与跳线（重要）

板子上的 J1 / J2 / J3 决定 D6 / D7 / D8 接到继电器还是 MP3：

- **家居模式**：跳线插继电器侧 → 远程/按键切换空调、风扇、灯；音乐只能触发第 1 首（A1=D5 直连）。
- **音乐模式**：J1 / J2 插语音侧 → 可切多首；继电器不可用。
- KEY2 长按约 2 秒切换模式（先全关）；模式会写入 EEPROM。

详情见固件文件头注释。

## MQTT 约定

| 主题 | 方向 | 内容 |
|------|------|------|
| `<prefix>/cmd` | 小程序 → 板 | `off` / `ac` / `fan` / `light` / `voice` / `get` |
| `<prefix>/state` | 板 → 小程序 | `0`–`3`（全关 / 空调 / 风扇 / 灯） |
| `<prefix>/online` | 板 → 小程序 | `1` 在线；断线遗嘱 `0` |
| `<prefix>/mode/cmd` | → 板 | `home` / `music` / `get` |
| `<prefix>/mode/state` | 板 → | `home` / `music` |
| `<prefix>/music/cmd` | → 板 | `play` / `play:N` / `stop` / `toggle` / `get` |
| `<prefix>/music/state` | 板 → | JSON，含 `playing`、`track`、`caps` 等 |

小程序默认连接 `wxs://broker.emqx.io:8084/mqtt`。公共 broker 任何人可订阅，请使用自己的 `TOPIC_PREFIX`，不要发送隐私内容。

## 硬件能力说明

- MP3 为 **LX-TRIG-MP3** 触发模块，无串口、无 BUSY 反馈；暂停 / 音量等按钮在小程序上会按 `caps` 变暗。
- 「正在演奏」时长由页面曲目 `dur` 与板端 `MUSIC_SHOW_MS` 估算。
- 曲目文案在 `home.js` 顶部的 `TRACKS` 数组，可按 TF 卡实际文件修改。

## 注意事项

- 勿把 Wi-Fi 密码、微信 AppSecret、阿里云密钥、MQTT 用户名密码写进本仓库；本公开副本已全部改为占位符。
- 板子连 MQTT 时按键可能短暂卡住（PubSubClient 阻塞特性）。
- `utils/mqtt.min.js` 为第三方 mqtt.js 的小程序适配副本。

## 许可

MIT License，版权所有 © 姜乐 (Jiang Le)。
