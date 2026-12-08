# k230_assistant

## 1. 概述

k230_assistant 是使用 k230 作为客户端、使用云端 LLM 实现实时语音对话的项目。客户端与 LLM 服务使用 WebRTC 建立连接，实现实时音频流传输。

## 2. 源码说明

本包已接入 buildroot 标准构建：**源码不在本仓库中**，构建时从外部压缩包下载
（`dl/k230_assistant/k230_assistant-<version>.tar.gz`，镜像站为
`https://download.kendryte.com/k230/downloads/dl/k230_assistant/`）。

本仓库目录内只保留构建配方：

| 文件 | 说明 |
|------|------|
| `k230_assistant.mk` | buildroot 包定义（cmake-package） |
| `Config.in` | Kconfig 入口（BR2_PACKAGE_K230_ASSISTANT） |
| `k230_assistant.hash` | 压缩包 sha256 校验 |
| `README.md` | 本文档 |

源码压缩包内部结构：

```shell
k230_assistant-<version>/
├── CMakeLists.txt     # 顶层 CMake（链接 dist 预编译库）
├── config/            # config.json（OpenAI url/key 模板）
├── dist/
│   ├── include/       # libpeer 及第三方库头文件
│   └── lib/           # 预编译 riscv64 静态库（libpeer、mbedtls、
│                      #   mbedcrypto、mbedx509、srtp2、usrsctp、cjson）
└── src/               # 应用源码（见下表）
```

- WebRTC 使用开源库 [libpeer](https://github.com/sepfy/libpeer)（已预编译进 `dist/lib`），
  其依赖的 `cjson/srtp2/usrsctp/mbedtls` 同样以预编译静态库方式提供；libpeer 源码不在压缩包内，
  修改 libpeer 后需重新构建并更新 `dist/lib`。
- HTTP 请求使用 `libcurl`，数据序列化使用 `cJSON`，音频 3A 处理使用 `webrtc-audio-processing`。

### 2.1 src 文件说明

| 文件名称 | 简介 |
|---------------------------|-----------------|
|main.cc|主函数，先启动k230上的音频配置，初始化音频编解码器|
|openai.cc| 使用 webrtc 调用 openai realtime api|
|http.h| 发送http请求头文件|
|http.cc| 按照不同的云端模型组织http请求并发送，现在仅支持openai|
|media.h|多媒体头文件，定义音频采集初始化，音频编解码，编码发送和解码播放的接口|
|media.cc|音频采集初始化，音频编解码，编码发送和解码播放的接口实现；|
|get_pcm.h|配置音频采集设备，从麦克风采集音频数据的接口|
|get_pcm.cc|音频采集设备初始化、音频采集PCM数据、反初始化接口实现|
|play_pcm.h|配置音频播放设备，播放解码器解码的音频数据接口|
|play_pcm.cc|音频播放设备的初始化、音频播放PCM数据、反初始化接口实现|
|webrtc_audio_enhance.h|使用webrtc音频处理库封装音频回声抑制、噪声抑制、音频增益的接口|
|webrtc_audio_enhance.cc|使用webrtc音频处理库进行音频回声抑制、噪声抑制、音频增益的接口实现代码|
|webrtc_audio_improvement.h|封装的音频数据处理的接口|
|webrtc_audio_improvement.cc|封装的音频数据处理的接口代码实现|
|webrtc.h|webrtc初始化接口|
|webrtc.cc|创建PeerConnection配置参数peer_connection_config并创建PeerConnection实例，创建本地SDP，设置peer_connection连接状态初始化，循环查询peer_connection状态，根据状态的不同分别开启，创建连接，握手，发送数据，接收数据的过程，设置音频播放函数play_audio作为收到数据回调函数, 并按照状态启动音频发送线程|

## 3. 编译

在 SDK 根目录：

```shell
# make menuconfig 进入 Target packages -> canaan package
# 启用 BR2_PACKAGE_K230_ASSISTANT
# （会自动 select libcurl/cjson/opus/alsa-lib/webrtc-audio-processing/openssl）
make CONF=k230_canmv_01studio_defconfig
```

k230_canmv_01studio_defconfig 已默认启用。构建产物安装到 rootfs：

- `/root/app/k230_assistant/k230_assistant.elf`
- `/root/app/k230_assistant/config.json`

> **注意：** `dist/lib` 中的预编译静态库是非 PIC 的旧物件，因此本包链接使用
> `-no-pie`（见 `src/CMakeLists.txt`）。若未来将静态库全部改为源码编译（buildroot 包），
> 可移除该选项恢复 PIE。

## 4. 配置与运行

### 4.1 配置 URL 和 Key

k230 语音助手使用 `openai` 提供的 `realtime api`，需要您**具备访问 openai api 的网络环境**和
直连 `key` 值。编辑设备上的 `/root/app/k230_assistant/config.json` 替换 url 和 key
（源码包中的 `config/config.json` 为模板）。

### 4.2 运行

烧录编译的固件后，在设备上执行：

```shell
cd /root/app/k230_assistant
./k230_assistant.elf
```

程序读取运行目录下的 `config.json`（若不存在则回退尝试 `/etc/k230_assistant/config.json`）。

> 如果连接失败，请输入 `q` 回车或者使用 `ctrl+C` 退出。

## 5. 二次开发（修改源码）

日常修改推荐 **patch 方式**：底包（压缩包）保持不动，改动以补丁文件放在本包目录，
buildroot 构建时自动应用，**无需重新打压缩包、无需传镜像**：

```shell
# 1. 解包一份源码作为修改基准
tar xzf dl/k230_assistant/k230_assistant-<version>.tar.gz -C /tmp/k230_dev
cd /tmp/k230_dev/k230_assistant-<version>

# 2. 修改 src/（或更新 dist/lib 下的预编译库）

# 3. 生成补丁放到包目录（buildroot 会自动应用包目录下的 *.patch）
cd /tmp/k230_dev
diff -Naur k230_assistant-<version>/src/xxx.cc.orig k230_assistant-<version>/src/xxx.cc \
    > <sdk>/buildroot-overlay/package/k230_assistant/0001-my-fix.patch

# 4. 重建（下载压缩包 + 应用补丁 + 编译）
make k230_assistant-dirclean k230_assistant
```

补丁积累较多或改动稳定后，合并为新版本压缩包一次性收编：

```shell
# 重新打包（保持可复现参数，否则 hash 对不上）
tar czf dl/k230_assistant/k230_assistant-<new-version>.tar.gz \
    --sort=name --owner=0 --group=0 --numeric-owner \
    --mtime="<date> 00:00Z" -C /tmp/k230_dev k230_assistant-<new-version>

# 删除已收编的 *.patch，更新 k230_assistant.mk 的 VERSION
# 与 k230_assistant.hash 的 sha256，并将新压缩包上传到镜像站对应目录
```
