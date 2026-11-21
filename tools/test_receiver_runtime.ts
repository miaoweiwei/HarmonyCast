import assert from 'node:assert/strict';
import test from 'node:test';
import { registerHooks, stripTypeScriptTypes } from 'node:module';
import { readFileSync } from 'node:fs';
import { fileURLToPath } from 'node:url';

// Load the real SDK adapter with API substitutes; these are not device-grant tests.
const state = { starts: 0, stops: 0, mediaCreated: 0, mediaDestroyed: 0, missingId: false, failStop: false, failQuery: false, failKeepOff: false, failRead: false, failMedia: false,
  tasks: [] as { abilityName: string; continuousTaskId: number; suspendState: boolean }[] };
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
  on() {}, off() {},
  async startBackgroundRunning(_context: object, request: Request) {
    // Independent API contract from OpenHarmony's public correspondence table.
    assert.deepEqual(request.backgroundTaskModes, [12]);
    assert.deepEqual(request.backgroundTaskSubmodes, [5]);
    state.starts++;
    state.tasks = [{ abilityName: 'EntryAbility', continuousTaskId: 731, suspendState: false }];
    return state.missingId ? {} : { continuousTaskId: 731 };
  },
  async stopBackgroundRunning() {
    state.stops++;
    if (state.failStop) throw Object.assign(new Error('stop rejected'), { code: 9800003 });
    state.tasks = [];
  },
  async getAllContinuousTasks() {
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
Reflect.set(globalThis, '__hcSdk', { backgroundTaskManager, avSession, wantAgent, distributedDeviceManager });
const sources: Record<string, string> = {
  '@kit.AbilityKit': 'export const common={};export const Permissions={};export const abilityAccessCtrl={};export const wantAgent=globalThis.__hcSdk.wantAgent;',
  '@kit.DistributedServiceKit': 'export const distributedDeviceManager=globalThis.__hcSdk.distributedDeviceManager;',
  '@kit.BackgroundTasksKit': 'export const backgroundTaskManager=globalThis.__hcSdk.backgroundTaskManager;',
  '@kit.AVSessionKit': 'export const avSession=globalThis.__hcSdk.avSession;',
  '@kit.ArkUI': 'export const window={};',
  '@kit.BasicServicesKit': 'export const settings={general:{DEVICE_NAME:"name"},getValueSync(){return "Public model";}};export const deviceInfo={sdkApiVersion:26};export class BusinessError extends Error{};',
  '@kit.PerformanceAnalysisKit': 'export const hilog={info(){},warn(){}};'
};
registerHooks({
  resolve(specifier, context, nextResolve) {
    if (sources[specifier]) return { url: 'data:text/javascript,' + encodeURIComponent(sources[specifier]), shortCircuit: true };
    if (specifier === './SessionLifecycle' || specifier === './Diagnostics') return nextResolve(specifier + '.ts', context);
    return nextResolve(specifier, context);
  },
  load(url, context, nextLoad) {
    if (url.endsWith('/ReceiverRuntime.ets') || url.endsWith('/ReceiverName.ets')) return { format: 'module', shortCircuit: true,
      source: stripTypeScriptTypes(readFileSync(fileURLToPath(url), 'utf8')) };
    return nextLoad(url, context);
  }
});
const { ReceiverRuntime } = await import('../entry/src/main/ets/services/ReceiverRuntime.ets');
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

function fixture(originalKeep = false) {
  state.starts = state.stops = state.mediaCreated = state.mediaDestroyed = 0;
  state.missingId = state.failStop = state.failQuery = state.failKeepOff = state.failRead = state.failMedia = false;
  state.tasks = [];
  let keep = originalKeep;
  const runtime = new ReceiverRuntime();
  runtime.attach({ abilityInfo: { bundleName: 'com.example.receiver' } }, { getWindowProperties() {
    if (state.failRead) throw new Error('window read unavailable');
    return { isKeepScreenOn: keep };
  }, async setWindowKeepScreenOn(value: boolean) {
    if (!value && state.failKeepOff) throw new Error('window restore rejected');
    keep = value;
  } });
  return { runtime, getKeep: () => keep };
}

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
