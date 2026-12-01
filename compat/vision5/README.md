# Vision 5 兼容入口

同一仓库生成两个鸿蒙 HAP。手机使用根目录的 Stage 工程和 ArkUI，Vision 5 使用 HarmonyOS API 8 的 Java FA。两者共用 `entry/src/main/cpp` 中的 AirPlay 接收、设备广播和在线显示协商。窗口、硬件解码、音频输出和遥控器焦点由对应系统的适配代码负责。

两端都有自动、流畅优先、本机屏幕和按解码能力筛选的 720p、1080p、1440p、4K 目标。电视默认自动选择最高候选尺寸。流畅优先会结合屏幕刷新率和解码能力，在 1080p 像素量以内优先选 60 fps。当前投屏需要更改帧率配置时，可以等到断开，也可手动重连。选择本机屏幕时使用系统显示区域的尺寸。电视设置中的「目标」是所选尺寸，「本次已请求」是接收器向发送端请求的尺寸。要核对实际画面大小，看控制面板的「实际接收」或诊断页的 H.264 尺寸。遥控器确认键可唤回面板，调整投屏声音、等比适配或铺满裁剪。

电视启动接收后，可在空闲时确认清除已配对的发送设备。首次连接输码模式下，原先已配对的设备下次需要重新输码。

电视使用鸿蒙 Java `Codec` 解码 H.264。原生接收器在连接本机 Java 服务时启用 `TCP_NODELAY`，让独立写入的包头和小视频帧及时到达解码端。初始化时优先请求低延迟解码，固件拒绝此配置时，会用同一帧和普通配置重新启动解码器。收起控制面板时，接收器将帧直接绘制到鸿蒙 `SurfaceProvider` 的原生图层。展开面板或固件没有可用图层时，使用 `PixelMap` 显示。支持 60 Hz 的显示器和硬件解码器可以在 1080p 以内协商最高 60 fps，较高分辨率保留 30 fps 上限。实际发送帧率由发送端决定。

投屏声音由 `AudioRenderer` 输出，静音可在当前连接中切换。诊断可导出到电视下载目录，系统没有提供下载服务时，页面会给出实际保存路径。

## 构建

仓库中的 `fa/` 是 Vision 5 的 HarmonyOS API 8 FA 工程模板，包名为 `com.miaoweiwei.flowcast`。在 macOS 上准备 Node.js 18（含 npm）、JDK 21、Python 3.8+、Make 和 Perl。将 Node.js 目录加入 `PATH` 并设置 `JAVA_HOME`。SDK 分为两个目录：

- `TV_SDK_ROOT` 包含 `openharmony/8/js`、`openharmony/8/toolchains` 和 `hmscore/3.0.0_8/toolchains`，用于编译和打包 FA。
- `LEGACY_NATIVE_SDK` 指向华为 HarmonyOS Native SDK 3.0.0.5（API 7）中包含 `llvm` 和 `sysroot` 的目录，用于交叉编译适配电视运行环境的 arm64 原生库。

Linux x86_64 也可使用这套工程。本次构建组合是 Node.js 18.20.1、JDK 21、华为 API 7 Native、华为 API 8 toolchains 3.1.1.4 和 OpenHarmony API 8 JS/toolchains 3.1.13.6。若下载的 JS SDK 缺少依赖，需按锁文件准备 `js/build-tools/ace-loader`（含 devDependencies）及其 `bin/ark/build` 子目录，再运行下方的离线构建。旧版 webpack 在 Node 18 上需要 `--openssl-legacy-provider`。[OpenHarmony 发布说明](https://github.com/openharmony/docs/blob/master/en/release-notes/OpenHarmony-v3.1.7-release.md)

在仓库根目录执行以下命令。脚本从模板创建临时工程，用锁定的 Hvigor 2.4.2 构建。打包时会读取整个 HAP 检查 ZIP 条目完整性，核对 API 8 电视入口清单和 `classes.dex` 中的 `MainAbility`，并逐字节比对两份 arm64 原生库与本次编译结果。默认产物是 `compat/vision5/build/FlowCast-Vision5-unsigned.hap`。

```sh
export NODE_OPTIONS="${NODE_OPTIONS:+$NODE_OPTIONS }--openssl-legacy-provider"
python3 compat/vision5/build_tv.py \
  --sdk-root "$TV_SDK_ROOT" \
  --native-sdk "$LEGACY_NATIVE_SDK"
```

首次构建会下载 npm 锁文件列出的依赖，以及经过 SHA-256 校验的 OpenSSL、FDK-AAC 和 FFmpeg 源码。后续可加 `--offline` 从 npm 缓存及 `.deps/vision5/cache` 中的源码归档重建。使用 `--deps-dir` 可指定原生依赖缓存目录，使用 `--openssl` 可复用已为 API 7 编译的 OpenSSL 静态库。

### 真机调试签名

在上面的命令中加 `--project "$FA_PROJECT"`，指定一个尚不存在的本机目录以保留完整工程。在其 `build-profile.json5` 中配置与电视和包名匹配的 AppGallery Connect 签名及调试 Profile，随后执行以下命令。已有的私有 FA 工程也可以沿用这组命令：

```sh
python3 compat/vision5/build_native.py \
  --native-sdk "$LEGACY_NATIVE_SDK" \
  --openssl "$LEGACY_OPENSSL" \
  --deps-dir .deps/vision5 \
  --out-dir "$FA_PROJECT/entry/libs/arm64-v8a"
python3 compat/vision5/build_hap.py "$FA_PROJECT"
```

新生成的工程已经编译了原生库，可以直接运行第二条命令。脚本默认使用 `PATH` 中的 `node`，在构建期间为该工程的 Hvigor 替换 FA 页面和窗口模板，结束后还原。若 Hvigor 报告构建失败、未生成新 HAP 或新 HAP 校验失败，脚本会以非零状态退出，并还原上一次的 HAP。

仅生成未签名 HAP 时，脚本也可以构建成功。真机安装前，确认本轮生成了 `$FA_PROJECT/entry/build/default/outputs/default/entry-default-signed.hap`，并使用调试 Profile 覆盖的电视。请将含有签名的工程保存在本机私有目录。手机 Stage HAP 使用 DevEco Studio 的签名配置另行构建。

## 设备名

Vision 5 从 FA 宿主的系统设置中依次读取用户自定义名称、设备显示名称和电视默认名称。手机在用户允许“附近设备”权限后，通过鸿蒙分布式设备管理读取“关于本机”中的设备名称。未授权时仍可用系统提供的通用名称投屏。两端在等待连接时更新广播名称，正在投屏时等发送端断开后更新。

同名的接收器已在局域网广播时，新接收器依次尝试 `(2)`、`(3)` 等编号。服务记录指向带本机安装标识的独立主机名。
