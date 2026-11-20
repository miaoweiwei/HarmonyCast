/*
 * HarmonyCast - AirPlay receiver for HarmonyOS
 * GPLv3: the AirPlay protocol core is UxPlay (https://github.com/FDH2/UxPlay).
 */

import { BusinessError, deviceInfo } from "@kit.BasicServicesKit";
import { hilog } from "@kit.PerformanceAnalysisKit";
import { display, window } from "@kit.ArkUI";
import { VideoViewport } from "../components/VideoViewport";
import { preferences } from "@kit.ArkData";
import libentry from "libentry.so";
import { picker, fileIo } from "@kit.CoreFileKit";
import { diagnostics } from "../services/Diagnostics";
import { receiverRuntime } from "../services/ReceiverRuntime";

const TAG: string = "HarmonyCast";
const DOMAIN: number = 0x0001;
const PREF_NAME: string = "harmonycast_settings";

interface Size {
  w: number;
  h: number;
}

interface ResChoice {
  label: string;
  value: string;
}

const RES_CHOICES: ResChoice[] = [
  { label: "本机屏幕", value: "auto" },
  { label: "1080p", value: "1080p" },
  { label: "1440p", value: "1440p" },
  { label: "4K", value: "4k" }
];

@Entry
@Component
struct Index {
  @State receiverState: string = "STOPPED";
  @State statusText: string = "就绪";
  @State serviceName: string = "";
  @State frameCount: number = 0;
  @State decodedCount: number = 0;
  @State lastWidth: number = 0;
  @State lastHeight: number = 0;
  @State clientName: string = "";
  @State connCount: number = 0;
  @State @Watch("onUiVisibilityChanged") uiVisible: boolean = true;
  @State fillScreen: boolean = false;
  @State landscapeLocked: boolean = false;
  @State settingsVisible: boolean = false;
  @State diagnosticsVisible: boolean = false;
  @State diagnosticSummary: string = "等待采样";
  @State diagnosticEvents: string[] = [];
  @State exporting: boolean = false;
  private initialized: boolean = false;
  /* Fallback aspect before the first decoded frame. Actual stream dimensions
   * take priority; rotating the window never changes the advertised session. */
  @State surfaceAspect: number = 16 / 9;
  @State audioEnabled: boolean = true;
  @State resMode: string = "auto";
  @State deviceSizeText: string = "";
  @State requestedWidth: number = 0;
  @State requestedHeight: number = 0;
  @State offeredWidth: number = 0;
  @State offeredHeight: number = 0;
  @State nativeReady: boolean = false;
  @State nativeBusy: boolean = false;
  @State nativeMessage: string = "";
  private lastNativeCompletedId: number = 0;
  private canRotate: boolean = deviceInfo.deviceType === "phone" || deviceInfo.deviceType === "tablet";
  private timer: number = -1;
  private pref: preferences.Preferences | null = null;
  private xComponentController: XComponentController = new XComponentController();

  aboutToAppear(): void {
    hilog.info(DOMAIN, TAG, "Index aboutToAppear");
    this.registerCallbacks();
    this.refreshDeviceSize();
  }

  onPageShow(): void {
    hilog.info(DOMAIN, TAG, "onPageShow");
    if (!this.initialized) {
      this.initialized = true;
      this.initAndStart();
    } else {
      this.startStatsTimer();
    }
  }

  onBackPress(): boolean {
    if (!this.uiVisible) {
      this.uiVisible = true;
      return true;
    }
    if (this.diagnosticsVisible) {
      this.diagnosticsVisible = false;
      return true;
    }
    if (this.landscapeLocked) {
      this.toggleLandscape();
      return true;
    }
    return false;
  }

  aboutToDisappear(): void {
    if (this.timer >= 0) {
      clearInterval(this.timer);
      this.timer = -1;
    }
  }

  private async initAndStart(): Promise<void> {
    await this.loadPrefs();
    this.refreshDeviceSize();
    this.startReceiver();
  }

  private onUiVisibilityChanged(): void {
    if (!this.canRotate) {
      return;
    }
    const context = this.getUIContext().getHostContext();
    if (!context) {
      return;
    }
    window.getLastWindow(context).then((win: window.Window) => {
      return win.setWindowSystemBarEnable(this.uiVisible ? ['status', 'navigation'] : []);
    }).catch((e: BusinessError) => {
      hilog.warn(DOMAIN, TAG, "system bars: %{public}s", e.message);
    });
  }

