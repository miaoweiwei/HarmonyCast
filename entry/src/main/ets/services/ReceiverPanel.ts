// Mirror and connection notifications are delivered separately. The current
// native connection count takes precedence over a queued mirror notification.
export function sessionPhase(previous: string, connections: number,
  mirroring: boolean = previous === "MIRRORING"): string {
  if (previous === "STOPPED") return "STOPPED";
  if (connections === 0) return "WAITING";
  return mirroring ? "MIRRORING" : "CONNECTED";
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
