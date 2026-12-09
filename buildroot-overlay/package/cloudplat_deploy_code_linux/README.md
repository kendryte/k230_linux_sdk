# Linux 部署勘智在线训练平台模型

## 1. 概述

`cloudplat_deploy_code_linux` 封装了勘智在线训练平台模型部署的代码，用户需要在`k230_linux_sdk`下编译可执行文件部署训练平台得到的模型。

## 2. 源码说明

`cloudplat_deploy_code_linux` 代码实现了训练平台支持的图像分类、目标检测、语义分割、OCR检测、OCR识别、双模型任务OCR检测+识别、度量学习（图像特征化）、多标签分类共计8个任务。代码封装了模型推理、预处理工具方法、配置文件解析、结果绘制的公共部分，放在`common_files`目录下，其他目录分别存放对应任务的推理代码。

### 3. 代码结构

下面是代码文件的说明：

```shell
cloudplat_deploy_code_linux
├── common_files
├── classification
├── detection
├── segmentation
├── ocr_detection
├── ocr_recognition
├── ocr
├── metric_learning
├── multilabel_classification
├── CMakeLists.txt
└── build.sh
```

结果绘制所需的中文字体（`SourceHanSansSC-Normal-Min.ttf`）不随源码携带，由 `common` 数据包（`kmodel_v<ver>_min.tgz`）提供，buildroot 构建时自动安装到程序目录。

## 4. 编译说明

### 4.1 buildroot 方式（推荐）

在 defconfig（或 `make menuconfig` 的 `canaan package -> AI` 菜单）中使能
`BR2_PACKAGE_CLOUDPLAT_DEPLOY_CODE_LINUX` 后按正常流程编译固件即可；也可以单独编译本包：

```shell
# 单独编译（产物在 output/<板级配置>/per-package/cloudplat_deploy_code_linux/target/root/app/cloudplat_deploy_code_linux/）
make cloudplat_deploy_code_linux

# 修改源码后增量编译
make cloudplat_deploy_code_linux-rebuild
```

固件里 8 个任务的 `elf` 与中文字体位于开发板 `/root/app/cloudplat_deploy_code_linux/` 目录。

### 4.2 手动编译（build.sh 方式）

不依赖镜像数据包，直接编译源码：

```shell
# 进入目录
cd buildroot-overlay/package/cloudplat_deploy_code_linux

# 编译文件，会在 k230_bin 目录下得到所有任务的 elf 文件
./build.sh

# 如果只想编译某一个任务的部署文件，可以使用 ./build.sh <任务名>
./build.sh classification
./build.sh detection
...
```

编译产物在 `k230_bin` 目录下。注意：中文字体不在源码树中，若手动编译的产物需要绘制中文标签，请从镜像数据包（`kmodel_v<ver>_min.tgz` 内 `kmodel/ai_poc/utils/`）或已构建的 `output/<配置>/build/common/kmodel/ai_poc/utils/` 中获取字体，与 elf 放同一目录。

## 5. 上板部署

将得到的`elf文件`、中文字体和勘智训练平台得到的`kmodel`、`deploy_config.json`以及测试图片拷贝到开发板上的某一目录中，运行命令（elf 与字体需在同一目录）：

```shell
# 分类-视频推理，输入`q`回车退出视频推理
./classification.elf deploy_config.json None 0

# 分类-图片推理
./classification.elf deploy_config.json test.jpg 0

# 检测-视频推理，输入`q`回车退出视频推理
./detection.elf deploy_config.json None 0

# 检测-图片推理
./detection.elf deploy_config.json test.jpg 0

# 语义分割-视频推理，输入`q`回车退出视频推理
./segmentation.elf deploy_config.json None 0

# 语义分割-图片推理
./segmentation.elf deploy_config.json test.jpg 0

# OCR检测-视频推理，输入`q`回车退出视频推理
./ocr_detection.elf deploy_config.json None 0

# OCR检测-图片推理
./ocr_detection.elf deploy_config.json test.jpg 0

# OCR识别-图片推理，该任务只支持图片推理
./ocr_recognition.elf deploy_config.json test.jpg 0

# OCR-视频推理，输入`q`回车退出视频推理
./ocr.elf ocrdet_deploy_config.json ocrrec_deploy_config.json None 0

# OCR-图片推理
./ocr.elf ocrdet_deploy_config.json ocrrec_deploy_config.json test.jpg 0

# 度量学习-视频推理，输入`q`回车退出视频推理
./metric_learning.elf deploy_config.json None 0

# 度量学习-图片推理
./metric_learning.elf deploy_config.json test.jpg 0

# 多标签分类-视频推理，输入`q`回车退出视频推理
./multilabel_cls.elf deploy_config.json None 0

# 多标签分类-图片推理
./multilabel_cls.elf deploy_config.json test.jpg 0
```
