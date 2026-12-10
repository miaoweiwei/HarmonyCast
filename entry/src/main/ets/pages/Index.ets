/*
 * FlowCast - AirPlay receiver for HarmonyOS
 * GPLv3: the AirPlay protocol core is UxPlay (https://github.com/FDH2/UxPlay).
 */

import { common } from "@kit.AbilityKit";
import { BusinessError, deviceInfo, systemDateTime } from "@kit.BasicServicesKit";
import { cryptoFramework } from "@kit.CryptoArchitectureKit";
import { hilog } from "@kit.PerformanceAnalysisKit";
import { display, window } from "@kit.ArkUI";
import { image } from "@kit.ImageKit";
import { DirectMediaVideo } from "../components/DirectMediaVideo";
import { VideoViewport } from "../components/VideoViewport";
import { preferences } from "@kit.ArkData";
import libentry from "libentry.so";
import { picker, fileIo } from "@kit.CoreFileKit";
import { util } from "@kit.ArkTS";
import { detectDisplayModes, DisplayMode } from "../services/DisplayModes";
import { diagnostics } from "../services/Diagnostics";
import { pairingModeFromSetting, discoveryStatus, panelVisible, sessionPhase, serviceText } from "../services/ReceiverPanel";
import { ReceiverName } from "../services/ReceiverName";
import { ReceiverWindow, receiverRuntime } from "../services/ReceiverRuntime";

const TAG: string = "FlowCast";
const DOMAIN: number = 0x0001;
const PAIRING_MODES: string[] = ["关闭", "首次连接输码", "每次连接都输码"];
// Keep the on-disk preference name shared with earlier app versions.
const PREF_NAME: string = "harmonycast_settings";
let latestCallbackRegistration: number = 0;
let latestPageOwner: number = 0;

// Check each destination after the preceding page has finished writing to it.
let previousDiagnosticWrite: Promise<void> = Promise.resolve();

// Newer pickers can return a destination without creating the file first.
class DeferredDocumentSaveOptions extends picker.DocumentSaveOptions {
  autoCreateEmptyFile: boolean = false;
}

async function retryInterrupted<T>(operation: () => Promise<T>): Promise<T> {
  for (let attempt = 0; ; attempt++) {
    try {
      return await operation();
    } catch (e) {
      // File I/O reports 13900004 for an interrupted system call.
      if ((e as BusinessError).code !== 13900004 || attempt >= 3) throw e as Error;
    }
  }
}

async function writeDiagnosticFile(uri: string, snapshot: string): Promise<boolean> {
  const bytes = util.TextEncoder.create().encodeInto(snapshot);
  const flags = fileIo.OpenMode.WRITE_ONLY | fileIo.OpenMode.CREATE |
    fileIo.OpenMode.APPEND | fileIo.OpenMode.NONBLOCK;
  const file = await retryInterrupted(() => fileIo.open(uri, flags));
  let sent = 0;
  try {
    // The picker grants access to this document. It may already contain a
    // report; the grant does not include a sibling for an atomic replacement.
    const target = await retryInterrupted(() => fileIo.stat(file.fd));
    if (!target.isFile() || target.size !== 0) return false;
    while (sent < bytes.byteLength) {
      // write() takes an ArrayBuffer and advances the file position. Its offset
      // option addresses the file, so pass the unwritten portion of the buffer.
      const end = Math.min(sent + 16384, bytes.byteLength);
      const chunk = bytes.buffer.slice(bytes.byteOffset + sent, bytes.byteOffset + end);
      const count = await retryInterrupted(() => fileIo.write(file.fd, chunk));
      if (!Number.isInteger(count) || count <= 0 || count > chunk.byteLength) throw new Error("诊断写入未完成");
      sent += count;
    }
    await retryInterrupted(() => fileIo.fsync(file.fd));
    return (await retryInterrupted(() => fileIo.stat(file.fd))).size === sent;
  } catch (e) {
    // Undo a partial write only on the same descriptor, while its size still
    // matches the bytes written to the originally empty file.
    if (sent > 0 && (await retryInterrupted(() => fileIo.stat(file.fd))).size === sent) {
      await retryInterrupted(() => fileIo.truncate(file.fd, 0));
      await retryInterrupted(() => fileIo.fsync(file.fd));
    }
    throw e as Error;
  } finally {
    await fileIo.close(file);
  }
}

// All pages share the SDK's in-memory Preferences cache. A failed flush leaves
// dirty values there; discard that instance before any later read or write.
let previousPreferenceAccess: Promise<void> = Promise.resolve();
let discardPreferenceCache: boolean = false;

function usePreferences(context: common.Context,
  operation: (store: preferences.Preferences) => Promise<void>): Promise<void> {
  const result = previousPreferenceAccess.then(async () => {
    if (discardPreferenceCache) {
      await preferences.removePreferencesFromCache(context, PREF_NAME);
      discardPreferenceCache = false;
    }
    const store = await preferences.getPreferences(context, PREF_NAME);
    try {
      await operation(store);
    } catch (e) {
      discardPreferenceCache = true;
      throw e as Error;
    }
  });
  previousPreferenceAccess = result.catch(() => {});
  return result;
}

