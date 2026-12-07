<div align="center">

# 随动展台

**ESP32-S3 Touch AMOLED · 互动枪械展台**

四款程序化枪械模型 · 两种装填机制 · 480 × 480 双页交互 · 网页与实机同源

[**简体中文**](README.md) · [English](README.en.md)

![License](https://img.shields.io/badge/license-MIT-3da639)
![Platform](https://img.shields.io/badge/platform-ESP32--S3-e7352c)
![Web](https://img.shields.io/badge/web-Three.js%20%2B%20Vite-1e90ff)

<img src="docs/acceptance/selector-ui/t1-desktop-selector.png" width="920" alt="随动展台网页模拟器：设备画面、型号目录、模拟转板与 BOOT / PWR / KEY 三键">

*网页模拟器：设备画面、型号目录、模拟转板与 BOOT / PWR / KEY 三键*

</div>

随动展台是一套运行在 2.16 英寸 480 × 480 AMOLED 触摸屏上的互动枪械展台。沙漠之鹰、Glock 17、1911 与左轮（Colt Python）四款展品都可以点按开火、拖动把玩、换弹、拆成悬浮爆炸视图，并跟随设备姿态 360° 环视。

项目同时提供**网页模拟器**与 **ESP32-S3 实机固件**。两端共享同一套模型、参数、状态机和验收样例；固件画面不是另做的简化版，而是把网页的 Three.js 场景按 480 × 320 逐帧烘焙成 1,468 条 JPEG 图集，再由与网页逐字段对齐的状态机取帧显示。实机与网页的 392 幅对照画面 PSNR 为 **37.69–38.44 dB**。

## 当前进度

| 阶段 | 状态 | 交付内容 |
| --- | --- | --- |
| **A · 网页模拟器** | ✅ 完成。W01–W07、W09 通过，W08 部分验收 | `web/`、38 项自动化测试、[验收记录](docs/acceptance/WEB_ACCEPTANCE.md) |
| **B · ESP32-S3 固件** | ✅ 完成并实机验证 | `firmware/`、[可烧录交付包](deliverables/ESP32-S3-Touch-AMOLED-2.16/README.md)、[验证记录](deliverables/ESP32-S3-Touch-AMOLED-2.16/VERIFICATION.md) |

**本轮主要改动（2026-12）**

- 四款枪械全部替换为各自独立、内嵌 PBR 贴图的程序化 CAD 展品；银色沙漠之鹰近景版含 37,066 个三角面与 9 张内嵌贴图。
- 网页新增选型页、型号目录、模拟转板、大图查看、手机体感入口，以及每款独立的余量与射击计数。
- 固件采用 `0xFE0000` 应用分区与 480 × 320 JPEG 图集，1,468 条记录（约 15.28 MB）装进 16 MB Flash，剩余约 123 KB。
- 完成 32/32 开机自检、392 幅双端画面对照、889 + 332 项主机测试与全部 1,468 张 JPEG 解码复核。
- 新增 `shared/catalog.json` 与 `shared/scenarios.json`，作为网页与固件共用的型号、展开参数和跨端验收样例。

## 功能亮点

- **四款可辨认的展品**：沙漠之鹰、Glock 17、1911、左轮各有独立网格、材质与轮廓，支持选型页预览和爆炸视图。
- **两种装填手感**：前三款整组换匣、动作结束一次补满；左轮甩出转轮逐格装填，已亮起的格数在切页、息屏后保留。
- **完整开火反馈**：后坐、枪口焰、抛壳、烟雾、枪声与射击计数；最后一发打完滑套后挂，空仓可拉开 / 放回滑套。
- **爆炸视图**：多个外观组悬浮，转动设备或拖动画面可 360° 环视，跨过 0°/360° 连续，换握不丢观察角。
- **体感与触摸**：板载 QMI8658 六轴 / 手机 DeviceOrientation；桌面提供模拟转板与 BOOT、PWR、KEY 三枚虚拟键。
- **双端一致**：网页 `state.ts` 与固件 `exhibit_state.c` 逐字段对照，共享 `catalog.json`、`scenarios.json` 和同一批音效素材。
- **离线可运行**：模型、贴图、音频全部本地打包，网页无需账户与联网素材。

## 四款展品

| 型号 | 原型 | 装填方式 | 容量 | 外观组 | 识别点 |
| --- | --- | --- | ---: | ---: | --- |
| 沙漠之鹰 | Desert Eagle Mark XIX .50 AE | 弹匣 · 整组替换 | 7 | 7 | 厚重轮廓、拉丝不锈钢、环绕式橡胶握把 |
| Glock 17 | Glock 17 Gen 4 | 弹匣 · 整组替换 | 17 | 6 | 方正上缘、哑光聚合物握把、七道防滑槽 |
| 1911 | Colt M1911A1 .45 ACP | 弹匣 · 整组替换 | 7 | 8 | 修长钢制轮廓、胡桃木握把片、外露击锤 |
| 左轮 | Colt Python .357 Magnum | 转轮 · 逐格装填 | 6 | 7 | 六道凹槽转轮、外摆吊架、黑色菱格纹握把 |

四款模型均由 `scripts/build_*.py` 程序化生成，随仓库 MIT 许可分发。每份 GLB 内嵌网格、材质与贴图，网页与固件共用同一份美术源。

## 两种模式与操作

| 输入 | 互动模式 | 爆炸视图 |
| --- | --- | --- |
| 点按模型区 | 开火。有余弹时减一；空仓只播放空击提示 | 按住画面可固定视角并换握 |
| 左右拖动 | 有余弹时把玩摆动；空仓时一档一停拉开 / 放回滑套；左轮转轮跟手，一格 60° | 绕整组模型水平环视 |
| 上下拖动 | 换弹（也可按 `R`）。弹匣款整组替换并一次补满；左轮甩出转轮逐格装填 | 向上 / 向下环视，可看顶面与底面 |
| `BOOT` / `B` | 打开选型页；选型页内翻页 | 同左，换款后保持展开 |
| `KEY` / `K` / `空格` | 开火；选型页内确认 | 收拢并开火 |
| 长按 `KEY` / 「回正」 | 以当前握姿重新设定中位，镜头回到默认构图 | 保持展开，平滑回到默认三分之四视角 |
| `PWR` / `P` | 息屏 / 唤醒，唤醒后保留型号与余量 | 同左，保留休眠前的观察角 |
| 声音图标 | 静音 / 取消静音 | 同左 |
| 「换弹」/「无限」 | 切换余量模式，各型号余量独立保存 | — |
| 顶部型号名 | 打开选型页 | 同左 |

一次按下到抬手只消费一个手势：横滑不扣余量，纵滑不会在结尾附带一次点击反馈；装填过程中切页、息屏或换型会取消未完成动作，已完成的左轮格数保留。

## 画面

**四款展品与两种模式**

<img src="docs/acceptance/model-art-live.jpg" width="920" alt="1911 互动模式与左轮爆炸视图实拍">

**银色沙漠之鹰近景**

<img src="docs/acceptance/silver-desert-eagle-views.jpg" width="920" alt="银色沙漠之鹰正侧视、斜视与五组外观件展开">

**开火逐帧：网页与实机对照**

<img src="deliverables/ESP32-S3-Touch-AMOLED-2.16/fire-sequence.png" width="920" alt="Glock 17、沙漠之鹰、1911 与左轮的开火逐帧对照">

**爆炸视图、展开过渡与 360° 环视**

<img src="deliverables/ESP32-S3-Touch-AMOLED-2.16/exploded-view.png" width="920" alt="网页与实机的爆炸视图、展开过渡和环视对照">

**换弹、滑套与转轮逐格装填**

<img src="deliverables/ESP32-S3-Touch-AMOLED-2.16/reload-slide-slots.png" width="920" alt="换弹、滑套与转轮装填的网页实机对照">

**转轮角度特写（每格 7.5° 一帧）**

<img src="deliverables/ESP32-S3-Touch-AMOLED-2.16/revolver-dial.png" width="920" alt="左轮转轮 0° 至 52.5° 的逐帧放大对照">

**网页与实机默认视角**

<img src="deliverables/ESP32-S3-Touch-AMOLED-2.16/desktop-and-device.png" width="760" alt="四款模型在网页模拟器与 ESP32-S3 实机上的默认视角对照">

## 快速开始

### 网页模拟器

需要 Node.js 24（本次开发环境为 Node.js 24.19.0、npm 11.17.0）。在仓库根目录运行：

```sh
npm --prefix web ci
npm --prefix web run dev -- --host 127.0.0.1 --port 5173 --strictPort
```

打开 [http://127.0.0.1:5173](http://127.0.0.1:5173)。默认显示 Glock 17；按 `B` 打开选型页，`K` 确认 / 开火，`R` 换弹，`P` 息屏，`Esc` 返回。页面右侧提供型号目录、模拟转板与「开启体感」入口，也可直接用 `?view=selector`、`?view=exploded`、`?view=side`、`?view=oblique` 打开对应视图。

```sh
npm --prefix web test          # 38 项自动化测试
npm --prefix web run build     # 生产构建，产物在 web/dist/
```

手机体感需要 HTTPS 安全上下文：

```sh
npm --prefix web run dev -- --mode phone --host 0.0.0.0 --port 5173 --strictPort
```

在手机打开终端输出的局域网 HTTPS 地址并信任测试证书，点击「开启体感」授权。详细说明见 [`web/README.md`](web/README.md)。

### ESP32-S3 固件

目标板为微雪 **ESP32-S3-Touch-AMOLED-2.16**（CO5300 480 × 480 AMOLED、CST9220 触摸、QMI8658 六轴、ES8311 音频、AXP2101 电源管理，8 MB PSRAM / 16 MB Flash）。可烧录包在 [`deliverables/ESP32-S3-Touch-AMOLED-2.16/`](deliverables/ESP32-S3-Touch-AMOLED-2.16/README.md)：

```sh
python -m esptool --chip esp32s3 --port COM4 --baud 921600 \
  write_flash --flash_mode dio --flash_size 16MB --flash_freq 80m \
  0x0 bootloader.bin 0x8000 partition-table.bin 0x20000 exhibit-app.bin
```

> 把 `COM4` 换成实际串口。分区表把应用分区扩大到 `0xFE0000`，**必须与应用一起烧录**；单独烧应用会因分区不足失败。

从源码构建（ESP-IDF 5.5.3）：

```sh
powershell.exe -NoProfile -File firmware/tools/idf.ps1 build
```

首次构建会按 `firmware/main/idf_component.yml` 与 `dependencies.lock` 拉取 LVGL、BSP、JPEG 解码等组件。烧录与操作的完整说明见[固件交付说明](deliverables/ESP32-S3-Touch-AMOLED-2.16/README.md)。

## 工程结构

| 路径 | 内容 |
| --- | --- |
| [`web/`](web/) | Vite + TypeScript + Three.js 网页模拟器：双页 UI、手势、体感、音频与生产构建 |
| [`firmware/`](firmware/) | ESP-IDF 5.5.3 固件：板级驱动、状态机、软件取帧渲染、LVGL UI、字体与资源 |
| [`shared/`](shared/) | `catalog.json`（型号、容量、外观组、展开偏移、视角）与 `scenarios.json`（跨端行为样例） |
| [`assets/`](assets/) | 四款 GLB、21 段 WAV 音效与[素材署名](assets/CREDITS.md) |
| [`scripts/`](scripts/) | 程序化建模（1911 / Glock 17 / 沙漠之鹰 / 左轮）与音频制备脚本 |
| [`docs/`](docs/) | [开发计划](docs/DEVELOPMENT_PLAN.md)、[设计稿与动效说明](docs/design/ui-motion-plan.md)、[网页验收记录](docs/acceptance/WEB_ACCEPTANCE.md) |
| [`deliverables/`](deliverables/) | 可烧录固件、实机验证记录、双端对照图与 Sol 交接包 |

## 双端如何保持一致

```text
        web/src/scene.ts + Three.js 场景
                    │
         按 480 × 320 逐帧烘焙
                    ▼
   1,468 条 JPEG 图集（15.28 MB）
                    │
    shared/catalog.json + scenarios.json
                    │
   web/src/state.ts  ⇄  firmware/main/exhibit_state.c
                    │
                    ▼
   ESP32-S3：LVGL 480 × 480 UI + 中央 480 × 320 取帧视口
```

图集按用途分为 11 类：视角 140、选型 4、开火 432、最后一发 90、换匣 72、转轮装填 18、滑套 27、摆动 12、展开 36、环视 392、转轮角度 245，共 1,468 条；其中整帧 908 条、局部裁块 560 条。固件以 PSRAM 缓存热点帧，UI 以 50 Hz 运行，按键 / 触摸 / 六轴事件驱动同一状态机，渲染层只负责按状态与姿态取最近帧。

- **网页**：Vite 7、TypeScript 5.9、Three.js 0.180。模型首次选中时加载并在会话内复用；Web Audio 负责本地解码、播放、静音与动作取消。
- **固件**：ESP-IDF 5.5.3、LVGL 9、Waveshare BSP。中央视口为 RGB565 + 抖动，图集为 baseline JPEG（主质量 93，环视 92，转轮 91）；板载 PSRAM 缓存解码结果，冷启动时后台预解码。
- **共享行为**：型号、容量、装填样式、外观组名、展开偏移、默认视角与音效键来自 `catalog.json`；W03–W05 的计数、中断与重复事件由 `scenarios.json` 驱动两端测试。

## 实机验证

| 项目 | 结果 |
| --- | --- |
| 开机自检 | 32/32 通过；首帧解码约 49 ms；UI 50 Hz；空闲 PSRAM 约 1.27 MB |
| 双端画面对照 | 392 幅，PSNR 37.69–38.44 dB，MAE 2.40–2.57，低于 30 dB 的 0 幅 |
| 实时节奏 | 预热开火各步 0 / 53–64 / 88–99 / 125–139 / 165–179 ms；弹壳帧 246–280 / 320–344 / 400–422 / 500–524 / 621–644 / 760–784 / 844–861 ms |
| 主机测试 | 889 项状态机对照 + 332 项渲染器 / 转轮 / 缓存 / 回退测试 |
| 烘焙校验 | 58 项差异自检 + 35 个姿态的 245 张转轮角度帧 + 1,468 张 JPEG 全解码 |
| 网页测试 | `npm test` 38/38 通过；`npm run build` 通过 |

完整数据、逐帧记录与未覆盖项见[实机验证记录](deliverables/ESP32-S3-Touch-AMOLED-2.16/VERIFICATION.md)。

## 已知限制

- **姿态分档**：互动视角每俯仰 5°、偏航 6° 一档；爆炸视图赤道每 15°、其余四行每 20° 一档。转动设备时画面按档切换，不是连续变化。
- **转轮角度**：左右滑动时每格 60° 分 8 个角度（每档 7.5°）；快速滑动会跳过一两档。
- **冷启动**：刚切换型号或刚转过设备、该姿态帧仍在解码（约 0.5 s）时立刻点按，枪口焰可能晚约 40 ms，前几帧可能跳过。
- **画质取舍**：JPEG 质量 93（爆炸视图 92、转轮角度 91），屏幕为 RGB565 + 抖动；应用分区仅剩约 123 KB，再增加画面需下调质量或帧数。
- **尚待人工确认**：声音音量 / 音色、真实手指触控与 IMU 转动尚未在实机上人工实测；手机体感的授权、传感器轴向、横竖屏与切标签恢复仍需真机试玩（W08 部分验收）。

## 素材与许可

- 仓库代码与程序化生成的模型、贴图：**MIT**，见 [LICENSE](LICENSE)。
- 音效：**CC0 1.0**。射击、换弹、空枪击发与左轮开合取自 Ben Jaszczak 的 Free Firearms SFX Library；滑套与转轮部分片段取自 Freesound（Stoniac、vabadus、Guy_Personface）。少量 UI 提示音由 Web Audio 本地合成。
- 逐文件来源、剪辑区间、作者与加工说明见[素材署名](assets/CREDITS.md)。

## 文档

- [开发计划与两阶段规格](docs/DEVELOPMENT_PLAN.md)
- [网页验收记录（W01–W09）](docs/acceptance/WEB_ACCEPTANCE.md)
- [两页 UI 与 360° 悬浮浏览设计](docs/design/ui-motion-plan.md)
- [固件交付说明](deliverables/ESP32-S3-Touch-AMOLED-2.16/README.md) · [实机验证记录](deliverables/ESP32-S3-Touch-AMOLED-2.16/VERIFICATION.md)
- [网页启动与部署](web/README.md) · [素材署名](assets/CREDITS.md)

---

<div align="center">

四款模型、两种装填、一整圈视角——先在网页里试玩，再装进 480 × 480 的 AMOLED 展台。

</div>