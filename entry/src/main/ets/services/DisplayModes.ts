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
}

export type DecoderProbe = (w: number, h: number, fps: number, hevc: boolean) => boolean;

export function detectDisplayModes(width: number, height: number, supports: DecoderProbe): DisplayCapabilities {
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
  if (choices.length === 0) return { choices: [], maxFps: 30, hevc: false };

  // The service's FPS base and HEVC feature bit are shared across live size
  // changes. Keep them valid for every offered mode, including the native screen.
  const area1080 = 1920 * 1080;
  const maxFps = choices.every(mode => mode.w * mode.h > area1080 || supports(mode.w, mode.h, 60, false)) ? 60 : 30;
  const hevc = choices.every(mode => supports(mode.w, mode.h, mode.w * mode.h > area1080 ? 30 : maxFps, true));
  let largest = choices[0];
  for (const mode of choices) {
    if (mode.w * mode.h > largest.w * largest.h) largest = mode;
  }
  choices.unshift({ id: "maximum", label: "自动", w: largest.w, h: largest.h });
  return { choices: choices, maxFps: maxFps, hevc: hevc };
}
