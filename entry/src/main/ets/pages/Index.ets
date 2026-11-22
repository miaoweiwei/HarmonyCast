/*
 * HarmonyCast - AirPlay receiver for HarmonyOS
 * GPLv3: the AirPlay protocol core is UxPlay (https://github.com/FDH2/UxPlay).
 */

import { common } from "@kit.AbilityKit";
import { BusinessError, deviceInfo } from "@kit.BasicServicesKit";
import { cryptoFramework } from "@kit.CryptoArchitectureKit";
import { hilog } from "@kit.PerformanceAnalysisKit";
import { display, window } from "@kit.ArkUI";
import { VideoViewport } from "../components/VideoViewport";
import { preferences } from "@kit.ArkData";
import libentry from "libentry.so";
import { picker, fileIo } from "@kit.CoreFileKit";
import { detectDisplayModes, DisplayMode } from "../services/DisplayModes";
import { diagnostics } from "../services/Diagnostics";
import { pairingModeFromSetting, discoveryStatus, panelVisible, sessionPhase, serviceText } from "../services/ReceiverPanel";
import { ReceiverName } from "../services/ReceiverName";
import { receiverRuntime } from "../services/ReceiverRuntime";

const TAG: string = "HarmonyCast";
const DOMAIN: number = 0x0001;
const PAIRING_MODES: string[] = ["关闭", "首次连接输码", "每次连接都输码"];
const PREF_NAME: string = "harmonycast_settings";

@Entry
@Component
struct Index {
  @State receiverPhase: string = "STOPPED";
  @State statusText: string = "就绪";
  @State serviceName: string = "";
  @State discoveryState: number = 0;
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
  @State pinMode: number = 0;
  @State pairingPin: string = "";
  @State savingPin: boolean = false;
  private pinPolicyLoaded: boolean = false;
  @State resMode: string = "maximum";
  @State resChoices: DisplayMode[] = [];
  @State maxFps: number = 30;
  private supportsHevc: boolean = false;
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
  @State namePermission: boolean = false;
  @State requestingName: boolean = false;
  private receiverName: ReceiverName = new ReceiverName();
  private requestedName: string = "";
  private namePending: boolean = false;
  private receiverMac: string = "";
  private xComponentController: XComponentController = new XComponentController();

  aboutToAppear(): void {
    hilog.info(DOMAIN, TAG, "Index aboutToAppear");
    this.registerCallbacks();
  }

