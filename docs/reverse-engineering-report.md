# MiShare PC 模式的 2.4 GHz 能力位

## 结论

所分析 APK 的 PC 接收端广播使用 BLE Manufacturer Specific Data，Company ID 为 911（0x038F）。在 subtype 0 的 App0 能力字段里，第二字节的 bit 3 置 1 表示接收端支持 5 GHz。ESP32 固件原先沿用 Tandem 的 0x0C，实际声明了 5 GHz 支持。将其改为 0x04 后，保留低三位 Wi-Fi 协议值 4，并将该支持位清零。设备名、设备类型、ID、版本和应答包保持原样。

APK 的非协同 PC 热点分支会据此向旧 Wi-Fi 配置 API 请求 2.4 GHz。最终实际频率取决于手机系统。S3 和 S31 的单芯片可行性要以实测的 2.4 GHz 关联和完整文件校验为准。

## 输入与证据

- base.apk SHA-256 为 3bba2f91a6af9a03a02e83e152d1f44db122f24cd88feb633c6ec03f027d0e05。用 JADX 1.5.7 读取 Java。整包反编译报告 29 处错误，表中关键路径已用其捆绑的 baksmali 核对 classes.dex。
- 本地固件基线为 Git 57d9f2c。改动仅针对能力位，保留现有工作区修改。
- 手机日志 text2.txt 第 609、613、640 行记录了 ap_mishare_154b、Channels={3=0} 和实际频率 5745 MHz（5 GHz，信道 149）。第 368、394 行的 2.4 GHz 配置属于普通热点。

| 环节 | JADX 证据 | DEX 交叉验证 |
| --- | --- | --- |
| BLE 广播提取 | d2/b.java:49–58 从 Company ID 911 取 payload；e2/c.java:97–109 检查 TLV 长度与 subtype；第 142–143 行取第二能力字节 | e2/c.smali:686–704 从 app0 起点加 1 后读字节，无符号右移 3，再掩码并存到 e2.b.g |
| 映射为 PC 能力 | d2/c.java:265 用 e2.b.g == 1 填充 DiscoverDeviceInfo；ConnectivityService.java:798、931 写入 KEY_WIFI_AP_5G | d2/c$c.smali:254 读取 e2.b.g；ConnectivityService$k$v.smali:425、428 读取 ap_5g |
| 传入热点任务 | ConnectivityService.java:3247–3257 在本机支持且对端标志为真时才传 true；c2/b.java:25–31 转存布尔值及信道；o2/c.java:398–399 构造配置并启动 | ConnectivityService$k$v.smali 在方法内偏移 0xE1 读取键名，0xF2 将计算后的布尔值交给 c2.b.a |
| 设置频段 | NetworkUtils.java:92–101 反射解析两种旧频段常量；第 165–183 行构造配置；第 353 行写入 apBand；第 411–446 行按 SDK 版本走对应 tethering 调用 | NetworkUtils.smali:1706 起的 q() 选择并写入 apBand；第 2151、2345 行分别引用 setWifiApConfiguration |

App0 TLV 标签为 0x38，低半字节表示类型 8，高半字节表示长度 3。能力位在其值的第二个字节。固件名称为 MultiDrop 时，这个字节位于 Android getManufacturerSpecificData(911) 返回值的零基偏移 20，含 Company ID 时为 22，含该 AD 结构的 length/type 时为 24。若名称变长或变短，应用 TLV 相对偏移。

以设备 ID 0x1234 为例，附带 Company ID 的固件广播字段如下。生产固件会生成自己的 ID。

    before  8f 03 15 11 00 11 12 93 4d 75 6c 74 69 44 72 6f 70 24 34 12 38 40 0c 30
    after   8f 03 15 11 00 11 12 93 4d 75 6c 74 69 44 72 6f 70 24 34 12 38 40 04 30

## 手机系统选频

