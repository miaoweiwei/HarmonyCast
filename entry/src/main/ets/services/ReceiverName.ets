import { abilityAccessCtrl, common, Permissions } from "@kit.AbilityKit";
import { deviceInfo, settings } from "@kit.BasicServicesKit";
import { distributedDeviceManager } from "@kit.DistributedServiceKit";

const NAME_PERMISSION: Permissions = "ohos.permission.DISTRIBUTED_DATASYNC";

export class ReceiverName {
  private manager: distributedDeviceManager.DeviceManager | null = null;
  private listening: boolean = false;

  isGranted(ctx: common.UIAbilityContext): boolean {
    try {
      return abilityAccessCtrl.createAtManager().checkAccessTokenSync(ctx.applicationInfo.accessTokenId,
        NAME_PERMISSION) === abilityAccessCtrl.GrantStatus.PERMISSION_GRANTED;
    } catch (_) {
      return false;
    }
  }

  async request(ctx: common.UIAbilityContext): Promise<boolean> {
    const result = await abilityAccessCtrl.createAtManager().requestPermissionsFromUser(ctx, [NAME_PERMISSION]);
    return result.authResults[0] === abilityAccessCtrl.GrantStatus.PERMISSION_GRANTED;
  }

  read(ctx: common.UIAbilityContext, granted: boolean, onChange: () => void): string {
    if (granted) {
      try {
        if (this.manager === null) this.manager = distributedDeviceManager.createDeviceManager(ctx.abilityInfo.bundleName);
        const name = this.manager.getLocalDeviceName().trim();
        if (!this.listening) {
          try {
            this.manager.on("deviceNameChange", onChange);
            this.listening = true;
          } catch (_) { /* Foreground and service startup also re-read the name. */ }
        }
        if (name) return name;
      } catch (_) { /* Distributed services can be unavailable on some devices. */ }
    } else {
      this.close();
    }
    const fallback = deviceInfo.marketName || deviceInfo.productModel || "FlowCast";
    try {
      return settings.getValueSync(ctx, settings.general.DEVICE_NAME, fallback).trim() || fallback;
    } catch (_) {
      return fallback;
    }
  }

  close(): void {
    if (this.manager === null) return;
    try {
      if (this.listening) this.manager.off("deviceNameChange");
    } catch (_) { /* Permission may have been revoked. */ }
    try {
      distributedDeviceManager.releaseDeviceManager(this.manager);
    } catch (_) { /* The distributed service may have already stopped. */ }
    this.listening = false;
    this.manager = null;
  }
}
