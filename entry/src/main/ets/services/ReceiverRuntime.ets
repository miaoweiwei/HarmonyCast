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

export class ReceiverRuntime implements SessionResources {
  lifecycle: SessionLifecycle = new SessionLifecycle(this, (message: string) => {
    hilog.info(0x0001, 'HarmonyCast', '%{public}s', diagnostics.event(message));
  });
  private context: common.UIAbilityContext | null = null;
  private mainWindow: window.Window | null = null;
  private originalKeep: boolean = false;
  private media: avSession.AVSession | null = null;
  private taskGranted: boolean = false;
  private listening: boolean = false;
  private onCancel = (info: backgroundTaskManager.ContinuousTaskCancelInfo): void => {
    this.lifecycle.cancelled(info.id, '后台任务被系统取消，原因码 ' + info.reason + '，细分 ' + info.detailedReason);
  };
  private onSuspend = (info: backgroundTaskManager.ContinuousTaskSuspendInfo): void => {
    this.lifecycle.suspended(info.continuousTaskId, info.suspendState, '后台任务暂停，原因码 ' + info.suspendReason);
  };

  private onActive = (info: backgroundTaskManager.ContinuousTaskActiveInfo): void => {
    this.lifecycle.suspended(info.id, false, '');
  };

  attach(context: common.UIAbilityContext, mainWindow: window.Window): void {
    this.context = context;
    this.mainWindow = mainWindow;
    this.originalKeep = mainWindow.getWindowProperties().isKeepScreenOn;
    if (deviceInfo.sdkApiVersion >= 20 && !this.listening) {
      try {
        backgroundTaskManager.on('continuousTaskCancel', this.onCancel);
        backgroundTaskManager.on('continuousTaskSuspend', this.onSuspend);
        backgroundTaskManager.on('continuousTaskActive', this.onActive);
        this.listening = true;
      } catch (e) { this.logError('后台任务通知注册', e as BusinessError); }
    }
  }

  foreground(value: boolean): void {
    this.lifecycle.setForeground(value);
    if (value && this.context !== null && deviceInfo.sdkApiVersion >= 20) {
      const queriedId = this.lifecycle.state.taskId;
      backgroundTaskManager.getAllContinuousTasks(this.context, true).then((tasks) => {
        if (queriedId < 0 || queriedId !== this.lifecycle.state.taskId) return;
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
    if (context === null) throw new Error('窗口上下文尚未就绪');
    if (this.taskGranted || this.media !== null) await this.stop(-1);
    try {
      // This represents the real incoming video, not silent audio or a synthetic player.
      if (this.media === null) {
        this.media = await avSession.createAVSession(context, 'HarmonyCast', 'video');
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
      if (context === null) throw new Error('清理后台任务所需上下文不可用');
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
      const desired = enabled || this.originalKeep;
      if (win.getWindowProperties().isKeepScreenOn !== desired) {
        await win.setWindowKeepScreenOn(desired);
        diagnostics.event('窗口保持亮屏=' + desired);
      }
      return win.getWindowProperties().isKeepScreenOn;
    } catch (e) {
      this.logError('窗口亮屏设置', e as BusinessError);
      try { return win.getWindowProperties().isKeepScreenOn; }
      catch (readError) { this.logError('读取窗口亮屏状态', readError as BusinessError); return null; }
    }
  }

  destroy(): void {
    this.lifecycle.setActive(false);
    this.lifecycle.settled().then(() => {
      if (this.lifecycle.state.taskState === 'release_failed') return;
      if (this.listening) {
        backgroundTaskManager.off('continuousTaskCancel', this.onCancel);
        backgroundTaskManager.off('continuousTaskSuspend', this.onSuspend);
        backgroundTaskManager.off('continuousTaskActive', this.onActive);
        this.listening = false;
      }
      this.mainWindow = null;
      this.context = null;
    }).catch((e: BusinessError) => this.logError('销毁会话资源', e));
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
    hilog.warn(0x0001, 'HarmonyCast', '%{public}s', diagnostics.event(operation + ' code=' + error.code + ' ' + error.message));
  }
}

export const receiverRuntime = new ReceiverRuntime();