  private async toggleLandscape(): Promise<void> {
    try {
      const context = this.getUIContext().getHostContext();
      if (!context || !this.canRotate) {
        return;
      }
      const win: window.Window = await window.getLastWindow(context);
      const lock: boolean = !this.landscapeLocked;
      await win.setPreferredOrientation(lock ? window.Orientation.LANDSCAPE :
        window.Orientation.AUTO_ROTATION_RESTRICTED);
      this.landscapeLocked = lock;
    } catch (e) {
      const err = e as BusinessError;
      this.pushLog("屏幕方向设置失败: " + err.message);
    }
  }

  private refreshDeviceSize(): void {
    try {
      const d: display.Display = display.getDefaultDisplaySync();
      this.deviceSizeText = d.width > 0 && d.height > 0 ? d.width + " x " + d.height : "未知";
    } catch (e) {
      this.deviceSizeText = "未知";
    }
  }

  private async loadPrefs(): Promise<void> {
    try {
      this.pref = await preferences.getPreferences(getContext(this), PREF_NAME);
      this.audioEnabled = await this.pref.get("audioEnabled", true) as boolean;
      this.resMode = await this.pref.get("resMode", "auto") as string;
      const initial: Size = this.targetSize();
      this.surfaceAspect = initial.w / initial.h;
    } catch (e) {
      const err = e as BusinessError;
      hilog.warn(DOMAIN, TAG, "loadPrefs failed: " + err.message);
    }
  }

  private async savePrefs(): Promise<void> {
    if (this.pref === null) {
      return;
    }
    try {
      await this.pref.put("audioEnabled", this.audioEnabled);
      await this.pref.put("resMode", this.resMode);
      await this.pref.flush();
    } catch (e) {
      const err = e as BusinessError;
      hilog.warn(DOMAIN, TAG, "savePrefs failed: " + err.message);
    }
  }

  private pushLog(line: string): void {
    diagnostics.event(line);
  }

  private registerCallbacks(): void {
    libentry.setCallbacks({
      onVideoInfo: (info: libentry.VideoInfo) => {
        if (info.width > 0 && info.height > 0) {
          this.surfaceAspect = info.width / info.height;
        }
        this.pushLog("发送端显示尺寸 " + info.width + "x" + info.height + (info.isH265 === 1 ? " HEVC" : " H.264"));
      },
      onAudioFormat: (fmt: libentry.AudioFormat) => {
        this.pushLog("audio ct=" + fmt.ct + " " + fmt.sampleRate + "Hz x" + fmt.channels);
      },
      onConnCount: (count: number) => {
        this.connCount = count;
        if (count > 0) {
          this.uiVisible = false;
        }
        if (count === 0) {
          receiverRuntime.lifecycle.setActive(false);
          this.clientName = "";
          this.lastWidth = 0;
          this.lastHeight = 0;
          this.offeredWidth = 0;
          this.offeredHeight = 0;
          this.statusText = "等待连接";
          this.uiVisible = true;
        }
      },
      onClient: (name: string, model: string, deviceId: string) => {
        this.clientName = name.length > 0 ? name : model;
        this.statusText = "已连接: " + this.clientName;
        this.pushLog("client " + name + " / " + model + " / " + deviceId);
      },
      onMirrorRunning: (running: boolean) => {
        receiverRuntime.lifecycle.setActive(running);
        this.statusText = running ? "正在投屏" : "已停止投屏";
        this.uiVisible = !running;
      },
      onLog: (level: number, msg: string) => {
        this.pushLog(msg);
      }
    });
  }

  /* Requested dimensions for the next /info handshake. The sender chooses the
   * actual stream; local viewport fitting always uses the incoming dimensions. */
  private targetSize(): Size {
    if (this.resMode === "1080p") {
      return { w: 1920, h: 1080 };
    }
    if (this.resMode === "1440p") {
      return { w: 2560, h: 1440 };
    }
    if (this.resMode === "4k") {
      return { w: 3840, h: 2160 };
    }
    try {
      const d: display.Display = display.getDefaultDisplaySync();
      if (d.width > 0 && d.height > 0) {
        return { w: d.width, h: d.height };
      }
      return { w: 1920, h: 1080 };
    } catch (e) {
      return { w: 1920, h: 1080 };
    }
  }

