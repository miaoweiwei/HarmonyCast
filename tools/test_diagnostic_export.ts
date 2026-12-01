import assert from 'node:assert/strict';
import test, { type TestContext } from 'node:test';
import { execFileSync } from 'node:child_process';
import { appendFileSync, closeSync, constants, existsSync, fstatSync, fsyncSync, ftruncateSync, mkdtempSync, open, openSync, readFileSync, rmSync, writeFileSync, writeSync } from 'node:fs';
import { registerHooks, stripTypeScriptTypes } from 'node:module';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { promisify } from 'node:util';
import { runInNewContext } from 'node:vm';

registerHooks({ resolve(specifier, context, nextResolve) {
  return nextResolve(specifier === './SessionLifecycle' ? specifier + '.ts' : specifier, context);
} });
const { Diagnostics } = await import('../entry/src/main/ets/services/Diagnostics.ts');
const { LifecycleState } = await import('../entry/src/main/ets/services/SessionLifecycle.ts');

// Exercise the ArkUI page actions and real report. Only the OS/ArkUI boundary is
// substituted. The file adapter uses real descriptors, modes, writes and closes.
const source = readFileSync(new URL('../entry/src/main/ets/pages/Index.ets', import.meta.url), 'utf8');
const methods = source.slice(0, source.indexOf('  @Builder')).replace(/^import .*;$/gm, '')
  .replace(/@(?:Entry|Component|State|Watch\("[^"]+"\))/g, '').replace('struct Index', 'class Index');
const pageClass = stripTypeScriptTypes(methods + '\n}\nIndex');

function utf8(data: ArrayBuffer | string): Uint8Array {
  return typeof data === 'string' ? Buffer.from(data) : new Uint8Array(data);
}

interface SaveOptions { newFileNames: string[]; fileSuffixChoices: string[]; autoCreateEmptyFile?: boolean }

function fixture(t: TestContext, sdkApiVersion = 22, folderSelection = true) {
  const directory = mkdtempSync(join(tmpdir(), 'flowcast-report-'));
  const path = join(directory, 'report.json');
  const descriptors = new Set<number>();
  t.after(() => {
    for (const fd of descriptors) closeSync(fd);
    rmSync(directory, { recursive: true, force: true });
  });
  const io = {
    OpenMode: { READ_WRITE: constants.O_RDWR, WRITE_ONLY: constants.O_WRONLY, CREATE: constants.O_CREAT,
      APPEND: constants.O_APPEND, NONBLOCK: constants.O_NONBLOCK, TRUNC: constants.O_TRUNC },
    async open(uri: string, flags: number) {
      const fd = await promisify(open)(uri, flags);
      descriptors.add(fd);
      return { fd };
    },
    async stat(fd: number): Promise<{ isFile(): boolean; size: number }> { return fstatSync(fd); },
    async truncate(fd: number, size: number) { ftruncateSync(fd, size); },
    async write(fd: number, data: ArrayBuffer | string) {
      return writeSync(fd, utf8(data));
    },
    async fsync(fd: number) { fsyncSync(fd); },
    async close(file: { fd: number }) { closeSync(file.fd); descriptors.delete(file.fd); }
  };
  const selections: SaveOptions[] = [];
  const picker = { choose: async (options: SaveOptions) => {
    if (options.autoCreateEmptyFile !== false && !existsSync(path)) closeSync(openSync(path, 'wx'));
    return [path];
  } };
  const toasts: string[] = [];
  const diagnostics = new Diagnostics();
  const runtime = { currentWindow: { canReceive: true, onAvailabilityChange: () => () => {} }, lifecycle: { state: new LifecycleState() } };
  let tick = () => {};
  const stats = { connections: 0, nativeSession: 0, nativeCloseCount: 0, nativeCompletedId: 0,
    videoFrames: 0, audioFrames: 0, decodedFrames: 0, width: 0, height: 0, codec: 0,
    nativeReady: false, nativeBusy: false, nativeStatus: 0, nativeRequestId: 0,
    nativeRequestedWidth: 0, nativeRequestedHeight: 0, requestedWidth: 0, requestedHeight: 0,
    offeredWidth: 0, offeredHeight: 0, nativeCloseSession: 0, nativeCloseReason: 0,
    nativeCloseErrno: 0, nativeCloseBytes: 0, nativeCloseKind: 0 };
  const Index = runInNewContext(pageClass, {
    receiverRuntime: runtime, diagnostics, deviceInfo: { sdkApiVersion },
    systemDateTime: { TimeType: { STARTUP: 0 }, getUptime: () => performance.now() },
    canIUse: (capability: string) => folderSelection && capability === 'SystemCapability.FileManagement.UserFileService.FolderSelection',
    fileIo: io, picker: { DocumentSaveOptions: class {}, DocumentViewPicker: class {
      save(options: SaveOptions) { selections.push(options); return picker.choose(options); }
    } },
    util: { TextEncoder: { create: () => ({ encodeInto: (text: string) => new TextEncoder().encode(text) }) } },
    libentry: { getMediaSnapshot: () => undefined, setCallbacks() {}, getStats: () => stats }, hilog: { info() {} },
    ReceiverName: class { close() {} }, XComponentController: class {},
    setInterval: (fn: () => void) => { tick = fn; return 1; }, clearInterval() {}
  });
  const page = new Index();
  page.getUIContext = () => ({ getHostContext: () => ({}),
    getPromptAction: () => ({ showToast: (options: { message: string }) => toasts.push(options.message) }) });
  page.aboutToAppear();
  return { page, diagnostics, runtime, io, path, descriptors, picker, selections, toasts, tick: () => tick() };
}

test('the picker defers document creation only where API 23 folder selection supports it', async t => {
  for (const [sdk, folderSelection] of [[23, true], [26, true], [12, true], [22, true], [23, false]] as const) {
    const f = fixture(t, sdk, folderSelection);
    assert.equal(existsSync(f.path), false);
    await f.page.exportDiagnostics();
    assert.equal(f.selections.length, 1);
    const options = f.selections[0];
    assert.match(options.newFileNames[0], /^FlowCast-diagnostics-\d+\.json$/);
    assert.equal(options.fileSuffixChoices.join(','), 'JSON|.json');
    if (sdk >= 23 && folderSelection) assert.equal(options.autoCreateEmptyFile, false);
    else assert.equal(Object.hasOwn(options, 'autoCreateEmptyFile'), false);
    assert.equal(JSON.parse(readFileSync(f.path, 'utf8')).sdkApi, sdk);
    assert.match(f.toasts.at(-1)!, /已导出/);
    assert.equal(f.descriptors.size, 0);

    const complete = readFileSync(f.path);
    f.diagnostics.event('第二次导出');
    await f.page.exportDiagnostics();
    assert.deepEqual(readFileSync(f.path), complete);
    assert.doesNotMatch(f.toasts.at(-1)!, /已导出/);
  }
});

test('short writes deliver a complete UTF-8 report to an empty selected document', async t => {
  const f = fixture(t);
  writeFileSync(f.path, '');
  f.diagnostics.event('屏幕 🛰️ café');
  f.diagnostics.event('client Private name / ID');
  for (let i = 0; i < 78; i++) f.diagnostics.event('测'.repeat(150) + ' ' + i);
  let first = true;
  f.io.write = async (fd, data) => {
    const bytes = utf8(data);
    // Cut the first Chinese code point in half on the very first write.
    const count = first ? bytes.findIndex(b => b >= 128) + 1 : 13;
    first = false;
    return writeSync(fd, bytes, 0, Math.min(count, bytes.length));
  };
  await f.page.exportDiagnostics();
  const text = new TextDecoder('utf-8', { fatal: true }).decode(readFileSync(f.path));
  const report = JSON.parse(text);
  assert.equal(report.schema, 2);
  assert.equal(report.sdkApi, 22);
  assert.match(report.events[0], /屏幕 🛰️ café$/);
  assert.equal(report.events.length, 80);
  assert.ok(report.events[79].endsWith('测 77'));
  assert.doesNotMatch(text, /Private name/);
  assert.match(f.toasts.at(-1)!, /已导出/);
  assert.equal(f.descriptors.size, 0);
});

test('an existing nonempty document is preserved and the user can export to a fresh name', async t => {
  const f = fixture(t);
  const original = Buffer.from([0, 255, 128, 1, 35]);
  writeFileSync(f.path, original);
  await f.page.exportDiagnostics();
  assert.deepEqual(readFileSync(f.path), original);
  assert.match(f.toasts.at(-1)!, /新文件|新名称|新文件名|另存|换个.*名/);
  assert.equal(f.descriptors.size, 0);
  assert.equal(f.page.exporting, false);

  const nextPath = f.path + '.new.json';
  writeFileSync(nextPath, '');
  f.picker.choose = async () => [nextPath];
  await f.page.exportDiagnostics();
  assert.equal(JSON.parse(readFileSync(nextPath, 'utf8')).schema, 2);
  assert.deepEqual(readFileSync(f.path), original);
  assert.match(f.toasts.at(-1)!, /已导出/);
  assert.equal(f.descriptors.size, 0);
});

test('unverifiable provider targets remain untouched', async t => {
  for (const reason of ['nonregular', 'unknown-size', 'unavailable']) {
    const f = fixture(t);
    writeFileSync(f.path, 'keep provider document');
    f.io.stat = async () => {
      if (reason === 'unavailable') throw Object.assign(new Error('metadata unavailable'), { code: 13900005 });
      return { isFile: () => reason !== 'nonregular', size: reason === 'unknown-size' ? -1 : 0 };
    };
    await f.page.exportDiagnostics();
    assert.equal(readFileSync(f.path, 'utf8'), 'keep provider document', reason);
    assert.equal(f.descriptors.size, 0, reason);
    assert.equal(f.page.exporting, false, reason);
    assert.doesNotMatch(f.toasts.at(-1)!, /已导出/, reason);
  }
});

test('a selected FIFO without a reader ends the export and permits a regular-file retry',
  { skip: process.platform === 'win32' }, async t => {
    const f = fixture(t);
    const fifo = f.path + '.fifo';
    execFileSync('mkfifo', [fifo], { stdio: 'inherit' });
    f.picker.choose = async () => [fifo];
    let rescueReader: number | undefined;
    // A blocking open runs on a libuv worker. Release it so the regression
    // fails as an assertion instead of wedging every subsequent export.
    const timer = setTimeout(() => {
      rescueReader = openSync(fifo, constants.O_RDONLY | constants.O_NONBLOCK);
    }, 1000);
    try {
      await f.page.exportDiagnostics();
      assert.equal(rescueReader, undefined, 'FIFO open waited for a reader');
    } finally {
      clearTimeout(timer);
      if (rescueReader !== undefined) closeSync(rescueReader);
    }
    assert.equal(f.page.exporting, false);
    assert.equal(f.descriptors.size, 0);
    assert.doesNotMatch(f.toasts.at(-1)!, /已导出/);

    writeFileSync(f.path, '');
    f.picker.choose = async () => [f.path];
    await f.page.exportDiagnostics();
    assert.equal(JSON.parse(readFileSync(f.path, 'utf8')).schema, 2);
    assert.match(f.toasts.at(-1)!, /已导出/);
    assert.equal(f.descriptors.size, 0);
  });

test('interrupted opens and writes resume without duplicate bytes', async t => {
  const f = fixture(t);
  const event = '连接成功🚀';
  f.diagnostics.event(event);
  const interrupt = Object.assign(new Error('interrupted'), { code: 13900004 });
  const open = f.io.open;
  f.io.open = async (path, mode) => { f.io.open = open; throw interrupt; };
  const write = f.io.write;
  let attempts = 0;
  f.io.write = async (fd, data) => {
    if (++attempts === 1) return writeSync(fd, utf8(data).subarray(0, 1));
    if (attempts === 2) throw interrupt;
    return write(fd, data);
  };
  await f.page.exportDiagnostics();
  assert.match(f.toasts.at(-1)!, /已导出/);
  const report = JSON.parse(readFileSync(f.path, 'utf8'));
  assert.equal(report.events.length, 1);
  assert.ok(report.events[0].endsWith(event));
  assert.equal(f.descriptors.size, 0);
});

test('picker, file and provider failures report failure, release the descriptor and unlock export', async t => {
  for (const fault of ['picker', 'zero', 'oversize', 'open', 'write', 'sync', 'close']) {
    const f = fixture(t);
    if (fault === 'picker') f.picker.choose = async () => { throw Object.assign(new Error('provider failure'), { code: 13900012 }); };
    if (fault === 'zero') f.io.write = async () => 0;
    if (fault === 'oversize') f.io.write = async (_fd, data) => utf8(data).byteLength + 1;
    if (fault === 'open') f.picker.choose = async () => [join(f.path, 'missing', 'report')];
    if (fault === 'write') {
      // EBADF from a real write, after earlier bytes did reach the file.
      let first = true;
      f.io.write = async (fd, data) => {
        if (!first) {
          const readOnly = openSync(f.path, 'r');
          try { return writeSync(readOnly, utf8(data)); } finally { closeSync(readOnly); }
        }
        first = false;
        return writeSync(fd, utf8(data).subarray(0, 11));
      };
    }
    if (fault === 'sync') f.io.fsync = async () => { throw Object.assign(new Error('provider failure'), { code: 13900005 }); };
    if (fault === 'close') {
      const close = f.io.close;
      f.io.close = async file => { await close(file); throw Object.assign(new Error('provider failure'), { code: 13900005 }); };
    }
    await f.page.exportDiagnostics();
    assert.equal(f.descriptors.size, 0, fault);
    assert.equal(f.page.exporting, false, fault);
    assert.equal(f.toasts.length, 1, fault);
    assert.match(f.toasts[0], /未完成|失败/, fault);
    assert.doesNotMatch(f.toasts[0], /undefined|flowcast-report-|provider failure/);
    if (fault === 'sync' || fault === 'write') assert.equal(readFileSync(f.path).length, 0, fault);
  }
});

test('a provider rejecting cleanup after a partial write leaves export retryable', async t => {
  const f = fixture(t);
  const write = f.io.write;
  const truncate = f.io.truncate;
  let first = true;
  f.io.write = async (fd, data) => {
    if (first) {
      first = false;
      return writeSync(fd, utf8(data).subarray(0, 11));
    }
    throw Object.assign(new Error('device unavailable'), { code: 13900005 });
  };
  f.io.truncate = async () => { throw Object.assign(new Error('permission revoked'), { code: 13900012 }); };
  await f.page.exportDiagnostics();
  assert.match(f.toasts.at(-1)!, /未完成|失败/);
  assert.equal(f.page.exporting, false);
  assert.equal(f.descriptors.size, 0);

  f.io.write = write;
  f.io.truncate = truncate;
  const retry = f.path + '.retry.json';
  writeFileSync(retry, '');
  f.picker.choose = async () => [retry];
  await f.page.exportDiagnostics();
  assert.equal(JSON.parse(readFileSync(retry, 'utf8')).schema, 2);
  assert.match(f.toasts.at(-1)!, /已导出/);
});

test('failed export does not truncate bytes that another writer appended to the destination', async t => {
  const f = fixture(t);
  let first = true;
  let expected: Buffer | undefined;
  f.io.write = async (fd, data) => {
    if (first) {
      first = false;
      return writeSync(fd, utf8(data).subarray(0, 11));
    }
    appendFileSync(f.path, '另一个程序刚写入的数据');
    expected = readFileSync(f.path);
    throw Object.assign(new Error('write unavailable'), { code: 13900005 });
  };
  await f.page.exportDiagnostics();
  assert.ok(expected);
  assert.deepEqual(readFileSync(f.path), expected);
  assert.match(f.toasts.at(-1)!, /未完成|失败/);
  assert.equal(f.descriptors.size, 0);
});

test('bytes appended after an empty-target check survive even when all report writes succeed', async t => {
  const f = fixture(t);
  const external = Buffer.from('外部写入：保留原样');
  const stat = f.io.stat;
  let first = true;
  f.io.stat = async fd => {
    const observed = await stat(fd);
    if (first) {
      first = false;
      appendFileSync(f.path, external);
    }
    return observed;
  };
  await f.page.exportDiagnostics();
  assert.deepEqual(readFileSync(f.path).subarray(0, external.length), external);
  assert.match(f.toasts.at(-1)!, /未完成|失败|已变化|已有内容|另存|新文件/);
  assert.doesNotMatch(f.toasts.at(-1)!, /已导出/);
  assert.equal(f.descriptors.size, 0);
});

test('a size conflict during the final sync is reported without removing the other writer’s data', async t => {
  const f = fixture(t);
  const sync = f.io.fsync;
  f.io.fsync = async fd => {
    appendFileSync(f.path, 'external tail');
    await sync(fd);
  };
  await f.page.exportDiagnostics();
  assert.ok(readFileSync(f.path, 'utf8').endsWith('external tail'));
  assert.doesNotMatch(f.toasts.at(-1)!, /已导出/);
  assert.equal(f.descriptors.size, 0);
});

test('a delayed writer keeps its completed report when a reopened page selects the same URI', async t => {
  const f = fixture(t);
  const entered = Promise.withResolvers<void>();
  const release = Promise.withResolvers<void>();
  const write = f.io.write;
  f.io.write = async (fd, data) => {
    f.io.write = write;
    entered.resolve();
    await release.promise;
    return write(fd, data);
  };
  f.diagnostics.event('第一个报告');
  const old = f.page.exportDiagnostics();
  await entered.promise;
  f.page.aboutToDisappear();
  f.page.aboutToAppear();
  f.diagnostics.event('后一个报告');
  const latest = f.page.exportDiagnostics();
  await new Promise(resolve => setImmediate(resolve));
  release.resolve();
  await Promise.all([old, latest]);
  const report = JSON.parse(readFileSync(f.path, 'utf8'));
  assert.ok(report.events[0].endsWith('第一个报告'));
  assert.doesNotMatch(report.events.join('\n'), /后一个报告/);
  assert.equal(f.descriptors.size, 0);
  assert.equal(f.toasts.length, 1);
  assert.match(f.toasts[0], /新文件|新名称|新文件名|另存|换个.*名/);
});

test('cancelling the picker or replacing the owning window before selection leaves the destination untouched', async t => {
  for (const scenario of ['cancel', 'replace']) {
    const f = fixture(t);
    writeFileSync(f.path, 'keep existing report');
    const gate = Promise.withResolvers<string[]>();
    f.picker.choose = () => gate.promise;
    const pending = f.page.exportDiagnostics();
    if (scenario === 'replace') f.runtime.currentWindow = { ...f.runtime.currentWindow };
    gate.resolve(scenario === 'cancel' ? [] : [f.path]);
    await pending;
    assert.equal(readFileSync(f.path, 'utf8'), 'keep existing report', scenario);
    assert.equal(f.toasts.length, 0, scenario);
  }
});

test('a page reopened during a write can export again and ignores the previous completion', async t => {
  const f = fixture(t);
  const entered = Promise.withResolvers<void>();
  const release = Promise.withResolvers<void>();
  const write = f.io.write;
  f.io.write = async (fd, data) => { entered.resolve(); await release.promise; return write(fd, data); };
  const pending = f.page.exportDiagnostics();
  await entered.promise;
  f.page.aboutToDisappear();
  f.page.aboutToAppear();
  const nextSelection = Promise.withResolvers<string[]>();
  f.picker.choose = () => nextSelection.promise;
  const next = f.page.exportDiagnostics();
  release.resolve();
  await pending;
  assert.equal(f.page.exporting, true);
  assert.equal(f.descriptors.size, 0);
  assert.ok(JSON.parse(readFileSync(f.path, 'utf8')).exportedAt);
  assert.equal(f.toasts.length, 0);
  nextSelection.resolve([]);
  await next;
  assert.equal(f.page.exporting, false);
});

test('a report preparation error allows retry without leaking private error text', async t => {
  const f = fixture(t);
  const snapshot = f.diagnostics.exportReport.bind(f.diagnostics);
  f.diagnostics.exportReport = () => { throw Error('private path /secret'); };
  await f.page.exportDiagnostics();
  assert.equal(f.page.exporting, false);
  assert.equal(existsSync(f.path), false);
  assert.match(f.toasts.at(-1)!, /未完成|失败/);
  assert.doesNotMatch(f.toasts.at(-1)!, /undefined|secret/);
  f.diagnostics.exportReport = snapshot;
  await f.page.exportDiagnostics();
  assert.equal(JSON.parse(readFileSync(f.path, 'utf8')).schema, 2);
});

test('closed and hidden diagnostic panels keep sampling and rebuild current history when reopened', t => {
  const f = fixture(t);
  for (let i = 0; i < 80; i++) f.diagnostics.event('sample ' + i);
  const initial = f.page.diagnosticEvents;
  f.page.startStatsTimer();
  f.tick();
  assert.ok(f.diagnostics.stats);
  assert.equal(f.page.diagnosticEvents, initial);
  assert.equal(f.page.diagnosticSummary, '等待采样');
  f.page.toggleDiagnostics();
  assert.match(f.page.diagnosticSummary, /未连接/);
  assert.ok(f.page.diagnosticEvents[0].endsWith('sample 79'));
  const visible = f.page.diagnosticEvents;
  f.tick();
  assert.equal(f.page.diagnosticEvents, visible);
  f.page.uiVisible = false;
  f.diagnostics.event('newest sample');
  f.tick();
  assert.equal(f.page.diagnosticEvents, visible);
  f.page.uiVisible = true;
  f.page.onUiVisibilityChanged();
  assert.equal(f.page.diagnosticEvents.length, 80);
  assert.ok(f.page.diagnosticEvents[0].endsWith('newest sample'));
  assert.ok(f.page.diagnosticEvents[79].endsWith('sample 1'));
});
