import assert from 'node:assert/strict';
import test from 'node:test';
import { registerHooks, stripTypeScriptTypes } from 'node:module';
import { readFileSync } from 'node:fs';
import { fileURLToPath } from 'node:url';

// Load the real SDK adapter with API substitutes; these are not device-grant tests.
type Task = { abilityName: string; continuousTaskId: number; suspendState: boolean };
type Listener = (info: { id: number; reason: number; detailedReason?: number }) => void;
const state = { starts: 0, stops: 0, mediaCreated: 0, mediaDestroyed: 0, missingId: false, failStop: false, failQuery: false, failKeepOff: false, failRead: false, failMedia: false,
  stopGate: null as (() => Promise<void>) | null, queryGate: null as (() => Promise<Task[]>) | null,
  stopContexts: [] as object[], startContexts: [] as object[], listeners: new Map<string, Set<Listener>>(),
  tasks: [] as Task[] };
class Request {
  backgroundTaskModes: number[] = [];
  backgroundTaskSubmodes: number[] = [];
  wantAgent = {};
  isModeSupported() { return true; }
}
const backgroundTaskManager = {
  ContinuousTaskRequest: Request,
  BackgroundTaskMode: { MODE_AUDIO_PLAYBACK: 2, MODE_AV_PLAYBACK_AND_RECORD: 12 },
  BackgroundTaskSubmode: { SUBMODE_AVSESSION_AUDIO_PLAYBACK: 5 },
  BackgroundMode: { AUDIO_PLAYBACK: 2 },
  on(kind: string, cb: Listener) {
    if (!state.listeners.has(kind)) state.listeners.set(kind, new Set());
    state.listeners.get(kind)!.add(cb);
  },
  off(kind: string, cb: Listener) { state.listeners.get(kind)?.delete(cb); },
  async startBackgroundRunning(context: object, request: Request) {
    // Independent API contract from OpenHarmony's public correspondence table.
    assert.deepEqual(request.backgroundTaskModes, [12]);
    assert.deepEqual(request.backgroundTaskSubmodes, [5]);
    state.starts++;
    state.startContexts.push(context);
    state.tasks = [{ abilityName: 'EntryAbility', continuousTaskId: 731, suspendState: false }];
    return state.missingId ? {} : { continuousTaskId: 731 };
  },
  async stopBackgroundRunning(context: object) {
    state.stops++;
    state.stopContexts.push(context);
    if (state.stopGate) await state.stopGate();
    if (state.failStop) throw Object.assign(new Error('stop rejected'), { code: 9800003 });
    state.tasks = [];
  },
  async getAllContinuousTasks() {
    if (state.queryGate) return state.queryGate();
    if (state.failQuery) throw new Error('query unavailable');
    return state.tasks;
  }
};
const avSession = {
  PlaybackState: { PLAYBACK_STATE_PLAY: 2 },
  async createAVSession(_context: object, name: string, type: string) {
    assert.equal(type, 'video'); assert.equal(name, 'HarmonyCast'); state.mediaCreated++;
    return { async setAVMetadata() {}, async setAVPlaybackState() {}, async activate() {},
      async destroy() {
        if (state.failMedia) throw new Error('media destroy rejected');
        state.mediaDestroyed++;
      } };
  }
};
const wantAgent = { OperationType: { START_ABILITY: 1 }, WantAgentFlags: { UPDATE_PRESENT_FLAG: 1 },
  async getWantAgent(info: { wants: { bundleName: string }[] }) {
    assert.equal(info.wants[0].bundleName, 'com.example.receiver');
    return {};
  } };
