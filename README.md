# Mochi USB · 会吃文件的小猫

本分支默认构建 `msc`。ESP32-S3-GEEK 将整张 microSD 作为 USB 大容量存储设备交给电脑，不启用无线、串口或本地文件系统，也不会自动格式化卡。下面原版 MultiDrop 的功能仅适用于对应的其他构建环境。

1. 断电插入已备份、已格式化的 microSD。运行 `pio run -e msc` 编译，或直接运行 `flash.bat` 编译并烧录。按脚本提示按住 BOOT 插入 USB，进入下载模式后松开。
2. 烧录后正常重新插入。READY 显示卡总容量。读卡时光点向外跑，写卡时小猫张嘴吃光点。速度按 400 ms 采样，同一窗口有写入时优先显示写速。系统后台访问也会触发动画。
3. 复制测试文件，用 PowerShell 的 `Get-FileHash` 比较原件和副本。拔出前以电脑安全弹出提示为准。收到主机弹出指令后小猫会闭眼，部分系统不会发送该指令。
4. 本次上电累计写入 1 MiB 解锁蝴蝶结，16 MiB 长芽，128 MiB 出现星星。系统元数据写入也计入，断电重置，不在卡上保存养成数据。
5. CHECK SD 表示初始化失败，检查卡和接触情况后重新上电。I/O ERROR 表示发生过读写失败，先检查文件完整性。请断电换卡。

MSC 固件优先请求 SD 高速模式（最高 40 MHz），初始化失败时以默认频率重试。对齐且可 DMA 的整扇区请求直接使用 TinyUSB 缓冲区，其他请求走中转缓冲区。出现运行时读写错误时请停用并检查卡，固件不会自动重试失败的写入。

---

# ESP32 MultiDrop

针对 Waveshare ESP32-S3-GEEK（16 MB Flash）。固件通过 1 位 SD 模式访问板载 microSD，再经板上的 USB-A 接口将整张卡作为 USB 大容量存储设备交给电脑。USB 模式下文件系统由电脑挂载。无线接收模式下，固件在主机弹出后挂载卡。

## 原版 MultiDrop 编译和烧录

1. 在 VS Code 打开项目目录，选择 PlatformIO 环境 `esp32-s3-geek`，执行 Build。
2. 若板子当前运行 USB U 盘固件，拔下板子，按住 BOOT 再插回 USB，出现 Espressif 下载串口后松开 BOOT。执行 Upload，或运行 `pio run -e esp32-s3-geek -t upload --upload-port COMx`，用实际端口替换 `COMx`。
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

在 TF 卡根目录创建 WLAN.txt，使用 UTF-8。第一行是 2.4 GHz Wi-Fi 网络名，第二行是密码。重新上电后，固件读取配置，连接路由器，打开端口 80 的网页文件管理器。屏幕显示 IP 和端口。浏览器用用户名 `tk` 和访问码登录，默认访问码为 `1234`。可在 **Wi-Fi settings → Web access code** 改成 4 到 8 位数字，重启后继续有效。HTTP 未加密，适合受信任的局域网。

网页支持浏览目录、上传、下载、新建目录和删除。上传使用临时文件，完成后才改成正式文件名。已有同名文件时保留原文件。WLAN.txt 不通过网页列出或下载。

登录后可从 **Wi-Fi settings** 填写 2.4 GHz 网络名和密码。保存会更新 TF 卡上的 WLAN.txt，并立即尝试连接。已保存的密码不会显示在网页上。切换 Wi-Fi 时可继续通过 USB 网卡打开页面，刷新设置页可查看连接状态和局域网 IP。

WLAN 模式由固件挂载 TF 卡。收到小米互传请求时，网页服务暂停，板子接入手机的临时热点以接收文件。结束后板子重新连接原来的路由器，网页恢复。若 DHCP 分配了新的 IP，以屏幕显示为准。

如果需要通过 USB 修改 WLAN.txt，可在串口监视器里发送小写 u，切回原有的 USB 磁盘模式。修改完成后安全弹出并重新上电。没有 WLAN.txt 时，开机直接进入 USB 磁盘模式。

测速时让电脑走有线连接同一路由器，板子连固定 2.4 GHz 信道。用同一个大文件上传和下载，串口会给出文件字节数、耗时和 KiB/s。这个数据覆盖明文 HTTP、局域网和 TF 卡路径，可和小米互传对照。

## USB 网卡模式