  private startReceiver(): void {
    hilog.info(0x0001, "HarmonyCast", "startReceiver clicked");
    /* Pin the advertised mode for this session. Viewport changes are local only;
     * XComponent stays mounted and onLoad rebinds if ArkUI replaces its surface. */
    const advertised: Size = this.targetSize();
    this.requestedWidth = advertised.w;
    this.requestedHeight = advertised.h;
    this.offeredWidth = 0;
    this.offeredHeight = 0;
    this.surfaceAspect = advertised.w / advertised.h;
    try {
      const surfIdStr: string = this.xComponentController.getXComponentSurfaceId();
      const surfaceIdNum: number = Number(surfIdStr);
      const rc: number = libentry.setSurface(surfaceIdNum);
      this.pushLog("setSurface(" + surfaceIdNum + ") = " + rc);
    } catch (e) {
      const err = e as BusinessError;
      this.pushLog("setSurface failed: " + err.message);
    }
    const size: Size = advertised;
    hilog.info(0x0001, "HarmonyCast", "calling libentry.start");
    const rc: number = libentry.start({
      name: "HarmonyCast",
      width: size.w,
      height: size.h,
      refreshRate: 60,
      maxFps: 60,
      h265: 1,
      audioEnabled: this.audioEnabled ? 1 : 0,
      logLevel: 2
    });
    hilog.info(0x0001, "HarmonyCast", "libentry.start returned " + rc);
    if (rc === 0) {
      this.receiverState = "RUNNING";
      this.statusText = "等待连接";
      this.serviceName = libentry.getServiceName();
      this.pushLog("started " + size.w + "x" + size.h + " audio=" + (this.audioEnabled ? "on" : "off"));
      this.startStatsTimer();
    } else {
      this.statusText = "启动失败, code=" + rc;
      this.pushLog("start failed code=" + rc);
    }
  }

  private stopReceiver(): void {
    receiverRuntime.lifecycle.setActive(false);
    libentry.stop();
    diagnostics.sample(libentry.getStats(), Date.now());
    diagnostics.lastDisconnect = "用户停止接收";
    this.receiverState = "STOPPED";
    this.statusText = "已停止";
    this.clientName = "";
    this.connCount = 0;
    this.lastWidth = 0;
    this.lastHeight = 0;
    this.offeredWidth = 0;
    this.offeredHeight = 0;
    this.nativeReady = false;
    this.nativeBusy = false;
    this.nativeMessage = "";
    this.lastNativeCompletedId = 0;
    this.pushLog("用户停止接收");
  }

  private selectResolution(mode: string): void {
    if (mode === this.resMode || this.nativeBusy) {
      return;
    }
    const previous: string = this.resMode;
    this.resMode = mode;
    const size: Size = this.targetSize();
    if (!libentry.setDisplaySize(size.w, size.h)) {
      this.resMode = previous;
      this.pushLog("分辨率保存失败，请重试");
      return;
    }
    this.requestedWidth = size.w;
    this.requestedHeight = size.h;
    this.savePrefs();
    if (this.nativeReady && this.connCount > 0 && this.lastWidth > 0) {
      this.negotiateResolution();
    } else {
      this.pushLog("目标已保存 " + size.w + "x" + size.h + "，下次连接生效");
    }
  }

  private negotiateResolution(): void {
    if (this.nativeBusy || !this.nativeReady || this.connCount === 0 || this.lastWidth <= 0) return;
    const result: number = libentry.requestDisplayUpdate(this.requestedWidth, this.requestedHeight);
    if (result === 0) {
      this.nativeBusy = true;
      this.nativeMessage = "";
      this.pushLog("正在原生协商 " + this.requestedWidth + "x" + this.requestedHeight);
    } else {
      this.nativeMessage = "即时协商暂不可用，目标已保存；当前画面不主动断开。";
      this.pushLog("原生协商未排队，code=" + result);
    }
  }

  private negotiationText(): string {
    if (this.nativeBusy) return "正在请求 Mac 调整分辨率…";
    if (this.connCount === 0) return "目标已保存，连接时请求生效。";
    if (!this.nativeReady) return "当前连接暂未提供即时协商通道。目标留给下次连接，也可选择重连应用。";
    if (this.nativeMessage.length > 0) return this.nativeMessage;
    return "支持原生即时协商；选择分辨率后请求 Mac 调整，画面可能短暂重排。";
  }

