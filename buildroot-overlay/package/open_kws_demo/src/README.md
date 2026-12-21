# open_kws 开放词汇关键词唤醒（中文 / English）

想让设备听到「你好小楠」或者 "Hey Kendryte" 就响应？这个示例让你**用自己的声音，现场注册自己的唤醒词**，
中文和英文都可以。注册后设备持续监听麦克风，听到其中任何一个词就立即唤醒，并告诉你是哪一个。

注册和检测全部在 K230 开发板上离线完成：不需要电脑重新训练模型，也不需要联网。

| 组成 | 说明 |
|---|---|
| 唤醒算法 | 库 `libopen_kws`（`buildroot-overlay/package/libopen_kws`），纯 C 接口 |
| 应用 | `open_kws`（C++，`buildroot-overlay/package/open_kws_demo`） |
| 统一接口 | `kws::Engine`（`kws_engine.h`），中英文同一套调用 |
| 界面 | LVGL 9 C API，DRM 显示 + evdev 触摸 |
| 录音 / 提示音 | ALSA |

> **中英文是两个独立的声学模型**：中文按 59 类声母/韵母建模，英文按 42 类 ARPAbet 音素建模，
> 归一化参数、阈值标定、注册文件都不通用。界面上的 **中文 / English** 按钮用来切换，
> 切换时会**释放旧模型再加载新模型**，任何时刻只有一个模型占用内存。
> 两种语言的唤醒词各存各的，互不影响，也不会互相误唤醒。

## 功能特点

| 特性 | 说明 |
|---|---|
| 唤醒词随你定 | 不限词表，录 3 遍就能注册。中文建议 4 个字以上（「你好小楠」）；英文建议 3 个音节、6 个音素以上（"Hey Kendryte"） |
| 中英文一键切换 | 顶部按钮同时切换**唤醒模型**和**界面语言**；库里没编进去的语言会自动隐藏 |
| 多个唤醒词 | 每种语言最多 8 个，同时监听并区分是哪一个。所有词共用一次神经网络推理 |
| 分得清相似词 | 两道关卡判定：「你好小楠」vs「你好小智」、"Hey Ken" vs "Hey Kendryte" 都不会互相误唤醒；注册时还会提前拦下太像的词 |
| 响应快 | 每 160 ms 处理一次音频，说完到唤醒约 0.3 s；神经网络在 KPU 上运行 |
| 录音省心 | 说完即自动停止；没说话会超时提醒 |
| 唤醒提示 | 扬声器播放提示音，屏幕以该词的颜色高亮显示 |
| 灵敏度可调 | 三档，同时调整两道关卡的松紧；中英各有各的标定值 |
| 离线、私密 | 录音与注册结果只保存在开发板上 |

---

## 快速上手

程序安装在 `/root/app/open_kws/`。在开发板串口或 ssh 里运行：

```sh
cd /root/app/open_kws
./open_kws
```

屏幕上出现界面后用触摸屏操作；`Ctrl+C` 退出。命令行参数：

| 参数 | 默认值 | 说明 |
|---|---|---|
| `-l zh\|en` | 上次使用的语言，否则中文 | 启动语言 |
| `-d DIR` | 程序所在目录 | 模型、资源和注册文件所在目录 |
| `-c DEVICE` | `default` | ALSA 录音设备 |
| `-p DEVICE` | `default` | ALSA 放音设备 |
| `-g GAIN` | 1.0 | 麦克风软件增益（线性倍数） |
| `-s SOUND` | `chime` | 唤醒提示音：`chime`、`none` 或 16 kHz 的 wav 文件 |
| `-r ROTATION` | `auto` | 屏幕旋转：`auto` / 0 / 90 / 180 / 270 |
| `-f FONT` | `/usr/lib/fonts/SourceHanSansSC-Normal-Min.ttf` | 中文字体 |
| `-t MAP` | `auto` | 触摸坐标映射：`auto`、`lvgl`（交给 LVGL 后端）、`none`，或 `swap,invx,invy` 的组合 |
| `-T` | 关 | 在控制台打印每次触摸的坐标，用于核对触摸位置 |