const nameDevice = {
  label: 'Desk phone', listener: null as null | (() => void), registrations: 0, releases: 0,
  getLocalDeviceName() { return this.label; },
  on(event: string, listener: () => void) {
    assert.equal(event, 'deviceNameChange');
    this.registrations++;
    this.listener = listener;
  },
  off() { this.listener = null; }
};
const distributedDeviceManager = {
  createDeviceManager() { return nameDevice; },
  releaseDeviceManager() { nameDevice.releases++; }
};
const native = { stops: 0, stop() { this.stops++; } };
const deviceInfo = { sdkApiVersion: 26, deviceType: 'phone' };
Reflect.set(globalThis, '__hcSdk', { backgroundTaskManager, avSession, wantAgent, distributedDeviceManager, native, deviceInfo });
const sources: Record<string, string> = {
  'libentry.so': 'export default globalThis.__hcSdk.native;',
  '@kit.AbilityKit': 'export const AbilityConstant={},Want={};export class UIAbility{};export const common={};export const Permissions={};export const abilityAccessCtrl={};export const wantAgent=globalThis.__hcSdk.wantAgent;',
  '@kit.DistributedServiceKit': 'export const distributedDeviceManager=globalThis.__hcSdk.distributedDeviceManager;',
  '@kit.BackgroundTasksKit': 'export const backgroundTaskManager=globalThis.__hcSdk.backgroundTaskManager;',
  '@kit.AVSessionKit': 'export const avSession=globalThis.__hcSdk.avSession;',
  '@kit.ArkUI': 'export const window={};',
  '@kit.BasicServicesKit': 'export const settings={general:{DEVICE_NAME:"name"},getValueSync(){return "Public model";}};export const deviceInfo=globalThis.__hcSdk.deviceInfo;export class BusinessError extends Error{};',
  '@kit.PerformanceAnalysisKit': 'export const hilog={info(){},warn(){}};'
};
registerHooks({
  resolve(specifier, context, nextResolve) {
    if (sources[specifier]) return { url: 'data:text/javascript,' + encodeURIComponent(sources[specifier]), shortCircuit: true };
    if (specifier === './SessionLifecycle' || specifier === './Diagnostics') return nextResolve(specifier + '.ts', context);
    if (specifier === '../services/ReceiverRuntime') return nextResolve(specifier + '.ets', context);
    return nextResolve(specifier, context);
  },
  load(url, context, nextLoad) {
    if (url.endsWith('/ReceiverRuntime.ets') || url.endsWith('/ReceiverName.ets') || url.endsWith('/EntryAbility.ets')) return { format: 'module', shortCircuit: true,
      source: stripTypeScriptTypes(readFileSync(fileURLToPath(url), 'utf8')) };
    return nextLoad(url, context);
  }
});
const { ReceiverRuntime, receiverRuntime } = await import('../entry/src/main/ets/services/ReceiverRuntime.ets');
const { default: EntryAbility } = await import('../entry/src/main/ets/entryability/EntryAbility.ets');
const { ReceiverName } = await import('../entry/src/main/ets/services/ReceiverName.ets');

test('authorized device names follow renames and revocation restores the public name', () => {
  const name = new ReceiverName();
  const ctx = { abilityInfo: { bundleName: 'com.example.receiver' } };
  let changes = 0;
  const changed = () => { changes++; };
  assert.equal(name.read(ctx, false, changed), 'Public model');
  assert.equal(nameDevice.registrations, 0);
  assert.equal(name.read(ctx, true, changed), 'Desk phone');
  nameDevice.label = 'Office display';
  nameDevice.listener?.();
  assert.equal(changes, 1);
  assert.equal(name.read(ctx, true, changed), 'Office display');
  assert.equal(nameDevice.registrations, 1);
  assert.equal(name.read(ctx, false, changed), 'Public model');
  assert.equal(nameDevice.listener, null);
  name.close();
  assert.equal(nameDevice.releases, 1);
});

function windowFixture(originalKeep = false) {
  let keep = originalKeep;
  const context = { abilityInfo: { bundleName: 'com.example.receiver' } };
  const win = { getWindowProperties() {
    if (state.failRead) throw new Error('window read unavailable');
    return { isKeepScreenOn: keep };
  }, async setWindowKeepScreenOn(value: boolean) {
    if (!value && state.failKeepOff) throw new Error('window restore rejected');
    keep = value;
  } };
  return { context, win, getKeep: () => keep };
}

