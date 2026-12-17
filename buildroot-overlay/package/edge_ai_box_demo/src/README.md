# K230 边缘 AI 盒子示例 · edge_ai_box

> 多路接入 → VPU 硬件解码 → 缩放引擎硬件扇出 → 分屏显示 ∥ KPU 实时推理 → 检测框叠加

K230 多路视频智能分析参考实现，面向边缘分析盒子形态，完整演示"解码—扇出—显示—推理—叠加"
全链路在单颗 SoC 上的落地方式。

核心设计是**单次解码、硬件扇出**：每路码流只解码一次，解码帧由缩放引擎一次调用同时产出
显示规格与推理规格两种输出，显示通路与推理通路全程零拷贝、不占用 CPU。最多 6 路并发接入，
按路数与屏幕比例自动分屏，推理结果实时叠加于独立图层。输入支持 RTSP 网络流与本地
MP4 / fMP4 / TS 文件，可混合使用；内置人脸、车牌（含字符识别）、车辆、通用目标四类检测器，
并允许各路配置不同模型。

**实测能力**：四路 1280×720@30fps 并发（合计 120 fps），解码与上屏零丢帧；四路同跑人脸检测时
单路推理 29.9 次/秒，与源帧率一致，做到逐帧分析；四路分跑人脸、车牌、车辆三类检测器时
推理速率降至 9.0 次/秒，而显示通路仍为 120 fps 零丢帧（详见[性能数据](#性能数据)）。

**适用场景**：边缘分析盒子选型评估与能力摸底、多路 AI 接入方案验证，或作为自研多路
分析程序的工程起点。

---

## 目录

- [核心特性](#核心特性)
- [系统架构](#系统架构)
- [环境依赖](#环境依赖)
- [编译与部署](#编译与部署)
- [快速开始](#快速开始)
- [AI 推理配置](#ai-推理配置)
- [命令行参数](#命令行参数)
- [运行状态输出](#运行状态输出)
- [性能数据](#性能数据)
- [使用限制](#使用限制)
- [目录结构](#目录结构)

---

## 核心特性

| 特性 | 说明 |
|---|---|
| **多路接入** | 1～6 路，RTSP 网络流与本地文件均支持，源参数重复书写即可增加路数 |
| **硬件解码** | H.264 / H.265 由 VPU 完成，CPU 不参与码流解析以外的工作 |
| **一次解码、硬件扇出** | 单帧经缩放引擎一次调用输出两种规格，像素全程不经过 CPU |
| **自动分屏** | 按路数与屏幕比例自动选择黑边最少的网格，支持手动指定排布与图层 |
| **多算法支持** | 人脸、车牌（含字符识别）、车辆、通用目标四类检测器 |
| **异构多路** | 各路可配置不同的模型与检测器，按路对位下发 |
| **零拷贝推理** | 缩放引擎输出帧以 dmabuf 直接导入 KPU，无内存拷贝 |
| **结果叠加** | 检测框绘制于独立图层，不污染视频画面，可按路开关 |
| **背压隔离** | 推理速度不影响显示出帧，慢消费者只影响自身通路 |
| **断线重连** | 链路中断画面保持，恢复后自动从新关键帧续播 |
| **无外部依赖** | 不依赖 ffmpeg，解封装由 libmux 完成 |

---

## 系统架构

### 数据流

```mermaid
flowchart LR
    S1["源 ①<br/>RTSP 流 / 本地文件"]
    S2["源 ②<br/>RTSP 流 / 本地文件"]
    SN["源 ⑥<br/>⋯ 最多 6 路"]

    subgraph CH1["通路 ①"]
        direction TB
        D1["解封装 + VPU 解码<br/>原分辨率 NV12"] --> X1{{"缩放引擎<br/>一次扇出两路"}}
        X1 --> V1["显示帧<br/>NV12 格子尺寸"]
        X1 --> A1["推理帧<br/>640x360 RGB888P"]
    end

    subgraph CH2["通路 ②"]
        direction TB
        D2["解封装 + VPU 解码"] --> X2{{"缩放引擎"}}
        X2 --> V2["显示帧"]
        X2 --> A2["推理帧"]
    end

    subgraph CHN["通路 ⑥"]
        direction TB
        DN["解封装 + VPU 解码"] --> XN{{"缩放引擎"}}
        XN --> VN["显示帧"]
        XN --> AN["推理帧"]
    end

    S1 --> D1
    S2 --> D2
    SN --> DN

    V1 --> LAY["分屏合成<br/>视频图层直收 NV12<br/>OSD 图层经 2D 引擎转 RGB888"]
    V2 --> LAY
    VN --> LAY
    LAY --> SCR["显示屏<br/>HDMI / LCD"]

    A1 --> Q1["等待队列 ①"]
    A2 --> Q2["等待队列 ②"]
    AN --> QN["等待队列 ⑥"]
    Q1 --> KPU
    Q2 --> KPU
    QN --> KPU["单推理线程<br/>各路轮转上 KPU<br/>预处理 → 推理 → 后处理"]
    KPU --> RES["结果表<br/>每路一份"]
    RES --> OSD["全屏叠加层<br/>一次画完所有路的框"]
    OSD --> SCR

    style D1 fill:#0a8,color:#fff
    style D2 fill:#0a8,color:#fff
    style DN fill:#0a8,color:#fff
    style X1 fill:#0a8,color:#fff
    style X2 fill:#0a8,color:#fff
    style XN fill:#0a8,color:#fff
    style LAY fill:#0a8,color:#fff
    style KPU fill:#c33,color:#fff
    style OSD fill:#36c,color:#fff
    style SCR fill:#36c,color:#fff
```

图中画了 3 条通路，实际接入几路就建立几条，彼此独立。**每路独占的**是解码器、缩放引擎通路、
等待队列和屏幕上的一个格子；**全程共用的**是一个 KPU、一个推理线程、一个全屏叠加层和一块屏幕。
因此某一路卡顿只影响自己的格子，而推理吞吐是所有路分摊的。

### 两路输出

同一路视频需同时满足两种互不兼容的需求：显示端要的是缩放到分屏格子尺寸的 YUV 画面，
KPU 要的是小尺寸的平面式 RGB。分别解码两次或由 CPU 复制均无法满足多路实时性要求，
因此采用单次解码、硬件扇出：

| 输出路 | 使用方 | 画面规格 | 默认状态 |
|---|---|---|---|
| 显示 | 显示控制器 | 缩放至分屏格子尺寸，NV12 | 常开 |
| 推理 | KPU | 640×360，RGB888P | 开启，`--no-ai` 关闭 |

### 推理调度

- **单推理线程**：KPU 为串行独占硬件，多线程仅会在同一硬件前排队，不提升吞吐
- **各路轮转**：按路轮流取帧，每轮一帧，保证多路公平
- **短队列缓冲**：每路维护先进先出队列吸收解码抖动，默认配置下解码多少帧即分析多少帧；
  队列溢出时丢弃最早一帧并计入 `too late`，不影响显示路出帧
- **显示不等待推理**：主循环读取结果表绘制，无新结果时沿用上一次结果

未指定 `--ai-model` 时，推理路退化为占位实现（持帧后释放），用于观察慢消费者
对整条管线的影响。

---

## 环境依赖

| 项目 | 要求 |
|---|---|
| 硬件平台 | K230，已接 HDMI 或 LCD 显示屏 |
| 运行时库 | libvcodec、libvpss、libmux、librtsp_client、libnncase（均由 SDK 提供） |
| 模型文件 | kmodel 格式，SDK 自带人脸、车牌、yolov8n 等，位于板端 `/root/app/` |
| 字体文件 | 车牌字符绘制需 CJK 字体，默认 `/root/app/edge_ai_box/plate_font.ttf` |
| 独占资源 | `/dev/dw200` 缩放引擎，运行期间不可与本地摄像头程序共存 |

---

## 编译与部署

SDK 根目录下执行：

```bash
make edge_ai_box_demo-dirclean edge_ai_box_demo
```

生成的可执行文件：

```
output/<配置名>/per-package/edge_ai_box_demo/target/usr/bin/edge_ai_box
```

部署到设备：

```bash
scp edge_ai_box root@<设备IP>:/usr/bin/
chmod 755 /usr/bin/edge_ai_box
```

整板打包编译时自动集成到文件系统，无需手动部署。

---

## 快速开始

### 命令格式

```
edge_ai_box [选项] <rtsp-url | 文件路径>...
```

源参数可重复书写，写几次即接入几路。未指定 `-t` 时持续运行，`Ctrl-C` 退出。

### 基础用例

```sh
U=rtsp://192.168.1.100:554/stream
M=/root/app/face_detect/face_detection_320.kmodel

# 单路显示（推理路为占位实现）
edge_ai_box $U

# 单路 + 人脸检测，检测框叠加显示
edge_ai_box --ai-model $M -t 30 -v $U

# 四路分屏，全部运行人脸检测并绘制检测框
edge_ai_box --ai-model $M -t 30 -v $U $U $U $U

# 本地文件，用法一致
edge_ai_box /root/a.mp4 /root/b.mp4
```

### 分屏与画面调整

```sh
edge_ai_box --layout 2x2 $U $U $U $U      # 强制 2 行 2 列
edge_ai_box --fill 0 $U                   # 画面完整保留，留黑边
edge_ai_box --fill 1 $U $U                # 填满格子，超出部分裁剪
```

### 文件源控制

```sh
edge_ai_box --loop /root/test.mp4                  # 循环播放
edge_ai_box --file-rate 0.5 /root/test.mp4         # 半速播放
edge_ai_box --file-rate 0 -t 15 -v /root/a.mp4     # 不限速，用于硬件吞吐测试
```

---

## AI 推理配置

### 检测器类型

| `--ai-task` | 检测目标 | 说明 |
|---|---|---|
| `face` | 人脸 | 默认值 |
| `plate` | 车牌 | 检出四角并输出外接矩形，配合 `--ai-reco` 识别字符 |
| `vehicle` | 车辆 | yolov8n，识别小车、摩托车、公交车、卡车 |
| `object` | 通用目标 | 同一模型开放 80 类，可用 `--ai-class` 指定类别 |

### 模型选型

640 输入模型精度更高，单次推理约 118 ms，单路即可占满 KPU；多路场景应使用
320 输入模型（单次约 30 ms），并相应降低置信度门限。

```sh
# 单路，640 输入
edge_ai_box --ai-task vehicle --ai-model .../yolov8n_640.kmodel -t 30 -v $U

# 四路，320 输入，门限降至 0.35 避免漏检小目标
edge_ai_box --ai-task vehicle --ai-thresh 0.35 \
  --ai-model .../yolov8n_320.kmodel -t 30 -v $U $U $U $U

# 指定检测类别，支持 COCO 名称或序号
edge_ai_box --ai-task object --ai-class person,car,dog --ai-model ... $U
```

### 各路运行不同模型

`--ai-model` 与 `--ai-task` 按路对位书写，第 i 路取第 i 项，项数不足时后续各路
沿用最后一项。

```sh
# 第 1 路人脸，第 2 路车牌（含字符识别），第 3、4 路车辆
edge_ai_box -t 30 -v --ai-thresh 0.4 \
  --ai-model /root/app/face_detect/face_detection_320.kmodel     --ai-task face \
  --ai-model /root/app/edge_ai_box/LPD_640.kmodel                --ai-task plate \
  --ai-model /root/app/object_detect_yolov8n/yolov8n_320.kmodel  --ai-task vehicle \
  --ai-reco  /root/app/edge_ai_box/licence_reco.kmodel \
  $U $U $U $U
```

### 检测框绘制

检测框绘制于独立的 OSD 图层，位于所有视频图层之上，不会被遮挡；各路一律绘制。

```sh
edge_ai_box --ai-model $M $U $U $U $U       # 各路均绘制检测框
edge_ai_box --ai-model $M --no-boxes $U     # 推理正常执行，不绘制
```

---

## 命令行参数

### 显示与分屏

| 参数 | 取值 | 默认 | 说明 |
|---|---|---|---|
| `--layout <RxC>` | 如 `2x2` | 自动 | 强制分屏网格 |
| `--fill <x>` | `0`~`1` | `0.35` | 为填满格子允许裁剪的最大比例，`0` 保留完整画面，`1` 强制填满 |

### AI 推理

| 参数 | 取值 | 默认 | 说明 |
|---|---|---|---|
| `--no-ai` | 开关 | 关 | 关闭推理路，仅解码显示 |
| `--ai-model <path>` | kmodel 路径 | 无 | 推理模型，可重复指定按路对位；未指定时为占位实现 |
| `--ai-task <name>` | 见上文 | `face` | 检测器类型，与 `--ai-model` 对位 |
| `--ai-class <list>` | 逗号分隔 | 无 | 指定检测类别，COCO 名称或序号，仅对 `vehicle` / `object` 有效 |
| `--ai-reco <path>` | kmodel 路径 | 无 | 车牌字符识别模型，未指定时仅输出车牌位置 |
| `--ai-font <path>` | 字体路径 | `/root/app/edge_ai_box/plate_font.ttf` | 车牌号绘制字体，文件缺失仅影响文字绘制 |
| `--ai-size <WxH>` | 尺寸 | `640x360` | 推理输入尺寸，**宽度须为 16 的整数倍** |
| `--ai-thresh <x>` | `0`~`1` | `0.6` | 置信度门限 |
| `--ai-nms <x>` | `0`~`1` | `0.2` | NMS 重叠门限 |
| `--ai-debug` | 开关 | 关 | 在 `-v` 状态块中逐条列出最近一次检测的坐标与分数，坐标为推理路像素 |

### 检测框

| 参数 | 取值 | 默认 | 说明 |
|---|---|---|---|
| `--no-boxes` | 开关 | 关 | 执行推理但不绘制 |

### 输入源与运行控制

| 参数 | 取值 | 默认 | 说明 |
|---|---|---|---|
| `--file-rate <x>` | 小数 | `1.0` | 文件播放速率，`1.0` 按时间戳，`0` 不限速，`0.5` 半速 |
| `--loop` | 开关 | 关 | 文件播放结束后循环 |
| `-t <秒>` | 整数 | 持续运行 | 运行指定时长后自动退出 |
| `-v [秒]` | 开关 / 小数 | 关，间隔 `5` 秒 | 定时输出运行状态，可附带间隔秒数，如 `-v 2` |
| `-h`, `--help` | 开关 | — | 输出帮助信息 |

---

## 运行状态输出

### 启动信息

```
screen is 480x800
4 stream(s) in a 4x1 grid, cells of about 480x200
AI leg on every stream: 640x360 RGB888P, inferred on the KPU
  model 0: /root/app/face_detect/face_detection_320.kmodel (face)
AI: frames go to the KPU where they lie, no copy
boxes drawn on layer 37

channel 0: video layer 31, 1280x720 decoded, crop 1280x532 at (0,94), 480x200 on screen at (0,0), 6 frames
```

其中两行用于确认关键路径是否生效：

| 输出 | 含义 | 缺失时的影响 |
|---|---|---|
| `AI: frames go to the KPU where they lie, no copy` | 零拷贝生效 | 回退为 CPU 拷贝，每帧额外开销数毫秒 |
| `boxes drawn on layer <id>` | OSD 图层分配成功 | 图层已被视频占满，推理正常但不绘制检测框 |

### 运行统计

```
 15.0s  1768 decoded, 1768 shown (120.2 fps), 0 skipped
         cpu 46%, avail 778.3M/985.5M, cma 421.5M/512.0M, max block 400.7M
         channel 0: 442 decoded, 442 shown, 0 skipped, display 0 dropped, AI 0 dropped, put 1.79/2.32 ms
                    face: 441 inferred (29.4/s), 0 too late, 1 in last frame, 237 found so far, pre 0.84 infer 4.84 post 0.06 ms
```

第一行为全局统计，第二行为**整机**资源占用（含解码器、缩放引擎、显示控制器），
其后每路一行，启用模型的路额外输出一行推理统计。

**通道与推理统计**

| 字段 | 含义 | 正常值 |
|---|---|---|
| `decoded` / `shown` | 解码帧数 / 上屏帧数 | 两者应一致 |
| `skipped` | 缩放完成但未赶上翻页而丢弃 | 本地源应为 0 |
| `display N dropped` | 无可用显示缓冲区而丢弃 | 本地源应为 0，网络源突发时少量属正常 |
| `AI N dropped` | 无可用推理缓冲区而跳过 | 启用真实模型时应为 0 |
| `put a/b ms` | 缩放引擎单次耗时，平均 / 最大 | 最大值应接近平均值 |
| `N inferred (X/s)` | 累计推理次数 / 每秒次数 | X 接近源帧率即为逐帧分析 |
| `M too late` | 队列溢出未能分析的帧数，不影响画面 | 默认配置下应为 0 |
| `K in last frame` | 最近一帧检出数量，非累计值 | — |
| `N found so far` | 累计检出数量 | 用于对比算法改动前后的结果 |
| `pre / infer / post` | 预处理 / KPU 推理 / 后处理平均耗时 | 仅 `infer` 占用 KPU |

**整机资源**

| 字段 | 含义 |
|---|---|
| `cpu` | 两核总占用率，统计区间为距上次输出 |
| `avail` | `MemAvailable` / `MemTotal`，应关注 available 而非 free |
| `cma` | CMA 实际空闲 / 总量，取自内核 CMA 位图而非 `/proc/meminfo` 的 `CmaFree` |
| `max block` | CMA 中最大连续空闲块，硬件需连续物理内存，碎片化时总量充足也可能分配失败 |
| `*** CMA ALLOC FAILED ***` | 仅在确实分配失败时出现，表示有通道未获得内存 |

### 退出汇总

```
channel 0 (rtsp://...): 512 in, 2 more dropped, 488 decoded, 488 shown, 0 skipped, 488 scaled (put 1.83/3.76 ms), AI 0 dropped
1953 access units in, ... 1953 frames decoded, 1953 shown, 0 skipped, 20.0s
1953 inferences in 20.0s, 4.61 ms each, KPU busy 54% of the time
```

`more dropped` 统计的是解码之前丢弃的数据：队列满（网络突发）或重连后等待关键帧。
该值增长表示网络或源端异常，与本地硬件无关。

---

## 性能数据

以下数据取自板端实际运行日志，均为四路 1280×720@30fps 并发（合计 120 fps 解码），
第 4 路使用 OSD 图层、额外经过一次 2D 引擎色彩转换。

### 场景一：四路同构，逐帧分析

四路均运行 `face_detection_320.kmodel`，第 74 秒的运行统计：

```
 74.1s  8852 decoded, 8852 shown (119.0 fps), 0 skipped
         channel 0: 2213 decoded, 2213 shown, 0 skipped, display 0 dropped, AI 0 dropped, put 1.78/2.46 ms
                    face: 2212 inferred (29.9/s), 1 too late, 1737 found so far, pre 0.84 infer 4.94 post 0.06 ms
         channel 1: 2213 decoded, 2213 shown, 0 skipped, display 0 dropped, AI 0 dropped, put 1.81/2.37 ms
                    face: 2212 inferred (29.9/s), 1 too late, 1737 found so far, pre 0.83 infer 4.48 post 0.06 ms
         channel 2: 2212 decoded, 2212 shown, 0 skipped, display 0 dropped, AI 0 dropped, put 1.79/2.36 ms
                    face: 2211 inferred (29.9/s), 1 too late, 1737 found so far, pre 0.84 infer 4.70 post 0.06 ms
         channel 3: 2214 decoded, 2214 shown, 0 skipped, display 0 dropped, AI 0 dropped, put 1.83/2.59 ms, 2D 1.50/2.12 ms
                    face: 2213 inferred (29.9/s), 1 too late, 1737 found so far, pre 0.83 infer 4.34 post 0.06 ms
```

| 指标 | 实测值 |
|---|---|
| 解码 / 上屏 | 零丢帧（`skipped`、`display dropped`、`AI dropped` 均为 0） |
| 单路推理速率 | 29.9 次/秒，与 30 fps 源帧率一致，即**逐帧分析** |
| 单帧推理耗时 | 预处理 0.83 ms + KPU 4.34～4.94 ms + 后处理 0.06 ms |
| 缩放引擎单次耗时 | 1.78～1.83 ms（峰值 2.59 ms） |
| 2D 引擎单次耗时 | 1.50 ms（峰值 2.12 ms），仅第 4 路 |

四路累计 `too late` 各 1 帧，为启动阶段加载模型权重所致，此后不再增长。
第 4 路虽多一次 2D 转换，推理速率与缩放耗时与前三路无差异。

### 场景二：四路异构，KPU 饱和

四路分别运行人脸、车牌（含字符识别）、车辆、车辆四种检测器，第 50 秒的运行统计：

```
 50.1s  5976 decoded, 5976 shown (120.0 fps), 0 skipped
         cpu 53%, avail 754.4M/985.5M, cma 401.6M/512.0M, max block 371.4M
         channel 0: 1494 decoded, 1494 shown, 0 skipped, display 0 dropped, AI 0 dropped, put 1.91/5.40 ms
                    face:    450 inferred (9.0/s), 1042 too late, 381 found so far, pre 0.88 infer  4.77 post  0.06 ms
         channel 1: 1494 decoded, 1494 shown, 0 skipped, display 0 dropped, AI 0 dropped, put 1.91/6.35 ms
                    plate:   451 inferred (9.0/s), 1041 too late, 358 found so far, pre 3.90 infer 15.53 post 12.72 ms
         channel 2: 1494 decoded, 1494 shown, 0 skipped, display 0 dropped, AI 0 dropped, put 1.92/6.43 ms
                    vehicle: 451 inferred (9.0/s), 1041 too late, 485 found so far, pre 1.12 infer 34.67 post  0.15 ms
         channel 3: 1494 decoded, 1494 shown, 0 skipped, display 0 dropped, AI 0 dropped, put 1.91/6.12 ms, 2D 1.53/4.83 ms
                    vehicle: 451 inferred (9.0/s), 1041 too late, 492 found so far, pre 1.09 infer 34.74 post  0.14 ms
```

| 指标 | 实测值 |
|---|---|
| 解码 / 上屏 | 零丢帧，全局仍为 120.0 fps |
| 单路推理速率 | 各路一致 9.0 次/秒，合计 36 次/秒 |
| 单帧推理耗时 | 人脸 4.77 ms、车牌 15.53 ms、车辆 34.67 ms，四路合计 89.7 ms |
| 整机 CPU 占用 | 53%（含解码、缩放、显示与全部前后处理） |

该场景给出三条工程结论：

- **背压不会外溢**。推理速率只有源帧率的 30%，但解码与上屏仍是 120 fps 零丢帧——
  跟不上的帧计入推理路的 `too late`，显示通路不受任何影响。
- **轮转调度是公平的**。四路推理次数为 450/451/451/451，重模型不会饿死轻模型。
  代价是轻模型也被拖至同一速率：单独运行时人脸可达 29.9 次/秒，与车辆检测同场后降至 9.0 次/秒。
- **瓶颈在最重的模型**。一轮四路耗时合计 89.7 ms，其中两路车辆检测就占去 69.4 ms。
  多路场景应优先缩小输入尺寸（320 替代 640），而非减少路数。

> 首批推理因加载模型权重耗时明显偏高，统计平均值需运行数秒后读取。

---

## 使用限制

### 缩放引擎独占

`/dev/dw200` 为进程级独占设备，摄像头工作时由 ISP 占用，因此本程序不能与设备本地的
摄像头推流程序同时运行。

---

## 目录结构

```
src/
├── ai_box.cpp              主体：分屏几何、图层分配、缓冲区构建、主循环、各路消费者
├── rtsp_source.cpp         RTSP 收流、帧组装、队列与关键帧对齐
├── file_source.cpp         文件源解封装（libmux）与两类源的统一外壳 MediaSource
├── csc2d.c                 2D 引擎（V4L2 M2M）封装，NV12 → RGB888
├── v4l2node.c              按驱动名查找 V4L2 节点
├── drmbuf.c                DRM 缓冲区分配与 dmabuf 导出
├── spsinfo.c               从参数集解析分辨率，用于首帧到达前建立管线
├── sysstat.c/.h            CPU、内存、CMA 采样
├── osd.cc/.h               OSD 叠加层管理与矩形绘制
└── ai/                     AI 推理模块
    ├── ai_engine.cc/.h     推理引擎核心：等待队列、线程轮转调度、结果表
    ├── ai_task.h           AITask 接口（pre / infer / post）与 AIBox 结构
    ├── ai_dmabuf.cc/.h     零拷贝实现：帧导入 AI2D 并获取物理地址
    ├── ai_task_face.*      人脸检测，AITask 参考实现
    ├── ai_task_plate.*     车牌检测与识别任务封装
    ├── plate_detection.*   车牌四角检测
    ├── plate_reco.*        车牌字符识别
    ├── ai_task_object.*    车辆 / 通用目标任务封装
    ├── object_detection.*  yolov8n 系列前后处理
    └── face_detection.*    人脸模型前后处理（含 anchors_*.cc）
```

新增算法只需实现 `ai_task.h` 中的 `AITask` 接口（`pre` / `infer` / `post`），
参考 `ai_task_face.cc` 即可，无需改动引擎与主循环。