界面按横屏设计。`-r auto` 启动时从 `/sys/class/drm` 读出面板的原生分辨率：竖屏面板（如 480×800 的
MIPI LCD）旋转 90° 当横屏用，横屏面板和 HDMI 不旋转。旋转由 DRM 显示平面硬件完成，触摸坐标由 LVGL
的 K230 后端按同一角度换轴、校准；画面上下颠倒时改用 `-r 270`。

01studio / lckfb 等 480×800 MIPI LCD 上的 ft5x06 触摸芯片，上报的横坐标和面板像素方向相反（纵坐标一致），
LVGL 后端的通用映射因此在每个旋转角度下都不对（例如 90° 时点右上角的「保守」会触发右下角的「清空全部」）。
`-t auto` 在竖屏面板上按旋转角度自己设置映射，横屏面板和 HDMI 仍交给 LVGL 后端：

| 旋转 | 0° | 90°（默认） | 180° | 270° |
|---|---|---|---|---|
| 触摸映射 | `invx` | `swap` | `invy` | `swap,invx,invy` |

换了别的面板触摸不对时，用 `-T` 看坐标，再用 `-t` 指定：`swap` 交换两轴，`invx` / `invy` 在交换之后把横 / 纵坐标镜像。

| 区域 | 内容 |
|---|---|
| 顶部 | 标题、**语言切换**（中文 / English）、灵敏度切换；下方一行显示操作提示和结果 |
| 得分卡片 | 曲线为所有唤醒词中「得分 − 阈值」的最大值，越过红线并通过第二道关卡即唤醒；下方有音量条、语音指示灯和处理耗时 |
| 唤醒词卡片 | 当前语言已注册的词：颜色、编号、阈值、解码出的单元（英文按音节用 `\|` 分隔），每行带删除按钮 |
| 底部按钮 | 注册新词 / New word、录音 / Record take N、开始检测 / Start detect、清空全部 / Clear all |

### 切换语言（同时切换界面语言）

点顶部的 **中文** 或 **English**，这一个按钮同时切换两件事：

| | 切换内容 |
|---|---|
| **唤醒功能** | 释放当前模型 → 加载另一种语言的模型、单元表、前端参数 → 载入该语言的唤醒词 |
| **界面显示** | 标题、按钮、状态提示、错误信息、灵敏度档位名称**全部**换成该语言 |

切换会被记住，下次启动直接用上次的语言（存在 `settings.json`）。**注册过程中语言按钮会被禁用**，
请先完成或取消注册。

### ① 注册唤醒词

1. 点 **注册新词 / New word**。
2. 点 **录第1段 / Record take 1**，清楚地说一遍唤醒词。
   - 说完停顿约 0.8 秒自动结束（最长 4 秒）；7 秒内没说话会提示重录。
     开始录音后要**连续** 0.32 秒高于语音门限才算开口，一声关门、挪椅子不会触发；
     录到至少 0.64 秒人声之前不会结束，所以不会出现「还没说就录完了」。
   - 程序自动截取有声音的部分并检查录音质量。
3. 同样录完第 2、3 段，三遍保持相同的语速和音量。
4. 自动进入计算并显示进度；完成后新词立即可用，状态栏显示解码出的单元，例如
   `kw_0 enrolled: HH EY | K EH N | D R AY T   (threshold -2.330, 1 word(s) total)`。

注册过程中随时可以点 **取消注册 / Cancel**。

### ② 唤醒

点 **开始检测 / Start detect**，说出任意一个已注册的词。唤醒时曲线越过红线、屏幕弹出提示、
扬声器播放提示音，状态栏显示得分、阈值和最弱音节得分；控制台同时打印
`>>> WAKE kw_0 score=... th=...`，方便接到别的程序上。