function fixture(originalKeep = false) {
  state.starts = state.stops = state.mediaCreated = state.mediaDestroyed = 0;
  state.missingId = state.failStop = state.failQuery = state.failKeepOff = state.failRead = state.failMedia = false;
  state.stopGate = state.queryGate = null;
  state.stopContexts = []; state.startContexts = []; state.listeners.clear(); state.tasks = [];
  const runtime = new ReceiverRuntime();
  const window = windowFixture(originalKeep);
  runtime.attach(window.context, window.win);
  return { runtime, ...window };
}

test('cancellation diagnostics work with the API 22 notice and preserve an optional detail code of zero', async () => {
  for (const detail of [undefined, 0]) {
    const { runtime, context } = fixture();
    runtime.lifecycle.setActive(true);
    await runtime.lifecycle.settled();
    const [cancel] = state.listeners.get('continuousTaskCancel')!;
    cancel(detail === undefined ? { id: 731, reason: 1 } : { id: 731, reason: 1, detailedReason: detail });
    assert.equal(runtime.lifecycle.state.detail, detail === undefined ? '后台任务被系统取消，原因码 1' :
      '后台任务被系统取消，原因码 1，细分 0');
    runtime.destroy(context);
    await runtime.lifecycle.settled();
  }
});

test('rapid reopen keeps the replacement window attached after the retiring task stops', async () => {
  const old = fixture();
  const r = old.runtime;
  r.lifecycle.setActive(true); await r.lifecycle.settled();
  const stopEntered = Promise.withResolvers<void>();
  const stopCompletes = Promise.withResolvers<void>();
  state.stopGate = () => { stopEntered.resolve(); return stopCompletes.promise; };
  r.destroy(old.context);
  await stopEntered.promise;
  const next = windowFixture();
  r.attach(next.context, next.win);
  stopCompletes.resolve(); await r.lifecycle.settled();
  r.lifecycle.setActive(true); await r.lifecycle.settled();
  assert.equal(r.lifecycle.state.taskState, 'active', r.lifecycle.state.detail);
  assert.equal(state.startContexts[1], next.context);
  assert.equal(state.stopContexts[0], old.context);
  assert.equal(old.getKeep(), false); assert.equal(next.getKeep(), true);
  for (const callbacks of state.listeners.values()) assert.equal(callbacks.size, 1);
  r.destroy(next.context); await r.lifecycle.settled();
  assert.equal(state.mediaCreated, 2); assert.equal(state.mediaDestroyed, 2);
  assert.equal(state.tasks.length, 0); assert.equal(next.getKeep(), false);
  for (const callbacks of state.listeners.values()) assert.equal(callbacks.size, 0);
});

test('old ability callbacks and a late system query cannot cancel a replacement with the same task ID', async () => {
  const old = fixture();
  const r = old.runtime;
  r.lifecycle.setActive(true); await r.lifecycle.settled();
  const oldCancel = [...state.listeners.get('continuousTaskCancel')!][0];
  const query = Promise.withResolvers<Task[]>();
  state.queryGate = () => query.promise;
  r.foreground(true, old.context);
  const next = windowFixture();
  r.attach(next.context, next.win);
  r.lifecycle.setActive(true); await r.lifecycle.settled();
  assert.equal(state.starts, 2);
  oldCancel({ id: 731, reason: 1, detailedReason: 1 });
  query.resolve([]); await new Promise(resolve => setImmediate(resolve));
  r.foreground(false, old.context); r.destroy(old.context); await r.lifecycle.settled();
  assert.equal(r.lifecycle.state.taskState, 'active');
  assert.equal(r.lifecycle.state.foreground, true); assert.equal(next.getKeep(), true);
  assert.equal(old.getKeep(), false);
  r.destroy(next.context); await r.lifecycle.settled();
});

test('reopened sessions retry failed cleanup with its original context before requesting a replacement', async () => {
  const old = fixture();
  const r = old.runtime;
  r.lifecycle.setActive(true); await r.lifecycle.settled();
  state.failStop = true;
  r.destroy(old.context); await r.lifecycle.settled();
  const next = windowFixture();
  r.attach(next.context, next.win);
  r.lifecycle.setActive(true); await r.lifecycle.settled();
  assert.equal(r.lifecycle.state.taskState, 'release_failed');
  assert.equal(state.starts, 1);
  state.failStop = false;
  r.lifecycle.retry(); await r.lifecycle.settled();
  assert.equal(r.lifecycle.state.taskState, 'active');
  assert.equal(state.startContexts[1], next.context);
  for (const context of state.stopContexts) assert.equal(context, old.context);
  r.destroy(next.context); await r.lifecycle.settled();
  assert.equal(state.mediaDestroyed, 2);
});