APK 中 PC 协同条件成立时跳过新建热点任务。常规 PC 分支通过旧 WifiConfiguration 设置 apBand，并在 Android 29 及以下和更新版本分别调用对应 tethering 接口。当前 APK 的静态证据只覆盖这个调用链，未提供小米系统 Wi-Fi 服务如何接收、转换和保留配置的运行证据。

AOSP 中旧版 AP_BAND_2GHZ 和 AP_BAND_5GHZ 的枚举分别为 0、1，转换为 SoftApConfiguration 的位掩码 1、2。AOSP 也有在自动信道和相应配置开关下给高频段附加 2.4 GHz 的逻辑，可解释如何出现组合位掩码 3。小米系统是否走了该路径、复用了已有热点配置或使用了厂商覆盖，现有日志无法区分。

- [AOSP 旧频段枚举转换](https://android.googlesource.com/platform/prebuilts/fullsdk/sources/+/88c7ff1cd72d6305ec59f97aadc2198cc2dc3592/android-34/android/net/wifi/SoftApConfToXmlMigrationUtil.java)
- [AOSP 自动信道频段扩展逻辑](https://android.googlesource.com/platform/packages/modules/Wifi/+/refs/heads/master/service/java/com/android/server/wifi/WifiApConfigStore.java)
- [ESP32-S31 芯片手册](https://documentation.espressif.com/esp32-s31_datasheet_en.pdf#page=3)

## 实机验收

使用同一部小米 14 和相同 Wi-Fi 环境，分别用原广播 0x0C 与清位版 0x04 各发一个小文件，等临时热点消失后再试，每组至少三次。通过 ADB 在传送期间读取对应 ap_mishare_* 的 mCurrentSoftApInfoMap，记录同一热点的实际频率、ESP32 连接结果和最终文件 SHA-256。频率需处于 2.4 GHz，且发送源与 microSD 回读文件哈希一致。

用户随后实测清位版。ESP32 扫到手机的临时热点并在实际信道 8（2447 MHz）关联成功，成功取得 10.134.243.0/24 内的 DHCP 地址。该次串口记录显示 HTTPS 取文件失败，因此实机验证已覆盖 2.4 GHz 和 STA 关联，文件接收和哈希验收仍待完成。该结果支持在这部手机上继续验证 S31 单芯片的射频可行性。

APK 中 f2/a.java:89–114 在 API 36 及以后可使用 10.x 等地址，并且广播只带 IPv4 的末两段。固件现从本机通过 DHCP 获得的地址补齐前两段，仅采用同网段且不等于本机的目标，否则使用 DHCP 网关。串口输出目标地址、各 HTTP 请求的状态，以及可用的 TLS 和文件系统失败信息。

## 下载地址的实测差异

第二次实测中，手机热点网关为 10.134.243.111，BLE type-15 广播的 HTTPS 地址后缀却是 1.206。ESP32 向网关的 9999 端口发起 fileinfo 时收到 connection refused。APK 的 f2/a.java:45–85 会枚举 tethered 接口，再枚举 wlan/ap0 接口，并优先返回以 192.168 开头的地址。f2/b.java:22–24 和 y3/a.java:1359 显示服务会绑定选中的地址。由此推测手机可能把服务绑定到了上游 Wi-Fi 的 192.168.1.206，实际绑定仍需手机日志或新固件实测确认。

新固件保留同网段目标和 DHCP 网关的优先顺序，首次 fileinfo 遇到连接失败时，用 BLE 后缀补全一个备用地址并重试一次。只有读取到文件列表后才开始下载。无需烧录的对照方法是保持手机 Wi-Fi 开启，断开当前路由器连接，再用同一文件试一次。

新版实测从 192.168.1.206:9999 获得 fileinfo、report 和 file 的 HTTP 200，验证了本次手机走备用 HTTPS 地址。文件正文随后返回 Arduino HTTPClient 的 HTTPC_ERROR_STREAM_WRITE（-10），该错误也可由正文提前结束导致。发送端 pc/send/b.java:74–86 会在收到请求时重置 10 秒计时器，因此固件已在接收数据期间按约两秒间隔发送进度。仍需实机确认正文长度、TF 卡写入和文件校验。
