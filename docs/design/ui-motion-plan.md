# 随动展台 · 两页 UI 与 360° 悬浮浏览

本文保存视觉参考和素材来源。交接入口是 [最终开发计划](../DEVELOPMENT_PLAN.md)，先交付可玩的网页模拟器，用户确认效果后再做 ESP32-S3 固件。

480 × 480 的屏幕只设「互动模式」和「爆炸视图」。按 KEY 后，几个外观大件从整体轮廓上拉开，各自悬浮。转动设备，镜头就绕整组模型走到侧面、背面或底面。停手时保留当前角度，所有部位始终处在同一场景中。

![互动模式和整组悬浮的爆炸视图](ui-overview.png)

[观看从 0° 转至 360° 的桌面动效](tilt-preview.gif)

## 页面与按键

| 输入 | 互动模式 | 爆炸视图 |
| --- | --- | --- |
| 转动设备 | 小幅视差。左右倾斜看侧面，前后倾斜看上沿或下沿 | 直接跟随设备的相对转角，连续绕整组展品旋转一周或多周。俯仰可看顶部和底部 |
| 轻点、横滑、纵滑模型区 | 轻点触发声画。横滑带动前三款的外壳，左轮则短暂转动圆筒外观。纵滑时前三款播放换匣动效并于结束时一次补满，左轮按圆形余量盘逐格补充，中断保留已完成格数 | 按住画面可暂时固定镜头并换握。若手指开始拖动，则由手指旋转整组模型。松手后以当前握姿继续体感环视 |
| BOOT 短按 | 换型号 | 换型号，继续以展开状态展示 |
| KEY 短按 | 展开模型，进入爆炸视图 | 从当前角度收拢，回到互动模式 |
| 右下「回正」或长按 KEY | 将当前握姿设为中位并回到默认构图 | 保持展开，平滑回到默认三分之四视角，将当前握姿设为新的起点 |
| PWR 短按 | 息屏或唤醒 | 同左。唤醒时保留休眠前的观察角度，按新的握姿接续 |

顶部显示型号、模式和静音按钮，中间约 480 × 296 px 留给模型。底部在互动模式显示余量，在爆炸视图提示「转动设备环视」。文字和按钮固定在屏幕坐标，角落按钮预留至少 84 × 84 px 触摸范围，PWR 长按由板载电源芯片处理。

## 六轴镜头与画面

- **一个固定的旋转中心。** 以全部展开件的整体中心为镜头支点，旋转时保留各件在三维空间中的相对位置。视角接近侧面时允许自然遮挡，接近画面边缘时平滑调整取景距离。用户可以看清哪些件在前、哪些在后。
- **两页有不同的体感规则。** 互动页从横向 ±18°、纵向 ±10° 的轻微视差起调。爆炸页由三轴角速度累计相对旋转，以四元数保存姿态，首轮测试采用 1∶1 角度增益。跨过 180° 后可继续同向旋转，经过顶视时画面保持连续。界面文字保持正向。
- **换握不会丢失观察角度。** 在爆炸页按住模型区固定镜头，把手腕转回舒适位置，松手时从刚才看到的角度接着转。手指拖动、长按换握和点右下「回正」共用同一套视角状态。纯平移的轻晃只在互动模式叠加短促视差。
- **用实机检查漂移。** QMI8658 提供三轴加速度和三轴角速度。用重力约束可观测的倾角，用角速度跟随旋转。绕重力轴的绝对朝向缺少磁航向参照，设计保留一键回正。暂停、息屏期间的角速度样本在恢复时丢弃。

## 首版四款模型

BOOT 依次循环沙漠之鹰、Glock、1911 和左轮。Glock 暂选 G17 轮廓，左轮暂选经典西部造型，便于与另外三款在小屏上拉开差异。下面四款候选的 Sketchfab 元数据均标为可下载、CC BY 4.0。三角面数已经核对，外观部位能否独立移动仍需导入检查。当前两页 UI 图稿使用原创示意道具「弧光 01」。