### ③ 灵敏度

漏唤醒多就调灵敏，误唤醒多就调保守。两种语言的档位是**分别标定**的：

| 档位 | 第一关偏移 | 核对序列条数 | α | δ | 说明 |
|---|---|---|---|---|---|
| 中文 灵敏 / 正常 / 保守 | −0.15 / 0 / +0.15 | 8 / 8 / 3 | 0 / 2.0 / 2.0 | 0 / 1.25 / 1.25 | 验证阈值 −3.0 |
| 英文 Sensitive / **Normal** / Conservative | −0.15 / 0 / +0.15 | 8 / 1 / 1 | 0 | 0 / 0 / **+1.4** | 验证阈值 **−6.0** |

> 英文只有 **Normal** 这一档有实测标定数据（K230 测试集：正例 64/64 检出，"Hey Ken-" 前缀 1/64 误触发）。
> Conservative 的 δ=+1.4 把验证阈值收紧到 −4.6，实测能消除该测试集上唯一的前缀误触发，
> 但离最差正例只剩 0.27 余量。拿不准就用 Normal。

### ④ 删除唤醒词

- 单个：该词右侧 **删除 / Delete** → **确认删除 / Confirm**（5 秒内）。列表滚动位置会保持，
  列满 8 个时删除靠下的词也不会跳回顶部。
- 全部：**清空全部 / Clear all** → 二次确认。**只清当前语言**，另一种语言的词不受影响。

### 注册时可能遇到的提示

| 提示 | 原因 | 处理 |
|---|---|---|
| 录音太短 / 太长 | 截取后不在 0.5–2.5 s（英文）或 0.6–2.5 s（中文）之间 | 完整说一遍唤醒词，不要多说别的 |
| 音量过低 | 峰值太小 | 靠近麦克风，30–100 cm 较合适；仍然偏小可用 `-g` 加软件增益 |
| 音量过大（削波） | 削顶采样过多 | 离远一点或小声一些 |
| 没有检测到说话声 | 7 秒内音量一直没明显高于底噪 | 靠近麦克风、说大声些 |
| 几乎听不到人声 | 语音比底噪高不到 3 dB | 靠近麦克风、说话大声一些 |
| 唤醒词太短 | 中文音节少于 4；英文元音核少于 3 或音素少于 6 | 换更长的词（「小楠」→「你好小楠」、"Kendryte" → "Hey Kendryte"） |
| 几段录音差异太大 | 算出的阈值高于最差的那段 | 三遍保持一致 |
| 与已注册的 kw_x 太相似 | 新词会唤醒 kw_x | 换一个读音区别更明显的词 |
| 说 kw_x 时也会唤醒新词 | 新词是旧词的一部分 | 换一个词 |

录音的信噪比门限是 **3 dB**（`kws::MIN_SNR_DB`），这是一道底线而不是质量标准 ——
低于它语音基本埋在噪声里，录下来也解码不出东西。信噪比在 3～10 dB 之间的录音会被
**收下并提示「环境偏吵」**；10 dB 以上（`WARN_SNR_DB`）不再提示。

> **麦克风音量**：K230 的 codec 在 Linux 下没有麦克风硬件增益控件（ALSA 里只有
> `Codec Route`），程序不会自动调低音量；削波的录音按不合格录音提示重录。`-g` 是软件增益，
> 只能放大或缩小已经采到的信号，不能挽救 ADC 已经削顶的录音。

---

## 中英文的差异

共用的部分（**完全相同**）：log-Mel 前端的窗函数与梅尔滤波器、96 帧滑窗推理、CTC-forward 打分、
确认帧数、冷却时间、VAD、注册的阈值标定方法。

不同的部分：