  onPageShow(): void {
    hilog.info(DOMAIN, TAG, "onPageShow");
    if (!this.initialized) {
      this.initialized = true;
      this.initAndStart();
    } else {
      this.refreshReceiverName();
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
    if (this.settingsVisible) {
      this.settingsVisible = false;
      return true;
    }
    if (this.landscapeLocked) {
      this.toggleLandscape();
      return true;
    }
    return false;
  }

  aboutToDisappear(): void {
    this.receiverName.close();
    if (this.timer >= 0) {
      clearInterval(this.timer);
      this.timer = -1;
    }
  }

  private async initAndStart(): Promise<void> {
    this.pinPolicyLoaded = false;
    await this.loadPrefs();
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

  private refreshDisplayModes(): void {
    let w = 0;
    let h = 0;
    try {
      const d: display.Display = display.getDefaultDisplaySync();
      w = d.width;
      h = d.height;
    } catch (e) {
      this.pushLog("无法读取本机屏幕尺寸");
    }
    this.deviceSizeText = w > 0 && h > 0 ? w + " × " + h : "未知";
    const capabilities = detectDisplayModes(w, h, libentry.supportsVideoMode);
    this.resChoices = capabilities.choices;
    this.maxFps = capabilities.maxFps;
    this.supportsHevc = capabilities.hevc;
    if (!this.resChoices.some(mode => mode.id === this.resMode)) this.resMode = "maximum";
  }

  private async loadPrefs(): Promise<void> {
    try {
      this.pref = await preferences.getPreferences(getContext(this), PREF_NAME);
      const previous = await this.pref.get("requirePin", false);
      const policy = await this.pref.get("pinMode", previous);
      if (typeof policy !== "number" && typeof policy !== "boolean") throw new Error("配对设置无效");
      this.pinMode = pairingModeFromSetting(policy as number | boolean);
      this.pinPolicyLoaded = true;
      this.audioEnabled = await this.pref.get("audioEnabled", true) as boolean;
      this.resMode = await this.pref.get("resMode", "maximum") as string;
      this.receiverMac = await this.pref.get("receiverMac", "") as string;
      if (this.receiverMac.length === 0) {
        this.receiverMac = this.createReceiverMac();
        await this.pref.put("receiverMac", this.receiverMac);
        await this.pref.flush();
      }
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
      onConnCount: (_count: number) => {
        this.syncSession();
      },
      onClient: (name: string, model: string, deviceId: string) => {
        this.syncSession();
        if (this.connCount > 0) this.clientName = name.length > 0 ? name : model;
        this.pushLog("client " + name + " / " + model + " / " + deviceId);
      },
      onMirrorRunning: (running: boolean) => {
        this.syncSession(running);
      },
      onLog: (level: number, msg: string) => {
        this.pushLog(msg);
      }
    });
  }

  private syncSession(mirroring: boolean = this.receiverPhase === "MIRRORING"): void {
    if (this.receiverPhase === "STOPPED") return;
    // The connection and mirror callbacks can arrive in either order.
    this.connCount = libentry.getStats().connections;
    const next = sessionPhase(this.receiverPhase, this.connCount, mirroring);
    if (next !== this.receiverPhase) {
      this.receiverPhase = next;
      receiverRuntime.lifecycle.setActive(next === "MIRRORING");
      if (!this.uiVisible && next !== "MIRRORING") {
        this.settingsVisible = false;
        this.diagnosticsVisible = false;
      }
      this.uiVisible = panelVisible(false, next);
    }
    if (next === "WAITING") {
      this.clientName = "";
      this.lastWidth = 0;
      this.lastHeight = 0;
      this.offeredWidth = 0;
      this.offeredHeight = 0;
      if (this.namePending) this.refreshReceiverName();
    }
  }

  private sessionStatus(): string {
    if (this.receiverPhase === "WAITING") return discoveryStatus(this.discoveryState);
    if (this.receiverPhase === "MIRRORING") return "正在投屏";
    if (this.receiverPhase === "CONNECTED") return this.clientName ? "已连接：" + this.clientName : "正在连接";
    return this.statusText;
  }

  private setPanelVisible(requested: boolean): void {
    this.uiVisible = panelVisible(requested, this.receiverPhase);
  }

  private createReceiverMac(): string {
    const bytes: Uint8Array = cryptoFramework.createRandom().generateRandomSync(6).data;
    bytes[0] = (bytes[0] & 0xfc) | 0x02;
    const parts: string[] = [];
    for (let i: number = 0; i < bytes.length; i++) {
      parts.push(bytes[i].toString(16).padStart(2, "0"));
    }
    return parts.join(":");
  }

  private configuredDeviceName(): string {
    const ctx = this.getUIContext().getHostContext() as common.UIAbilityContext;
    this.namePermission = this.receiverName.isGranted(ctx);
    return this.receiverName.read(ctx, this.namePermission, () => this.refreshReceiverName());
  }

  private refreshReceiverName(): void {
    const name = this.configuredDeviceName();
    this.namePending = this.receiverPhase !== "STOPPED" && name !== this.requestedName;
    if (this.namePending && libentry.getStats().connections === 0) {
      this.stopReceiver();
      this.startReceiver();
    }
  }

  private async authorizeReceiverName(): Promise<void> {
    if (this.requestingName) return;
    this.requestingName = true;
    try {
      const ctx = this.getUIContext().getHostContext() as common.UIAbilityContext;
      if (await this.receiverName.request(ctx)) {
        this.refreshReceiverName();
      } else {
        this.getUIContext().getPromptAction().showToast({ message: "可继续使用默认名称。可在应用权限中允许附近设备。" });
      }
    } catch (_) {
      this.getUIContext().getPromptAction().showToast({ message: "暂时无法读取系统设备名，继续使用默认名称。" });
    } finally {
      this.requestingName = false;
    }
  }

  private startReceiver(): void {
    if (!this.pinPolicyLoaded || this.savingPin) {
      this.statusText = "暂时无法读取连接配对设置，请重试";
      return;
    }
    if (this.receiverPhase !== "STOPPED") return;
    hilog.info(0x0001, "HarmonyCast", "startReceiver clicked");
    /* Pin the advertised mode for this session. Viewport changes are local only;
     * XComponent stays mounted and onLoad rebinds if ArkUI replaces its surface. */
    this.refreshDisplayModes();
    const advertised = this.resChoices.find(mode => mode.id === this.resMode);
    if (!advertised) {
      this.statusText = "未检测到支持的 H.264 解码分辨率";
      this.pushLog(this.statusText);
      return;
    }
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
    hilog.info(0x0001, "HarmonyCast", "calling libentry.start");
    if (this.receiverMac.length === 0) {
      this.receiverMac = this.createReceiverMac();
    }
    this.requestedName = this.configuredDeviceName();
    this.namePending = false;
    const rc: number = libentry.start({
      name: this.requestedName,
      mac: this.receiverMac,
      keyfile: getContext(this).filesDir + "/receiver.pem",
      width: advertised.w,
      height: advertised.h,
      refreshRate: this.maxFps,
      maxFps: this.maxFps,
      h265: this.supportsHevc ? 1 : 0,
      audioEnabled: this.audioEnabled ? 1 : 0,
      pin: this.pinMode,
      logLevel: 2
    });
    hilog.info(0x0001, "HarmonyCast", "libentry.start returned " + rc);
    if (rc === 0) {
      this.receiverPhase = "WAITING";
      this.refreshDiscovery();
      this.pushLog("started " + advertised.w + "x" + advertised.h + " audio=" + (this.audioEnabled ? "on" : "off"));
      this.startStatsTimer();
    } else {
      this.statusText = "启动失败, code=" + rc;
      this.pushLog("start failed code=" + rc);
    }
  }

  private stopReceiver(): void {
    this.receiverPhase = "STOPPED";
    this.pairingPin = "";
    this.uiVisible = true;
    receiverRuntime.lifecycle.setActive(false);
    libentry.stop();
    diagnostics.sample(libentry.getStats(), Date.now());
    diagnostics.lastDisconnect = "用户停止接收";
    this.serviceName = "";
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

  private choosePairing(): void {
    this.getUIContext().getPromptAction().showActionMenu({
      title: "连接配对码",
      buttons: [{ text: PAIRING_MODES[0], color: "#2F6FED" },
        { text: PAIRING_MODES[1], color: "#2F6FED" }, { text: PAIRING_MODES[2], color: "#2F6FED" }]
    }).then((selection) => {
      if (selection.index >= 0 && selection.index < PAIRING_MODES.length) this.setPairingMode(selection.index);
    }).catch(() => {});
  }

  private async setPairingMode(next: number): Promise<void> {
    if (next === this.pinMode) return;
    if (this.savingPin || !this.pinPolicyLoaded || !this.pref || libentry.getStats().connections > 0) return;
    const restart = this.receiverPhase !== "STOPPED";
    this.savingPin = true;
    if (restart) this.stopReceiver();
    try {
      await this.pref.put("pinMode", next);
      await this.pref.flush();
      this.pinMode = next;
    } catch (_) {
      this.pinPolicyLoaded = false;
      this.statusText = "配对设置保存失败，请重新启动接收";
      this.getUIContext().getPromptAction().showToast({ message: this.statusText });
      return;
    } finally {
      this.savingPin = false;
    }
    if (restart) this.startReceiver();
  }

  private selectResolution(mode: string): void {
    if (mode === this.resMode || this.nativeBusy) {
      return;
    }
    const size = this.resChoices.find(choice => choice.id === mode);
    if (!size) return;
    if (!libentry.setDisplaySize(size.w, size.h)) {
      this.pushLog("分辨率保存失败，请重试");
      return;
    }
    this.resMode = mode;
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
    if (this.receiverPhase === "STOPPED" || this.connCount === 0 || this.nativeBusy) {
      return;
    }
    this.getUIContext().getPromptAction().showDialog({
      title: "断开并应用分辨率？",
      message: "目标 " + this.requestedWidth + " x " + this.requestedHeight +
        "。当前投屏将断开，请在 Mac 的屏幕镜像中重新选择" +
        (this.serviceName ? "“" + this.serviceName + "”" : "本设备") + "。实际接收尺寸由发送端协商决定。",
      buttons: [{ text: "取消", color: "#999999" }, { text: "断开并应用", color: "#2F6FED" }]
    }).then((result) => {
      if (result.index === 1 && this.receiverPhase !== "STOPPED" && this.connCount > 0) {
        this.stopReceiver();
        this.startReceiver();
      }
    }).catch((e: BusinessError) => {
      this.pushLog("无法显示确认框: " + e.message);
    });
  }

  private refreshDiscovery(): void {
    const discovery = libentry.getDiscovery();
    this.discoveryState = discovery.state;
    this.serviceName = discovery.advertisedName;
  }

  private startStatsTimer(): void {
    if (this.timer >= 0) {
      clearInterval(this.timer);
    }
    this.timer = setInterval(() => {
      const stats: libentry.CastStats = libentry.getStats();
      if (this.receiverPhase !== "STOPPED") {
        this.refreshDiscovery();
      }
      this.pairingPin = this.pinMode !== 0 && this.receiverPhase !== "STOPPED" ? libentry.getPairingPin() : "";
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
      const uris = await view.save({ newFileNames: ["FlowCast-diagnostics-" + Date.now() + ".json"],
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
      Button("连接配对码 · " + PAIRING_MODES[this.pinMode])
        .backgroundColor(this.pinMode !== 0 ? "#2F6FED" : "#33FFFFFF")
        .enabled(this.pinPolicyLoaded && !this.savingPin && this.connCount === 0)
        .onClick(() => this.choosePairing())
      Text(this.connCount > 0 ? "断开投屏后可更改配对设置。" :
        this.pinMode === 2 ? "每次开始投屏，都需在发送设备上输入本机显示的新四位码。" :
        this.pinMode === 1 ? "首次连接时输入四位码，已配对的设备可直接重连。" : "同一局域网的设备可直接投屏。")
        .fontSize(12)
        .fontColor("#AAAAAA")
        .width("100%")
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
        ForEach(this.resChoices, (item: DisplayMode) => {
          Button(item.label)
            .margin({ right: 8, bottom: 8 })
            .fontSize(12)
            .height(32)
            .backgroundColor(this.resMode === item.id ? "#2F6FED" : "#33FFFFFF")
            .onClick(() => this.selectResolution(item.id))
            .enabled(!this.nativeBusy)
        }, (item: DisplayMode) => item.id)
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
          .enabled(this.receiverPhase === "MIRRORING")
          .onClick(() => this.setPanelVisible(false))
      }
      .width("100%")
      Text("等比适配保留完整画面；铺满会裁掉边缘。轻触画面显示控制。自动旋转遵循系统旋转开关，也可点横屏观看。")
        .fontSize(12)
        .fontColor("#AAAAAA")
        .width("100%")

      Text("本机屏幕 " + this.deviceSizeText + "。自动使用最高可接收分辨率。Mac 决定可选缩放档位，较大的输入会缩放到本机屏幕。超过 1080p 像素量最高 30 fps，其余最高 " + this.maxFps + " fps。")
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
              Text($r("app.string.EntryAbility_label"))
                .margin({ right: 12, bottom: 4 })
                .fontSize(28)
                .fontWeight(FontWeight.Bold)
                .fontColor(Color.White)
              Text(this.sessionStatus())
                .fontSize(16)
                .fontColor(this.receiverPhase !== "STOPPED" ? "#7CFC9A" : "#AAAAAA")
            }
            .width("100%")

            Flex({ wrap: FlexWrap.Wrap }) {
              Button("启动接收")
                .margin({ right: 8, bottom: 8 })
                .onClick(() => this.initAndStart())
                .enabled(this.receiverPhase === "STOPPED" && !this.savingPin)
              Button("停止")
                .margin({ right: 8, bottom: 8 })
                .onClick(() => this.stopReceiver())
                .enabled(this.receiverPhase !== "STOPPED")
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

            if (this.pairingPin.length === 4) {
              Text("AirPlay 配对码  " + this.pairingPin)
                .fontSize(32)
                .fontWeight(FontWeight.Bold)
                .fontColor(Color.White)
              Text("在发起屏幕镜像的设备上输入此码。")
                .fontSize(14)
                .fontColor("#DDDDDD")
            }
            if (this.settingsVisible) {
              this.settingsPanel()
            }
            if (this.diagnosticsVisible) {
              this.diagnosticsPanel()
            }
            if (this.serviceName.length > 0) {
              Text(serviceText(this.receiverPhase, this.serviceName, !this.settingsVisible && !this.diagnosticsVisible))
                .fontSize(14)
                .fontColor("#DDDDDD")
            }
            if (!this.namePermission && canIUse("SystemCapability.DistributedHardware.DeviceManager")) {
              Button("使用系统设备名称")
                .fontSize(14)
                .backgroundColor("#33FFFFFF")
                .enabled(!this.requestingName)
                .onClick(() => this.authorizeReceiverName())
              Text("允许附近设备权限后，Mac 将显示“关于本机”中的设备名称。")
                .fontSize(12)
                .fontColor("#AAAAAA")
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
      } else if (this.pairingPin.length === 4) {
        Text("AirPlay 配对码  " + this.pairingPin)
          .padding(16)
          .fontSize(32)
          .fontColor(Color.White)
          .backgroundColor("#DD17191E")
      }
    }
    .width("100%")
    .height("100%")
    .backgroundColor(Color.Black)
    .onClick(() => this.setPanelVisible(!this.uiVisible))
  }
}