test('a reused window restores its original off state after a previous stage failed to release keep-on', async () => {
  const old = fixture();
  const r = old.runtime;
  r.lifecycle.setActive(true); await r.lifecycle.settled();
  state.failKeepOff = true;
  r.destroy(old.context); await r.lifecycle.settled();
  assert.equal(old.getKeep(), true);

  const other = windowFixture(true);
  r.attach(other.context, other.win);
  r.lifecycle.setActive(true); await r.lifecycle.settled();
  r.destroy(other.context); await r.lifecycle.settled();
  assert.equal(other.getKeep(), true);

  const next = windowFixture();
  state.failKeepOff = false;
  r.attach(next.context, old.win);
  r.lifecycle.setActive(true); await r.lifecycle.settled();
  r.destroy(next.context); await r.lifecycle.settled();
  assert.equal(old.getKeep(), false);
  await old.win.setWindowKeepScreenOn(true);
  r.attach(next.context, old.win);
  r.lifecycle.setActive(true); await r.lifecycle.settled();
  r.destroy(next.context); await r.lifecycle.settled();
  assert.equal(old.getKeep(), true);
});

test('stage teardown stops its receiver even when window lookup failed, and a late ability destroy leaves the next stage running', async () => {
  native.stops = 0;
  const old = new EntryAbility(); old.context = windowFixture().context;
  let loaded = false;
  old.onWindowStageCreate({
    getMainWindowSync() { throw new Error('window unavailable'); },
    loadContent() { loaded = true; }
  });
  assert.equal(loaded, true);
  old.onWindowStageDestroy();
  assert.equal(native.stops, 1);
  const next = new EntryAbility();
  const replacement = windowFixture();
  next.context = replacement.context;
  next.onWindowStageCreate({ getMainWindowSync() { return replacement.win; }, loadContent() {} });
  receiverRuntime.lifecycle.setActive(true); await receiverRuntime.lifecycle.settled();
  old.onDestroy(); old.onBackground();
  assert.equal(native.stops, 1); assert.equal(receiverRuntime.lifecycle.state.foreground, true);
  assert.equal(receiverRuntime.lifecycle.state.taskState, 'active');
  next.onWindowStageDestroy(); await receiverRuntime.lifecycle.settled();
  assert.equal(native.stops, 2); assert.equal(receiverRuntime.lifecycle.state.taskState, 'idle');
  assert.equal(replacement.getKeep(), false);
  next.onDestroy(); assert.equal(native.stops, 2);
});

test('the phone closes the native receiver and releases playback resources on background even without a page', async () => {
  const { runtime, context, getKeep } = fixture();
  native.stops = 0;
  runtime.lifecycle.setActive(true); await runtime.lifecycle.settled();
  runtime.foreground(false, context);
  runtime.foreground(false, context);
  assert.equal(native.stops, 1);
  await runtime.lifecycle.settled();
  assert.equal(runtime.currentWindow.canReceive, false);
  assert.equal(runtime.lifecycle.state.active, false);
  assert.equal(runtime.lifecycle.state.taskState, 'idle');
  assert.equal(state.mediaDestroyed, 1);
  assert.equal(getKeep(), false);
  runtime.foreground(true, context);
  assert.equal(runtime.currentWindow.canReceive, true);
  assert.equal(native.stops, 1);
  runtime.destroy(context); await runtime.lifecycle.settled();
});

