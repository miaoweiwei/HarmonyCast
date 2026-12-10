import { common, wantAgent } from '@kit.AbilityKit';
import { backgroundTaskManager } from '@kit.BackgroundTasksKit';
import { avSession } from '@kit.AVSessionKit';
import { window } from '@kit.ArkUI';
import { deviceInfo } from '@kit.BasicServicesKit';
import { BusinessError } from '@kit.BasicServicesKit';
import { hilog } from '@kit.PerformanceAnalysisKit';
import { SessionLifecycle } from './SessionLifecycle';
import type { SessionResources } from './SessionLifecycle';
import { diagnostics } from './Diagnostics';
import libentry from 'libentry.so';

const TAG: string = 'FlowCast';

// API 26 adds the optional detail code to the cancellation notice.
interface TaskCancellation extends backgroundTaskManager.ContinuousTaskCancelInfo {
  detailedReason?: number;
}

export class ReceiverWindow implements SessionResources {
  readonly context: common.UIAbilityContext;
  readonly mainWindow: window.Window | null;
  manuallyStopped: boolean = false;
  private readonly lifecycle: SessionLifecycle;
  private readonly restoreOff: WeakSet<window.Window>;
  private originalKeep: boolean | null = null;
  private media: avSession.AVSession | null = null;
  private taskGranted: boolean = false;
  private receivingAllowed: boolean;
  private availabilityListener: ((allowed: boolean) => void) | null = null;
  private unsubscribe: Array<() => void> = [];
  private onCancel = (info: TaskCancellation): void => {
    if (!this.lifecycle.ownsResources(this)) return;
    const detail = info.detailedReason === undefined ? '' : '，细分 ' + info.detailedReason;
    this.lifecycle.cancelled(info.id, '后台任务被系统取消，原因码 ' + info.reason + detail);
  };
  private onSuspend = (info: backgroundTaskManager.ContinuousTaskSuspendInfo): void => {
    if (!this.lifecycle.ownsResources(this)) return;
    this.lifecycle.suspended(info.continuousTaskId, info.suspendState, '后台任务暂停，原因码 ' + info.suspendReason);
  };

  private onActive = (info: backgroundTaskManager.ContinuousTaskActiveInfo): void => {
    if (!this.lifecycle.ownsResources(this)) return;
    this.lifecycle.suspended(info.id, false, '');
  };

  constructor(context: common.UIAbilityContext, mainWindow: window.Window | null,
    lifecycle: SessionLifecycle, restoreOff: WeakSet<window.Window>, foreground: boolean) {
    this.context = context;
    this.mainWindow = mainWindow;
    this.lifecycle = lifecycle;
    this.restoreOff = restoreOff;
    this.receivingAllowed = foreground || deviceInfo.deviceType !== 'phone';
  }

  get canReceive(): boolean { return this.receivingAllowed; }

  onAvailabilityChange(listener: (allowed: boolean) => void): () => void {
    this.availabilityListener = listener;
    return () => {
      if (this.availabilityListener === listener) this.availabilityListener = null;
    };
  }

  attachListeners(): void {
    if (deviceInfo.sdkApiVersion >= 20) {
      try {
        backgroundTaskManager.on('continuousTaskCancel', this.onCancel);
        this.unsubscribe.push(() => backgroundTaskManager.off('continuousTaskCancel', this.onCancel));
        backgroundTaskManager.on('continuousTaskSuspend', this.onSuspend);
        this.unsubscribe.push(() => backgroundTaskManager.off('continuousTaskSuspend', this.onSuspend));
        backgroundTaskManager.on('continuousTaskActive', this.onActive);
        this.unsubscribe.push(() => backgroundTaskManager.off('continuousTaskActive', this.onActive));
      } catch (e) { this.logError('后台任务通知注册', e as BusinessError); }
    }
  }

