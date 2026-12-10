import { AbilityConstant, UIAbility, Want } from '@kit.AbilityKit';
import { receiverRuntime } from '../services/ReceiverRuntime';
import libentry from 'libentry.so';
import { window } from '@kit.ArkUI';
import { hilog } from '@kit.PerformanceAnalysisKit';

import { BusinessError, deviceInfo } from '@kit.BasicServicesKit';

const DOMAIN: number = 0x0001;
const TAG: string = 'FlowCast';

export default class EntryAbility extends UIAbility {
  private abilityForeground: boolean = true;

  onCreate(want: Want, launchParam: AbilityConstant.LaunchParam): void {
    hilog.info(DOMAIN, TAG, 'EntryAbility onCreate');
  }

  onDestroy(): void {
    if (receiverRuntime.destroy(this.context)) libentry.stop();
    hilog.info(DOMAIN, TAG, 'EntryAbility onDestroy');
  }

  onWindowStageCreate(windowStage: window.WindowStage): void {
    hilog.info(DOMAIN, TAG, 'onWindowStageCreate');
    let mainWindow: window.Window | null = null;
    try {
      mainWindow = windowStage.getMainWindowSync();
      mainWindow.setWindowLayoutFullScreen(true).catch((err: BusinessError) => {
        hilog.warn(DOMAIN, TAG, 'fullscreen: %{public}s', err.message);
      });
      if (deviceInfo.deviceType === 'phone' || deviceInfo.deviceType === 'tablet') {
        // The receiver controls use a dark backdrop in both system color modes.
        mainWindow.setWindowSystemBarProperties({
          statusBarColor: '#00000000',
          statusBarContentColor: '#FFFFFF'
        }).catch((err: BusinessError) => {
          hilog.warn(DOMAIN, TAG, 'status bar: %{public}s', err.message);
        });
        mainWindow.setPreferredOrientation(window.Orientation.AUTO_ROTATION_RESTRICTED)
          .catch((err: BusinessError) => {
            hilog.warn(DOMAIN, TAG, 'orientation: %{public}s', err.message);
          });
      }
    } catch (e) {
      const err = e as BusinessError;
      hilog.warn(DOMAIN, TAG, 'window configuration: %{public}s', err.message);
    }
    if (receiverRuntime.attach(this.context, mainWindow, this.abilityForeground)) libentry.stop();
    windowStage.loadContent('pages/Index', (err) => {
      if (err.code) {
        hilog.error(DOMAIN, TAG, 'loadContent failed: %{public}s', JSON.stringify(err));
        return;
      }
      hilog.info(DOMAIN, TAG, 'loadContent succeeded');
    });

  }

  onWindowStageDestroy(): void {
    if (receiverRuntime.destroy(this.context)) libentry.stop();
    hilog.info(DOMAIN, TAG, 'onWindowStageDestroy');
  }

  onForeground(): void {
    this.abilityForeground = true;
    receiverRuntime.foreground(true, this.context);
    hilog.info(DOMAIN, TAG, 'onForeground');
  }

  onBackground(): void {
    this.abilityForeground = false;
    receiverRuntime.foreground(false, this.context);
    hilog.info(DOMAIN, TAG, 'onBackground');
  }

  onConfigurationUpdate(newConfig: object): void {
    hilog.info(DOMAIN, TAG, 'onConfigurationUpdate');
  }
}
