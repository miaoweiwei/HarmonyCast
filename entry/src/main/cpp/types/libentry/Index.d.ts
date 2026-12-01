export interface CastStartConfig {
  name?: string;
  mac?: string;
  keyfile?: string;
  width?: number;
  height?: number;
  refreshRate?: number;
  maxFps?: number;
  overscanned?: number;
  /** Local playback only: 0 silences output without rejecting AirPlay audio. */
  audioEnabled?: number;
  pin?: number;
  h265?: number;
  logLevel?: number;
}

export interface VideoInfo {
  isH265: boolean;
  width: number;
  height: number;
  widthSource: number;
  heightSource: number;
  xOffset: number;
  yOffset: number;
}

export interface AudioFormat {
  ct: number;
  samplesPerFrame: number;
  sampleRate: number;
  channels: number;
}

export interface AudioFrame {
  data: ArrayBuffer;
  ct: number;
  pts: number;
}

export interface CastStats {
  nativeReady: boolean;
  nativeBusy: boolean;
  nativeStatus: number;
  nativeRequestId: number;
  nativeCompletedId: number;
  nativeSession: number;
  nativeRequestedWidth: number;
  nativeRequestedHeight: number;
  nativeCloseCount: number;
  nativeCloseSession: number;
  nativeCloseReason: number;
  nativeCloseErrno: number;
  nativeCloseBytes: number;
  nativeCloseKind: number;
  requestedWidth: number;
  requestedHeight: number;
  offeredWidth: number;
  offeredHeight: number;
  connections: number;
  videoFrames: number;
  audioFrames: number;
  decodedFrames: number;
  width: number;
  height: number;
  codec: number;
}

export interface CastCallbacks {
  onVideoInfo?: (info: VideoInfo) => void;
  onAudioFormat?: (fmt: AudioFormat) => void;
  onAudioFrame?: (frame: AudioFrame) => void;
  onConnCount?: (count: number) => void;
  onClient?: (name: string, model: string, deviceId: string) => void;
  onMirrorRunning?: (running: boolean) => void;
  onLog?: (level: number, msg: string) => void;
}

export const start: (config: CastStartConfig) => number;
export const stop: () => void;
/** Stop only a running receiver with no transports or pending pairing challenge. */
export const stopIfIdle: () => boolean;
/** Hardware decoder support for the requested input dimensions, rate and codec. */
export const supportsVideoMode: (width: number, height: number, fps: number, hevc: boolean) => boolean;
export const setAudioEnabled: (enabled: boolean) => boolean;
/** Update the next display handshake without interrupting existing media. */
export const setDisplaySize: (width: number, height: number) => boolean;
/** 0 queues native AirPlay updateDisplayInfo; a reply is not an exact-size guarantee. */
export const requestDisplayUpdate: (width: number, height: number) => number;
export const isRunning: () => boolean;
export const getStats: () => CastStats;
export const getServiceName: () => string;
export interface DiscoverySnapshot {
  state: number;
  advertisedName: string;
}
export const getDiscovery: () => DiscoverySnapshot;
export const getPairingPin: () => string;
/** Clear persisted sender trust when idle or stopped. Takes the same base keyfile as start. */
export const clearPairedDevices: (keyfile: string) => boolean;
export const getHttpPort: () => number;
/** Attach the XComponent decimal surface ID. Legacy safe positive integers are also accepted. */
export const setSurface: (surfaceId: string | number) => boolean;
/** Replace the current handlers. Pass an empty object to unsubscribe. */
export const setCallbacks: (callbacks: CastCallbacks) => boolean;

export interface DirectVideoCommand {
  id: number;
  url: string;
  startFraction: number;
  rate: number;
  seekSeconds: number;
  seekRevision: number;
}

export interface MediaSnapshot {
  revision: number;
  kind: string;
  imageId: number;
  imageData?: ArrayBuffer;
  title: string;
  artist: string;
  album: string;
  positionMs: number;
  durationMs: number;
  video?: DirectVideoCommand;
}

export const getMediaSnapshot: (knownRevision: number, knownImageId: number) => MediaSnapshot | undefined;
export const reportMediaVideo: (id: number, position: number, duration: number, rate: number, ready: boolean) => void;
export const finishMediaVideo: (id: number) => void;