  foreground(value: boolean): void {
    this.lifecycle.setForeground(value);
    // UIAbility background means the interface is no longer visible. A split-screen
    // focus change alone never comes through this callback.
    if (deviceInfo.deviceType === 'phone' && this.receivingAllowed !== value) {
      this.receivingAllowed = value;
      if (!value) {
        this.lifecycle.setActive(false);
        libentry.stop();
      }
      this.availabilityListener?.(value);
    }
    if (value && this.lifecycle.ownsResources(this) && deviceInfo.sdkApiVersion >= 20) {
      const queriedId = this.lifecycle.state.taskId;
      if (queriedId < 0) return;
      backgroundTaskManager.getAllContinuousTasks(this.context, true).then((tasks) => {
        if (!this.lifecycle.ownsResources(this) || queriedId !== this.lifecycle.state.taskId) return;
        let found = false;
        for (const task of tasks) {
          if (task.continuousTaskId === queriedId) {
            found = true;
            this.lifecycle.suspended(queriedId, task.suspendState, '系统报告后台任务已暂停');
          }
        }
        if (!found) this.lifecycle.cancelled(queriedId, '系统查询中已无此后台任务，原因未知');
      }).catch((e: BusinessError) => this.logError('查询后台任务', e));
    }
  }

  async start(): Promise<number> {
    const context = this.context;
    if (this.taskGranted || this.media !== null) await this.stop(-1);
    try {
      // This represents the real incoming video, not silent audio or a synthetic player.
      if (this.media === null) {
        this.media = await avSession.createAVSession(context, 'FlowCast', 'video');
        await this.media.setAVMetadata({ assetId: 'airplay-live', title: 'FlowCast 无线显示' });
        await this.media.setAVPlaybackState({ state: avSession.PlaybackState.PLAYBACK_STATE_PLAY });
        await this.media.activate();
      }
      const agent = await wantAgent.getWantAgent({
        wants: [{ bundleName: context.abilityInfo.bundleName, abilityName: 'EntryAbility' }],
        actionType: wantAgent.OperationType.START_ABILITY, requestCode: 0,
        actionFlags: [wantAgent.WantAgentFlags.UPDATE_PRESENT_FLAG]
      });
      if (deviceInfo.sdkApiVersion >= 22) {
        const request = new backgroundTaskManager.ContinuousTaskRequest();
        // AVSession playback submode belongs to the newer multimedia main mode (12).
        request.backgroundTaskModes = [backgroundTaskManager.BackgroundTaskMode.MODE_AV_PLAYBACK_AND_RECORD];
        request.backgroundTaskSubmodes = [backgroundTaskManager.BackgroundTaskSubmode.SUBMODE_AVSESSION_AUDIO_PLAYBACK];
        request.wantAgent = agent;
        if (!request.isModeSupported()) throw new Error('当前设备不支持所需媒体后台模式');
        const result = await backgroundTaskManager.startBackgroundRunning(context, request);
        this.taskGranted = true;
        if (result.continuousTaskId === undefined) throw new Error('系统未返回后台任务 ID');
        return result.continuousTaskId;
      }
      await backgroundTaskManager.startBackgroundRunning(context, backgroundTaskManager.BackgroundMode.AUDIO_PLAYBACK, agent);
      this.taskGranted = true;
      if (deviceInfo.sdkApiVersion >= 20) {
        const tasks = await backgroundTaskManager.getAllContinuousTasks(context, true);
        for (const task of tasks) if (task.abilityName === 'EntryAbility') return task.continuousTaskId;
      }
      return -1; // Accepted legacy API, which does not return an ID; never invent one.
    } catch (e) {
      await this.stop(-1);
      const err = e as BusinessError;
      throw new Error('code=' + err.code + ' ' + err.message);
    }
  }

