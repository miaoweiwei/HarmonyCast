import assert from 'node:assert/strict';
import test from 'node:test';
import { readFileSync } from 'node:fs';
import { stripTypeScriptTypes } from 'node:module';
import { runInNewContext } from 'node:vm';
import { detectDisplayModes } from '../entry/src/main/ets/services/DisplayModes.ts';
import { pairingModeFromSetting, sessionPhase, panelVisible } from '../entry/src/main/ets/services/ReceiverPanel.ts';

// Exercise the actual page actions, using substitutes for ArkUI and the OS.
// Omit the declarative layout, which is compiled by hvigor in the HAP build.
const input = readFileSync(new URL('../entry/src/main/ets/pages/Index.ets', import.meta.url), 'utf8');
const methods = input.slice(0, input.indexOf('  @Builder')).replace(/^import .*;$/gm, '')
  .replace(/@(?:Entry|Component|State|Watch\("[^"]+"\))/g, '').replace('struct Index', 'class Index');
const pageClass = stripTypeScriptTypes(methods + '\n}\nIndex');

type PhoneCallbacks = { onVideoInfo?: (info: { isH265: boolean; width: number; height: number }) => void };

function phone() {
  let disk = new Map<string, unknown>([['receiverMac', '02:00:00:00:00:01'], ['requirePin', true]]);
  let cache = new Map(disk);
  const io = {
    fail: false, beforeFlush: async () => {},
    async get(key: string, fallback: unknown) {
      const value = cache.get(key);
      return typeof value === typeof fallback ? value : fallback;
    },
    beforeRead: async () => {},
    async getAll() { await this.beforeRead(); return Object.fromEntries(cache); },
    async put(key: string, value: unknown) { cache.set(key, value); },
    async flush() {
      await this.beforeFlush();
      if (this.fail) throw new Error('disk full');
      disk = new Map(cache);
    }
  };
  const preferences = {
    async getPreferences() { return io; },
    async removePreferencesFromCache() { cache = new Map(disk); }
  };
  const messages: string[] = [];
  const sizes: number[][] = [];
  const starts: { width: number; height: number; maxFps: number; pin: number; h265: number }[] = [];
  const native = {
    connections: 0, pendingPairing: false, clearOK: true, clears: [] as string[],
    surfaces: [] as (string | number)[], surfaceOK: true, audio: [] as boolean[],
    callbacks: {} as PhoneCallbacks,
    getMediaSnapshot: (_revision: number, _image: number): unknown => undefined,
    running: false, isRunning() { return this.running; },
    start(config: typeof starts[number]) { this.running = true; starts.push(config); return 0; },
    stops: 0, stop() { this.stops++; this.running = false; this.connections = 0; this.pendingPairing = false; }, stopIfIdle() { return this.connections === 0 && !this.pendingPairing; },
    setCallbacks(value: PhoneCallbacks) { this.callbacks = value; return true; },
    setSurface(id: string | number) { this.surfaces.push(id); return this.surfaceOK; },
    setAudioEnabled(on: boolean) { this.audio.push(on); return true; },
    setDisplaySize(w: number, h: number) { sizes.push([w, h]); return true; },
    getStats() { return { nativeSession: 1, connections: this.connections }; },
    supportsVideoMode(w: number, _h: number, fps: number, hevc: boolean) {
      return w <= 1920 && (fps === 30 || (w === 1280 && !hevc));
    },
    getPairingPin() { return this.pendingPairing ? '1234' : ''; },
    getDiscovery() { return { state: 3, advertisedName: 'phone' }; },
    clearPairedDevices(path: string) { this.clears.push(path); return this.clearOK; }
  };
  const screen = { width: 0, height: 0, refreshRate: 60, supportedRefreshRates: [] as number[] };
  let timer: () => void = () => {};
  const dialog = { choose: async () => ({ index: 0 }) };
  const context = { filesDir: '/app/files' };
  type Listener = (visible: boolean) => void;
  const receiverWindow = {
    canReceive: true, manuallyStopped: false, listener: null as Listener | null,
    onAvailabilityChange(listener: Listener) {
      this.listener = listener;
      return () => { if (this.listener === listener) this.listener = null; };
    },
    show(visible: boolean) {
      if (this.canReceive === visible) return;
      this.canReceive = visible;
      if (!visible) native.stop(); // Runtime owns the native stop even when no page is mounted.
      this.listener?.(visible);
    }
  };
  const runtime = { currentWindow: receiverWindow, lifecycle: {
    active: false, setActive(active: boolean) { this.active = active; }, settled: () => Promise.resolve()
  } };
  const Index = runInNewContext(pageClass, {
    picker: { DocumentSaveOptions: class {} },
    systemDateTime: { TimeType: { STARTUP: 0 }, getUptime: () => performance.now() },
    getContext: () => context, display: { getDefaultDisplaySync: () => screen },
    preferences, libentry: native, deviceInfo: { sdkApiVersion: 22 }, ReceiverName: class { close() {} }, XComponentController: class { getXComponentSurfaceId() { return "9007199254740993"; } },
    detectDisplayModes, pairingModeFromSetting, sessionPhase, panelVisible, diagnostics: { sample() {}, describe() {}, events: [] },
    setInterval: (fn: () => void) => { timer = fn; return 1; }, clearInterval() { timer = () => {}; },
    receiverRuntime: runtime, hilog: { info() {}, warn() {} }
  });
  const make = () => {
    const page = new Index();
    page.getUIContext = () => ({ getPromptAction: () => ({
      showToast: (options: { message: string }) => messages.push(options.message),
      showDialog: () => dialog.choose(), showActionMenu: () => dialog.choose()
    }) });
    page.aboutToAppear();
    page.configuredDeviceName = () => 'phone';
    page.pushLog = (line: string) => messages.push(line);
    return page;
  };
  return { make, io, native, starts, sizes, dialog, screen, runtime, window: receiverWindow, tick: () => timer(), messages, saved: (key: string) => disk.get(key) };
}

test('a flush failure keeps the old selected resolution and handshake; another setting cannot flush the failed value', async () => {
  const p = phone();
  const page = p.make();
  await page.initAndStart();
  p.io.fail = true;
  await page.selectResolution('720p');
  assert.equal(page.resMode, 'maximum');
  assert.deepEqual(p.sizes, []);
  assert.ok(p.messages.some(line => line.includes('失败')));

  p.io.fail = false;
  await page.selectFillScreen(true);
  assert.equal(p.saved('resMode'), undefined);
  assert.equal(p.saved('fillScreen'), true);
  await page.selectResolution('720p');
  assert.equal(page.resMode, '720p');
  assert.deepEqual(p.sizes, [[1280, 720]]);
  const reopened = p.make();
  await reopened.initAndStart();
  assert.equal(reopened.fillScreen, true);
  assert.equal(reopened.resMode, '720p');
  assert.equal(reopened.pinMode, 1);
});

test('target and live handshake stay at the confirmed selection until the outstanding write finishes', async () => {
  const p = phone();
  const page = p.make();
  await page.initAndStart();
  const gate = Promise.withResolvers<void>();
  p.io.beforeFlush = () => gate.promise;
  const saving = page.selectResolution('720p');
  await new Promise(resolve => setImmediate(resolve));
  assert.equal(page.resMode, 'maximum');
  assert.deepEqual(p.sizes, []);
  await page.selectResolution('1080p');
  gate.resolve();
  await saving;
  assert.equal(page.resMode, '720p');
  assert.equal(p.saved('resMode'), '720p');
});

test('smooth rate changes wait for disconnect and never send the new size with a stale rate in either direction', async () => {
  const p = phone();
  const page = p.make();
  await page.initAndStart();
  assert.equal(p.starts[0].maxFps, 30);
  p.native.connections = 1;
  page.syncSession();
  await page.selectResolution('smooth');
  assert.equal(p.saved('resMode'), 'smooth');
  assert.equal(p.starts.length, 1);
  assert.deepEqual(p.sizes, []);
  p.native.connections = 0;
  page.syncSession();
  assert.deepEqual(p.starts.map(s => [s.width, s.height, s.maxFps, s.h265]), [[1920, 1080, 30, 1], [1280, 720, 60, 0]]);
  await page.selectResolution('1080p');
  assert.equal(p.starts.length, 3);
  assert.equal(p.starts[2].maxFps, 30);
  assert.deepEqual(p.sizes, []);
});

test('clear requires confirmation, rechecks the connection and preserves PIN policy and service state', async () => {
  const p = phone();
  const page = p.make();
  await page.initAndStart();
  await page.confirmClearPairedDevices();
  assert.deepEqual(p.native.clears, []);
  p.dialog.choose = async () => { p.native.connections = 1; return { index: 1 }; };
  await page.confirmClearPairedDevices();
  assert.deepEqual(p.native.clears, []);
  p.native.connections = 0;
  p.dialog.choose = async () => ({ index: 1 });
  p.native.clearOK = false;
  await page.confirmClearPairedDevices();
  assert.ok(p.messages.at(-1)?.includes('失败'));
  page.stopReceiver();
  p.native.clearOK = true;
  await page.confirmClearPairedDevices();
  assert.equal(page.receiverPhase, 'STOPPED');
  assert.deepEqual(p.native.clears, ['/app/files/receiver.pem', '/app/files/receiver.pem']);
  assert.ok(p.messages.at(-1)?.includes('已清除'));
  assert.equal(page.pinMode, 1);
  assert.equal(p.saved('pinMode'), undefined);
  assert.equal(p.starts.length, 1);
});

test('smooth requires a known display rate while allowing high-refresh panels idling at 30 Hz', async () => {
  const p = phone();
  p.screen.refreshRate = 30;
  p.screen.supportedRefreshRates = [30, 120];
  let page = p.make();
  await page.initAndStart();
  await page.selectResolution('smooth');
  assert.equal(p.starts.at(-1)?.maxFps, 60);
  p.screen.supportedRefreshRates = [];
  for (const refresh of [30, 0]) {
    p.screen.refreshRate = refresh;
    page = p.make();
    await page.initAndStart();
    assert.equal(p.starts.at(-1)?.width, 1920);
    assert.equal(p.starts.at(-1)?.maxFps, 30);
  }
});

test('idle polling applies a deferred profile even if the disconnect callback is missed', async () => {
  const p = phone();
  const page = p.make();
  await page.initAndStart();
  p.native.connections = 1;
  page.syncSession();
  await page.selectResolution('smooth');
  p.native.connections = 0;
  p.tick();
  assert.equal(p.starts.at(-1)?.maxFps, 60);
  assert.equal(page.receiverPhase, 'WAITING');
});

test('polling recovers missed connection notifications and releases the active mirror on disconnect', async () => {
  const p = phone();
  const page = p.make();
  await page.initAndStart();
  p.native.connections = 1;
  p.tick();
  assert.equal(page.connCount, 1);
  assert.equal(page.receiverPhase, 'CONNECTED');
  assert.equal(page.uiVisible, true);
  assert.equal(p.runtime.lifecycle.active, false);

  page.syncSession(true);
  assert.equal(page.uiVisible, false);
  assert.equal(p.runtime.lifecycle.active, true);
  p.native.connections = 0;
  p.tick();
  assert.equal(page.connCount, 0);
  assert.equal(page.receiverPhase, 'WAITING');
  assert.equal(page.uiVisible, true);
  assert.equal(p.runtime.lifecycle.active, false);
});

test('manually stopping cancels native polling immediately and an explicit start restores it', async () => {
  const p = phone();
  const page = p.make();
  await page.initAndStart();
  page.stopReceiver();
  assert.equal(page.timer, -1);
  let reads = 0;
  const readStats = p.native.getStats.bind(p.native);
  p.native.getStats = () => { reads++; return readStats(); };
  p.tick();
  assert.equal(reads, 0);
  await page.initAndStart();
  p.tick();
  assert.equal(reads, 1);
});

test('failed PIN-mode save keeps the service stopped and retries from the durable policy', async () => {
  const p = phone();
  const page = p.make();
  await page.initAndStart();
  p.io.fail = true;
  await page.setPairingMode(0);
  assert.equal(page.receiverPhase, 'STOPPED');
  assert.equal(page.pinPolicyLoaded, false);
  assert.deepEqual(p.starts.map(s => s.pin), [1]);
  p.io.fail = false;
  await page.initAndStart();
  assert.deepEqual(p.starts.map(s => s.pin), [1, 1]);
});

test('dismissed pages cannot change pairing mode or disconnect a later session through an old dialog', async () => {
  const p = phone();
  const page = p.make();
  await page.initAndStart();
  const gate = Promise.withResolvers<{ index: number }>();
  p.dialog.choose = () => gate.promise;
  page.choosePairing();
  p.native.connections = 1;
  page.syncSession();
  page.applyResolutionNow();
  page.aboutToDisappear();
  gate.resolve({ index: 1 });
  await new Promise(resolve => setImmediate(resolve));
  assert.equal(p.starts.length, 1);
});

test('a saved numeric PIN policy takes precedence over the legacy boolean on reopen', async () => {
  const p = phone();
  const page = p.make();
  await page.initAndStart();
  await page.setPairingMode(2);
  await p.make().initAndStart();
  assert.deepEqual(p.starts.map(s => s.pin), [1, 2, 2]);
});

test('a malformed saved PIN policy leaves the receiver stopped', async () => {
  const p = phone();
  await p.io.put('pinMode', 'invalid');
  await p.io.flush();
  const page = p.make();
  await page.initAndStart();
  assert.equal(page.receiverPhase, 'STOPPED');
  assert.equal(p.starts.length, 0);
});

test('explicitly choosing automatic replaces an unavailable saved resolution after fallback', async () => {
  const p = phone();
  await p.io.put('resMode', '4k');
  await p.io.flush();
  const page = p.make();
  await page.initAndStart();
  assert.equal(page.resMode, 'maximum');
  await page.selectResolution('maximum');
  assert.equal(p.saved('resMode'), 'maximum');
});


test('a pending PIN handshake defers smooth restart until the real transport is idle', async () => {
  const p = phone();
  const page = p.make();
  await page.initAndStart();
  p.native.pendingPairing = true;
  await page.selectResolution('smooth');
  p.tick();
  assert.equal(p.starts.length, 1);
  assert.equal(page.displayRestartPending, true);
  assert.equal(page.pairingPin, '1234');
  p.native.pendingPairing = false;
  p.tick();
  assert.equal(p.starts.length, 2);
  assert.equal(p.starts[1].maxFps, 60);
});

test('device rename waits for unfinished pairing even with zero authorized media sessions', async () => {
  const p = phone();
  const page = p.make();
  await page.initAndStart();
  p.native.pendingPairing = true;
  page.configuredDeviceName = () => 'new name';
  page.refreshReceiverName();
  assert.equal(p.starts.length, 1);
  p.tick();
  assert.equal(p.starts.length, 1);
  p.native.pendingPairing = false;
  p.tick();
  assert.equal(p.starts.length, 2);
  assert.equal(page.requestedName, 'new name');
});

test('late saves, clear confirmation and surface events cannot touch the replacement receiver', async () => {
  for (const action of ['resolution', 'audio', 'clear']) {
    const p = phone();
    const oldPage = p.make();
    await oldPage.initAndStart();
    const gate = Promise.withResolvers<void>();
    p.io.beforeFlush = () => gate.promise;
    p.dialog.choose = async () => { await gate.promise; return { index: 1 }; };
    const pending = action === 'resolution' ? oldPage.selectResolution('720p') :
      action === 'audio' ? oldPage.selectAudio(false) : oldPage.confirmClearPairedDevices();
    p.runtime.currentWindow = { ...p.window }; // new Stage attached before aboutToDisappear on the old page
    gate.resolve();
    await pending;
    oldPage.bindSurface();
    assert.deepEqual(p.sizes, []);
    assert.deepEqual(p.native.audio, []);
    assert.deepEqual(p.native.clears, []);
    assert.deepEqual(p.native.surfaces, ['9007199254740993']);
    assert.equal(p.starts.length, 1);
  }
});


test('only the current page can release native callbacks, and sender codec follows its boolean flag', () => {
  const p = phone();
  const previous = p.make();
  const current = p.make();
  previous.aboutToDisappear();
  const info = p.native.callbacks.onVideoInfo;
  assert.ok(info);
  info({ isH265: true, width: 1920, height: 1080 });
  assert.match(p.messages.at(-1)!, /HEVC$/);
  info({ isH265: false, width: 1280, height: 720 });
  assert.match(p.messages.at(-1)!, /H\.264$/);
  current.aboutToDisappear();
  assert.equal(p.native.callbacks.onVideoInfo, undefined);
});


test('receiver startup and surface reload preserve the SDK ID and report a failed reattach', async () => {
  const p = phone();
  const page = p.make();
  await page.initAndStart();
  p.native.surfaceOK = false;
  page.bindSurface();
  assert.deepEqual(p.native.surfaces, ['9007199254740993', '9007199254740993']);
  assert.match(p.messages.at(-1)!, /失败/);
});

test('hiding during mirroring clears the screen state and resuming advertises once with the same pairing policy', async () => {
  const p = phone();
  const page = p.make();
  await page.initAndStart();
  p.native.connections = 1;
  page.syncSession(true);
  page.pairingPin = '1234';
  p.window.show(false);
  assert.equal(page.receiverPhase, 'STOPPED');
  assert.equal(page.connCount, 0);
  assert.equal(page.pairingPin, '');
  assert.equal(page.timer, -1);
  assert.equal(p.native.stops, 1);
  p.window.show(true);
  page.onPageShow();
  p.window.show(true);
  assert.equal(page.receiverPhase, 'WAITING');
  assert.deepEqual(p.starts.map(s => s.pin), [1, 1]);
  assert.notEqual(page.timer, -1);
});

test('an explicitly stopped phone remains stopped across hiding and foreground page notifications', async () => {
  const p = phone();
  const page = p.make();
  page.onPageShow();
  await new Promise(resolve => setImmediate(resolve));
  page.stopReceiver();
  p.window.show(false);
  page.onPageShow();
  assert.equal(page.timer, -1);
  p.window.show(true);
  page.onPageShow();
  assert.equal(page.receiverPhase, 'STOPPED');
  assert.equal(p.starts.length, 1);
  await page.initAndStart();
  assert.equal(page.receiverPhase, 'WAITING');
});

test('initial settings can finish offscreen; hiding before mounting and hiding while loading both defer startup', async () => {
  for (const hideFirst of [true, false]) {
    const p = phone();
    if (hideFirst) p.window.show(false);
    const page = p.make();
    const gate = Promise.withResolvers<void>();
    p.io.beforeRead = () => gate.promise;
    const pending = page.initAndStart();
    if (!hideFirst) p.window.show(false);
    gate.resolve();
    await pending;
    assert.equal(p.starts.length, 0);
    page.onPageShow();
    assert.equal(page.timer, -1);
    p.window.show(true);
    await new Promise(resolve => setImmediate(resolve));
    assert.deepEqual(p.starts.map(s => s.pin), [1]);
  }
});

test('retiring an old page cannot unregister visibility handling for the current page', async () => {
  const p = phone();
  const previous = p.make();
  const current = p.make();
  await current.initAndStart();
  previous.aboutToDisappear();
  p.window.show(false);
  p.window.show(true);
  assert.deepEqual(p.starts.map(s => s.pin), [1, 1]);
});

test('background transitions around a pending PIN save never advertise a stale or hidden pairing policy', async () => {
  for (const returnWhileSaving of [true, false]) {
    const p = phone();
    const page = p.make();
    await page.initAndStart();
    const gate = Promise.withResolvers<void>();
    p.io.beforeFlush = () => gate.promise;
    const saving = page.setPairingMode(2);
    p.window.show(false);
    if (returnWhileSaving) p.window.show(true);
    assert.deepEqual(p.starts.map(s => s.pin), [1]);
    gate.resolve();
    await saving;
    if (!returnWhileSaving) {
      assert.deepEqual(p.starts.map(s => s.pin), [1]);
      p.window.show(true);
    }
    assert.deepEqual(p.starts.map(s => s.pin), [1, 2]);
  }
});

test('rapid return during a resolution save starts once from the durable resolution', async () => {
  const p = phone();
  const page = p.make();
  await page.initAndStart();
  const gate = Promise.withResolvers<void>();
  p.io.beforeFlush = () => gate.promise;
  const saving = page.selectResolution('720p');
  p.window.show(false);
  p.window.show(true);
  gate.resolve();
  await saving;
  assert.deepEqual(p.starts.map(s => s.width), [1920, 1280]);
  assert.deepEqual(p.sizes, []);
});

test('a remounted page restores its own waiting intent when the app hid and returned without a page listener', async () => {
  const p = phone();
  const page = p.make();
  await page.initAndStart();
  page.aboutToDisappear();
  p.window.show(false);
  p.window.show(true);
  page.aboutToAppear();
  page.onPageShow();
  assert.deepEqual(p.starts.map(s => s.pin), [1, 1]);
  assert.equal(p.native.isRunning(), true);
});

test('detaching while initial settings are read preserves the start request only for the page that remounts', async () => {
  const p = phone();
  const page = p.make();
  const gate = Promise.withResolvers<void>();
  p.io.beforeRead = () => gate.promise;
  const pending = page.initAndStart();
  page.aboutToDisappear();
  gate.resolve();
  await pending;
  assert.equal(p.starts.length, 0);
  page.aboutToAppear();
  page.onPageShow();
  assert.equal(p.starts.length, 1);
  assert.equal(page.receiverPhase, 'WAITING');
});

test('a previous page cannot issue native commands after a replacement subscribes on the same window', async () => {
  for (const operation of ['init', 'audio', 'pin', 'resolution']) {
    const p = phone();
    const previous = p.make();
    const gate = Promise.withResolvers<void>();
    if (operation !== 'init') await previous.initAndStart();
    p.io.beforeRead = p.io.beforeFlush = () => gate.promise;
    const pending = operation === 'init' ? previous.initAndStart() : operation === 'pin' ? previous.setPairingMode(2) :
      operation === 'resolution' ? previous.selectResolution('720p') : previous.selectAudio(false);
    const expected = p.starts.length;
    const current = p.make();
    gate.resolve();
    await pending;
    assert.equal(p.starts.length, expected, operation);
    assert.deepEqual(p.sizes, [], operation);
    assert.deepEqual(p.native.audio, [], operation);
    await current.initAndStart();
    assert.equal(p.starts.length, expected + 1, operation);
  }
});

test('a reconnect confirmation from before hiding cannot terminate a new session with the same native session number', async () => {
  const p = phone();
  const page = p.make();
  await page.initAndStart();
  p.native.connections = 1;
  page.syncSession(true);
  const gate = Promise.withResolvers<{index: number}>();
  p.dialog.choose = () => gate.promise;
  page.applyResolutionNow();
  p.window.show(false);
  p.window.show(true);
  p.native.connections = 1;
  page.syncSession(true);
  const starts = p.starts.length;
  const stops = p.native.stops;
  gate.resolve({ index: 1 });
  await new Promise(resolve => setImmediate(resolve));
  assert.equal(p.native.stops, stops);
  assert.equal(p.starts.length, starts);
  assert.equal(page.receiverPhase, 'MIRRORING');
});

test('manually stopping survives a fresh page on the same window and still allows starting explicitly', async () => {
  const p = phone();
  const first = p.make();
  await first.initAndStart();
  first.stopReceiver();
  p.window.show(false);
  first.aboutToDisappear();
  const second = p.make();
  second.onPageShow();
  await new Promise(resolve => setImmediate(resolve));
  p.window.show(true);
  second.onPageShow();
  assert.equal(p.starts.length, 1);
  assert.equal(second.receiverPhase, 'STOPPED');
  assert.equal(second.statusText, '已停止');
  assert.equal(second.pinPolicyLoaded, true);
  assert.ok(second.resChoices.length > 0);
  await second.initAndStart();
  assert.equal(p.starts.length, 2);
  assert.equal(second.receiverPhase, 'WAITING');
});

test('restarting for a confirmed resolution change still allows automatic reception on a fresh page', async () => {
  const p = phone();
  const first = p.make();
  await first.initAndStart();
  p.native.connections = 1;
  first.syncSession(true);
  p.dialog.choose = async () => ({ index: 1 });
  first.applyResolutionNow();
  await new Promise(resolve => setImmediate(resolve));
  assert.equal(p.starts.length, 2);
  p.window.show(false);
  first.aboutToDisappear();
  const second = p.make();
  second.onPageShow();
  await new Promise(resolve => setImmediate(resolve));
  p.window.show(true);
  assert.equal(p.starts.length, 3);
  assert.equal(second.receiverPhase, 'WAITING');
});

test('a direct photo or audio item can own the screen without a mirrored video connection; mirror takes it back promptly', async () => {
  const p = phone();
  const page = p.make();
  await page.initAndStart();
  let item = { revision: 2, kind: 'music', imageId: 0, title: '曲名', artist: '歌手', album: '专辑',
    positionMs: 12500, durationMs: 65000 };
  const requests: number[][] = [];
  p.native.getMediaSnapshot = (revision: number, imageId: number) => {
    requests.push([revision, imageId]); return revision === item.revision ? undefined : item;
  };
  p.tick();
  assert.equal(page.mediaKind, 'music'); assert.equal(page.uiVisible, false);
  assert.equal(page.mediaTitle, '曲名'); assert.equal(page.mediaPositionMs, 12500);
  page.setPanelVisible(true); p.tick(); assert.equal(page.uiVisible, true);
  p.native.connections = 1;
  page.syncSession(true);
  assert.equal(page.mediaKind, ''); assert.equal(page.receiverPhase, 'MIRRORING');
  assert.equal(page.mediaTitle, '');
  item = { ...item,kind:'',revision:3,title:'' };
  page.syncSession(false); p.tick();
  assert.equal(page.mediaKind, ''); assert.equal(page.uiVisible, true);
  assert.ok(requests.length >= 2);
});

test('short control connections preserve the chosen panel state while a photo stays on screen', async () => {
  const p = phone();
  const page = p.make();
  await page.initAndStart();
  let photoVisible = true;
  p.native.getMediaSnapshot = (known: number) => {
    const revision = photoVisible ? 1 : 2;
    if (revision === known) return undefined;
    return { revision, kind: photoVisible ? 'photo' : '', imageId: 0, title: '', artist: '',
      album: '', positionMs: -1, durationMs: -1 };
  };
  p.tick();
  for (const visible of [true, false]) {
    page.setPanelVisible(visible);
    for (const refresh of [() => page.syncSession(), p.tick]) {
      for (const connections of [1, 0]) {
        p.native.connections = connections;
        refresh();
        assert.equal(page.connCount, connections);
        assert.equal(page.mediaKind, 'photo');
        assert.equal(page.uiVisible, visible);
        assert.equal(p.runtime.lifecycle.active, true);
      }
    }
  }
  photoVisible = false;
  p.tick();
  assert.equal(page.uiVisible, true);
});

test('a stale photo decode after a replacement or backgrounding is released without reaching the screen', async () => {
  const p = phone();
  const page = p.make();
  await page.initAndStart();
  let revision = 1;
  const gates = new Map<number, ReturnType<typeof Promise.withResolvers<object>>>();
  const requests: number[][] = [];
  p.native.getMediaSnapshot = (known: number, knownImage: number) => {
    requests.push([known, knownImage]);
    if (known === revision) return undefined;
    return {revision,kind:'photo',imageId:revision,imageData:new Uint8Array([revision]).buffer,
      title:'',artist:'',album:'',positionMs:-1,durationMs:-1};
  };
  page.decodeMediaImage = (bytes: ArrayBuffer) => {
    const gate = Promise.withResolvers<object>();
    gates.set(new Uint8Array(bytes)[0], gate); return gate.promise;
  };
  let releases = 0;
  const pixel = { async release() { releases++; } };
  p.tick(); revision++; p.tick(); p.tick();
  assert.equal(page.mediaKind,'photo'); assert.equal(gates.size,1);
  gates.get(1)!.resolve(pixel); await new Promise(resolve => setImmediate(resolve));
  assert.equal(releases,1); assert.equal(page.mediaImage,undefined);
  gates.get(2)!.resolve(pixel); await new Promise(resolve => setImmediate(resolve));
  assert.equal(page.mediaImage,pixel); assert.deepEqual(requests.at(-1),[2,2]);
  revision++; p.tick(); p.window.show(false);
  gates.get(3)!.resolve(pixel); await new Promise(resolve => setImmediate(resolve));
  assert.equal(page.mediaImage,undefined); assert.equal(page.mediaKind,''); assert.equal(releases,3);
});

test('an unsupported photo leaves a visible failure state until another image arrives', async () => {
  const p = phone();
  const page = p.make();
  await page.initAndStart();
  let revision = 1;
  p.native.getMediaSnapshot = () => ({ revision, kind: 'photo', imageId: revision,
    imageData: new Uint8Array([revision]).buffer, title: '', artist: '', album: '', positionMs: -1, durationMs: -1 });
  page.decodeMediaImage = async () => { throw new Error('image decode'); };
  p.tick();
  await new Promise(resolve => setImmediate(resolve));
  assert.equal(page.mediaImageError, true);
  revision++;
  page.decodeMediaImage = async () => ({ async release() {} });
  p.tick();
  await new Promise(resolve => setImmediate(resolve));
  assert.equal(page.mediaImageError, false);
});