@Entry
@Component
struct Index {
  @State receiverPhase: string = "STOPPED";
  @State statusText: string = "就绪";
  @State serviceName: string = "";
  @State discoveryState: number = 0;
  @State mediaKind: string = "";
  @State mediaTitle: string = "";
  @State mediaArtist: string = "";
  @State mediaAlbum: string = "";
  @State mediaPositionMs: number = -1;
  @State mediaDurationMs: number = -1;
  @State mediaImageError: boolean = false;
  @State mediaImage: image.PixelMap | undefined = undefined;
  @State mediaVideo: libentry.DirectVideoCommand = { id: 0, url: "", rate: 0,
    seekRevision: 0, seekSeconds: 0, startFraction: 0 };
  private mediaRevision: number = 0;
  private mediaImageId: number = 0;
  private imageGeneration: number = 0;
  private pendingImage: ArrayBuffer | undefined = undefined;
  private decodingImage: boolean = false;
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
  private displayedEventRevision: number = -1;
  @State exporting: boolean = false;
  private initialized: boolean = false;
  private callbackRegistration: number = 0;
  private pageOwner: number = 0;
  private receiverGeneration: number = 0;
  /* Fallback aspect before the first decoded frame. Actual stream dimensions
   * take priority; rotating the window never changes the advertised session. */
  @State surfaceAspect: number = 16 / 9;
  @State audioEnabled: boolean = true;
  @State pinMode: number = 0;
  @State pairingPin: string = "";
  @State settingsBusy: boolean = false;
  @State confirmingClear: boolean = false;
  @State pinPolicyLoaded: boolean = false;
  private pageOpen: boolean = true;
  private pageGeneration: number = 0;
  @State resMode: string = "maximum";
  private savedResMode: string = "maximum";
  @State resChoices: DisplayMode[] = [];
  @State maxFps: number = 30;
  private supportsHevc: boolean = false;
  private smoothHevc: boolean = false;
  @State smoothFps: number = 30;
  private runningFps: number = 0;
  @State displayRestartPending: boolean = false;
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
  @State controlInsets: Padding = {};
  private timer: number = -1;
  @State namePermission: boolean = false;
  @State requestingName: boolean = false;
  private receiverName: ReceiverName = new ReceiverName();
  private requestedName: string = "";
  private namePending: boolean = false;
  private receiverMac: string = "";
  private xComponentController: XComponentController = new XComponentController();
  private receiverWindow: ReceiverWindow | null = null;
  private removeAvailabilityListener: (() => void) | null = null;
  private resumePending: boolean = false;

  // The media surface fills the window. Only the controls avoid bars and cutouts.
  private updateControlInsets = (): void => {
    const win = this.receiverWindow?.mainWindow;
    if (!win || !this.ownsReceiverWindow()) return;
    try {
      const bars = win.getWindowAvoidArea(window.AvoidAreaType.TYPE_SYSTEM);
      const cutout = win.getWindowAvoidArea(window.AvoidAreaType.TYPE_CUTOUT);
      const navigation = win.getWindowAvoidArea(window.AvoidAreaType.TYPE_NAVIGATION_INDICATOR);
      const ui = this.getUIContext();
      this.controlInsets = {
        top: ui.px2vp(Math.max(bars.topRect.height, cutout.topRect.height, navigation.topRect.height)),
        bottom: ui.px2vp(Math.max(bars.bottomRect.height, cutout.bottomRect.height, navigation.bottomRect.height)),
        left: ui.px2vp(Math.max(bars.leftRect.width, cutout.leftRect.width, navigation.leftRect.width)),
        right: ui.px2vp(Math.max(bars.rightRect.width, cutout.rightRect.width, navigation.rightRect.width))
      };
    } catch (e) {
      hilog.warn(DOMAIN, TAG, "control insets: %{public}s", (e as BusinessError).message);
    }
  };

  private ownsReceiverWindow(): boolean {
    return this.pageOpen && this.pageOwner === latestPageOwner && this.receiverWindow !== null &&
      this.receiverWindow === receiverRuntime.currentWindow;
  }

  aboutToAppear(): void {
    this.pageOpen = true;
    this.pageOwner = ++latestPageOwner;
    this.receiverWindow = receiverRuntime.currentWindow;
    hilog.info(DOMAIN, TAG, "Index aboutToAppear");
    if (this.receiverWindow !== null) {
      if (this.canRotate && this.receiverWindow.mainWindow) {
        try {
          this.receiverWindow.mainWindow.on('avoidAreaChange', this.updateControlInsets);
        } catch (e) {
          hilog.warn(DOMAIN, TAG, "observe control insets: %{public}s", (e as BusinessError).message);
        }
        this.updateControlInsets();
      }
      this.removeAvailabilityListener = this.receiverWindow.onAvailabilityChange((available: boolean) => {
        this.receiverAvailabilityChanged(available);
      });
      if (this.receiverWindow.canReceive && this.receiverPhase !== "STOPPED" && !libentry.isRunning()) {
        // A full hide and return can occur between this page detaching and remounting.
        this.resumePending = true;
        this.resetStopped("接收服务已停止");
      }
      this.receiverAvailabilityChanged(this.receiverWindow.canReceive);
    }
  }

  private receiverAvailabilityChanged(available: boolean): void {
    if (!this.ownsReceiverWindow()) return;
    if (available) {
      this.registerCallbacks();
      this.resumeIfReady();
    } else {
      this.releaseCallbacks();
      this.stopStatsTimer();
      if (this.receiverPhase !== "STOPPED") {
        this.resumePending = true;
        // ReceiverRuntime already stopped the native listener and any connected sender.
        this.resetStopped("应用退到后台，停止接收");
      }
    }
  }