用 flash-usb-network.bat 烧录 esp32-s3-geek-usb-network。Windows 11 通过 USB CDC-NCM 自动获取地址，浏览器打开 http://192.168.77.1，使用用户名 tk 和屏幕访问码。USB 接口的 DHCP 不发布默认网关，电脑继续走原来的网络上网。USB 网页无需 WLAN.txt。TF 卡上的 WLAN.txt 可选，存在时板子也连接局域网。MiShare 切换手机热点期间，USB 网页在独立任务中继续提供文件访问。TF 卡始终由固件挂载，文件系统操作按短临界区串行；上传和无线接收使用临时文件，完成后才公布文件名。

## iPhone 单向 AirDrop 接收

### ESP32-S3 单板接收

`flash.bat "" esp32-s3-geek-airdrop` 烧录 **USB 网卡 + 隔空投送 + 小米互传** 的三合一固件。该版本使用 Arduino-ESP32 3.3.8 和 [ESP32Drop](https://github.com/s-iwaki-d/ESP32Drop) 的 0BSD 源码（版本 `92bdc1221924ca522f3ccbebbd9353612ce5b2d7`）。开机后 ESP32-S3 用 2.4 GHz 信道 6 建立 AWDL，iPhone/iPad 在分享菜单中选择 **MultiDrop**。后台接收任务逐段解压并写入 TF 卡临时文件，收到完整归档并同步到卡后才公布 `/AirDrop` 下的文件，并向 Apple 设备确认。接收缓冲大小固定，文件大小受发送端格式和 TF 文件系统可用空间约束。每批最多保存 256 个普通文件。

开机默认监听隔空投送。固件运行时**短按 BOOT**切换 AirDrop 或 MiShare，屏幕显示当前模式。每种模式会持续监听，直到再次短按。正在传输时，切换请求会等这一笔处理完。按住 BOOT 上电仍会进入下载模式。

USB 网卡与网页文件管理始终可用：它是 USB gadget，不占用这块射频。电脑访问 `http://192.168.77.1`，默认登录为 `tk` / `1234`。AirDrop、小米互传和网页访问共用 TF 文件系统锁。

隔空投送的无线同步可查看串口里的 `lock=`、`psf=` 和 `mifSync=`。连续三秒没有收到可用 PSF 时，固件会用收到的 MIF 辅助同步。

### Linux OWL 桥接

Linux 主机运行 OWL 和 OpenDrop 接收桥。OWL 负责 AWDL，桥接程序先把完整文件暂存到主机，再通过 ESP32 的 HTTP 上传接口转存到 TF 卡根目录。iPhone 显示发送完成时，文件已经进入 Linux 暂存目录。桥接程序会在成功写入 TF 卡后打印 `Saved to MultiDrop`，失败时保留文件供重试。

1. 在 Linux 上准备支持 active monitor mode 和 frame injection 的专用 Wi-Fi 网卡，按 [OWL 上游说明](https://github.com/seemoo-lab/owl) 启动 OWL，确认 `ip -6 addr show dev awdl0` 有链路本地 IPv6 地址。
2. 让 Linux 主机通过 USB CDC-NCM 或板子所在的 WLAN 访问 MultiDrop。先确认能打开板子的 `/wifi` 页面。桥接程序需要 Python 3.11+、OpenDrop 及其系统依赖，安装方法见 [OpenDrop 上游说明](https://github.com/seemoo-lab/opendrop)。
3. 在 Linux 终端运行下面的命令，输入板子当前的访问码。iPhone 从分享菜单打开 AirDrop，选择 **MultiDrop**。桥接版沿用 OpenDrop 的发现和接受逻辑，以自有设备发送普通文件为验证目标。

```bash
python3 -m venv ~/.venvs/multidrop-airdrop
~/.venvs/multidrop-airdrop/bin/python -m pip install -r tools/airdrop-requirements.txt
read -rsp 'MultiDrop code: ' MULTIDROP_CODE
export MULTIDROP_CODE
~/.venvs/multidrop-airdrop/bin/python tools/airdrop_bridge.py --interface awdl0 --board http://192.168.77.1
unset MULTIDROP_CODE
```

路由器连接时把 `--board` 换成板子的 WLAN 地址。桥接程序以普通用户运行。收到的文件带 `AirDrop-` 前缀，暂存默认在 `~/.local/state/multidrop-airdrop`。网页访问码修改后，用新访问码重启桥接程序，已进入暂存的文件会继续上传。
