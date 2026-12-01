// Use an actual host N-API runtime to queue from a native producer thread.
const assert = require('node:assert/strict');
const { Worker, isMainThread, parentPort, workerData } = require('node:worker_threads');
const addon = require(isMainThread ? process.argv[2] : workerData);
const immediate = () => new Promise(resolve => setImmediate(resolve));

async function until(condition) {
  const deadline = Date.now() + 5000;
  while (!condition()) {
    assert.ok(Date.now() < deadline, 'timed out waiting for native callbacks');
    await immediate();
  }
}

async function checkMemory(discard) {
  let delivered = 0;
  const listener = { onLog(level, message) {
    assert.equal(level, 2);
    assert.equal(message.length, 1024);
    ++delivered;
  } };
  if (!discard) addon.setCallbacks(listener);
  let baseline;
  for (let batch = 1; batch <= 80; ++batch) {
    if (discard) addon.setCallbacks(listener);
    addon.postLogs();
    if (discard) {
      addon.setCallbacks({});
      // Let the N-API queue close and drain its undeliverable items.
      await immediate();
      await immediate();
    } else {
      await until(() => delivered === 1024 * batch);
    }
    if (batch === 16) {
      global.gc();
      baseline = process.memoryUsage.rss();
    }
  }
  global.gc();
  // The remaining 65,536 native messages alone hold 64 MiB if leaked.
  // Allow ample headroom for Node's allocator and callback handles.
  const growth = process.memoryUsage.rss() - baseline;
  assert.ok(growth < 40 * 1024 * 1024, 'RSS grew by ' + (growth / 1048576).toFixed(1) + ' MiB after warmup');
  assert.equal(delivered, discard ? 0 : 81920);
  console.log('PASS: 81,920 ' + (discard ? 'discarded' : 'delivered') + ' native log messages, ' +
    (growth / 1048576).toFixed(1) + ' MiB RSS growth after warmup');
}

async function checkReplacement() {
  let oldCalls = 0, received;
  addon.setCallbacks({ onVideoInfo() { ++oldCalls; }, onConnCount() { ++oldCalls; } });
  addon.postInfo();
  const current = { onVideoInfo(info) {
    assert.equal(this, current);
    received = info;
  } };
  addon.setCallbacks(current);
  addon.postInfo();
  await until(() => received !== undefined);
  assert.deepEqual(received, { isH265: true, width: 1280, height: 720,
    widthSource: 1920, heightSource: 1080, xOffset: 8, yOffset: 4 });
  await immediate();
  assert.equal(oldCalls, 0, 'queued or omitted handlers reached the old listener');
  addon.setCallbacks({});
  addon.postInfo();
  await immediate();
  console.log('PASS: callback replacement, receiver identity and video metadata');
}

function checkSurface() {
  for (const id of ['9007199254740993', '18446744073709551615', 123, Number.MAX_SAFE_INTEGER]) {
    assert.equal(addon.setSurface(id), true);
    assert.equal(addon.surfaceId(), String(id));
  }
  assert.equal(addon.setSurface('13'), false, 'propagate a decoder attach failure');
  for (const invalid of [0, -1, 1.5, NaN, Infinity, 2 ** 53, null, '', '0', '-1', ' 7',
    '12.0', '12x', '1\u00002', '18446744073709551616', '100000000000000000000']) {
    assert.equal(addon.setSurface(invalid), false);
    assert.equal(addon.surfaceId(), '13', 'invalid ID reached the decoder');
  }
  console.log('PASS: full uint64 surface IDs, safe numeric callers, and decoder attach failures');
}

async function workerWithQueuedEvents() {
  const worker = new Worker(__filename, { workerData: process.argv[2] });
  await new Promise((resolve, reject) => { worker.once('message', resolve); worker.once('error', reject); });
  return worker;
}

function checkStopReleasesSurface() {
  const surface = '9007199254740993';
  assert.equal(addon.setSurface(surface), true);
  addon.connectSender();
  assert.equal(addon.stopIfIdle(), false);
  assert.equal(addon.surfaceId(), surface, 'deferred stop must preserve an active stream');
  addon.stop();
  assert.equal(addon.surfaceId(), '0', 'hidden phone still owns its decoder surface');
  assert.equal(addon.setSurface(surface), true);
  assert.equal(addon.surfaceId(), surface);
  assert.equal(addon.stopIfIdle(), true);
  assert.equal(addon.surfaceId(), '0', 'successful idle stop kept the decoder surface');
  console.log('PASS: active and idle stop release the decoder after transport shutdown, rebind on return');
}

async function main() {
  addon.seedMedia(false);
  const photo=addon.getMediaSnapshot(0, 0);
  assert.equal(photo.kind,'photo');
  assert.ok(photo.imageId>0 && photo.imageData instanceof ArrayBuffer);
  const encoded = Buffer.from(photo.imageData);
  assert.deepEqual(encoded.subarray(0,8),Buffer.from([137,80,78,71,13,10,26,10]));
  const dataChunk = encoded.indexOf(Buffer.from('IDAT'));
  assert.ok(dataChunk > 0, 'missing PNG image data');
  const bytes = encoded.readUInt32BE(dataChunk - 4);
  assert.deepEqual(require('node:zlib').inflateSync(encoded.subarray(dataChunk+4,dataChunk+4+bytes)),
    Buffer.from([0,40,120,255]), 'the copied PNG must decompress to the original RGB pixel');
  assert.equal(addon.getMediaSnapshot(photo.revision,photo.imageId),undefined);
  assert.equal(addon.getMediaSnapshot(0,photo.imageId).imageData,undefined);
  addon.seedMedia(true);
  const video=addon.getMediaSnapshot(photo.revision,photo.imageId);
  assert.equal(video.kind,'video'); assert.equal(video.video.startFraction,0.25);
  addon.reportMediaVideo(video.video.id,12,40,1,true);
  assert.equal(addon.observedPosition(),12);
  addon.reportMediaVideo(video.video.id+1,32,40,1,true);
  assert.equal(addon.observedPosition(),12);
  addon.finishMediaVideo(video.video.id);
  assert.equal(addon.getMediaSnapshot(video.revision,0).kind,'');
  console.log('PASS: native media snapshots transfer fresh image bytes only, and use ID-scoped direct player feedback');
  checkSurface();
  checkStopReleasesSurface();
  await checkMemory(false);
  await checkMemory(true);
  await checkReplacement();
  const closing = await workerWithQueuedEvents();
  await closing.terminate();
  addon.postInfo(); // A native producer can outlive the listener's environment.

  const replaced = await workerWithQueuedEvents();
  let count;
  addon.setCallbacks({ onConnCount(value) { count = value; } });
  await replaced.terminate();
  addon.postInfo();
  await until(() => count === 1);
  console.log('PASS: worker teardown with queued events and replacement in another JS environment');
  addon.setCallbacks({});
}

if (isMainThread) main().catch(error => { console.error(error); process.exit(1); });
else {
  addon.setCallbacks({ onLog() {}, onVideoInfo() {}, onConnCount() {} });
  addon.postLogs();
  parentPort.postMessage('queued');
  Atomics.wait(new Int32Array(new SharedArrayBuffer(4)), 0, 0);
}
