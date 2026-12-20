# Mochi USB · 带相册和无线文件柜的电子猫

适用于 Waveshare ESP32-S3-GEEK。默认环境为 `msc`。下方原版 MultiDrop 的其他功能需要另选固件。

| 使用方法 | 屏幕和操作 |
| --- | --- |
| 接电脑 | USB U 盘 + 诊断串口。Mochi 在写入时吃小饼干，读取时转动眼睛，平时眨眼、摇尾巴。速度按 400 ms 采样，混合读写优先显示写速。 |
| 在资源管理器中弹出盘符，保持供电 | 收到 SCSI 弹出请求后，设备停止向电脑提供介质，接管卡并轮播根目录 `/MOCHI` 中的照片。没有照片时猫咪打盹。此时按一下 BOOT 可切换到无线文件柜。 |
| 接充电宝或充电头 | 上电约 7 秒未检测到 USB 主机，自动启动独立热点。某些电脑枚举很慢也可能触发此模式，此时重新插入。 |
| 返回 U 盘 | 等待无线传输完成，重新插拔。USB 模式拔出前请先安全弹出。部分系统的“移除整个设备”不会发出介质弹出指令，或会直接断电。 |

## BOOT 玩法

接电脑完成启动后，直接使用板上的 BOOT 键。下面的操作只切换画面，不卸载卡或中断传输。

| 操作 | 反应 |
| --- | --- |
| 单击 | 在猫咪和仪表盘之间切换。绿色为读，粉色为写，曲线显示最近约 22 秒。 |
| 双击 | 摸摸 Mochi，猫咪跳起来冒爱心。两次按键间隔小于 280 毫秒。 |
| 按住 1 秒 | 进入钓鱼小游戏，再按住 1 秒退出。 |
| 游戏中短按 | 在鱼的中心游进绿色框时松开。连续命中让小鱼加速，失手后重新计数。BEST 保留至断电。 |

30 秒没有按键操作会回到猫咪页。安全弹出后仍按原来的相册逻辑处理 BOOT，按住 BOOT 插电仍进入下载模式。

仪表盘 USB 百分比为读写总速率相对 1,216,000 字节/秒的估值。PREFETCH 是读取回调中预取命中的占比，I/O AVG 是读写回调平均耗时（微秒，包含预取等待和拷贝）。每 400 毫秒采样，空闲时保留最近有读或写的该项统计。FED 是累计养成量。

USB 传输期间暂缓串口诊断回复，空闲 750 毫秒后回复最近一次查询。串口发送 `p` 查看页面编号（0 猫咪、1 仪表盘、2 钓鱼）和连击数据。`[` 和 `]` 分别模拟按下和松开，仅用于 USB 画面测试。主机端手势测试源码在 `tools/test-boot-play.cpp`。

## 放入回忆

在卡根目录建立 `MOCHI`，放入普通基线 JPEG（.jpg 或 .jpeg），不扫描子目录，也不展示其他目录的照片。每张约 7 秒，按比例居中。建议横向 16:9、640×360 或 1280×720，提前应用旋转方向。单张不超过 12 MiB、2400 万像素，单边不超过 8192。渐进式 JPEG、PNG 和 HEIC 请先转换。仅使用可信来源的照片。

## 手机文件柜

1. 扫第一个二维码连接 Mochi 热点。也可手动输入屏幕显示的热点名和密码。手机提示无互联网时选择保持连接。
2. 连接后扫描第二个二维码，或打开 http://192.168.4.1/ 。用户名 `tk`，密码为屏幕底部 8 位数字。热点密码和网页密码每次启动热点都会更换。
3. 可浏览、下载、上传、建目录或删除文件。文件柜对已登录用户开放卡上普通文件，只允许一台终端连接。请保护屏幕上的凭据，仅在可信环境使用。网页使用 HTTP，热点独立运行，不连接家用路由器。
4. 上传照片到 `MOCHI` 后重新接电脑并弹出即可播放。断电前等待网页确认传输完成。

## 养成和存储

累计 USB 写入量（含系统元数据）和成功的网页上传量达到 1、16、128 MiB 时解锁蝴蝶结、小芽和星星。进度写入板载 NVS，换卡和普通断电后保留。旧版没有持久存档，首次使用新版从零开始。写入停止约 1.5 秒后保存，两次常规保存至少相隔 5 秒，持续写入约每 30 秒保存一次。弹出和网页上传成功时立即保存。突然拔掉可能损失最后一段进度，擦除 Flash 会清空存档。SAVE ERROR 表示保存失败。

电脑挂载时不在板端挂载文件系统。SD 优先请求高速模式（最高 40 MHz），初始化失败时以默认频率重试。对齐且可 DMA 的整扇区请求直接使用 TinyUSB 缓冲区。CHECK SD / CHECK FS 表示卡初始化或本地挂载失败。I/O ERROR 时先检查数据完整性，断电后换卡。固件不会自动格式化卡。

## 编译和诊断

运行 `pio run -e msc` 编译。运行 `flash.bat`，按提示按住 BOOT 插入 USB，松开后等待烧录完成。如仍停在下载模式，正常重新插入。115200 串口发送 `?` 查看累计字节、已保存字节、相册帧数、热点和错误状态。弹出后发送 `a` 开热点，热点运行时发送 `t` 自测未登录与登录 HTTP 状态码。

## Windows 实机测速

确认盘符后运行 `python tools/bench-mochi.py D:`。脚本使用唯一临时文件、无缓存读写和写穿透，逐块比对数据并在关闭文件时自动清理。需要至少 16 MiB 空间，测试写入同样增加养成进度。随机写包含文件扩展和 FAT 元数据开销。串口发 `i` 可查看并清零自上次采样以来的回调计数、预取命中数和耗时。

连续两次读取相邻的 4 KiB 块后，独立任务在 USB 发送期间提前读取下一块。写入、非连续请求和本地挂载前会等待尚未完成的预取，预取失败时按正常路径重读。所有写请求仍同步提交给卡。

| FAT32 实测，MiB/s | 预取前读 | 预取后读 | 预取前写 | 预取后写 |
| --- | ---: | ---: | ---: | ---: |
| 1 MiB 顺序，共 16 MiB | 0.841 | 1.076 | 0.642 | 0.640 |
| 4 KiB 顺序，共 1 MiB | 0.804 | 1.021 | 0.619 | 0.620 |
| 4 KiB 随机，共 1 MiB | 0.810 | 0.810 | 0.319 | 0.319 |

以上为单块板卡和当前 microSD 的测量结果，实际速度会随卡、文件系统和主机负载变化。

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
