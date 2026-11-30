# ChargeStudio C++ 版

Qt 6 Widgets / C++17，桌面 USB 通道用 HIDAPI。Vina 和百石科技版共用桌面源码，签名升级包由 EJC 从 Release 归档生成。

## Windows 构建

发布新上位机版本时，更新 `native/CMakeLists.txt` 中的 `project(... VERSION ...)`。窗口、Windows 文件属性和便携版构建记录都从该版本号生成。

在 MSYS2 UCRT64 安装 `mingw-w64-ucrt-x86_64-{gcc,cmake,ninja,qt6-base,hidapi,openssl,zlib,libarchive}`，从仓根用 PowerShell 7 构建。

```powershell
$env:PATH = 'C:\msys64\ucrt64\bin;' + $env:PATH
cmake -S native -B build/chargestudio -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_PREFIX_PATH=C:/msys64/ucrt64 `
  "-DOTA_PUBLIC_KEY_FILE=$PWD/.local/ejc/ota-public.pem" "-DOTA_LOOPBACK_CA_FILE=$PWD/.local/ejc/ca.pem"
cmake --build build/chargestudio --parallel
ctest --test-dir build/chargestudio --output-on-failure
pwsh -File native/deploy-windows.ps1
```

以上命令对应本机 EJC 验收环境。`.local/ejc/` 中放验收签名公钥和 HTTPS CA 公共证书，首次在其它电脑配置时请向 EJC 管理员获取。正式构建使用正式签名公钥，并将 `OTA_LOOPBACK_CA_FILE` 设为空。`STUDIO_BRAND` 默认是 `Vina`，上面的部署命令将 Vina 版输出到 `dist/chargestudio`。百石科技版使用独立的构建和便携目录。

```powershell
cmake -S native -B build/bskj -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_PREFIX_PATH=C:/msys64/ucrt64 -DSTUDIO_BRAND=BSKJ `
  "-DOTA_PUBLIC_KEY_FILE=$PWD/.local/ejc/ota-public.pem" "-DOTA_LOOPBACK_CA_FILE=$PWD/.local/ejc/ca.pem"
cmake --build build/bskj --parallel
ctest --test-dir build/bskj --output-on-failure
pwsh -File native/deploy-windows.ps1 -Build build/bskj
```

百石科技版入口为 `dist/bskj/BSKJCharger.exe`。部署会保留该品牌上一套完整运行目录，见[归档索引](../archive/README.md)。

## Android 构建

Android 与 Windows 共用工作台、图表、记录、素材转换、验签和升级流程。安卓包使用 USB Host，在切换 APP / Boot 模式后可能再次弹出 USB 授权。模拟器可验收演示模式和文件操作，设备读取、背景写入和升级重启需在支持 OTG 的安卓设备上实测。