| 项 | 中文 | 英文 |
|---|---|---|
| 建模单元 | 59 类（21 声母 + 35 韵母 + 3 特殊） | 42 类（39 ARPAbet 音素 + 3 特殊） |
| 归一化参数 | `zh/assets/cmvn_*.npy` | `en/assets/cmvn_*_en.npy` |
| 模型 | `zh/model/kws.kmodel`（0.95 MB） | `en/model/kws_en.kmodel`（1.64 MB） |
| 音节怎么分 | 由单元 id 直接推出（到韵母为止） | 注册时按「元音核 + 最大首音原则」切好写进注册文件，检测端不含语言规则 |
| 验证阈值 | −3.0 | **−6.0**（英文弱读使末音节天然偏低，照搬 −3.0 会误拒约 5% 的真实唤醒） |
| 长度门禁 | 音节 ≥ 4 | 元音核 ≥ 3 且音素 ≥ 6 |
| 注册文件目录 | `enroll/zh/` | `enroll/en/` |

---

## 实现原理

### 整体结构

```mermaid
flowchart LR
    subgraph APP["open_kws（C++ 应用）"]
        UI["LVGL 界面 + 语言切换"]
        SM["状态机"]
        MIC["ALSA 麦克风 16 kHz 单声道"]
        FAC["kws::Engine<br/>统一接口"]
    end
    subgraph LIB["libopen_kws.so（C 接口）"]
        ZH["okws_*<br/>59 声韵母"]
        EN["okws_en_*<br/>42 音素"]
    end
    KPU[("KPU")]
    MIC -- "每 160 ms 一块" --> SM --> FAC
    FAC -- "Lang::ZH" --> ZH
    FAC -- "Lang::EN" --> EN
    ZH <--> KPU
    EN <--> KPU
    FAC -- "唤醒事件" --> SM <--> UI
```

**声学模型的作用**：模型不直接识别某个词，而是把声音转换成「单元」的概率序列。
任意一个词都可以写成一串单元 —— 中文「你好小楠」= `n i h ao x iao n an`，
英文 "Hey Kendryte" = `HH EY K EH N D R AY T` —— 所以不用重新训练模型就能支持任意的词。

### 流式检测

每块 160 ms 的音频：能量 VAD 判断有没有人说话 → log-Mel 特征（10 ms 一帧，40 维）→
KPU 推理最近 0.96 s 的特征 → 输出单元概率（40 ms 一帧）→ 每个唤醒词算 CTC-forward 得分 →
两阶段判定 → 唤醒事件。多个唤醒词共用同一次 KPU 推理。

### 两阶段判定

第一阶段的得分是整个词的平均水平，相似词差距会被平均稀释。所以触发前再加一道**逐音节核对**：
把注册的单元逐个强制对齐到最近 1.6–2.0 s 的声音上，按音节分组求平均，取**最弱的那个音节**。

- 真正说的是这个词时，每个音节的得分都接近 0（对数概率）。
- 差一个音节的相似词，那个音节会明显偏低，因此被拦下。
- 规则：`最弱音节得分 + α × (整词得分 − 阈值) > 验证阈值 + δ`。

### 注册

3 段录音 → 端点检测 + 质量检查 → 束搜索解出若干候选单元序列 → 合并加权（取前 8 条）→
长度门禁 → 音节切分 → 阈值标定 → 与已注册词的双向相似度检查 → 保存。

阈值标定：**正例**用留一法（另外 2 段的序列给剩下那段打分），**负例**把录音切成 3 份打乱重拼
（音素相同但顺序不对），阈值取 `0.38 × 正例均值 + 0.62 × 负例均值`。

---

## 开发接口

### libopen_kws：C 接口

库对外是纯 C 接口，头文件安装在 `/usr/include/open_kws/`，没有 C++ 异常越过接口边界：

| 头文件 | 内容 |
|---|---|
| `open_kws_config.h` | 编进库的语言（`OPEN_KWS_ZH` / `OPEN_KWS_EN`）、采样率 `OKWS_SAMPLE_RATE`、块长 `OKWS_CHUNK` |
| `okws_bridge.h` | 中文：`okws_engine_*`、`okws_trim`、`okws_check_audio` … |
| `okws_en_bridge.h` | 英文：`okws_en_engine_*`，另有语言包 `set_langpack` 与音节切分 `syllabify` |

