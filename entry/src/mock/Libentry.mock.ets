// DevEco preview only. No sockets, native decoding, or real device state.
import type { CastStartConfig, CastStats, CastCallbacks, DiscoverySnapshot } from '../main/cpp/types/libentry';

let running: boolean = false;
let width: number = 1920;
let height: number = 1080;
let callbacks: CastCallbacks = {};
const NativeMock: Record<string, Object> = {
  'start': (config: CastStartConfig): number => {
    running = true;
    width = config.width ?? 1920;
    height = config.height ?? 1080;
    if (callbacks.onLog) {
      callbacks.onLog(1, 'DevEco 预览模拟，不接收真实投屏');
    }
    return 0;
  },
  'stop': (): void => { running = false; },
  'stopIfIdle': (): boolean => {
    if (!running) return false;
    running = false;
    return true;
  },
  'isRunning': (): boolean => running,
  'supportsVideoMode': (w: number, h: number, fps: number, _hevc: boolean): boolean =>
    w > 0 && h > 0 && w * h <= 3840 * 2160 && fps <= 60,
  'setAudioEnabled': (_enabled: boolean): boolean => true,
  'setDisplaySize': (w: number, h: number): boolean => { width = w; height = h; return true; },
  'requestDisplayUpdate': (_width: number, _height: number): number => -2,
  'setSurface': (id: string | number): boolean => {
    if (typeof id === 'number') return Number.isSafeInteger(id) && id > 0;
    return /^[0-9]{1,20}$/.test(id) && /[1-9]/.test(id) &&
      (id.length < 20 || id <= '18446744073709551615');
  },
  'setCallbacks': (value: CastCallbacks): boolean => { callbacks = value; return true; },
  'getMediaSnapshot': (_revision: number, _image: number): undefined => undefined,
  'reportMediaVideo': (_id: number, _position: number, _duration: number, _rate: number, _ready: boolean): void => {},
  'finishMediaVideo': (_id: number): void => {},
  'getServiceName': (): string => 'HarmonyCast（预览模拟）',
  'getDiscovery': (): DiscoverySnapshot => ({ state: 1, advertisedName: '' }),
  'getPairingPin': (): string => '',
  'clearPairedDevices': (keyfile: string): boolean => keyfile.length > 0,
  'getHttpPort': (): number => 0,
  'getStats': (): CastStats => ({
    nativeReady: false, nativeBusy: false, nativeStatus: 0, nativeRequestId: 0,
    nativeCompletedId: 0, nativeSession: 0, nativeRequestedWidth: 0, nativeRequestedHeight: 0,
    nativeCloseCount: 0, nativeCloseSession: 0, nativeCloseReason: 0, nativeCloseErrno: 0, nativeCloseBytes: 0, nativeCloseKind: 0,
    connections: 0, videoFrames: 0, audioFrames: 0,
    decodedFrames: 0, width: 0, height: 0, codec: 0,
    requestedWidth: width, requestedHeight: height, offeredWidth: 0, offeredHeight: 0
  })
};
export default NativeMock;
