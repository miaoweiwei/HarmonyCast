/** One AirPlay display descriptor is advertised at a time. macOS derives its
 * scaled display choices from the selected input size. */
export interface DisplayMode {
  id: string;
  label: string;
  w: number;
  h: number;
}

export interface DisplayCapabilities {
  choices: DisplayMode[];
  maxFps: number;
  hevc: boolean;
  smoothFps: number;
  smoothHevc: boolean;
}

export type DecoderProbe = (w: number, h: number, fps: number, hevc: boolean) => boolean;

export function detectDisplayModes(width: number, height: number, supports: DecoderProbe,
  display60: boolean): DisplayCapabilities {
  // "auto" is the persisted id of the original 本机屏幕 setting.
  const candidates: DisplayMode[] = [
    { id: "auto", label: "本机屏幕", w: width, h: height },
    { id: "720p", label: "720p", w: 1280, h: 720 },
    { id: "1080p", label: "1080p", w: 1920, h: 1080 },
    { id: "1440p", label: "1440p", w: 2560, h: 1440 },
    { id: "4k", label: "4K", w: 3840, h: 2160 }
  ];
  const choices = candidates.filter(mode => mode.w > 0 && mode.h > 0 &&
    supports(mode.w, mode.h, 30, false));
  if (choices.length === 0) return { choices: [], maxFps: 30, hevc: false, smoothFps: 30, smoothHevc: false };

  const area = (mode: DisplayMode): number => mode.w * mode.h;
  const largest = (modes: DisplayMode[]): DisplayMode =>
    modes.reduce((best, mode) => area(mode) > area(best) ? mode : best);
  const low = choices.filter(mode => area(mode) <= 1920 * 1080);
  const fast = low.filter(mode => supports(mode.w, mode.h, 60, false));
  const smoothFast = display60 ? fast : [];
  const smallest = choices.reduce((best, mode) => area(mode) < area(best) ? mode : best);
  const smooth = smoothFast.length > 0 ? largest(smoothFast) : low.length > 0 ? largest(low) : smallest;
  const maximum = largest(choices);

  // The legacy modes share one service configuration for live size changes.
  // Smooth can start a new configuration if only some sizes support 60 fps.
  const maxFps = fast.length === low.length ? 60 : 30;
  const hevc = choices.every(mode => supports(mode.w, mode.h, area(mode) > 1920 * 1080 ? 30 : maxFps, true));
  const smoothFps = smoothFast.length > 0 ? 60 : 30;
  const smoothHevc = smoothFps === maxFps ? hevc : supports(smooth.w, smooth.h, smoothFps, true);
  choices.unshift({ id: "maximum", label: "自动", w: maximum.w, h: maximum.h },
    { id: "smooth", label: "流畅优先", w: smooth.w, h: smooth.h });
  return { choices: choices, maxFps: maxFps, hevc: hevc, smoothFps: smoothFps, smoothHevc: smoothHevc };
}