  private applyResolutionNow(): void {
    if (this.receiverState !== "RUNNING" || this.connCount === 0 || this.nativeBusy) {
      return;
    }
    this.getUIContext().getPromptAction().showDialog({
      title: "断开并应用分辨率？",
      message: "目标 " + this.requestedWidth + " x " + this.requestedHeight +
        "。当前投屏将断开，请在 Mac 上重新选择 HarmonyCast。实际接收尺寸由发送端协商决定。",
      buttons: [{ text: "取消", color: "#999999" }, { text: "断开并应用", color: "#2F6FED" }]
    }).then((result) => {
      if (result.index === 1 && this.receiverState === "RUNNING" && this.connCount > 0) {
        this.stopReceiver();
        this.startReceiver();
      }
    }).catch((e: BusinessError) => {
      this.pushLog("无法显示确认框: " + e.message);
    });
  }

  private startStatsTimer(): void {
    if (this.timer >= 0) {
      clearInterval(this.timer);
    }
    this.timer = setInterval(() => {
      const stats: libentry.CastStats = libentry.getStats();
      diagnostics.sample(stats, Date.now());
      this.diagnosticSummary = diagnostics.describe(receiverRuntime.lifecycle.state);
      this.diagnosticEvents = diagnostics.events.slice().reverse();
      this.requestedWidth = stats.requestedWidth;
      this.requestedHeight = stats.requestedHeight;
      this.offeredWidth = stats.offeredWidth;
      this.offeredHeight = stats.offeredHeight;
      this.nativeReady = stats.nativeReady;
      this.nativeBusy = stats.nativeBusy;
      if (stats.nativeCompletedId !== this.lastNativeCompletedId) {
        this.lastNativeCompletedId = stats.nativeCompletedId;
        if (stats.nativeCompletedId > 0) {
          this.nativeMessage = stats.nativeStatus === 200 ?
            "Mac 已响应；实际尺寸以接收码流为准。" : "即时协商未完成，目标仍已保存；可稍后重试。";
          this.pushLog(this.nativeMessage);
          hilog.info(DOMAIN, TAG, "native display reply session=" + stats.nativeSession +
            " id=" + stats.nativeCompletedId + " status=" + stats.nativeStatus +
            " target=" + stats.nativeRequestedWidth + "x" + stats.nativeRequestedHeight);
        } else {
          this.nativeMessage = "";
        }
      }
      this.frameCount = stats.videoFrames;
      this.decodedCount = stats.decodedFrames;
      this.lastWidth = stats.width;
      this.lastHeight = stats.height;
    }, 500);
  }

  private async exportDiagnostics(): Promise<void> {
    if (this.exporting) return;
    this.exporting = true;
    const snapshot = diagnostics.exportReport(receiverRuntime.lifecycle.state, deviceInfo.sdkApiVersion);
    try {
      const context = this.getUIContext().getHostContext();
      if (context === undefined) throw new Error("窗口上下文尚未就绪");
      const view = new picker.DocumentViewPicker(context);
      const uris = await view.save({ newFileNames: ["HarmonyCast-diagnostics-" + Date.now() + ".json"],
        fileSuffixChoices: ["JSON|.json"] });
      if (uris.length === 0) { this.pushLog("诊断导出已取消"); return; }
      const file = await fileIo.open(uris[0], fileIo.OpenMode.READ_WRITE | fileIo.OpenMode.CREATE | fileIo.OpenMode.TRUNC);
      try { await fileIo.write(file.fd, snapshot); } finally { await fileIo.close(file); }
      this.pushLog("诊断报告已导出");
      this.getUIContext().getPromptAction().showToast({ message: "诊断报告已导出" });
    } catch (e) {
      const err = e as BusinessError;
      this.pushLog("诊断导出失败 code=" + err.code);
      this.getUIContext().getPromptAction().showToast({ message: "导出未完成 code=" + err.code });
    } finally { this.exporting = false; }
  }