库里静态链接了 nncase runtime，但只导出 `okws_*` 符号，不会和应用自己链接的 nncase 冲突。
链接方式：`-lopen_kws`，或 `pkg-config --cflags --libs open_kws`。

### kws::Engine：中英文统一接口

应用里的 `kws_engine.h` 把两套 C 接口包成一个类，**中英文只差一个参数**：

```cpp
#include "kws_engine.h"

for (kws::Lang l : kws::available())     // 库里实际有的语言
    printf("%s\n", kws::profile(l).code);

auto eng = std::make_unique<kws::Engine>(kws::Lang::EN, "/root/app/open_kws/");
eng->add_keyword(rec);                   // rec 为注册结果（nlohmann::ordered_json）
eng->set_tier(1);                        // 灵敏度档位（该语言的标定值）

// 麦克风：16 kHz、单声道、16 bit，每块 2560 个采样（kws::CHUNK）
for (const kws::Event &e : eng->push(pcm, kws::CHUNK))
    printf("wake: %s\n", e.kw_id.c_str()); // 在这里接你自己的动作

eng->close();                            // 切换语言前先释放模型（析构也会释放）
eng = std::make_unique<kws::Engine>(kws::Lang::ZH, "/root/app/open_kws/");
```

| 接口 | 作用 |
|---|---|
| `kws::available()` | 库里可用的语言 |
| `kws::profile(lang)` | 该语言的资源路径、验证阈值、灵敏度档位等常量 |
| `Engine(lang, root)` | 加载该语言的模型、前端参数、单元表；英文还会注入语言包 |
| 析构 / `close()` | 释放模型与 KPU 内存，切换语言前必须先释放 |
| `push(pcm, n)` | 送入一块音频，返回 `kws::Event`（`kw_id, score, threshold, start_ms, end_ms, has_weak, weak`）；中文的 `has_weak` 恒为 false |
| `add_keyword / set_keywords / clear_keywords / keywords` | 管理唤醒词 |
| `accepts(rec)` / `stamp(rec)` | 校验 / 标记注册记录所属语言（防止中英文记录串用，见下） |
| `set_tier(i)` / `tier_bias(i)` | 按语言档案应用灵敏度 |
| `unit_text(rec)` | 把主假设渲染成可读符号，英文按音节加 `\|` |
| `enroll_begin / enroll_add / enroll_step / enroll_result / enroll_end` | 注册流程 |
| `enroll_confusion()` / `probe(rec, pcm, n)` | 注册时的相似度检查 |
| `kws::verify_threshold(rec)` / `kws::syllables(rec)` | 读两种 schema 的记录 |
| `kws::level(pcm, n)` / `kws::trim(pcm, n, lang)` | 音量/峰值、截取语音段 |

出错时抛 `kws::ValueError`（记录格式不对、注册失败，`what()` 是库返回的原文，例如
`keyword too short`）或 `kws::RuntimeError`（模型加载或推理失败）。

> ⚠️ **注册记录不能串用。** 英文的音素 id 全都落在中文 59 类的合法范围内，
> 所以把英文记录喂给中文引擎**不会报错，只会静默算错**。`accepts()` 用记录里的
> `lang` / `units_sha1` / `n_units` 做校验，应用加载时会跳过不属于当前语言的文件。
> 两种语言也分开目录存放（`enroll/zh/` 与 `enroll/en/`）。

### 界面文案

界面文案集中在 `ui_text.cc`，按语言分两套，**字段完全相同**（`struct UiText`）；
`ui_reason()` / `ui_error()` 把库返回的录音质量原因和注册错误翻成人话，覆盖了库会返回的全部字符串。
切换语言时整屏重建，所以标题、灵敏度档位名这类静态文本也会一起换掉。
控制台日志固定英文，便于检索。

