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


### Wi-Fi 接收性能对照

默认环境为 esp32-s3-geek。实验环境 esp32-s3-geek-wifi-only 会在手机热点连上后暂时停用 BLE，关闭 Wi-Fi modem sleep，并在传输结束后恢复 BLE 广播。固件通过串口输出 disable modem sleep 的结果。

使用同一部手机和同一张图，各传三次，记录 file body 的 waiting for data 以及 saved 的总耗时。实验组再连续发送第二张图，确认 BLE 发现恢复。当前基线示例为 1327132 字节，68.622 秒，其中等待正文数据 53.156 秒，TF 卡写入 0.851 秒。

- [ESP-IDF 4.4 的 Wi-Fi 省电与蓝牙共存说明](https://docs.espressif.com/projects/esp-idf/en/v4.4/esp32s3/api-guides/wifi.html)

## WLAN 文件管理器

在 TF 卡根目录创建 WLAN.txt，使用 UTF-8。第一行是 2.4 GHz Wi-Fi 网络名，第二行是密码。重新上电后，固件读取配置，连接路由器，打开端口 80 的网页文件管理器。屏幕显示 IP 和端口。浏览器用用户名 tk 和屏幕上的随机访问码登录。HTTP 未加密，适合受信任的局域网。

网页支持浏览目录、上传、下载、新建目录和删除。上传使用临时文件，完成后才改成正式文件名。已有同名文件时保留原文件。WLAN.txt 不通过网页列出或下载。

登录后可从 **Wi-Fi settings** 填写 2.4 GHz 网络名和密码。保存会更新 TF 卡上的 WLAN.txt，并立即尝试连接。已保存的密码不会显示在网页上。切换 Wi-Fi 时可继续通过 USB 网卡打开页面，刷新设置页可查看连接状态和局域网 IP。

WLAN 模式由固件挂载 TF 卡。收到小米互传请求时，网页服务暂停，板子接入手机的临时热点以接收文件。结束后板子重新连接原来的路由器，网页恢复。若 DHCP 分配了新的 IP，以屏幕显示为准。

如果需要通过 USB 修改 WLAN.txt，可在串口监视器里发送小写 u，切回原有的 USB 磁盘模式。修改完成后安全弹出并重新上电。没有 WLAN.txt 时，开机直接进入 USB 磁盘模式。

测速时让电脑走有线连接同一路由器，板子连固定 2.4 GHz 信道。用同一个大文件上传和下载，串口会给出文件字节数、耗时和 KiB/s。这个数据覆盖明文 HTTP、局域网和 TF 卡路径，可和小米互传对照。

## USB 网卡模式

用 flash-usb-network.bat 烧录 esp32-s3-geek-usb-network。Windows 11 通过 USB CDC-NCM 自动获取地址，浏览器打开 http://192.168.77.1，使用用户名 tk 和屏幕访问码。USB 接口的 DHCP 不发布默认网关，电脑继续走原来的网络上网。USB 网页无需 WLAN.txt。TF 卡上的 WLAN.txt 可选，存在时板子也连接局域网。MiShare 切换手机热点期间，USB 网页在独立任务中继续提供文件访问。TF 卡始终由固件挂载，文件系统操作按短临界区串行；上传和无线接收使用临时文件，完成后才公布文件名。
