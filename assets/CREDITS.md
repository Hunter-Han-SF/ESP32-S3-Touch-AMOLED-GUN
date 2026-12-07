# 随动展台 · 素材署名

网页使用四份独立的 glTF 2.0 二进制美术资产。每份 GLB 内嵌该款的网格、材质和贴图。网页用各型号的展示节点分别绘制普通视图、选枪预览和展开视图。本文件随静态网页分发，网页通过 `rel="license"` 指向它。

| 网页文件 | 原作、作者及许可 | 本版美术处理 |
| --- | --- | --- |
| `models/1911.glb` | **Colt M1911A1 (.45 ACP) 原创 CAD 展示模型**，本项目通过 `scripts/build_1911.py` 程序化生成，随仓库 MIT 许可分发。 | 按真枪结构比例从零程序化建模，包含带短防尘罩与握把保险的钢制下机匣、弧顶与前端缩口复进簧筒套筒、20 道细竖直防滑槽、双侧双菱格胡桃木握把片与一字螺钉、可倾斜 5 寸枪管与亮钢闭锁块/导套、短导杆螺旋复进簧与簧帽、外露带刺击锤及 7 发单排 `.45 ACP` 弹匣与实弹，内嵌 Parkerized 钢面与胡桃木防滑 PBR 纹理。 |
| `models/revolver.glb` | **Colt Python (.357 Magnum) 原创 CAD 展示模型**，本项目通过 `scripts/build_revolver.py` 程序化生成，随仓库 MIT 许可分发。 | 按真枪结构比例从零程序化建模，包含拉丝不锈钢下机匣/顶梁/靶标照门与左轮释放钮、带三道散热肋孔与橙红准星及全长底部配重块的 6 寸枪管、带六道凹凸槽与 `.357` 空尖实弹的六发转轮、含中心轴/滚花退壳杆/螺旋复位弹簧与六爪星形退壳器的外摆吊架、外露击锤与左右独立的装饰握把。握把依用户参考图上方的黑色款重绘，采用圆弧外沿、光滑包边、凹入的菱格纹区及银色圆徽，石墨色表面的颜色、法线和粗糙度贴图均内嵌于 GLB。 |
| `models/desert-eagle.glb` | **Desert Eagle Mark XIX (.50 AE) 原创 CAD 展示模型**，本项目通过 `scripts/build_desert_eagle.py` 程序化生成，随仓库 MIT 许可分发。 | 按真枪结构比例从零程序化建模，包含拉丝不锈钢下机匣与扳机/空仓挂机/分解钮、前部敞开式往复滑套与多闭锁凸笋枪机、可拆卸环绕式菱格纹橡胶握把、固定式带导轨槽重型凹槽枪管、双并列螺旋复进簧与导杆、外露可击发击锤及 14° 烤蓝钢弹匣与 `.50 AE` 实弹，并内嵌拉丝金属与橡胶防滑 PBR 纹理。 |
| `models/glock-17.glb` | **Glock 17 Gen 4 原创 CAD 展示模型**，本项目通过 `scripts/build_glock17.py` 程序化生成，随仓库 MIT 许可分发。 | 按真枪结构比例从零程序化建模，包含聚合物下机匣与扳机/扳机保险、镂空抛壳窗与七道防滑槽滑套、可倾动冷锻枪管与闭锁块、螺旋复进簧与导杆、内部击针组件及 22° 弹匣与 9×19mm 实弹，并内嵌自主生成的 Tenifer 钢面与 Gen 4 颗粒防滑 PBR 纹理。 |

