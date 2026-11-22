// Mirror and connection notifications are delivered separately. The current
// native connection count takes precedence over a queued mirror notification.
export function sessionPhase(previous: string, connections: number,
  mirroring: boolean = previous === "MIRRORING"): string {
  if (previous === "STOPPED") return "STOPPED";
  if (connections === 0) return "WAITING";
  return mirroring ? "MIRRORING" : "CONNECTED";
}

// State values are supplied by the native DNS-SD responder.
export function discoveryStatus(state: number): string {
  switch (state) {
    case 1: return "离线，等待局域网";
    case 2: return "正在发布 AirPlay 服务";
    case 3: return "正在广播，等待连接";
    default: return "正在检查广播状态";
  }
}

export function serviceText(phase: string, name: string, homePane: boolean): string {
  if (phase === "STOPPED" || name.length === 0) return "";
  const title = "AirPlay 名称：" + name;
  if (phase !== "WAITING" || !homePane) return title;
  return title + "\nMac、iPhone 或 iPad 连入同一局域网后，在「控制中心 → 屏幕镜像」选择上方名称。" +
    "\nMac 可在「系统设置 → 显示器」中选择「用作 → 扩展显示器」。";
}

export function panelVisible(requested: boolean, phase: string): boolean {
  return requested || phase !== "MIRRORING";
}

export function pairingModeFromSetting(value: number | boolean): number {
  if (typeof value === "boolean") return value ? 1 : 0;
  if (value !== 0 && value !== 1 && value !== 2) throw new Error("配对设置无效");
  return value;
}
