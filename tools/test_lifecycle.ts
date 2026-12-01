import assert from 'node:assert/strict';
import test from 'node:test';
import { registerHooks } from 'node:module';
import type { SessionResources } from '../entry/src/main/ets/services/SessionLifecycle.ts';
// ArkTS uses extensionless relative imports; resolve this one for native Node TS loading.
registerHooks({ resolve(specifier, context, nextResolve) {
  return nextResolve(specifier === './SessionLifecycle' ? specifier + '.ts' : specifier, context);
} });
const { SessionLifecycle, LifecycleState } = await import('../entry/src/main/ets/services/SessionLifecycle.ts');
const { Diagnostics, redact } = await import('../entry/src/main/ets/services/Diagnostics.ts');

class Resources implements SessionResources {
  starts = 0;
  stops: number[] = [];
  keep = false;
  originalKeep = false;
  fail = false;
  defer = false;
  release: ((id: number) => void) | null = null;
  entered: () => void = () => {};
  async start(): Promise<number> {
    this.starts++;
    this.entered();
    if (this.fail) throw new Error('denied code=9800002');
    if (this.defer) return new Promise(resolve => { this.release = resolve; });
    return 40 + this.starts;
  }
  async stop(id: number): Promise<void> { if (id >= 0) this.stops.push(id); }
  async keepScreenOn(enabled: boolean): Promise<boolean> {
    this.keep = enabled || this.originalKeep;
    return this.keep;
  }
}
function fixture() {
  const resources = new Resources(); const events: string[] = [];
  return { resources, events, policy: new SessionLifecycle(resources, s => events.push(s)) };
}

test('idle does not request a task; active foreground owns one real ID; stop restores window', async () => {
  const { resources: r, policy: p } = fixture();
  p.setForeground(true); await p.settled(); assert.equal(r.starts, 0);
  p.setActive(true); await p.settled(); assert.equal(p.state.taskId, 41); assert.equal(r.keep, true);
  p.setActive(true); p.setForeground(false); await p.settled();
  assert.equal(r.starts, 1); assert.equal(r.keep, false); assert.equal(p.state.taskId, 41);
  p.setForeground(true); await p.settled(); assert.equal(r.starts, 1); assert.equal(r.keep, true);
  p.setActive(false); await p.settled(); assert.deepEqual(r.stops, [41]); assert.equal(r.keep, false);
  assert.equal(p.state.taskState, 'idle'); assert.equal(p.state.taskId, -1);
});

test('original keep-on is preserved rather than forcing it off', async () => {
  const { resources: r, policy: p } = fixture(); r.originalKeep = true;
  p.setActive(true); await p.settled(); p.setActive(false); await p.settled(); assert.equal(r.keep, true);
});

test('late task grant after Stop is released', async () => {
  const { resources: r, policy: p } = fixture(); r.defer = true;
  const entered = new Promise<void>(resolve => { r.entered = resolve; });
  p.setActive(true); await entered; p.setActive(false); r.release!(77); await p.settled();
  assert.deepEqual(r.stops, [77]); assert.equal(p.state.taskId, -1); assert.equal(r.keep, false);
});

test('cancellation arriving before start promise resolves cannot leave a false active task', async () => {
  const { resources: r, policy: p } = fixture(); r.defer = true;
  const entered = new Promise<void>(resolve => { r.entered = resolve; });
  p.setActive(true); await entered; p.cancelled(77, 'system revoked'); r.release!(77); await p.settled();
  assert.equal(p.state.taskState, 'cancelled'); assert.equal(p.state.taskId, -1);
  assert.equal(r.starts, 1); assert.deepEqual(r.stops, [77]);
});

test('a foreground request may finish in background without leaving the window awake', async () => {
  const { resources: r, policy: p } = fixture(); r.defer = true;
  const entered = new Promise<void>(resolve => { r.entered = resolve; });
  p.setActive(true); await entered; p.setForeground(false); r.release!(88); await p.settled();
  assert.equal(p.state.taskId, 88); assert.equal(p.state.taskState, 'active'); assert.equal(r.keep, false);
  p.setActive(false); await p.settled(); assert.deepEqual(r.stops, [88]);
});

test('platform rejection does not spin retry; explicit retry may recover', async () => {
  const { resources: r, policy: p } = fixture(); r.fail = true;
  p.setActive(true); await p.settled(); assert.equal(p.state.taskState, 'failed'); assert.equal(p.state.taskId, -1);
  p.setActive(true); await p.settled(); assert.equal(r.starts, 1);
  p.setForeground(false); p.retry(); await p.settled(); assert.equal(r.starts, 1);
  r.fail = false; p.setForeground(true); await p.settled(); assert.equal(p.state.taskId, 42);
});

