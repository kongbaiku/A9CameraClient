# A9CameraClient (Qt 5.14.2)

基于 Qt 5.14.2 (C++14, qmake) 编写的 Linklemo / XCThings A9（Beken BK7252N）Wi-Fi 摄像头本地桌面客户端，**零外部第三方库依赖**（内置纯 C++ AES-256-CBC、RFC 1951/1952 Gzip/DEFLATE 解压器与 RIFF AVI MJPEG 封装器）。本版本标志着项目阶段性完结，已涵盖该型摄像头局域网发现、实时预览、录像录制、TF 卡全天历史检索、缩略图预览、回放控制、一键导出及硬件参数配置等全部实机可用功能。

---

## 核心功能一览

- **设备发现与能力解析**：UDP `20190` 广播/定向探测（`2600`），自动解压解析设备内嵌 `*_skill.json` 能力表并支持弹窗查看。
- **实时直播与本地录制**：TCP `20190` 局域网鉴权（`2650`）与双向心跳保活（`106 / 107`）；支持实时音视频开关、画质/翻转切换、原画本地拍照（JPEG）及本地 AVI（MJPEG）录制。
- **TF 卡全天检索与缩略图预览**：支持容量查询（`2653`）、按月查询有录像日期（`2623`）、全天录像自动分页拉取（`2624`）及录像删除（`2628`）；完整支持 `msgType=8` 文件通道解密（`MD5(PreKey + ",FileID:" + fid + "-AMiQ-Offset:" + offset)`，`IV = key[0:16]`）与 `DNE` 结束帧识别，实现 `2627` 缩略图实时预览与本地落盘。
- **历史回放与一键无损导出**：双击列表行或点击按钮触发 `2625` 历史回放（内置回放帧 `+1` 字节偏移自适应与 `avSeq / mediaType` 防花屏过滤）；支持基于 `2625` 回放流的一键自动导出标准 4:3 AVI 文件。
- **系统与硬件控制**：支持综合配置查询（`2630`）、本机时间同步（`2631 / 2632`）、夜视/指示灯/隐私/音量/抗闪烁参数设置、Wi-Fi 扫描与配网及重启/恢复出厂安全确认。

---

## 目录结构

```text
A9CameraClient/
├── A9CameraClient.pro               # qmake 工程文件 (C++14, 零外部依赖)
├── README.md                        # 项目说明文档
└── src/
    ├── main.cpp                     # 程序入口
    ├── crypto/
    │   ├── Aes256Cbc.{h,cpp}        # 纯 C++ AES-256-CBC 加解密 (PKCS#7 / 无填充)
    │   └── GzipInflate.{h,cpp}      # 纯 C++ RFC 1951/1952 Gzip 解压器
    ├── protocol/
    │   └── PprpcCodec.{h,cpp}       # PPRPC 帧编解码 (msgType=4/6/8) 与业务 Protobuf 解析
    ├── network/
    │   ├── A9Discoverer.{h,cpp}     # UDP 20190 局域网设备发现
    │   └── A9CameraWorker.{h,cpp}   # 独立子线程 TCP 通信、音视频重组与文件通道落盘
    ├── audio/
    │   └── AudioPlayer.{h,cpp}      # QtMultimedia 实时音频播放与自动重采样适配
    ├── recorder/
    │   └── AviMjpegWriter.{h,cpp}   # RIFF AVI (MJPEG) 封装与 JFIF 1:1 比例修正
    └── ui/
        ├── VideoWidget.{h,cpp}      # 视频渲染与 LIVE / PLAYBACK / REC / 回放进度 OSD
        └── MainWindow.{h,cpp,ui}    # 主窗口交互逻辑与 Qt Designer 界面布局
```

---

## 截图

![1.png](https://github.com/kongbaiku/A9CameraClient/blob/main/img/1.png)

![2.png](https://github.com/kongbaiku/A9CameraClient/blob/main/img/2.png)

---

## 编译与运行

1. 使用 Qt Creator 打开 `A9CameraClient.pro`。
2. 选择 **Desktop Qt 5.14.2 MinGW 64-bit**（Windows）或 GCC 套件（Linux）直接构建运行。
3. 配置文件 `A9CameraClient.ini` 自动读写于可执行程序同级目录，支持绿色免安装部署。
