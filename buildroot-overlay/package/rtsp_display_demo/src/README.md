# rtsp_display_demo —— RTSP 网络视频解码显示

把网络摄像头（或任意 RTSP 服务器）的视频流拉下来，用 K230 的硬件解码器解开，直接显示到屏幕上。
最多可以同时放 **6 路**，自动排成分屏，像监控大屏那样。

典型用途：看看 K230 当 NVR（网络硬盘录像机）/ 监控分屏终端能跑到什么程度，或者作为自己写解码显示程序的起点。

## 它能做什么

- **拉 RTSP 流**：支持 H.264 和 H.265，标准 RTSP 协议，网络摄像头、流媒体服务器都能接
- **硬件解码**：用 K230 芯片里的 VPU 解码，CPU 几乎不干活
- **直接上屏**：解出来的画面直接送到显示控制器，**全程没有一次内存拷贝**
- **HDMI / LCD 都能显示**：接哪个就用哪个，程序自动识别，不用改配置
- **断线自动重连**：网络断了、摄像头重启了，画面停在最后一帧，等网络恢复自己接着放，不用重启程序
- **多路分屏**：1～6 路任意，自动算出最合适的网格（2 路左右分、4 路田字格……），也可以手动指定
- **自动适配画面**：视频比例和屏幕格子比例对不上时，可以选择裁掉一点填满，或者留黑边完整显示
- **不依赖 ffmpeg**：整个程序很轻，不需要装一大堆库

两个程序，按需要选：

| 程序 | 说明 |
|---|---|
| **`rtsp_display`** | 单路，画面铺满整个屏幕。先用它确认一路能放，再试多路 |
| **`rtsp_display_multi`** | 多路，最多 6 路同时放，自动分屏 |

## 工作流程

```mermaid
flowchart LR
    CAM["网络摄像头<br/>/ RTSP 服务器"] -->|"以太网<br/>H.264 / H.265"| RTSP["RTSP 客户端<br/>收流"]
    RTSP --> DEC["VPU 硬件解码器<br/>解成 YUV 画面"]
    DEC --> L1["显示层 1~3<br/>直接显示"]
    DEC --> G2D["2D 引擎<br/>转成 RGB"]
    G2D --> L2["显示层 4~7<br/>显示"]
    L1 --> SCR["🖥️ 显示屏<br/>HDMI 或 LCD"]
    L2 --> SCR

    style DEC fill:#0a8,color:#fff
    style G2D fill:#0a8,color:#fff
    style SCR fill:#36c,color:#fff
```

屏幕上的分屏**不是程序拼出来的一张大图**，而是显示控制器自带 7 个图层，每个图层可以独立摆放在屏幕的任意位置。
程序只负责告诉硬件"第几路放在哪个格子"，拼接这件最费资源的事由硬件完成，所以多开几路 CPU 占用也几乎不变。

前 3 个图层能直接显示解码器输出的格式；从第 4 路开始用的图层只认 RGB，所以中间多走一次 2D 引擎做格式转换——这同样是硬件，CPU 还是不参与。

## 编译

在 SDK 根目录下：

```bash
make rtsp_display_demo-dirclean rtsp_display_demo
```

编出来的两个程序在：

```
output/<配置名>/per-package/rtsp_display_demo/target/usr/bin/rtsp_display
output/<配置名>/per-package/rtsp_display_demo/target/usr/bin/rtsp_display_multi
```

拷到板子的 `/usr/bin/` 下，加上可执行权限就能跑。整板打包编译时它们会自动装进文件系统。

## 快速上手

接好显示屏（**HDMI 显示器或板载 LCD 屏都行**，程序会自动用当前接着的那个，不用加参数），
确认板子能连上摄像头所在的网络，然后：

```sh
# 放一路，铺满屏幕，30 秒后自动退出
rtsp_display -t 30 rtsp://192.168.1.100:554/stream

# 放四路，排成田字格，顺便每秒打印一行状态
rtsp_display_multi -v -t 30 rtsp://地址1 rtsp://地址2 rtsp://地址3 rtsp://地址4
```

不加 `-t` 就一直放，`Ctrl+C` 退出。

手头只有一个摄像头也能试分屏——**同一个地址写几遍就是几路**：