test('suspend/resume/cancel track the actual owner; an old cancellation cannot erase its replacement', async () => {
  const { resources: r, policy: p } = fixture(); p.setActive(true); await p.settled();
  p.suspended(41, true, 'policy suspended'); assert.equal(p.state.taskState, 'suspended');
  p.suspended(41, false, ''); assert.equal(p.state.taskState, 'active');
  p.cancelled(41, 'revoked'); assert.equal(p.state.taskState, 'cancelled');
  p.setActive(true); await p.settled(); assert.equal(r.starts, 1);
  p.retry(); await p.settled(); assert.equal(p.state.taskId, 42);
  p.cancelled(41, 'old notification'); assert.equal(p.state.taskId, 42);
});

const stats = (videoFrames: number, decodedFrames: number, connections = 1, session = 1) => ({
  nativeReady: true, nativeBusy: false, nativeStatus: 200, nativeRequestId: 1, nativeCompletedId: 1,
  nativeSession: session, nativeRequestedWidth: 1920, nativeRequestedHeight: 1080,
  nativeCloseCount: 0, nativeCloseSession: 0, nativeCloseReason: 0, nativeCloseErrno: 0, nativeCloseBytes: 0, nativeCloseKind: 0,
  requestedWidth: 1920, requestedHeight: 1080, offeredWidth: 1920, offeredHeight: 1080,
  connections, videoFrames, audioFrames: 0, decodedFrames, width: 1920, height: 1080, codec: 0
});

test('FPS uses counter deltas, resets on session replacement, disconnect, rollback and stale clocks', () => {
  const d = new Diagnostics(); d.sample(stats(0, 0), 1000); d.sample(stats(120, 118), 3000);
  assert.equal(d.rates.receive, 60); assert.equal(d.rates.decode, 59);
  d.sample(stats(140, 150, 1, 2), 4000); assert.equal(d.rates.receive, -1);
  d.sample(stats(200, 210, 0, 2), 6000); assert.equal(d.rates.decode, -1);
  assert.match(d.lastDisconnect, /未知/);
  d.sample(stats(0, 211, 1, 3), 7000); d.sample(stats(120, 329, 1, 3), 9000);
  assert.equal(d.rates.receive, 60);
  d.sample(stats(1, 330, 1, 3), 9500); assert.equal(d.rates.receive, -1);
  d.sample(stats(10, 340, 1, 3), 17000); assert.equal(d.rates.receive, -1);
  d.sample(stats(20, 350, 1, 3), 16000); assert.equal(d.rates.receive, -1);
});

test('a counter reset between FPS updates starts a fresh sampling window', () => {
  for (const reset of [stats(140, 190), stats(190, 140)]) {
    const d = new Diagnostics();
    d.sample(stats(0, 0), 1000);
    d.sample(stats(120, 120), 3000);
    d.sample(stats(180, 180), 4000);
    d.sample(reset, 4500);
    assert.equal(d.rates.receive, -1);
    assert.equal(d.rates.decode, -1);
    d.sample(stats(reset.videoFrames + 30, reset.decodedFrames + 29), 5000);
    assert.equal(d.rates.receive, -1);
    d.sample(stats(reset.videoFrames + 120, reset.decodedFrames + 118), 6500);
    assert.equal(d.rates.receive, 60);
    assert.equal(d.rates.decode, 59);
  }
});

test('renegotiating the input format invalidates FPS even if both counters have caught up', () => {
  for (const format of [{ width: 1280 }, { height: 720 }, { codec: 2 }]) {
    const d = new Diagnostics();
    d.sample(stats(0, 0), 1000);
    d.sample(stats(120, 120), 3000);
    d.sample({ ...stats(140, 139), ...format }, 3500);
    assert.equal(d.rates.receive, -1);
    d.sample({ ...stats(260, 257), ...format }, 5500);
    assert.equal(d.rates.receive, 60);
    assert.equal(d.rates.decode, 59);
  }
});

test('codec labels follow native values 1=H.264, 2=HEVC, with unknown kept explicit', () => {
  const d = new Diagnostics(); const state = new LifecycleState();
  for (const [codec, label] of [[1, 'H.264'], [2, 'HEVC'], [0, '未知']] as const) {
    d.sample({ ...stats(120, 118), codec }, 1000);
    assert.equal(d.describe(state).includes('编码：' + label), true);
  }
});