  @Builder
  diagnosticsPanel() {
    Column({ space: 12 }) {
      Text("连接诊断").fontSize(20).fontColor(Color.White)
      Text(this.diagnosticSummary).fontSize(13).fontColor("#DDDDDD").width("100%")
      Text("前台投屏自动保持亮屏；停止后恢复窗口原设置。后台任务受系统管理，以此页实际状态为准。")
        .fontSize(12).fontColor("#AAAAAA").width("100%")
      Flex({ wrap: FlexWrap.Wrap }) {
        Button(this.exporting ? "正在导出" : "导出脱敏诊断")
          .enabled(!this.exporting).onClick(() => this.exportDiagnostics())
          .margin({ right: 8, bottom: 8 })
        Button("重试会话资源").onClick(() => receiverRuntime.lifecycle.retry())
          .margin({ right: 8, bottom: 8 })
      }
      Text("最近事件（最多80条；不导出设备名称、网络地址或密钥）")
        .fontSize(12).fontColor("#AAAAAA")
      ForEach(this.diagnosticEvents, (line: string) => {
        Text(line).fontSize(11).fontColor("#88CC88").width("100%")
      }, (line: string, index: number) => index.toString() + line)
    }.width("100%").alignItems(HorizontalAlign.Start)
  }

  @Builder
  settingsPanel() {
    Column({ space: 10 }) {
      Row({ space: 12 }) {
        Text("播放投屏声音")
          .fontSize(15)
          .fontColor("#EEEEEE")
        Toggle({ type: ToggleType.Switch, isOn: this.audioEnabled })
          .onChange((isOn: boolean) => {
            if (libentry.setAudioEnabled(isOn)) {
              this.audioEnabled = isOn;
              this.savePrefs();
              this.pushLog(isOn ? "投屏声音已开启" : "本机已静音，投屏连接保持");
            }
          })
        Text(this.audioEnabled ? "开" : "关")
          .fontSize(13)
          .fontColor("#AAAAAA")
      }
      .width("100%")

      Text("关闭仅让本机静音，不会断开投屏。要在 Mac 上听声音，请在 Mac 的声音设置中选择扬声器或耳机。")
        .fontSize(12)
        .fontColor("#AAAAAA")
        .width("100%")

      Flex({ wrap: FlexWrap.Wrap, alignItems: ItemAlign.Center }) {
        Text("投屏分辨率")
          .margin({ right: 8, bottom: 8 })
          .fontSize(15)
          .fontColor("#EEEEEE")
        ForEach(RES_CHOICES, (item: ResChoice) => {
          Button(item.label)
            .margin({ right: 8, bottom: 8 })
            .fontSize(12)
            .height(32)
            .backgroundColor(this.resMode === item.value ? "#2F6FED" : "#33FFFFFF")
            .onClick(() => this.selectResolution(item.value))
            .enabled(!this.nativeBusy)
        }, (item: ResChoice) => item.value)
      }
      .width("100%")

      Text("目标分辨率 " + this.requestedWidth + " x " + this.requestedHeight)
        .fontSize(13)
        .fontColor("#CCCCCC")
      Text(this.offeredWidth > 0 ? "本次已请求 " + this.offeredWidth + " x " + this.offeredHeight :
        "本次已请求：等待 Mac 连接")
        .fontSize(13)
        .fontColor("#CCCCCC")
      Text(this.negotiationText())
        .fontSize(12)
        .fontColor("#AAAAAA")
        .width("100%")
      if (this.connCount > 0) {
        Flex({ wrap: FlexWrap.Wrap }) {
          Button("原生协商（不断开）")
            .fontSize(13)
            .margin({ right: 8, bottom: 8 })
            .enabled(this.nativeReady && !this.nativeBusy && this.lastWidth > 0)
            .onClick(() => this.negotiateResolution())
          Button("重连应用")
            .fontSize(13)
            .backgroundColor("#33FFFFFF")
            .enabled(!this.nativeBusy)
            .onClick(() => this.applyResolutionNow())
        }
      }

      Flex({ wrap: FlexWrap.Wrap }) {
        Button("等比适配")
          .fontSize(13)
          .margin({ right: 8, bottom: 8 })
          .backgroundColor(this.fillScreen ? "#33FFFFFF" : "#2F6FED")
          .onClick(() => { this.fillScreen = false; })
        Button("铺满裁剪")
          .fontSize(13)
          .margin({ right: 8, bottom: 8 })
          .backgroundColor(this.fillScreen ? "#2F6FED" : "#33FFFFFF")
          .onClick(() => { this.fillScreen = true; })
        Button("隐藏面板")
          .fontSize(13)
          .onClick(() => { this.uiVisible = false; })
      }
      .width("100%")
      Text("等比适配保留完整画面；铺满会裁掉边缘。轻触画面显示控制。自动旋转遵循系统旋转开关，也可点横屏观看。")
        .fontSize(12)
        .fontColor("#AAAAAA")
        .width("100%")

      Text("本机屏幕 " + this.deviceSizeText + "。目标也会保存供下次连接使用。超过1080p像素量的目标最高30fps，其余最高60fps；实际帧率由发送端决定。支持即时协商的 Mac 会在选择后调整当前画面；发送端仍可能采用不同的实际尺寸。")
        .fontSize(11)
        .fontColor("#999999")
        .width("100%")
    }
    .padding(12)
    .width("100%")
    .backgroundColor("#33000000")
    .borderRadius(8)
  }