  async stop(id: number): Promise<void> {
    if (id >= 0 || this.taskGranted) {
      const context = this.context;
      try {
        if (id >= 0 && deviceInfo.sdkApiVersion >= 15) await backgroundTaskManager.stopBackgroundRunning(context, id);
        else await backgroundTaskManager.stopBackgroundRunning(context);
      } catch (e) {
        this.logError('释放后台任务', e as BusinessError);
        let absent = false;
        if (deviceInfo.sdkApiVersion >= 20) {
          try {
            const tasks = await backgroundTaskManager.getAllContinuousTasks(context, true);
            absent = !tasks.some(task => id >= 0 ? task.continuousTaskId === id : task.abilityName === 'EntryAbility');
          } catch (queryError) { this.logError('核对后台任务释放结果', queryError as BusinessError); }
        }
        if (!absent) throw e as Error;
        diagnostics.event('系统已确认后台任务不存在');
      }
    }
    this.taskGranted = false;
    await this.releaseMedia();
  }

  async keepScreenOn(enabled: boolean): Promise<boolean | null> {
    const win = this.mainWindow;
    if (win === null) return null;
    try {
      const current = win.getWindowProperties().isKeepScreenOn;
      // If a previous stage's restore failed, the on value still belongs to us.
      if (this.originalKeep === null) this.originalKeep = current && !this.restoreOff.has(win);
      const desired = enabled || this.originalKeep;
      if (current !== desired) {
        if (!this.originalKeep) this.restoreOff.add(win);
        await win.setWindowKeepScreenOn(desired);
        diagnostics.event('窗口保持亮屏=' + desired);
      }
    } catch (e) {
      this.logError('窗口亮屏设置', e as BusinessError);
    }
    try {
      const actual = win.getWindowProperties().isKeepScreenOn;
      if (!actual) this.restoreOff.delete(win);
      return actual;
    } catch (e) {
      this.logError('读取窗口亮屏状态', e as BusinessError);
      return null;
    }
  }

  detachListeners(): void {
    this.availabilityListener = null;
    for (const off of this.unsubscribe) {
      try { off(); }
      catch (e) { this.logError('移除后台任务通知', e as BusinessError); }
    }
    this.unsubscribe = [];
  }

  private async releaseMedia(): Promise<void> {
    const media = this.media;
    if (media !== null) {
      try { await media.destroy(); }
      catch (e) { this.logError('释放媒体会话', e as BusinessError); throw e as Error; }
      this.media = null;
    }
  }

  private logError(operation: string, error: BusinessError): void {
    hilog.warn(0x0001, TAG, '%{public}s', diagnostics.event(operation + ' code=' + error.code + ' ' + error.message));
  }
}

export class ReceiverRuntime {
  readonly lifecycle: SessionLifecycle = new SessionLifecycle(null, (message: string) => {
    hilog.info(0x0001, TAG, '%{public}s', diagnostics.event(message));
  });
  private attached: ReceiverWindow | null = null;
  private readonly restoreOff: WeakSet<window.Window> = new WeakSet<window.Window>();

  get currentWindow(): ReceiverWindow | null { return this.attached; }

  attach(context: common.UIAbilityContext, mainWindow: window.Window | null, foreground: boolean = true): boolean {
    if (this.attached !== null && this.attached.mainWindow === mainWindow && this.attached.context === context) return false;
    const next = new ReceiverWindow(context, mainWindow, this.lifecycle, this.restoreOff, foreground);
    const previous = this.attached;
    this.attached = next;
    this.lifecycle.replaceWindow(next);
    if (!foreground) this.lifecycle.setForeground(false);
    previous?.detachListeners();
    next.attachListeners();
    return previous !== null;
  }

  foreground(value: boolean, context?: common.UIAbilityContext): void {
    const current = this.attached;
    if (current !== null && (context === undefined || current.context === context)) current.foreground(value);
  }

  destroy(context?: common.UIAbilityContext): boolean {
    const current = this.attached;
    if (current === null || (context !== undefined && current.context !== context)) return false;
    this.attached = null;
    this.lifecycle.replaceWindow(null);
    current.detachListeners();
    return true;
  }
}

export const receiverRuntime = new ReceiverRuntime();
