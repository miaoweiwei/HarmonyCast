# Vision 5 兼容入口

同一仓库生成两个鸿蒙 HAP。手机使用根目录的 Stage 工程和 ArkUI，Vision 5 使用 HarmonyOS API 8 的 Java FA。两者共用 `entry/src/main/cpp` 中的 AirPlay 接收、设备广播和在线显示协商。窗口、硬件解码、音频输出和遥控器焦点由对应系统的适配代码负责。

两端都有自动、本机屏幕和按解码能力筛选的 720p、1080p、1440p、4K 目标，投屏声音、等比适配、铺满裁剪、面板隐藏、原生协商和重连应用。电视可用遥控器确认键唤回面板。新安装默认选择自动，向 Mac 提供设备可以接收的最高候选尺寸。选择本机屏幕时使用系统显示区域的尺寸。macOS 会根据握手描述生成桌面缩放档位。设置中区分本机屏幕、请求目标与解码输出。

电视使用鸿蒙 Java `Codec` 解码 H.264。原生接收器在连接本机 Java 服务时启用 `TCP_NODELAY`，让独立写入的包头和小视频帧及时到达解码端。初始化时优先请求低延迟解码，固件拒绝此配置时，会用同一帧和普通配置重新启动解码器。收起控制面板时，接收器将帧直接绘制到鸿蒙 `SurfaceProvider` 的原生图层。展开面板或固件没有可用图层时，使用 `PixelMap` 显示。支持 60 Hz 的显示器和硬件解码器可以在 1080p 以内协商最高 60 fps，较高分辨率保留 30 fps 上限。实际发送帧率由发送端决定。

投屏声音由 `AudioRenderer` 输出，静音可在当前连接中切换。诊断可导出到电视下载目录，系统没有提供下载服务时，页面会给出实际保存路径。

## 构建

准备独立的 HarmonyOS API 8 FA 调试工程，包名为 `com.miaoweiwei.flowcast`，Ability 名为 `.MainAbility`，设备类型为 `tv`，声明 `ohos.permission.INTERNET`。在工程中配置与电视匹配的 AppGallery Connect 签名和调试 Profile，使用项目私有的 Hvigor 2.4.2 与对应 JS/Java FA 模板。构建脚本只在打包期间替换该工程的页面模板与兼容窗口主题，结束时恢复原文件。

在华为 HarmonyOS Native SDK 3.0.0.5（API 7）中交叉编译 OpenSSL 3.4.4 静态库。使用以下命令编译原生库并生成 HAP。音频依赖的版本和校验值随仓库固定，重复构建复用本机缓存。

```sh
python3 compat/vision5/build_native.py \
  --native-sdk "$LEGACY_NATIVE_SDK" \
  --openssl "$LEGACY_OPENSSL" \
  --out-dir "$FA_PROJECT/entry/libs/arm64-v8a"
python3 compat/vision5/build_hap.py "$FA_PROJECT" --node "$NODE_HOME/bin/node"
```

在此 FA 工程的 `entry/build/default/outputs/default/` 中取签名的 HAP。手机 Stage HAP 使用 DevEco Studio 的签名配置另行构建。调试包的设备范围由各自 Profile 决定。

## 设备名

Vision 5 从 FA 宿主的系统设置中依次读取用户自定义名称、设备显示名称和电视默认名称。手机在用户允许“附近设备”权限后，通过鸿蒙分布式设备管理读取“关于本机”中的设备名称。未授权时仍可用系统提供的通用名称投屏。两端在等待连接时更新广播名称，正在投屏时等发送端断开后更新。

同名的接收器已在局域网广播时，新接收器依次尝试 `(2)`、`(3)` 等编号。服务记录指向带本机安装标识的独立主机名。