  build() {
    Stack({ alignContent: Alignment.Center }) {
      VideoViewport({
        contentAspect: this.lastWidth > 0 && this.lastHeight > 0 ?
          this.lastWidth / this.lastHeight : this.surfaceAspect,
        fill: this.fillScreen
      }) {
        // Keep this surface mounted through viewport and direction changes.
        XComponent({
          id: "castSurface",
          type: XComponentType.SURFACE,
          controller: this.xComponentController
        })
          .width("100%")
          .height("100%")
          .backgroundColor(Color.Black)
          .onLoad(() => {
            // Rebind if ArkUI recreates the surface during a layout change.
            try {
              const id: string = this.xComponentController.getXComponentSurfaceId();
              if (id.length > 0) {
                libentry.setSurface(Number(id));
              }
            } catch (e) {
              const err = e as BusinessError;
              hilog.warn(DOMAIN, TAG, "onLoad setSurface failed: " + err.message);
            }
          })
      }

      if (this.uiVisible) {
        Scroll() {
          Column({ space: 12 }) {
            Flex({ wrap: FlexWrap.Wrap, alignItems: ItemAlign.Center }) {
              Text("HarmonyCast")
                .margin({ right: 12, bottom: 4 })
                .fontSize(28)
                .fontWeight(FontWeight.Bold)
                .fontColor(Color.White)
              Text(this.statusText)
                .fontSize(16)
                .fontColor(this.receiverState === "RUNNING" ? "#7CFC9A" : "#AAAAAA")
            }
            .width("100%")

            Flex({ wrap: FlexWrap.Wrap }) {
              Button("启动接收")
                .margin({ right: 8, bottom: 8 })
                .onClick(() => this.startReceiver())
                .enabled(this.receiverState === "STOPPED")
              Button("停止")
                .margin({ right: 8, bottom: 8 })
                .onClick(() => this.stopReceiver())
                .enabled(this.receiverState === "RUNNING")
              if (this.canRotate) {
                Button(this.landscapeLocked ? "跟随系统" : "横屏观看")
                  .margin({ right: 8, bottom: 8 })
                  .onClick(() => this.toggleLandscape())
              }
              Button("设置")
                .margin({ right: 8, bottom: 8 })
                .backgroundColor("#33FFFFFF")
                .onClick(() => {
                  this.settingsVisible = !this.settingsVisible;
                  this.diagnosticsVisible = false;
                })
            }

            if (this.settingsVisible) {
              this.settingsPanel()
            }
            if (this.diagnosticsVisible) {
              this.diagnosticsPanel()
            }
            if (this.serviceName.length > 0) {
              Text("AirPlay 名称: " + this.serviceName)
                .fontSize(14)
                .fontColor("#DDDDDD")
            }
            Text("连接数 " + this.connCount + "   帧 " + this.frameCount + "   解码 " + this.decodedCount)
              .fontSize(14)
              .fontColor("#CCCCCC")
            if (this.lastWidth > 0) {
              Text("实际接收 " + this.lastWidth + " x " + this.lastHeight)
                .fontSize(14)
                .fontColor("#CCCCCC")
            }
            Button("诊断")
              .backgroundColor("#33FFFFFF")
              .onClick(() => {
                this.diagnosticsVisible = !this.diagnosticsVisible;
                this.settingsVisible = false;
              })
          }
          .padding({ left: 28, right: 28, top: 40, bottom: 32 })
          .width("100%")
          .constraintSize({ maxWidth: 760 })
          .alignItems(HorizontalAlign.Start)
          .backgroundColor("#B3000000")
        }
        .width("100%")
        .height("100%")
      }
    }
    .width("100%")
    .height("100%")
    .backgroundColor(Color.Black)
    .onClick(() => {
      this.uiVisible = !this.uiVisible;
    })
  }
}
