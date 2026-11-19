import assert from 'node:assert/strict';
import test from 'node:test';
import { registerHooks, stripTypeScriptTypes } from 'node:module';
import { readFileSync } from 'node:fs';
import { fileURLToPath } from 'node:url';

// Load the real SDK adapter with API substitutes; these are not device-grant tests.
const state = { starts: 0, stops: 0, mediaCreated: 0, mediaDestroyed: 0, missingId: false,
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
  async stopBackgroundRunning() { state.stops++; state.tasks = []; },
  async getAllContinuousTasks() { return state.tasks; }
};
const avSession = {
  PlaybackState: { PLAYBACK_STATE_PLAY: 2 },
  async createAVSession(_context: object, name: string, type: string) {
    assert.equal(type, 'video'); assert.equal(name, 'HarmonyCast'); state.mediaCreated++;
    return { async setAVMetadata() {}, async setAVPlaybackState() {}, async activate() {},
      async destroy() { state.mediaDestroyed++; } };
  }
};
const wantAgent = { OperationType: { START_ABILITY: 1 }, WantAgentFlags: { UPDATE_PRESENT_FLAG: 1 },
  async getWantAgent() { return {}; } };
Reflect.set(globalThis, '__hcSdk', { backgroundTaskManager, avSession, wantAgent });
const sources: Record<string, string> = {
  '@kit.AbilityKit': 'export const common={};export const wantAgent=globalThis.__hcSdk.wantAgent;',
  '@kit.BackgroundTasksKit': 'export const backgroundTaskManager=globalThis.__hcSdk.backgroundTaskManager;',
  '@kit.AVSessionKit': 'export const avSession=globalThis.__hcSdk.avSession;',
  '@kit.ArkUI': 'export const window={};',
  '@kit.BasicServicesKit': 'export const deviceInfo={sdkApiVersion:26};export class BusinessError extends Error{};',
  '@kit.PerformanceAnalysisKit': 'export const hilog={info(){},warn(){}};'
};
registerHooks({
  resolve(specifier, context, nextResolve) {
    if (sources[specifier]) return { url: 'data:text/javascript,' + encodeURIComponent(sources[specifier]), shortCircuit: true };
    if (specifier === './SessionLifecycle' || specifier === './Diagnostics') return nextResolve(specifier + '.ts', context);
    return nextResolve(specifier, context);
  },
  load(url, context, nextLoad) {
    if (url.endsWith('/ReceiverRuntime.ets')) return { format: 'module', shortCircuit: true,
      source: stripTypeScriptTypes(readFileSync(fileURLToPath(url), 'utf8')) };
    return nextLoad(url, context);
  }
});
const { ReceiverRuntime } = await import('../entry/src/main/ets/services/ReceiverRuntime.ets');
function fixture(originalKeep = false) {
  state.starts = state.stops = state.mediaCreated = state.mediaDestroyed = 0;
  state.missingId = false; state.tasks = [];
  let keep = originalKeep;
  const runtime = new ReceiverRuntime();
  runtime.attach({}, { getWindowProperties() { return { isKeepScreenOn: keep }; },
    async setWindowKeepScreenOn(value: boolean) { keep = value; } });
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