test('diagnostic events and lifecycle details redact identities, addresses and secrets; history is bounded', () => {
  const d = new Diagnostics();
  for (let i = 0; i < 100; i++) d.event('event ' + i);
  assert.equal(d.events.length, 80); assert.equal(d.events.some(e => e.endsWith('event 0')), false);
  for (const input of ['client Private-Mac / Mac16,7', 'aeskey=deadbeef', 'nonce=hello',
    'peer 192.0.2.10:5000', '02:00:00:00:00:01', '2001:db8::1', 'e0ff8a27-6738-3d56-8a16-cc53aacee925']) d.event(input);
  const state = new LifecycleState(); state.detail = 'peer 192.0.2.10 2001:db8::1';
  d.sample(Object.assign(stats(120, 118), { deviceName: "private-extra-field" }), 1000);
  const text = d.exportReport(state, 26); assert.equal(text.includes("private-extra-field"), false);
  for (const value of ['Private-Mac', 'deadbeef', 'hello', '192.0.2.10', '02:00:00:00:00:01', '2001:db8::1', 'e0ff8a27-6738-3d56-8a16-cc53aacee925']) assert.equal(text.includes(value), false, value);
  const report = JSON.parse(text); assert.equal(report.schema, 2); assert.equal(report.latency, '端到端延迟未测量');
  assert.equal(redact("listening on TCP port 7000 as 'Personalized receiver'"), 'AirPlay 服务已启动');
  assert.equal(redact('x'.repeat(800)).length, 500);
});

test('grant-time pause is retained and unrelated notifications cannot overwrite it', async () => {
  const { resources: r, policy: p } = fixture(); r.defer = true;
  const entered = new Promise<void>(resolve => { r.entered = resolve; });
  p.setActive(true); await entered;
  p.suspended(77, true, 'early pause'); p.suspended(76, false, 'old task');
  r.release!(77); await p.settled();
  assert.equal(p.state.taskState, 'suspended'); assert.equal(p.state.detail, 'early pause');
  p.setActive(false); await p.settled();
});

test('grant-time resume replaces pause but cannot revive a cancelled task', async () => {
  for (const cancel of [false, true]) {
    const { resources: r, policy: p } = fixture(); r.defer = true;
    const entered = new Promise<void>(resolve => { r.entered = resolve; });
    p.setActive(true); await entered; p.suspended(77, true, 'pause');
    if (cancel) p.cancelled(77, 'revoked');
    p.suspended(77, false, 'resume'); p.cancelled(76, 'old task');
    r.release!(77); await p.settled();
    assert.equal(p.state.taskState, cancel ? 'cancelled' : 'active');
    assert.equal(p.state.taskId, cancel ? -1 : 77);
    p.setActive(false); await p.settled();
  }
});

test('unknown window state and cleanup failure remain explicit in diagnostics', () => {
  const d = new Diagnostics(); const state = new LifecycleState();
  state.keepScreenOn = null; state.taskState = 'release_failed'; state.taskId = 77;
  assert.match(d.describe(state), /窗口保持亮屏：未知/);
  assert.match(d.describe(state), /释放失败/);
  const exported = JSON.parse(d.exportReport(state, 26));
  assert.equal(exported.lifecycle.keepScreenOn, null); assert.equal(exported.lifecycle.taskId, 77);
});

test('event closure diagnostics retain numeric evidence without packet contents', () => {
  const d = new Diagnostics();
  const s = { ...stats(10, 9), nativeCloseCount: 1, nativeCloseSession: 7,
    nativeCloseReason: 2, nativeCloseErrno: 0, nativeCloseBytes: 16, nativeCloseKind: 3 };
  d.sample(s, 1000); d.sample({ ...s, nativeSession: 8 }, 3000);
  assert.equal(d.events.filter(e => e.includes('事件通道结束')).length, 1);
  const report = JSON.parse(d.exportReport(new LifecycleState(), 26));
  assert.equal(report.stats.nativeCloseReason, 2); assert.equal(report.stats.nativeCloseBytes, 16);
  assert.match(report.lastEventClose, /空闲时收到未处理数据/);
  assert.match(d.describe(new LifecycleState()), /最近事件通道结束/);
});

test('late cancellation cannot erase failed cleanup of remaining session resources', async () => {
  const { resources: r, policy: p } = fixture();
  let rejectStop = true;
  r.stop = async (id: number): Promise<void> => {
    if (rejectStop) throw new Error('media cleanup still pending');
    if (id >= 0) r.stops.push(id);
  };
  p.setActive(true); await p.settled();
  p.setActive(false); await p.settled();
  assert.equal(p.state.taskState, 'release_failed');
  p.cancelled(41, 'system task was cancelled');
  assert.equal(p.state.taskState, 'release_failed');
  assert.equal(p.state.taskId, 41);
  assert.match(p.state.detail, /media cleanup/);
  rejectStop = false; p.retry(); await p.settled();
  assert.equal(p.state.taskState, 'idle'); assert.equal(p.state.taskId, -1);
  assert.deepEqual(r.stops, [41]);
});