[CC0 1.0 Universal](https://creativecommons.org/publicdomain/zero/1.0/) · [Creative Commons Attribution 4.0 International](https://creativecommons.org/licenses/by/4.0/)

仓库代码及原创模型与纹理按本仓库 MIT 许可提供。既有射击、换弹、空枪击发与左轮开合等音效取自 Ben Jaszczak 的 Free Firearms SFX Library，许可为 CC0 1.0。其中左轮 `.357 Magnum` 枪声由 `Model 1894/L_17P.wav` 与 `Smith & Wesson 642/V_22P.wav` 的近距瞬态叠加制成。少量 UI 提示音及解码前的播放兜底由 Web Audio 本地合成。[录音库及原作者说明](https://github.com/buddingmonkey/FreeFirearmsSFXLibrary/tree/beb2f4041f3d6740fa0aeaf0e71159bd65a78c1b)

## 手势录音

以下七段成品均为 **CC0 1.0 Universal**。时间以源文件开头为零，区间右端不包含在剪辑内。Freesound 的剪辑取自作者原作页面公开的高质量 MP3 试听，录音库的剪辑取自原始 WAV。成品均为 32 kHz、16 位、单声道 PCM。[CC0 许可](https://creativecommons.org/publicdomain/zero/1.0/) · [录音库许可](https://github.com/buddingmonkey/FreeFirearmsSFXLibrary/blob/beb2f4041f3d6740fa0aeaf0e71159bd65a78c1b/LICENSE)

| 展台动作 | 成品文件（`audio/`） | 源区间（秒） | 录音作者、原作与剪辑依据 |
| --- | --- | --- | --- |
| Glock 17 拉开 | `slide-pull-glock.wav` | 19.101–19.261 | Stoniac，《Glock17_Slide》。作者说明为 Glock 17 拉开及释放，未细分代际。截取这一对动作中较长的后拉声。[原作](https://freesound.org/people/Stoniac/sounds/842731/) |
| Glock 17 复位 | `slide-release-glock.wav` | 21.324–21.407 | Stoniac，同一轮录音，截取其后独立的闭合撞击。[原作](https://freesound.org/people/Stoniac/sounds/842731/) |
| Desert Eagle 拉开（重型旋转枪机实录替代） | `slide-pull-deagle.wav` | 0.326–0.472 | Ben Jaszczak，重型钢制旋转枪机 `C_0`（192 kHz 24 位近距母带，作者索引标为 `pull slide no mag`）。Desert Eagle Mk. XIX 采用导气式多闭锁凸笋旋转枪机与重型钢制滑套，完整保留开锁、导轨弹簧摩擦与钢制后止点三段真实机械声，只做自然钢质频响修整，无合成音色。[母带](https://github.com/buddingmonkey/FreeFirearmsSFXLibrary/blob/beb2f4041f3d6740fa0aeaf0e71159bd65a78c1b/Master%20Tracks/AK-47/C_0.wav) · [沙鹰原作套录](https://freesound.org/people/vabadus/packs/9325/) |
| Desert Eagle Mk. XIX 复位 | `slide-release-deagle.wav` | 0.078–0.220 | vabadus，《Desert Eagle .50AE slide release》，录自真枪 Magnum Research Desert Eagle Mk. XIX .50AE。保留释放卡笋、导轨前推及 0.123–0.143 秒处真实的 `.50 AE` 旋转枪机闭锁重击全过程，不使用人工正弦共振合成，仅做带通/低频厚重均衡与尾段房间回声收紧。[原作](https://freesound.org/people/vabadus/sounds/151070/) |
| 1911 拉开 | `slide-pull-steel.wav` | 0.618969–0.743969 | Ben Jaszczak，1911 `A_6` 的第一声，索引及 WAV 标签均为 `pull back slide`，沿用既有剪辑。[母带](https://github.com/buddingmonkey/FreeFirearmsSFXLibrary/blob/beb2f4041f3d6740fa0aeaf0e71159bd65a78c1b/Master%20Tracks/1911/A_6.wav) |
| 1911 复位 | `slide-release-steel.wav` | 0.619219–0.684219 | Ben Jaszczak，1911 `A_9`，索引及 WAV 标签均为 `release slide`，沿用既有剪辑。[母带](https://github.com/buddingmonkey/FreeFirearmsSFXLibrary/blob/beb2f4041f3d6740fa0aeaf0e71159bd65a78c1b/Master%20Tracks/1911/A_9.wav) |
| 左轮转一格（同类实录替代） | `rev-step.wav` | 2.458–2.498 | Guy_Personface，《Revolver Cylinder Turn - Remington 1875》。展台的 Colt Python 使用这份 Remington 1875 转轮实录的第三次孤立卡嗒，相邻动作间隔约一秒。[原作](https://freesound.org/people/Guy_Personface/sounds/795318/) |

录音库条目按作者工作表的 `Filename` 和 `Description` 核对，使用 buddingmonkey 镜像的固定版本 `beb2f404`。[原始项目](https://www.kickstarter.com/projects/bjjaszcz/the-firearm-sound-library/description) · [作者动作索引 Master Sheet.xlsx](https://github.com/buddingmonkey/FreeFirearmsSFXLibrary/blob/beb2f4041f3d6740fa0aeaf0e71159bd65a78c1b/Master%20Sheet.xlsx)

运行 `python -I scripts/prepare_audio.py --gestures-only` 可单独重建这七个文件。脚本核验母带 SHA-256，按上述区间裁剪，做峰值归一和短淡入淡出，以原速回放。无参运行会制备整库。制备使用 NumPy、SciPy 和 FFmpeg（Windows 下未安装 FFmpeg 时会自动回退到系统内置的 `Windows.Media.Transcoding` 解码），`--ffmpeg` 可指定可执行文件，`--output-dir` 可将成品写入独立目录。

已有 vabadus 的高质量试听文件时，运行 `python -I scripts/prepare_audio.py --deagle-release-from 151070_2732486-hq.mp3 --output-dir ./audio-preview` 可校验本地母带并仅重建沙鹰复位声。
