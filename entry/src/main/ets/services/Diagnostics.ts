import type { CastStats } from '../../cpp/types/libentry/Index';
import { LifecycleState } from './SessionLifecycle';

export function redact(message: string): string {
  if (/\b(password|authorization|aeskey|ekey|secret|token|nonce|pin)\b/i.test(message)) return '[敏感字段日志已省略]';
  if (/^listening on TCP port [0-9]+ as '/.test(message)) return 'AirPlay 服务已启动';
  if (/\bclient\b/i.test(message)) return '发送端事件（设备名称和标识已省略）';
  return message.replace(/(?:[0-9a-f]{2}:){5}[0-9a-f]{2}/gi, '[MAC]')
    .replace(/\b(?:[0-9]{1,3}\.){3}[0-9]{1,3}\b/g, '[IPv4]')
    .replace(/(?:[0-9a-f]{0,4}:){2,}[0-9a-f:.%]+/gi, '[IPv6]')
    .replace(/\b[0-9a-f]{8}(?:-[0-9a-f]{4}){3}-[0-9a-f]{12}\b/gi, '[UUID]')
    .replace(/\b[0-9a-f]{16,}\b/gi, '[标识]').slice(0, 500);
}

export class FrameRates {
  receive: number = -1;
  decode: number = -1;
}

interface DiagnosticReport {
  schema: number;
  exportedAt: string;
  sdkApi: number;
  stats: CastStats | null;
  rates: FrameRates;
  lifecycle: LifecycleState;
  lastDisconnect: string;
  lastEventClose: string;
  events: string[];
  latency: string;
}

export class Diagnostics {
  stats: CastStats | null = null;
  rates: FrameRates = new FrameRates();
  events: string[] = [];
  eventRevision: number = 0;
  lastDisconnect: string = '尚未观察到连接结束';
  lastEventClose: string = '尚未观察到事件通道结束';
  private closeCount: number = 0;
  private baselineTime: number = 0;
  private baseline: CastStats | null = null;

  event(message: string): string {
    const safe = redact(message);
    this.events.push(new Date().toISOString() + ' ' + safe);
    if (this.events.length > 80) this.events.shift();
    this.eventRevision++;
    return safe;
  }

  sample(stats: CastStats, now: number): void {
    if (stats.nativeCloseCount > this.closeCount) {
      const causes: string[] = ['无', '对端 EOF', '空闲时收到未处理数据', '套接字错误', '控制连接所有者变化', '服务关闭', '请求超时', '响应格式无效', '请求被拒绝', '请求 I/O 失败'];
      const kinds: string[] = ['无', 'RTSP 前缀', 'HTTP 前缀', '其他文本前缀', '非文本前缀'];
      const cause = causes[stats.nativeCloseReason] ?? '未知';
      const kind = kinds[stats.nativeCloseKind] ?? '未知';
      this.lastEventClose = cause + '；会话代数 ' + stats.nativeCloseSession + '，errno=' + stats.nativeCloseErrno + '，有界窥探字节=' + stats.nativeCloseBytes + '，类型=' + kind;
      this.event('事件通道结束：' + this.lastEventClose);
    }
    this.closeCount = stats.nativeCloseCount;
    if (this.stats !== null && this.stats.connections > 0 && stats.connections === 0) {
      this.lastDisconnect = '连接已结束；发送端或网络原因未知，请结合生命周期事件';
      this.event(this.lastDisconnect);
    }
    const last = this.stats;
    const start = this.baseline;
    const elapsed = now - this.baselineTime;
    // A short poll can reveal a stream reset before the next two-second FPS update.
    if (last === null || start === null || stats.connections <= 0 || last.connections <= 0 ||
      stats.nativeSession !== last.nativeSession || stats.videoFrames < last.videoFrames ||
      stats.decodedFrames < last.decodedFrames || stats.width !== last.width ||
      stats.height !== last.height || stats.codec !== last.codec || elapsed <= 0 || elapsed > 5000) {
      this.rates = new FrameRates();
      this.baseline = stats;
      this.baselineTime = now;
    } else if (elapsed >= 2000) {
      const seconds = elapsed / 1000;
      this.rates.receive = (stats.videoFrames - start.videoFrames) / seconds;
      this.rates.decode = (stats.decodedFrames - start.decodedFrames) / seconds;
      this.baseline = stats;
      this.baselineTime = now;
    }
    this.stats = stats;
  }

  exportReport(lifecycle: LifecycleState, sdkApi: number): string {
    const safeState = new LifecycleState();
    safeState.active = lifecycle.active;
    safeState.foreground = lifecycle.foreground;
    safeState.keepScreenOn = lifecycle.keepScreenOn;
    safeState.taskId = lifecycle.taskId;
    safeState.taskState = lifecycle.taskState;
    safeState.detail = redact(lifecycle.detail);
    const s = this.stats;
    const safeStats: CastStats | null = s === null ? null : {
      nativeReady: s.nativeReady, nativeBusy: s.nativeBusy, nativeStatus: s.nativeStatus,
      nativeRequestId: s.nativeRequestId, nativeCompletedId: s.nativeCompletedId, nativeSession: s.nativeSession,
      nativeRequestedWidth: s.nativeRequestedWidth, nativeRequestedHeight: s.nativeRequestedHeight,
      nativeCloseCount: s.nativeCloseCount, nativeCloseSession: s.nativeCloseSession,
      nativeCloseReason: s.nativeCloseReason, nativeCloseErrno: s.nativeCloseErrno, nativeCloseBytes: s.nativeCloseBytes, nativeCloseKind: s.nativeCloseKind,
      requestedWidth: s.requestedWidth, requestedHeight: s.requestedHeight,
      offeredWidth: s.offeredWidth, offeredHeight: s.offeredHeight,
      connections: s.connections, videoFrames: s.videoFrames, audioFrames: s.audioFrames,
      decodedFrames: s.decodedFrames, width: s.width, height: s.height, codec: s.codec
    };
    const report: DiagnosticReport = {
      schema: 2, exportedAt: new Date().toISOString(), sdkApi: sdkApi,
      stats: safeStats, rates: this.rates, lifecycle: safeState,
      lastDisconnect: this.lastDisconnect, lastEventClose: this.lastEventClose, events: this.events, latency: '端到端延迟未测量'
    };
    return JSON.stringify(report, null, 2);
  }

  describe(lifecycle: LifecycleState): string {
    const s = this.stats;
    const rate = (v: number): string => v < 0 ? '尚未采样' : v.toFixed(1) + ' fps';
    let task = '未申请（无投屏会话）';
    if (lifecycle.taskState === 'requesting') task = '正在申请';
    if (lifecycle.taskState === 'active') task = '已申请，任务 ID ' + lifecycle.taskId;
    if (lifecycle.taskState === 'failed') task = '申请失败';
    if (lifecycle.taskState === 'release_failed') task = '释放失败，等待重试清理';
    if (lifecycle.taskState === 'cancelled') task = '系统已取消';
    if (lifecycle.taskState === 'suspended') task = '系统已暂停';
    return '应用：' + (lifecycle.foreground ? '前台' : '后台') +
      '\n投屏会话：' + (lifecycle.active ? '进行中' : '未连接') +
      '\n窗口保持亮屏：' + (lifecycle.keepScreenOn === null ? '未知（读取失败或窗口未就绪）' : (lifecycle.keepScreenOn ? '开启' : '关闭')) +
      '\n后台任务：' + task + (lifecycle.detail ? '\n说明：' + redact(lifecycle.detail) : '') +
      '\n接收帧率：' + rate(this.rates.receive) + '\n解码帧率：' + rate(this.rates.decode) +
      '\n编码：' + (s !== null && s.width > 0 ? (s.codec === 2 ? 'HEVC' : (s.codec === 1 ? 'H.264' : '未知')) : '等待码流') +
      '\n原生协商通道：' + (s !== null && s.nativeReady ? (s.nativeBusy ? '请求处理中' : '就绪') : '未就绪') +
      '\n最近事件通道结束：' + this.lastEventClose + '\n最近连接结束：' + this.lastDisconnect + '\n端到端延迟：未测量';
  }
}

export const diagnostics = new Diagnostics();
