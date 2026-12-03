# ESP32 MultiDrop

针对 Waveshare ESP32-S3-GEEK（16 MB Flash）。固件通过 1 位 SD 模式访问板载 microSD，再经板上的 USB-A 接口将整张卡作为 USB 大容量存储设备交给电脑。USB 模式下文件系统由电脑挂载。无线接收模式下，固件在主机弹出后挂载卡。

## 编译和烧录

1. 在 VS Code 打开项目目录，选择 PlatformIO 环境 `esp32-s3-geek`，执行 Build。
2. 若板子当前运行 USB U 盘固件，拔下板子，按住 BOOT 再插回 USB，出现 Espressif 下载串口后松开 BOOT。执行 Upload，或运行 `pio run -t upload --upload-port COMx`，用实际端口替换 `COMx`。
3. 装入已格式化的 microSD 后重新上电。Windows 应显示可移动磁盘。可在新枚举出的 USB 串口上用 115200 波特率查看卡初始化结果和扇区数。复制测试文件并读回验证后，使用系统的安全弹出功能。

## HyperOS 小米互传实验

1. 启动后自动持续广播 MultiDrop，无需在串口发命令。
2. 在 Windows 安全弹出 ESP32 对应的盘符，保持板子通电。屏幕显示 USB ejected 后，板子可以接收文件。电脑占用 microSD 时，收到传输请求会提示先弹出盘符。
3. 在小米手机通过系统分享菜单的小米互传选择 MultiDrop。板子自动接受请求、连接手机临时热点，经 HTTPS 接收并校验文件，保存到 microSD 的 MultiDrop 目录。失败或完成后会继续广播。
4. 要用电脑查看文件，等当前接收结束再拔插板子。排查时可以打开固件 USB 串口（115200），查看接受请求、热点连接及文件写入日志。

系统互传广播和请求识别已有手机实测。热点握手、传输以及固件直接写入 exFAT 需要整链路实测。手机热点必须能以 2.4 GHz 连接。系统互传协议使用临时热点和自签证书，此实现仅在收到发给本机的请求且 USB 已弹出后连接，沿用该协议的自签证书处理方式。独立 ShareMe App 和 AirDrop 尚未验证。

- [Waveshare ESP32-S3-GEEK 文档](https://docs.waveshare.com/ESP32-S3-GEEK)
- [Tandem MiShare PC 模式参考实现](https://github.com/wumai2580/tandem/blob/main/tandem/mtapc.py)

## 板载屏幕

横屏显示 USB 写入量、写入速率、互传发现、文件接收百分比和传输结果。USB 主机只提交扇区读写请求，固件无法获得 Windows 正在复制的文件名或文件总大小。无线进度按当前文件的实际接收字节数计算。