test('a replacement phone page gets each visibility edge once, after native disconnection', async () => {
  const { runtime, context } = fixture();
  native.stops = 0;
  const events: [boolean, boolean, number][] = [];
  const owner = runtime.currentWindow;
  const removePrevious = owner.onAvailabilityChange(() => assert.fail('retired page received a visibility change'));
  const removeCurrent = owner.onAvailabilityChange((visible: boolean) => {
    events.push([visible, owner.canReceive, native.stops]);
  });
  removePrevious();
  runtime.foreground(true, context);
  runtime.foreground(false, context);
  runtime.foreground(false, context);
  runtime.foreground(true, context);
  runtime.foreground(true, context);
  assert.deepEqual(events, [[false, false, 1], [true, true, 1]]);
  removeCurrent();
  runtime.foreground(false, context);
  assert.equal(events.length, 2);
  assert.equal(native.stops, 2);
  runtime.destroy(context); await runtime.lifecycle.settled();
});

test('page loading after a phone background callback observes hidden until this ability returns', async () => {
  const ability = new EntryAbility();
  const owner = windowFixture();
  ability.context = owner.context;
  native.stops = 0;
  ability.onBackground();
  let visibleDuringLoad: boolean | undefined;
  ability.onWindowStageCreate({
    getMainWindowSync() { return owner.win; },
    loadContent() { visibleDuringLoad = receiverRuntime.currentWindow.canReceive; }
  });
  assert.equal(visibleDuringLoad, false);
  ability.onForeground();
  assert.equal(receiverRuntime.currentWindow.canReceive, true);
  ability.onWindowStageDestroy(); await receiverRuntime.lifecycle.settled();
});

test('backgrounding another form factor preserves its existing receiver behavior', async () => {
  deviceInfo.deviceType = 'tablet';
  try {
    const { runtime, context } = fixture();
    runtime.lifecycle.setActive(true); await runtime.lifecycle.settled();
    native.stops = 0;
    runtime.foreground(false, context); await runtime.lifecycle.settled();
    assert.equal(native.stops, 0); assert.equal(runtime.lifecycle.state.active, true);
    assert.equal(runtime.currentWindow.canReceive, true);
    runtime.destroy(context); await runtime.lifecycle.settled();
  } finally { deviceInfo.deviceType = 'phone'; }
});

test('real adapter sends multimedia main mode with AVSession submode and returns actual ID', async () => {
  const { runtime: r, getKeep } = fixture();
  r.lifecycle.setActive(true); await r.lifecycle.settled();
  assert.equal(state.starts, 1); assert.equal(r.lifecycle.state.taskId, 731); assert.equal(getKeep(), true);
  r.lifecycle.setActive(false); await r.lifecycle.settled();
  assert.equal(state.stops, 1); assert.equal(state.mediaDestroyed, 1); assert.equal(getKeep(), false);
});

test('a successful platform grant with missing ID is cleaned instead of orphaned', async () => {
  const { runtime: r } = fixture(); state.missingId = true;
  r.lifecycle.setActive(true); await r.lifecycle.settled();
  assert.equal(r.lifecycle.state.taskState, 'failed'); assert.equal(r.lifecycle.state.taskId, -1);
  assert.equal(state.starts, 1); assert.equal(state.stops, 1); assert.equal(state.mediaDestroyed, 1);
  r.lifecycle.setActive(false); await r.lifecycle.settled();
});

test('foreground reconciliation notices a silently removed system task without auto-restarting it', async () => {
  const { runtime: r } = fixture(true);
  r.lifecycle.setActive(true); await r.lifecycle.settled(); state.tasks = [];
  r.foreground(true); await new Promise(resolve => setImmediate(resolve)); await r.lifecycle.settled();
  assert.equal(r.lifecycle.state.taskState, 'cancelled'); assert.equal(r.lifecycle.state.taskId, -1);
  assert.equal(state.starts, 1);
  r.lifecycle.setActive(false); await r.lifecycle.settled();
});