### 注册结果文件

每个唤醒词一个 `kw_<n>.json`。两种语言保持各自的 schema：

```jsonc
// 中文 enroll/zh/kw_0.json
{ "kw_id": "kw_0", "n_units": 59,
  "hypotheses": [{"units": [21,38,25,31,...], "weight": 0.195}],
  "threshold": -3.1259, "verify_threshold": -3.0,
  "cooldown_ms": 1500, "confirm_frames": 2, ...,
  "lang": "zh", "units_sha1": "..." }

// 英文 enroll/en/kw_0.json
{ "kw_id": "kw_0", "lang": "en", "n_units": 42,
  "hypotheses": [{"units": [18,15,22,13,25,11,30,8,33], "weight": 0.196}],
  "threshold": -2.3293, "cooldown_ms": 1500, "confirm_frames": 2,
  "verify": {"units": [18,15,22,13,25,11,30,8,33],
             "syllables": [2,3,4], "aggregate": "min", "threshold": -6.0},
  "tail": {"enabled": false, "w": 4, "theta_spike": 0.5}, ...,
  "units_sha1": "ae006c197917" }
```

---

## 文件说明

```
/root/app/open_kws/
├── open_kws                示例程序：LVGL 界面、状态机、录音、语言切换、注册文件管理
├── open_kws_test           板上接口测试（不需要屏幕和麦克风）
├── README.md               本文件
│
├── zh/                     ── 中文的全部资料 ──
│   ├── units.txt           59 个声韵母单元
│   ├── assets/             前端参数：window512 / mel_fb / cmvn_mean / cmvn_std
│   └── model/kws.kmodel    模型：40×96 特征 → 24 帧 × 59 类（0.95 MB）
│
├── en/                     ── 英文的全部资料 ──
│   ├── units_en.txt        42 个 ARPAbet 单元
│   ├── assets/             前端参数：window512 / mel_fb / cmvn_*_en
│   │                       + langpack_en.json（注册期语言包）
│   └── model/kws_en.kmodel 模型：40×96 特征 → 24 帧 × 42 类（1.64 MB）
│
├── enroll/                 运行时写入，按语言分开
│   ├── zh/                 中文 kw_<n>.json 与录音 kw_<n>_clip_<k>.wav
│   └── en/                 英文 同上
└── settings.json           运行时生成：上次使用的语言
```

`assets/` 里的参数必须与同目录的模型配套，**请勿修改或跨语言混用**：
`window512.npy` 和 `mel_fb.npy` 两边逐字节相同，但 CMVN 参数不同，混用会让输出全错。

源码：

```
buildroot-overlay/package/
├── libopen_kws/            接口库
│   └── src/zh/、src/en/    中文 / 英文算法核心
└── open_kws_demo/          应用
    └── src/
        ├── kws_engine.*    中英文统一接口
        ├── app.*           界面与状态机
        ├── audio.*         ALSA 录音与提示音
        ├── wav.*           注册录音的读写
        ├── ui_text.*       界面文案
        ├── main.cc         命令行、显示初始化、主循环
        ├── test_main.cc    open_kws_test
        └── res/            模型、前端参数、单元表
```

## 编译

在 menuconfig 的 `canaan package → AI` 下：

| 选项 | 说明 |
|---|---|
| `BR2_PACKAGE_LIBOPEN_KWS` | 接口库；子选项 `BR2_PACKAGE_LIBOPEN_KWS_ZH`（中文）与 `BR2_PACKAGE_LIBOPEN_KWS_EN`（英文）默认都开 |
| `BR2_PACKAGE_OPEN_KWS_DEMO` | 本示例，自动选上接口库；需要 lvgl 版本 `97a99a8affe966617f048830a007bbf8bea63da6` |

关掉某个语言，库里不再包含它，示例也不安装它的模型和资源，界面上该语言的按钮不会出现。

