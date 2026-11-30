# Mac 演示版构建与交付

本包包含演示版源码与 Mac 构建脚本。构建产物默认进入演示模式。

构建人员在 Mac 上安装 Xcode Command Line Tools 和 Homebrew，在本目录运行 bash build.command。脚本运行 CTest、打包和签名完整性检查，并输出 BSKJCharger-Mac-Demo-<架构>.zip。

交付前，在与接收方芯片架构一致的 Mac 上解压产物 ZIP，双击 BSKJCharger.app，确认演示仪表和曲线正常。arm64 对应 Apple 芯片，x86_64 对应 Intel。跨机发送前验证签名和 Gatekeeper，正式分发可使用 Developer ID 签名和公证。接收方只需产物 ZIP。

当前已检查脚本语法。Mac 编译、打包以及接收机启动待验证。