配置与 Qt Android ABI 匹配的 Clang、SDK、JDK、Qt 主机工具、OpenSSL、zlib 和 libarchive。将 Qt Network 的 `libcrypto_3.so` 和 `libssl_3.so` 放到同一目录，参见 [Qt Android OpenSSL 配置](https://doc.qt.io/qt-6/android-openssl-support.html)。用本机的 `Enter-AndroidEnv.ps1` 设置工具链路径后，从仓库根目录构建。

```powershell
$androidOptions = @(
  "-DQT_HOST_PATH=$env:CHARGESTUDIO_QT_HOST"
  "-DANDROID_SDK_ROOT=$env:ANDROID_HOME"
  "-DANDROID_NDK_ROOT=$env:ANDROID_NDK_HOME"
  "-DCMAKE_FIND_ROOT_PATH=$env:CHARGESTUDIO_ANDROID_DEPS"
  "-DCMAKE_PREFIX_PATH=$env:CHARGESTUDIO_ANDROID_DEPS"
  "-DOPENSSL_ROOT_DIR=$env:CHARGESTUDIO_ANDROID_DEPS"
  "-DZLIB_ROOT=$env:CHARGESTUDIO_ANDROID_DEPS"
  "-DSTUDIO_ANDROID_OPENSSL_DIR=$env:CHARGESTUDIO_ANDROID_DEPS/tls"
  "-DOTA_PUBLIC_KEY_FILE=$PWD/.local/ejc/ota-public.pem"
  "-DANDROID_ABI=arm64-v8a"
  "-DCMAKE_BUILD_TYPE=Debug"
)
& "$env:CHARGESTUDIO_QT_ANDROID/bin/qt-cmake.bat" -S native -B build/chargestudio-android-full -G Ninja @androidOptions
cmake --build build/chargestudio-android-full --target apk
```

Vina 调试 APK 位于 `build/chargestudio-android-full/android-build/ChargeStudio.apk`。设置页可启用演示模式，或导入离线归档目录。Android 记录默认保存在应用目录，通过系统文件选择器导出 CSV。正式分发使用正式 OTA 签名公钥。

## .otazip 签名与安装

离线识别版本时，从 EJC「选择已归档版本生成 .otazip → 导出归档指纹目录」下载 `archive-catalog.json`，放到上位机 EXE 旁并重新启动。已推送且拥有完整指纹的内部归档可直接供 QA、DAP 识别，签名、验收或上线前即可导出。也可将已上线的 `catalog.json` 以同一文件名放到 EXE 旁。在线与离线条目合并后，只有目标、APP 和活动素材指纹唯一匹配同一版本和标签时才显示发布 SemVer。在设备信息中点「读取在用素材指纹」可查看实板素材 SHA-256，用于 EJC 新包验收。在线升级按钮仅展示从 HTTPS 目录加载的候选包。

1. 在待发布提交上执行 Keil Rebuild。在 EJC 的 BSKJ/TD009-OTA 项目上传 APP HEX 或 BIN，选择对应的 Keil 目标，可同时上传配套素材 BIN。填写本次交付物的发行版本 `release_version`（SemVer，如 `1.2.0-rc.1`）和摘要。默认标签为 `客户/项目[/OTA目标]/v发行版本`，例如 `BSKJ/TD009-OTA/TD_009_F071_APP/v1.2.0-rc.1`。预检时核对完整标签、硬件目标、APP 和配套素材，随后确认归档。
2. 在已推送归档中选择版本和组件，点击「生成签名 OTAZIP」。生成的文件包含 manifest.json、app.bin、可选 assets.bin、ticket.bin 及 P-256 签名 ticket.sig。该格式提供来源认证与完整性，包内组件为明文。升级人员无需密码。
3. 在 ChargeStudio「固件升级」选择 .otazip，或从在线固件目录下载并校验。上位机用构建时固定的公钥验证签名、清单和所有组件的摘要，匹配产品、端口、分辨率及 Boot 目标和最低版本后才能安装。
4. 轻量 APP 使用 schema 2 签名清单、`OTAZIP02` 票据及产品 Boot v0.06 或以上。上位机验签后用 `0xAD` 发送签名目标、最低 Boot、安装序号、APP 长度、CRC32 和 SHA-256。Boot 核对硬件与镜像。历史 schema 1 包沿用原先的 APP 产品描述及各自的验签要求。

schema 2 组合包按以下顺序决定 USB 传输量。

1. 用 `0x2A` 读取当前素材 SHA-256 和长度。与票据相符时，用 `0x28` 确认并绑定到本次 APP。旧 APP 或未登记的工厂槽若有 `0x27/ASET1` 能力，设备也可通过 `0x28` 按已签名长度实读素材并核对 SHA-256。当前槽确认成功后仅传 APP。手选的仅 MCU 包也要求当前槽实测匹配。
2. 若当前槽未通过，先以无参数 `0x2C` 查询能力。仅在设备返回 `ALT1` 后对备用槽发 `0x2B`。命令携带 Boot 目标、布局、素材长度、目标 APP 长度及 CRC32、素材 SHA-256 和安装序号。只有设备校验实际 Flash、保存绑定，并回报相反的物理槽号，才跳过素材写入。
3. 两个槽均未确认时传组合包的完整素材。支持 `ALT1` 的 APP 用 `0x2D` 接受安装序号和素材 SHA-256；老 APP 使用 `0x21`。后续均按 `0x22/0x23` 完成数据传输和确认。
4. 重启后核对安装序号、运行 APP SHA-256、活动槽号、实读素材 SHA-256 和长度。成功提示列出实际 APP、素材发送字节数，以及复用的物理槽。USB 传输量与磁盘上的签名包大小可不同。

源码 Git hash 对应构建提交。归档的 `sha256sum.txt` 可核验原始 HEX 和素材 BIN；包清单中 `app.bin` 的 SHA-256 对应实际写入 Flash 的镜像，可与运行 APP 回报值比较。下载和实板验收用整包 SHA-256 定位具体签名文件。

## 在线固件目录

设备连接后，ChargeStudio 用目标、运行 APP SHA-256（`0x25`）、活动素材 SHA-256 和长度（`0x2A`）查找 HTTPS 发布目录。相同组合唯一对应一个发行版本及归档 tag 时显示 SemVer。同一归档的 MCU-only 与组合包可以共同匹配。目录未加载、素材无法读取、没有匹配项或多个归档使用同一组合时显示「发布版本未知」。直接 DAP 烧录后也按这套规则识别。

正式在线目录只提示比已识别发行版本更高的兼容 SemVer。预发布标识按 SemVer 顺序比较，构建元数据不影响优先级。当前版本未知时，列表提示手动选择兼容包。验收目录允许重复安装，本地文件保留手动选择。安装序号用于 Boot 事务。历史包继续使用原有设备版本判断。下载时核验整包长度和 SHA-256，并将目录的发行版本、tag 和两个组件标识与已签名包逐项核对。

构建本机 EJC 验收版时指定 `-DOTA_PUBLIC_KEY_FILE=<P-256 公钥 PEM>` 和 `-DOTA_LOOPBACK_CA_FILE=<测试 CA PEM>`。正式分发应固定正式发布公钥。

合作开发的完整构建、打包、验收与发布步骤见 [TD009 OTA 打包与发布手册](../docs/ota-release-guide.html)。

本地 HTTPS 回归测试会用临时 CA 和测试服务器执行，不修改系统信任库：

```powershell
python native/verify_online.py build/chargestudio/ota_native_test.exe
python native/verify_archive_bundle.py
```

## 实板签名包验收

仅连接待测板，保留其 Boot、APP、设置及出厂素材的恢复备份。在配置了本次签名公钥的 QA 构建目录中，先运行 `ota_native_test.exe signed-package <文件.otazip>` 和 `simulate-internal <文件.otazip>`。两项都在离线运行。`probe` 只读显示唯一 HID 的模式、路径与序列号。

在 APP 模式下，运行 `ota_native_test.exe inspect-usb-assets --single-device serial:<APP序列号>` 可只读核对运行 APP SHA-256、活动素材 SHA-256 和长度。输出中的 `read_ms` 为实际素材核验耗时。TD009 在核验 3,607,079 字节时实测约 51 秒。

要针对一个签名归档验证已安装的实板，可运行 `ota_native_test.exe verify-usb <文件.otazip> --single-device serial:<APP序列号> --slot <预期物理槽0或1>`。该命令与安装后的确认逻辑共用代码，只读查询 `0x02` 与 `0x20`，核对两个安装序号、Boot 状态 IDLE、启动次数 0 和机型，再核对物理槽及 APP、素材的 SHA-256 和素材长度。两条状态回复可跨越多个 HID 报告。

确认 APP 和 Boot 两种模式的身份后，通过 `ota_native_test.exe install-usb <文件.otazip> --single-device serial:<APP序列号> serial:<Boot序列号>` 执行真实安装。选择符也支持 `path:<完整HID路径>`。命令在验签通过后检查设备，每次重连均确认只有一个匹配设备，并核对选择符和已经观察到的路径。先验收组合包，再使用同一归档的 MCU-only 包复测素材复用。发生身份不符或重启校验失败时，保留输出并核对板况。重新接入已确认的实板后再决定重试或从备份恢复。

## 功能及边界

- 固件升级只读取签名的 .otazip 文件，沿用 Boot 的暂存、校验、安装及重启确认流程。
- 工作台沿用 Python 版的菜单、设备侧栏、仪表卡和页面布局。
- 数据记录支持 3C1A 实时报文、端口选择、60 秒及 180 秒曲线、暂停、CSV 导出、自动停止条件与演示数据。
- 图片页按设备分辨率提供填充、补边、拖动、缩放、RGB565 预览和 WPG V0 exact 导出，以及受支持机型的背景写入和删除。

## 运行日志

从「帮助 → 打开日志目录」或「设置与更新」可以打开日志。Windows 下各版本使用自己的日志目录。
Vina 版的日志路径为 `%LOCALAPPDATA%/Vina/ChargeStudio/logs/runtime.log`，百石科技版为
`%LOCALAPPDATA%/BSKJ/BSKJCharger/logs/runtime.log`。日志以 UTC 时间记录启动、USB 枚举、升级阶段及结果、打包结果和 CSV 记录事件。
单个日志达到约 1 MiB 后轮转，并保留一份上一轮日志。日志不保存包密码、固件内容、文件路径或 USB 序列号。

## MCP 接入

`ChargeStudioMcp.exe` 是独立本地 stdio 服务，支持 MCP 2026-07-28 和 2025-11-25 初始化协议族。便携目录包含这个进程，
支持 `device_status`（枚举 APP/Boot 模式设备）和 `read_runtime_log`（读取最近 1–100 条事件）。
它没有网络监听端口，工具调用只读取本机诊断信息。

在支持 `mcpServers` 配置的客户端中添加以下配置，并将路径改为实际 EXE 路径。

```json
{
  "mcpServers": {
    "chargestudio": {
      "command": "D:/01_Projects/02_pilot/OTA/02_STUDIO/ChargeStudio/dist/chargestudio/ChargeStudioMcp.exe",
      "args": []
    }
  }
}
```

启动一次上位机生成运行日志后，可运行 `python native/verify_mcp.py build/chargestudio/ChargeStudioMcp.exe` 验证 stdio 接入。

旧包兼容性回归使用冻结的 Python 样本工具。安装 `archive/python/source/requirements-packager.txt` 后运行：

```powershell
python native/interop.py build/chargestudio/ota_native_test.exe
```

也可以在命令末尾传入已知版本为 v0.06 的 APP BIN。实际硬件可用测试工具做只读枚举和打开验证：

```powershell
build/chargestudio/ota_native_test.exe probe
```

从仓根运行 `build/chargestudio/ChargeStudio.exe --demo --capture-ui build/chargestudio/parity/demo` 可以导出演示模式页面截图。把 `--demo` 改为 `--real` 可以截图当前 USB 设备的页面。