单独重编：`make libopen_kws-rebuild open_kws_demo-rebuild`。

## 测试

```sh
/root/app/open_kws/open_kws_test
```

在板上真正调用库。**不需要屏幕、触摸和麦克风**，信号全部合成；**不改动已注册的词**
（跨语言用例会在 `enroll/` 下建一个临时目录，跑完删掉）。结果打印到控制台，最后一行是
`ALL PASSED` 或 `FAILED` 加失败清单，退出码 0 表示全部通过。

用例只覆盖**会静默出错**的地方 —— 加载另一种语言的模型或归一化参数、加载另一套单元表的
注册记录、切换语言时模型没还给 KPU：这几类坏掉以后系统看着正常、算出来是垃圾。

| 分组 | 每语言 | 测什么 |
|---|---|---|
| 引擎 | 1 | 加载、自述、**连续释放重建 3 次**（语言切换的核心） |
| 跨语言 | 2 | 另一语言的模型/资源被拒；外来注册记录被拒而旧记录仍可用 |
| 唤醒词 | 2 | 增删替换与上限；8 种非法记录合为一条；音节分组对不上时重新推导 |
| 流式 | 3 | 事件与时钟、**VAD 门控**、噪声不误唤醒 |
| 注册 | 4 | 状态机跑到底，终点必须是记录或 7 种已知错误之一 |
| 英文规则 | 1（仅英文） | 音节切分与 `\|` 渲染 |

另有 3 条库级用例只跑一次：接口与常量、音频工具、两种记录格式的读取。

**它检查的是接口行为，不是数值正确性。** 全程不和参考值比对；真实唤醒率也测不了，那需要麦克风和人声。

## 可调参数

应用的可调参数集中在 `app.cc` 开头的 Configuration 区：

| 参数 | 默认值 | 说明 |
|---|---|---|
| `N_CLIPS` | 3 | 每个词的注册录音段数 |
| `REC_END_SILENCE` / `REC_MAX_CHUNKS` / `REC_WAIT_CHUNKS` | 5 / 25 / 44 | 录音自动结束：静音 0.8 s、最长 4 s、等待 7 s（单位 160 ms） |
| `REC_ONSET_CHUNKS` / `REC_MIN_VOICED` | 2 / 4 | 开口判定需连续 0.32 s；录到 0.64 s 人声前不结束 |
| `SAVE_CLIPS` | true | 保存注册录音；关闭后不做反向相似度检查 |
| `CONFUSION_MARGIN` / `VERIFY_CONFUSION_MARGIN` | −0.15 / −0.5 | 相似度检查余量，越小越严格 |
| `WAKE_SHOW_MS` / `CONFIRM_MS` | 1500 / 5000 | 唤醒提示时长、二次确认时长 |

录音质量门限在 `kws_engine.h`，中英文共用：`MIN_SNR_DB` 3.0、`WARN_SNR_DB` 10.0、`CLIP_RATIO_MAX` 0.005。
灵敏度档位、验证阈值、模型与资源路径等**按语言**的值在 `kws_engine.cc` 的语言档案里。

## 使用建议

- **注册环境与使用环境尽量一致**：同一个麦克风、差不多的距离和音量。
- **选词**：中文 4 个字以上，英文 3 个音节以上且最好是两个单词的组合（"Hey Kendryte"）；
  避开日常口头禅，各个词之间读音区别明显。
- **易混音**：只靠模型本身容易混淆的音来区分的词（中文 lan/nan、in/ing；英文弱读音节），两道关卡也难分辨，建议避开。
- **英文的已知局限**：模型的 K230 适应数据很可能来自同一位说话人，其他口音效果待验证；
  中文语音引起的英文误唤醒约为英文语音的 2 倍，环境里有人说中文时建议用 Conservative。
- **备份**：重新烧录系统镜像会清空 `enroll/`，需要保留的唤醒词请先备份。