test('stop rejection retains ownership until explicit cleanup retry succeeds', async () => {
  const { runtime: r, getKeep } = fixture();
  r.lifecycle.setActive(true); await r.lifecycle.settled();
  state.failStop = true; r.lifecycle.setActive(false); await r.lifecycle.settled();
  assert.equal(state.tasks.length, 1); assert.equal(r.lifecycle.state.taskId, 731);
  assert.equal(r.lifecycle.state.taskState, 'release_failed'); assert.equal(getKeep(), false);
  assert.equal(state.mediaDestroyed, 0); assert.equal(state.starts, 1);
  state.failStop = false; r.lifecycle.retry(); await r.lifecycle.settled();
  assert.equal(state.tasks.length, 0); assert.equal(r.lifecycle.state.taskId, -1);
  assert.equal(r.lifecycle.state.taskState, 'idle'); assert.equal(state.mediaDestroyed, 1);
});

test('an unconfirmed stop cannot be overwritten by a new start', async () => {
  const { runtime: r } = fixture();
  r.lifecycle.setActive(true); await r.lifecycle.settled();
  state.failStop = state.failQuery = true;
  r.lifecycle.setActive(false); await r.lifecycle.settled();
  r.lifecycle.setActive(true); await r.lifecycle.settled();
  assert.equal(state.starts, 1); assert.equal(r.lifecycle.state.taskId, 731);
  assert.equal(r.lifecycle.state.taskState, 'release_failed');
  state.failStop = state.failQuery = false; r.lifecycle.retry(); await r.lifecycle.settled();
  assert.equal(state.starts, 2); assert.equal(state.mediaDestroyed, 1);
  r.lifecycle.setActive(false); await r.lifecycle.settled();
});

test('stop rejection is harmless only when the system confirms the task absent', async () => {
  const { runtime: r } = fixture(); r.lifecycle.setActive(true); await r.lifecycle.settled();
  state.tasks = []; state.failStop = true;
  r.lifecycle.setActive(false); await r.lifecycle.settled();
  assert.equal(r.lifecycle.state.taskState, 'idle'); assert.equal(r.lifecycle.state.taskId, -1);
  assert.equal(state.mediaDestroyed, 1);
});

test('failed media destruction retains the media reference for cleanup retry', async () => {
  const { runtime: r } = fixture(); r.lifecycle.setActive(true); await r.lifecycle.settled();
  state.failMedia = true; r.lifecycle.setActive(false); await r.lifecycle.settled();
  assert.equal(r.lifecycle.state.taskState, 'release_failed'); assert.equal(state.mediaDestroyed, 0);
  state.failMedia = false; r.lifecycle.retry(); await r.lifecycle.settled();
  assert.equal(r.lifecycle.state.taskState, 'idle'); assert.equal(state.mediaCreated, 1);
  assert.equal(state.mediaDestroyed, 1);
});

test('failed window restoration reports the actual still-on value', async () => {
  const { runtime: r, getKeep } = fixture(); r.lifecycle.setActive(true); await r.lifecycle.settled();
  state.failKeepOff = true; r.lifecycle.setActive(false); await r.lifecycle.settled();
  assert.equal(getKeep(), true); assert.equal(r.lifecycle.state.keepScreenOn, true);
  state.failKeepOff = false; r.lifecycle.retry(); await r.lifecycle.settled();
  assert.equal(r.lifecycle.state.keepScreenOn, false);
});

test('unreadable window state is unknown rather than falsely off', async () => {
  const { runtime: r, getKeep } = fixture(); r.lifecycle.setActive(true); await r.lifecycle.settled();
  state.failRead = true; r.lifecycle.setActive(false); await r.lifecycle.settled();
  assert.equal(getKeep(), true); assert.equal(r.lifecycle.state.keepScreenOn, null);
  state.failRead = false; r.lifecycle.retry(); await r.lifecycle.settled();
  assert.equal(r.lifecycle.state.keepScreenOn, false);
});

test('a late active notification cannot hide failed cleanup', async () => {
  const { runtime: r } = fixture(); r.lifecycle.setActive(true); await r.lifecycle.settled();
  state.failStop = true; r.lifecycle.setActive(false); await r.lifecycle.settled();
  r.lifecycle.suspended(731, false, 'late active callback');
  assert.equal(r.lifecycle.state.taskState, 'release_failed'); assert.equal(r.lifecycle.state.taskId, 731);
  state.failStop = false; r.lifecycle.retry(); await r.lifecycle.settled();
  assert.equal(r.lifecycle.state.taskState, 'idle');
});