| 首版款式 | 在小屏上要保留的识别点 | 已核对的低模候选 |
| --- | --- | --- |
| 沙漠之鹰 | 厚重的上半部和折面上的金属高光 | Disme_B_red，1,688 个三角面。[Desert Eagle · PSX](https://sketchfab.com/3d-models/ps1-psx-style-desert-eagle-lowpoly-697b277695254870bc23a312868478ca) |
| Glock | 方正的上方轮廓和哑光握把之间的材质区别 | TastyTony，2,319 个三角面。[Low-Poly G17](https://sketchfab.com/3d-models/low-poly-g17-60efc54ac59e47d18bdff94b2f5144ff) |
| 1911 | 修长的金属侧面、与主体形成对比的握把饰板 | Colin.Greenall，806 个三角面。[Colt M1911 · PSX](https://sketchfab.com/3d-models/lowpoly-colt-m1911-ps1-psx-style-f9fc36a1f07b47faaadb761702f703b0) |
| 左轮 | 中段圆筒和弧形握把。圆筒外形可作为一个完整展示块 | Gabriel Tarzia，972 个三角面。[Low Poly Revolver](https://sketchfab.com/3d-models/low-poly-revolver-ebe35bf460244838b26bfc446ac4bfcb) |

### 按照片制作简化外观

一张清楚的侧面照就足以起草轮廓。准备做 360° 环视时，再补能看到另一侧和厚度的斜视照。在 Blender 中按视觉比例做有厚度的展示网格，每款约 3～5 个独立外观组。遮住的表面按统一美术风格补面，握把纹理和金属拉丝放进自制贴图。照片若要直接用于贴图，先确认有相应使用权。

选模型时，先移动各个外观组，检查展开后是否露出缺面，再转到背面和底部，用 480 × 480 预览检查轮廓。如果现有网格容易分组，就复用并统一材质。若是单一网格且背面残缺，按照片重新做外形往往更省工。四款可以共用展台灯光、镜头和展开过渡，左轮的圆筒外观单独设计展示动作。

### 可用于技术原型的其他候选

| 候选 | 资产与授权 | 适用性 |
| --- | --- | --- |
| Quaternius《Sci-Fi Modular Gun Pack》 | 作者标注 CC0。已核对 GitHub 展示库中的 `Pistol_1.glb`、`Body_Pistol_1.glb`、`Grip_Pistol_1.glb`、`Barrel_Pistol_1.glb`。[固定版本的 GitHub 目录](https://github.com/trebeljahr/quaternius-showcase/tree/e47a86cdc6a7c57ea8c8e515602953da2e24c50e/public/glb/modular_sci_fi_guns_pack) · [作者许可](https://quaternius.com/packs/scifimodularguns.html) | 科幻外观，主体、握把、前段已有独立文件。最适合先验证悬浮、转动和小屏帧率。 |
| Quaternius《Survival Pack》 | 作者标注 CC0。GitHub 有 `Pistol_1.glb`、`Pistol_2.glb`。[固定版本的 GitHub 目录](https://github.com/trebeljahr/quaternius-showcase/tree/e47a86cdc6a7c57ea8c8e515602953da2e24c50e/public/glb/survival_pack) · [作者许可](https://quaternius.com/packs/survival.html) | 适合希望在 GitHub 获取常规手枪轮廓的情况。作者未指定现实型号，是否能按外观块直接展开仍待检查。 |

两套 Quaternius 的 GitHub 目录是第三方 GLB 展示库，模型授权以作者素材页为据。CC0 便于将改过的美术随固件分发。采用 CC BY 4.0 的素材时，把署名、来源、许可和改动说明放进随固件分发的素材清单。[CC0 条款](https://creativecommons.org/publicdomain/zero/1.0/) · [CC BY 4.0 条款](https://creativecommons.org/licenses/by/4.0/)

## 声音从哪里取

| 展台声音 | 素材与作者 | 许可和取用说明 |
| --- | --- | --- |
| 金属零件轻碰 | Kenney《Impact Sounds》中的 `impactMetal_light_000.ogg`。[作者素材页](https://kenney.nl/assets/impact-sounds) · [文件清单](https://cc0-sounds.exi.software/collection/kenney_impactsounds/) | CC0。适合展开、收拢或局部接触的轻响。 |
| 上膛动效的整段游戏拟音 | SpringySpringo《Gun reload sounds》中的 `gunreload1.wav`。[素材页](https://opengameart.org/content/gun-reload-sounds) · [直接试听 WAV](https://opengameart.org/sites/default/files/gunreload1.wav) | CC0。作者将其列为通用换装拟音，适合先听整体质感。 |
| 空拉动效的滑动与回位 | Nanashi 的 `Slide pull.wav` 和 `Slide Released.wav`，分别是可独立剪辑的短音。[滑动](https://freesound.org/people/Nanashi/sounds/104409/) · [回位](https://freesound.org/people/Nanashi/sounds/104408/) | Freesound 的公开索引标为 CC0。本次直连条目时受到访问限制，正式入包时再核对下载页许可。 |
| 射击声 | Tabasco《Gunshot Sounds》，页面列出包内有 CZ-52 手枪录音，压缩包名为 `sounds.zip`。[录音素材页](https://opengameart.org/content/gunshot-sounds) | CC0。适合用实录比较声底，素材页没有列出包内各条文件名。 |

先在电脑试听候选，再用板载 ES8311 和小扬声器调音。将动作拟音与射击声独立保存、分别调音量，比较金属声的清晰度和冲击音是否破音。首轮可从单声道短采样起步，保留原素材信息以便替换。以上是素材筛选，本次交付的 PNG 和 GIF 使用示意模型，动效无声。

## 开发与验收入口

先在网页版验证两页交互、四款模型、两种装填、音效与整圈环视。用户试玩确认后，将相同行为移植到 ESP32-S3。里程碑、共享资源约定、启动命令、九组网页验收用例及真机指标见 [最终开发计划](../DEVELOPMENT_PLAN.md)。