```sh
U=rtsp://192.168.1.100:554/stream
rtsp_display_multi -v $U $U $U $U
```

## 更多用法

```sh
# 强制排成 1 行 2 列（默认会按屏幕形状自己挑一个黑边最少的排法）
rtsp_display_multi --layout 1x2 $U $U

# 画面一点都不裁，宁可四周留黑边
rtsp_display_multi --fill 0 $U $U

# 画面一定填满格子，超出的部分裁掉
rtsp_display_multi --fill 1 $U $U

# 只用前 3 个图层，第 4 路起直接不放（不走 2D 引擎）
rtsp_display_multi --no-csc $U $U $U $U
```

## 参数说明

两个程序都有的：

| 参数 | 取值 | 默认 | 说明 |
|---|---|---|---|
| `--drm <n>` | 整数 | `0` | 用哪块显示设备，对应 `/dev/dri/card<n>` |
| `--fill <0~1>` | 小数 | `0.35` | 最多允许裁掉画面的多少来填满格子。`0` = 一点不裁、留黑边；`1` = 一定填满、超出就裁 |
| `-t <秒>` | 整数 | 一直放 | 跑够这么久自动退出 |
| `-v` | 开关 | 关 | 每秒打印一行运行状态 |
| `-h` / `--help` | 开关 | — | 打印帮助 |

只有 `rtsp_display_multi` 有的：

| 参数 | 取值 | 默认 | 说明 |
|---|---|---|---|
| `--layout <行x列>` | 如 `2x2` | 自动 | 强制指定分屏排法。不写就按路数和屏幕比例自动算 |
| `--no-csc` | 开关 | 关 | 只用能直接显示的 3 个图层，第 4 路起直接拒绝播放 |
| `--csc-format <名>` | `rgb` / `bgr` / `abgr` | `rgb` | 2D 引擎转成哪种 RGB 排列。颜色不对（红蓝反了）时换一个试试 |

## 看运行输出

启动时每一路打印一行，告诉你它拿到了哪个图层、视频原始多大、实际在屏幕上占多大：

```
screen is 1920x1080
4 stream(s) in a 2x2 grid, cells of about 960x540
channel 0: video layer 31, 800x480 decoded, 800x450 of it on screen at (80,45), 6 frames
```

加了 `-v` 后每秒一行总计：

```
 10.0s  298 decoded, 295 shown (29.5 fps), 3 skipped, 0 dropped
```

退出时每一路一行汇总：

```
channel 0 (rtsp://...): 727 in, 171 more dropped, 724 decoded, 718 shown, 6 skipped
```

| 字段 | 含义 |
|---|---|
| `in` | 从网络收到的视频数据包数 |
| `dropped` | 还没来得及送进解码器就丢掉的（网络来得比解得快） |
| `decoded` | 成功解出来的画面数 |
| `shown` | 真正显示到屏幕上的画面数 |
| `skipped` | 解出来了但没赶上这次屏幕刷新，被跳过的 |
| `fps` | 实际显示帧率 |

`shown` 比 `decoded` 略少是正常的：屏幕刷新率是固定的，解得比刷得快，多出来的画面自然会被跳过。

## 断线重连

网络断了、摄像头重启了、服务器挂了又起来——这些都不用管，程序会自己接回去：

- 画面**停在最后一帧**，不会黑屏、不会退出
- 后台按 1 秒 → 2 秒 → 4 秒 → 5 秒的间隔重试，**一直试到接上为止**，不会放弃
- 接上后自动从新的关键帧开始播，分辨率变了也能跟上

断开和恢复各打印一行：

```
channel 0: the stream dropped, the client is reopening it - the picture will hold until it is back
channel 0: the stream is back after 3.2s (1 drop so far)
```

退出时的汇总里会带上重连次数：

```
channel 0 (rtsp://...): 1270 in, 0 more dropped, 1268 decoded, 1260 shown, 8 skipped, 1 reconnect
```

> 注意：只有网络**明确断开**（对方关闭连接、服务器停掉、路由拒绝）才能立刻发现。
> 如果是网线被拔、或者丢包式的断网，对方没发任何信号，画面会一直停住，要等 TCP 自己超时才会重连。