  private resumeIfReady(): void {
    if (this.resumePending && !this.settingsBusy && this.pinPolicyLoaded &&
      this.receiverWindow?.canReceive) this.startReceiver();
  }

  onPageShow(): void {
    hilog.info(DOMAIN, TAG, "onPageShow");
    if (!this.initialized) {
      this.initAndStart(false);
    } else if (this.receiverWindow?.canReceive && this.receiverPhase !== "STOPPED") {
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

  private releaseCallbacks(): void {
    if (this.callbackRegistration !== 0 && this.callbackRegistration === latestCallbackRegistration) {
      libentry.setCallbacks({});
    }
    this.callbackRegistration = 0;
  }

  aboutToDisappear(): void {
    if (this.canRotate && this.receiverWindow?.mainWindow) {
      try {
        this.receiverWindow.mainWindow.off('avoidAreaChange', this.updateControlInsets);
      } catch (e) {
        hilog.warn(DOMAIN, TAG, "release control insets: %{public}s", (e as BusinessError).message);
      }
    }
    this.removeAvailabilityListener?.();
    this.removeAvailabilityListener = null;
    this.releaseCallbacks();
    this.clearMediaPresentation();
    this.pageOpen = false;
    this.receiverWindow = null;
    this.pageGeneration++;
    this.exporting = false;
    this.receiverName.close();
    this.stopStatsTimer();
  }

  private stopStatsTimer(): void {
    if (this.timer >= 0) {
      clearInterval(this.timer);
      this.timer = -1;
    }
  }

  private async initAndStart(userRequested: boolean = true): Promise<void> {
    const owner = this.receiverWindow;
    if (owner === null || !this.ownsReceiverWindow() || this.settingsBusy || this.receiverPhase !== "STOPPED") return;
    if (userRequested) owner.manuallyStopped = false;
    this.initialized = true;
    this.resumePending = !owner.manuallyStopped;
    this.settingsBusy = true;
    this.pinPolicyLoaded = false;
    try {
      await this.loadPrefs();
      this.pinPolicyLoaded = true;
    } catch (e) {
      this.resumePending = false;
      this.statusText = "暂时无法读取接收设置，请重试";
      this.pushLog(this.statusText);
      return;
    } finally {
      this.settingsBusy = false;
    }
    if (owner.manuallyStopped && this.ownsReceiverWindow()) {
      this.statusText = "已停止";
      this.refreshDisplayModes();
    }
    this.resumeIfReady();
  }

  private onUiVisibilityChanged(): void {
    this.refreshDiagnostics();
    const win = this.receiverWindow?.mainWindow;
    if (!this.canRotate || !win || !this.ownsReceiverWindow()) return;
    // A system gesture can briefly reveal the bar over a bright, full-screen video.
    Promise.all([
      win.setWindowSystemBarProperties({
        statusBarColor: this.uiVisible ? '#00000000' : '#B3000000',
        statusBarContentColor: '#FFFFFF'
      }),
      win.setWindowSystemBarEnable(this.uiVisible ? ['status', 'navigation'] : [])
    ]).catch((e: BusinessError) => {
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
      if (!this.ownsReceiverWindow()) return;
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
    let display60 = false;
    try {
      const d: display.Display = display.getDefaultDisplaySync();
      w = d.width;
      h = d.height;
      display60 = d.refreshRate >= 59;
      if (deviceInfo.sdkApiVersion >= 20 && d.supportedRefreshRates) {
        display60 = display60 || d.supportedRefreshRates.some(rate => rate >= 59);
      }
    } catch (e) {
      this.pushLog("无法读取本机屏幕尺寸");
    }
    this.deviceSizeText = w > 0 && h > 0 ? w + " × " + h : "未知";
    const capabilities = detectDisplayModes(w, h, libentry.supportsVideoMode, display60);
    this.resChoices = capabilities.choices;
    this.maxFps = capabilities.maxFps;
    this.supportsHevc = capabilities.hevc;
    this.smoothFps = capabilities.smoothFps;
    this.smoothHevc = capabilities.smoothHevc;
    this.resMode = this.resChoices.some(mode => mode.id === this.savedResMode) ? this.savedResMode : "maximum";
  }

  private async loadPrefs(): Promise<void> {
    await usePreferences(getContext(this), async (store: preferences.Preferences) => {
      // get() may substitute its default for a different stored type. Inspect the
      // snapshot so a legacy boolean and a newer numeric PIN policy stay distinct.
      const saved = await store.getAll() as Record<string, preferences.ValueType>;
      const previous = saved.requirePin !== undefined ? saved.requirePin : false;
      const policy = saved.pinMode !== undefined ? saved.pinMode : previous;
      if (typeof policy !== "number" && typeof policy !== "boolean") throw new Error("配对设置无效");
      this.pinMode = pairingModeFromSetting(policy as number | boolean);
      this.audioEnabled = typeof saved.audioEnabled === "boolean" ? saved.audioEnabled : true;
      this.fillScreen = typeof saved.fillScreen === "boolean" ? saved.fillScreen : false;
      this.savedResMode = typeof saved.resMode === "string" ? saved.resMode : "maximum";
      this.receiverMac = typeof saved.receiverMac === "string" ? saved.receiverMac : "";
      if (this.receiverMac.length === 0) {
        this.receiverMac = this.createReceiverMac();
        await store.put("receiverMac", this.receiverMac);
        await store.flush();
      }
    });
  }

  private async saveSetting(key: string, value: preferences.ValueType, label: string): Promise<boolean> {
    this.settingsBusy = true;
    try {
      await usePreferences(getContext(this), async (store: preferences.Preferences) => {
        await store.put(key, value);
        await store.flush();
      });
      return true;
    } catch (e) {
      this.settingMessage(label + "保存失败，请重试");
      return false;
    } finally {
      this.settingsBusy = false;
    }
  }

  private settingMessage(message: string): void {
    this.pushLog(message);
    if (this.pageOpen) this.getUIContext().getPromptAction().showToast({ message: message });
  }

  private async selectFillScreen(fill: boolean): Promise<void> {
    if (this.settingsBusy || !this.pinPolicyLoaded || fill === this.fillScreen) return;
    if (await this.saveSetting("fillScreen", fill, "画面适配")) this.fillScreen = fill;
    this.resumeIfReady();
  }

  private async selectAudio(enabled: boolean): Promise<void> {
    if (this.settingsBusy || !this.pinPolicyLoaded || enabled === this.audioEnabled) return;
    if (await this.saveSetting("audioEnabled", enabled, "声音设置") && this.ownsReceiverWindow()) {
      this.audioEnabled = enabled;
      if (this.receiverPhase !== "STOPPED") {
        if (libentry.setAudioEnabled(enabled)) {
          this.pushLog(enabled ? "投屏声音已开启" : "本机已静音，投屏连接保持");
        } else {
          this.settingMessage("声音设置已保存，重新启动接收后生效");
        }
      }
    }
    this.resumeIfReady();
  }

  private pushLog(line: string): void {
    diagnostics.event(line);
  }

  private registerCallbacks(): void {
    if (libentry.setCallbacks({
      onVideoInfo: (info: libentry.VideoInfo) => {
        if (info.width > 0 && info.height > 0) {
          this.surfaceAspect = info.width / info.height;
        }
        this.pushLog("发送端显示尺寸 " + info.width + "x" + info.height + (info.isH265 ? " HEVC" : " H.264"));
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
    })) {
      this.callbackRegistration = ++latestCallbackRegistration;
    }
  }

  private syncSession(mirroring: boolean = this.receiverPhase === "MIRRORING", connections?: number): boolean {
    if (!this.ownsReceiverWindow() || this.receiverPhase === "STOPPED") return false;
    // The connection and mirror callbacks can arrive in either order.
    this.connCount = connections ?? libentry.getStats().connections;
    const next = sessionPhase(this.receiverPhase, this.connCount, mirroring);
    if (next !== this.receiverPhase) {
      this.receiverPhase = next;
      if (next === "MIRRORING") this.clearMediaPresentation();
      receiverRuntime.lifecycle.setActive(next === "MIRRORING" || this.mediaKind !== "");
      // Short AirPlay control connections can close while direct media stays on screen.
      if (this.mediaKind === "") {
        if (!this.uiVisible && next !== "MIRRORING") {
          this.settingsVisible = false;
          this.diagnosticsVisible = false;
        }
        this.uiVisible = panelVisible(false, next);
      }
    }
    if (next === "WAITING") {
      this.clientName = "";
      this.lastWidth = 0;
      this.lastHeight = 0;
      this.offeredWidth = 0;
      this.offeredHeight = 0;
      if (this.displayRestartPending || this.namePending) return this.restartIfIdle();
    }
    return false;
  }

  private sessionStatus(): string {
    if (this.mediaKind === "video") return "正在接收视频";
    if (this.mediaKind === "photo") return "正在展示照片";
    if (this.mediaKind === "music") return "正在接收音乐";
    if (this.receiverPhase === "WAITING") return discoveryStatus(this.discoveryState);
    if (this.receiverPhase === "MIRRORING") return "正在投屏";
    if (this.receiverPhase === "CONNECTED") return this.clientName ? "已连接：" + this.clientName : "正在连接";
    return this.statusText;
  }

  private setPanelVisible(requested: boolean): void {
    this.uiVisible = this.mediaKind !== "" ? requested : panelVisible(requested, this.receiverPhase);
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
    if (!this.ownsReceiverWindow()) return;
    const name = this.configuredDeviceName();
    this.namePending = this.receiverPhase !== "STOPPED" && name !== this.requestedName;
    if (this.namePending) this.restartIfIdle();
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

  private bindSurface(): void {
    if (!this.ownsReceiverWindow() || !this.receiverWindow?.canReceive) return;
    try {
      const id = this.xComponentController.getXComponentSurfaceId();
      if (id.length > 0) {
        const attached = libentry.setSurface(id);
        this.pushLog(attached ? "已连接视频显示表面" : "连接视频显示表面失败");
      }
    } catch (e) {
      this.pushLog("连接视频显示表面失败 " + (e as BusinessError).message);
    }
  }

  private startReceiver(): void {
    if (!this.ownsReceiverWindow()) return;
    if (!this.pinPolicyLoaded) {
      this.statusText = "暂时无法读取连接配对设置，请重试";
      return;
    }
    if (this.receiverPhase !== "STOPPED") return;
    if (!this.receiverWindow?.canReceive) {
      this.resumePending = true;
      return;
    }
    this.resumePending = false;
    hilog.info(DOMAIN, TAG, "startReceiver clicked");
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
    this.bindSurface();
    hilog.info(DOMAIN, TAG, "calling libentry.start");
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
      refreshRate: this.targetFps(),
      maxFps: this.targetFps(),
      h265: (this.resMode === "smooth" ? this.smoothHevc : this.supportsHevc) ? 1 : 0,
      audioEnabled: this.audioEnabled ? 1 : 0,
      pin: this.pinMode,
      logLevel: 2
    });
    hilog.info(DOMAIN, TAG, "libentry.start returned " + rc);
    if (rc === 0) {
      this.runningFps = this.targetFps();
      this.displayRestartPending = false;
      this.receiverPhase = "WAITING";
      this.refreshDiscovery();
      this.pushLog("started " + advertised.w + "x" + advertised.h + " audio=" + (this.audioEnabled ? "on" : "off"));
      this.startStatsTimer();
    } else {
      this.statusText = "启动失败, code=" + rc;
      this.pushLog("start failed code=" + rc);
    }
  }

  private stopReceiver(reason: "manual" | "idle" | "reconnect" = "manual"): boolean {
    const owner = this.receiverWindow;
    if (owner === null || !this.ownsReceiverWindow() || (reason === "idle" && !libentry.stopIfIdle())) return false;
    if (reason === "manual") owner.manuallyStopped = true;
    this.resumePending = false;
    if (reason !== "idle") libentry.stop();
    this.resetStopped(reason === "manual" ? "用户停止接收" : "应用接收设置");
    return true;
  }

  private resetStopped(reason: string): void {
    this.stopStatsTimer();
    this.receiverGeneration++;
    this.clearMediaPresentation();
    this.displayRestartPending = false;
    this.namePending = false;
    this.receiverPhase = "STOPPED";
    this.pairingPin = "";
    this.uiVisible = true;
    receiverRuntime.lifecycle.setActive(false);
    diagnostics.sample(libentry.getStats(), systemDateTime.getUptime(systemDateTime.TimeType.STARTUP));
    diagnostics.lastDisconnect = reason;
    this.frameCount = 0;
    this.decodedCount = 0;
    this.discoveryState = 0;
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
    this.pushLog(diagnostics.lastDisconnect);
    receiverRuntime.lifecycle.settled().then(() => this.refreshDiagnostics());
  }

  private choosePairing(): void {
    const generation = this.pageGeneration;
    this.getUIContext().getPromptAction().showActionMenu({
      title: "连接配对码",
      buttons: [{ text: PAIRING_MODES[0], color: "#2F6FED" },
        { text: PAIRING_MODES[1], color: "#2F6FED" }, { text: PAIRING_MODES[2], color: "#2F6FED" }]
    }).then((selection) => {
      if (this.ownsReceiverWindow() && generation === this.pageGeneration && selection.index >= 0 &&
        selection.index < PAIRING_MODES.length) this.setPairingMode(selection.index);
    }).catch(() => {});
  }

  private async setPairingMode(next: number): Promise<void> {
    if (next === this.pinMode || this.settingsBusy || !this.pinPolicyLoaded ||
      libentry.getStats().connections > 0) return;
    const restart = this.receiverPhase !== "STOPPED";
    if (restart && !this.stopReceiver("idle")) {
      this.settingMessage("正在处理连接，请在断开投屏后重试");
      return;
    }
    if (restart) this.resumePending = true;
    if (!await this.saveSetting("pinMode", next, "配对设置")) {
      this.resumePending = false;
      this.pinPolicyLoaded = false;
      this.statusText = "配对设置保存失败，请重新启动接收";
      return;
    }
    this.pinMode = next;
    this.resumeIfReady();
  }

  private async confirmClearPairedDevices(): Promise<void> {
    if (this.confirmingClear || this.settingsBusy || libentry.getStats().connections > 0) return;
    const generation = this.pageGeneration;
    this.confirmingClear = true;
    try {
      const result = await this.getUIContext().getPromptAction().showDialog({
        title: "清除所有已配对设备？",
        message: "在首次连接输码模式下，原先已配对的设备下次投屏时需要重新输码。当前配对模式将保留。",
        buttons: [{ text: "取消", color: "#999999" }, { text: "全部清除", color: "#CF4242" }]
      });
      if (result.index !== 1 || !this.ownsReceiverWindow() || generation !== this.pageGeneration) return;
      if (this.settingsBusy || libentry.getStats().connections > 0) {
        this.settingMessage("接收设置正在使用，请在断开投屏后重试");
        return;
      }
      const cleared: boolean = libentry.clearPairedDevices(getContext(this).filesDir + "/receiver.pem");
      this.settingMessage(cleared ? "已清除所有已配对设备" : "清除失败，请确认已断开投屏后重试");
    } catch (e) {
      this.settingMessage("清除失败，请重试");
    } finally {
      this.confirmingClear = false;
    }
  }

  private targetFps(): number {
    return this.resMode === "smooth" ? this.smoothFps : this.maxFps;
  }

  private restartIfIdle(): boolean {
    if (this.receiverPhase === "STOPPED" || !this.stopReceiver("idle")) return false;
    this.startReceiver();
    return true;
  }

  private async selectResolution(mode: string): Promise<void> {
    if (this.settingsBusy || !this.pinPolicyLoaded || this.nativeBusy ||
      (mode === this.resMode && mode === this.savedResMode)) return;
    const size = this.resChoices.find(choice => choice.id === mode);
    if (!size) return;
    if (await this.saveSetting("resMode", mode, "分辨率")) this.applySavedResolution(mode, size);
    this.resumeIfReady();
  }

  private applySavedResolution(mode: string, size: DisplayMode): void {
    this.savedResMode = mode;
    if (this.resMode === mode) return;
    this.resMode = mode;
    this.requestedWidth = size.w;
    this.requestedHeight = size.h;
    this.nativeMessage = "";
    if (!this.ownsReceiverWindow() || this.receiverPhase === "STOPPED") return;
    // A live update only carries dimensions. Keep the previous handshake
    // intact until the service can start with the new rate and codec flags.
    this.displayRestartPending = this.targetFps() !== this.runningFps || !libentry.setDisplaySize(size.w, size.h);
    if (this.displayRestartPending) {
      this.restartIfIdle();
    } else if (this.nativeReady && this.connCount > 0 && this.lastWidth > 0) {
      this.negotiateResolution();
    } else {
      this.pushLog("目标已保存 " + size.w + "x" + size.h + "，下次连接生效");
    }
  }

  private negotiateResolution(): void {
    if (this.settingsBusy || this.displayRestartPending || this.nativeBusy || !this.nativeReady || this.connCount === 0 || this.lastWidth <= 0) return;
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
    if (!this.pinPolicyLoaded) return "接收设置尚未就绪。";
    if (this.settingsBusy) return "正在读取或保存设置…";
    if (this.displayRestartPending) return "目标已保存，当前投屏结束后将按新配置启动接收，也可选择重连应用。";
    if (this.nativeBusy) return "正在请求 Mac 调整分辨率…";
    if (this.connCount === 0) return "下次连接将请求此目标。";
    if (!this.nativeReady) return "当前连接暂未提供即时协商通道。目标留给下次连接，也可选择重连应用。";
    if (this.nativeMessage.length > 0) return this.nativeMessage;
    return "支持原生即时协商；选择分辨率后请求 Mac 调整，画面可能短暂重排。";
  }

  private applyResolutionNow(): void {
    if (this.receiverPhase === "STOPPED" || this.connCount === 0 || this.nativeBusy) {
      return;
    }
    const generation = this.pageGeneration;
    const receiverGeneration = this.receiverGeneration;
    const session = libentry.getStats().nativeSession;
    this.getUIContext().getPromptAction().showDialog({
      title: "断开并应用分辨率？",
      message: "目标 " + this.requestedWidth + " x " + this.requestedHeight +
        "。当前投屏将断开，请在 Mac 的屏幕镜像中重新选择" +
        (this.serviceName ? "“" + this.serviceName + "”" : "本设备") + "。实际接收尺寸由发送端协商决定。",
      buttons: [{ text: "取消", color: "#999999" }, { text: "断开并应用", color: "#2F6FED" }]
    }).then((result) => {
      const stats = libentry.getStats();
      if (result.index === 1 && this.ownsReceiverWindow() && generation === this.pageGeneration && !this.settingsBusy &&
        this.receiverGeneration === receiverGeneration && this.receiverPhase !== "STOPPED" &&
        stats.connections > 0 && stats.nativeSession === session) {
        this.stopReceiver("reconnect");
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
      if (!this.ownsReceiverWindow()) return;
      const stats: libentry.CastStats = libentry.getStats();
      // Callbacks may have been detached while the native service stayed active.
      // A socket count recovers connect/disconnect, but cannot identify a mirror.
      if (stats.connections !== this.connCount ||
        (stats.connections === 0 && (this.displayRestartPending || this.namePending))) {
        if (this.syncSession(this.receiverPhase === "MIRRORING", stats.connections)) return;
      }
      if (this.receiverPhase !== "STOPPED") {
        this.refreshDiscovery();
        this.refreshMedia();
      }
      this.pairingPin = this.pinMode !== 0 && this.receiverPhase !== "STOPPED" ? libentry.getPairingPin() : "";
      diagnostics.sample(stats, systemDateTime.getUptime(systemDateTime.TimeType.STARTUP));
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
      this.refreshDiagnostics();
    }, 500);
  }

  private clearMediaImage(): void {
    this.imageGeneration++;
    this.pendingImage = undefined;
    this.mediaImageError = false;
    this.mediaImageId = 0;
    const previous = this.mediaImage;
    this.mediaImage = undefined;
    if (previous) previous.release().catch(() => {});
  }

  private clearMediaPresentation(): void {
    this.clearMediaImage();
    this.mediaRevision = 0;
    this.mediaKind = "";
    this.mediaTitle = this.mediaArtist = this.mediaAlbum = "";
    this.mediaPositionMs = this.mediaDurationMs = -1;
    if (this.mediaVideo.id !== 0) this.mediaVideo = { id: 0, url: "", rate: 0,
      seekRevision: 0, seekSeconds: 0, startFraction: 0 };
  }

  private async decodeMediaImage(bytes: ArrayBuffer): Promise<image.PixelMap> {
    const source = image.createImageSource(bytes);
    try {
      const size = (await source.getImageInfo()).size;
      if (size.width <= 0 || size.height <= 0 || size.width * size.height > 16777216) {
        throw new Error("图片尺寸超出范围");
      }
      const scale = Math.min(1, 3840 / Math.max(size.width, size.height));
      return await source.createPixelMap({ desiredSize: { width: Math.max(1, Math.round(size.width * scale)),
        height: Math.max(1, Math.round(size.height * scale)) } });
    } finally { await source.release().catch(() => {}); }
  }

  // Decode one image at a time and keep only the latest waiting payload.
  private async decodePendingImage(): Promise<void> {
    if (this.decodingImage) return;
    this.decodingImage = true;
    try {
      while (this.pendingImage !== undefined) {
        const data = this.pendingImage;
        this.pendingImage = undefined;
        const generation = this.imageGeneration;
        try {
          const pixel = await this.decodeMediaImage(data);
          if (generation === this.imageGeneration && this.ownsReceiverWindow()) this.mediaImage = pixel;
          else await pixel.release();
        } catch (_) {
          if (generation === this.imageGeneration && this.ownsReceiverWindow()) {
            this.mediaImageError = true;
            this.pushLog("媒体图片解码失败");
          }
        }
      }
    } finally { this.decodingImage = false; }
  }

  private refreshMedia(): void {
    if (this.receiverPhase === "MIRRORING") return;
    const item = libentry.getMediaSnapshot(this.mediaRevision, this.mediaImageId);
    if (item === undefined) return;
    this.mediaRevision = item.revision;
    if (item.imageId !== this.mediaImageId) {
      this.clearMediaImage();
      this.mediaImageId = item.imageId;
      if (item.imageData !== undefined) {
        this.pendingImage = item.imageData;
        this.decodePendingImage();
      }
    }
    if (item.kind !== this.mediaKind) {
      this.mediaKind = item.kind;
      this.uiVisible = item.kind === "";
      receiverRuntime.lifecycle.setActive(item.kind !== "");
    }
    this.mediaTitle = item.title;
    this.mediaArtist = item.artist;
    this.mediaAlbum = item.album;
    this.mediaPositionMs = item.positionMs;
    this.mediaDurationMs = item.durationMs;
    if (item.video !== undefined) this.mediaVideo = item.video;
    else if (this.mediaVideo.id !== 0) this.mediaVideo = { id: 0, url: "", rate: 0,
      seekRevision: 0, seekSeconds: 0, startFraction: 0 };
  }

  private musicTime(ms: number): string {
    if (ms < 0) return "–";
    const sec = Math.floor(ms / 1000);
    return Math.floor(sec / 60) + ":" + (sec % 60).toString().padStart(2, "0");
  }

  private refreshDiagnostics(): void {
    if (!this.uiVisible || !this.diagnosticsVisible || !this.ownsReceiverWindow()) return;
    this.diagnosticSummary = diagnostics.describe(receiverRuntime.lifecycle.state);
    if (this.displayedEventRevision !== diagnostics.eventRevision) {
      this.diagnosticEvents = diagnostics.events.slice().reverse();
      this.displayedEventRevision = diagnostics.eventRevision;
    }
  }

  private toggleDiagnostics(): void {
    this.diagnosticsVisible = !this.diagnosticsVisible;
    this.settingsVisible = false;
    this.refreshDiagnostics();
  }

  private async exportDiagnostics(): Promise<void> {
    if (this.exporting || !this.ownsReceiverWindow()) return;
    this.exporting = true;
    const generation = this.pageGeneration;
    const current = (): boolean => this.ownsReceiverWindow() && this.pageGeneration === generation;
    try {
      const snapshot = diagnostics.exportReport(receiverRuntime.lifecycle.state, deviceInfo.sdkApiVersion);
      const context = this.getUIContext().getHostContext();
      if (context === undefined) throw new Error("窗口上下文尚未就绪");
      const view = new picker.DocumentViewPicker(context);
      const deferCreation = deviceInfo.sdkApiVersion >= 23 &&
        canIUse("SystemCapability.FileManagement.UserFileService.FolderSelection");
      const options = deferCreation ? new DeferredDocumentSaveOptions() : new picker.DocumentSaveOptions();
      options.newFileNames = ["FlowCast-diagnostics-" + Date.now() + ".json"];
      options.fileSuffixChoices = ["JSON|.json"];
      const uris = await view.save(options);
      if (!current()) return;
      if (uris.length === 0) { this.pushLog("诊断导出已取消"); return; }
      const writing = previousDiagnosticWrite.then(async () => {
        if (!current()) return;
        const saved = await writeDiagnosticFile(uris[0], snapshot);
        if (current()) this.settingMessage(saved ? "诊断报告已导出" : "诊断报告未保存，请选择新文件名另存");
      });
      previousDiagnosticWrite = writing.catch(() => {});
      await writing;
    } catch (e) {
      const code = (e as BusinessError).code;
      if (current()) this.settingMessage("诊断导出未完成，请另存为新文件" + (typeof code === "number" ? " code=" + code : ""));
    } finally {
      if (current()) this.exporting = false;
    }
  }

  @Builder
  diagnosticsPanel() {
    Column({ space: 12 }) {
      Text("连接诊断").fontSize(20).fontColor(Color.White)
      Text(this.diagnosticSummary).fontSize(13).fontColor("#DDDDDD").width("100%")
      Text("前台投屏时保持亮屏。手机退到后台会断开投屏，返回应用后可重新连接。")
        .fontSize(12).fontColor("#AAAAAA").width("100%")
      Flex({ wrap: FlexWrap.Wrap }) {
        Button(this.exporting ? "正在导出" : "另存诊断报告")
          .enabled(!this.exporting).onClick(() => this.exportDiagnostics())
          .margin({ right: 8, bottom: 8 })
        Button("重试会话资源").onClick(() => {
          if (this.ownsReceiverWindow()) {
            receiverRuntime.lifecycle.retry();
            receiverRuntime.lifecycle.settled().then(() => this.refreshDiagnostics());
          }
        })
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
        .id("receiverPairingModeButton")
        .backgroundColor(this.pinMode !== 0 ? "#2F6FED" : "#33FFFFFF")
        .enabled(this.pinPolicyLoaded && !this.settingsBusy && !this.confirmingClear && this.connCount === 0)
        .onClick(() => this.choosePairing())
      Button("清除已配对设备")
        .backgroundColor("#33FFFFFF")
        .enabled(!this.settingsBusy && !this.confirmingClear && this.connCount === 0)
        .onClick(() => this.confirmClearPairedDevices())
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
          .enabled(this.pinPolicyLoaded && !this.settingsBusy)
          .onChange((isOn: boolean) => this.selectAudio(isOn))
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
            .enabled(this.pinPolicyLoaded && !this.settingsBusy && !this.nativeBusy)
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
            .enabled(!this.settingsBusy && !this.displayRestartPending && this.nativeReady && !this.nativeBusy && this.lastWidth > 0)
            .onClick(() => this.negotiateResolution())
          Button("重连应用")
            .fontSize(13)
            .backgroundColor("#33FFFFFF")
            .enabled(!this.settingsBusy && !this.nativeBusy)
            .onClick(() => this.applyResolutionNow())
        }
      }

      Flex({ wrap: FlexWrap.Wrap }) {
        Button("等比适配")
          .fontSize(13)
          .margin({ right: 8, bottom: 8 })
          .backgroundColor(this.fillScreen ? "#33FFFFFF" : "#2F6FED")
          .enabled(this.pinPolicyLoaded && !this.settingsBusy)
          .onClick(() => this.selectFillScreen(false))
        Button("铺满裁剪")
          .fontSize(13)
          .margin({ right: 8, bottom: 8 })
          .backgroundColor(this.fillScreen ? "#2F6FED" : "#33FFFFFF")
          .enabled(this.pinPolicyLoaded && !this.settingsBusy)
          .onClick(() => this.selectFillScreen(true))
        Button("隐藏面板")
          .fontSize(13)
          .enabled(this.receiverPhase === "MIRRORING" || this.mediaKind !== "")
          .onClick(() => this.setPanelVisible(false))
      }
      .width("100%")
      Text("等比适配保留完整画面；铺满会裁掉边缘。轻触画面显示控制。自动旋转遵循系统旋转开关，也可点横屏观看。")
        .fontSize(12)
        .fontColor("#AAAAAA")
        .width("100%")

      Text("本机屏幕 " + this.deviceSizeText + "。自动选择最高分辨率。流畅优先在 1080p 像素量以内优先选择支持 60 fps 的尺寸。当前目标最高 " +
        (this.requestedWidth * this.requestedHeight > 1920 * 1080 ? 30 : this.targetFps()) + " fps，实际尺寸和帧率由发送端协商。")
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
          .onLoad(() => this.bindSurface())
      }

      if (this.mediaKind === "video" && this.mediaVideo.id > 0) {
        // Recreate the platform player even if two requests carry the same URL.
        ForEach([this.mediaVideo.id], (_id: number) => {
          DirectMediaVideo({ command: this.mediaVideo, muted: !this.audioEnabled, fill: this.fillScreen })
        }, (id: number) => id.toString())
      } else if (this.mediaKind === "photo") {
        Stack() {
          if (this.mediaImage) {
            Image(this.mediaImage).width("100%").height("100%")
              .objectFit(this.fillScreen ? ImageFit.Cover : ImageFit.Contain)
          } else if (this.mediaImageError) {
            Text("系统无法显示这张照片").fontSize(16).fontColor(Color.White)
          }
        }.width("100%").height("100%").backgroundColor(Color.Black)
      } else if (this.mediaKind === "music") {
        Column({ space: 8 }) {
          if (this.mediaImage) {
            Image(this.mediaImage).width("36%").height("42%").objectFit(ImageFit.Contain)
          }
          Text(this.mediaTitle || "正在播放音乐").fontSize(24).fontColor(Color.White).maxLines(2)
          if (this.mediaArtist) { Text(this.mediaArtist).fontSize(18).fontColor("#EEEEEE").maxLines(2) }
          if (this.mediaAlbum) { Text(this.mediaAlbum).fontSize(15).fontColor("#BBBBBB").maxLines(2) }
          if (this.mediaPositionMs >= 0 || this.mediaDurationMs >= 0) {
            Text(this.musicTime(this.mediaPositionMs) + " / " + this.musicTime(this.mediaDurationMs))
              .fontSize(14).fontColor("#CCCCCC")
          }
        }.width("100%").height("100%").padding(16).justifyContent(FlexAlign.Center).backgroundColor(Color.Black)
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
                .enabled(this.receiverPhase === "STOPPED" && !this.settingsBusy)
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
                .id("receiverSettingsButton")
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
              Text(serviceText(this.receiverPhase, this.serviceName,
                this.mediaKind === "" && !this.settingsVisible && !this.diagnosticsVisible))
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
              .onClick(() => this.toggleDiagnostics())
          }
          .padding({ left: 28, right: 28, top: this.canRotate ? 12 : 40, bottom: 32 })
          .width("100%")
          .constraintSize({ maxWidth: 760 })
          .alignItems(HorizontalAlign.Start)
          .backgroundColor(this.canRotate ? Color.Transparent : "#B3000000")
        }
        .padding(this.controlInsets)
        .backgroundColor(this.canRotate ? "#B3000000" : Color.Transparent)
        .edgeEffect(this.canRotate ? EdgeEffect.Spring : EdgeEffect.None, { alwaysEnabled: true })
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
