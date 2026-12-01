import assert from 'node:assert/strict';
import test from 'node:test';
import { readFileSync } from 'node:fs';
import { stripTypeScriptTypes } from 'node:module';
import { runInNewContext } from 'node:vm';

test('the direct player applies each seek once and reports callbacks for its own source', () => {
  const source = readFileSync(new URL('../entry/src/main/ets/components/DirectMediaVideo.ets', import.meta.url), 'utf8');
  const methods = source.slice(0, source.indexOf('  build()')).replace(/^import .*;$/gm, '')
    .replace(/@(?:Component|Prop|State|Watch\("[^"]+"\))/g, '').replace('export struct DirectMediaVideo', 'class DirectMediaVideo');
  const feedback: unknown[][] = [];
  const finished: number[] = [];
  const calls: unknown[] = [];
  const Component = runInNewContext(stripTypeScriptTypes(methods + '\n}\nDirectMediaVideo'), {
    VideoController: class {
      start() { calls.push('start'); }
      pause() { calls.push('pause'); }
      setCurrentTime(seconds: number) { calls.push(seconds); }
    },
    libentry: {
      reportMediaVideo: (...values: unknown[]) => feedback.push(values),
      finishMediaVideo: (id: number) => finished.push(id)
    }
  });

  const player = new Component();
  player.command = { id: 4, url: 'http://127.0.0.1/movie.mp4', startFraction: 0.25, seekRevision: 0, seekSeconds: 0, rate: 1 };
  player.aboutToAppear();
  player.commandChanged();
  assert.deepEqual(calls, []);

  player.prepared(80);
  assert.deepEqual(calls, [20, 'start']);
  assert.deepEqual(feedback.at(-1), [4, 0, 80, 0, true]);
  player.playing(true);
  player.updated(22);
  assert.deepEqual(feedback.at(-1), [4, 22, 80, 1, true]);

  player.command = { ...player.command, seekRevision: 2, seekSeconds: 51, rate: 0 };
  player.commandChanged();
  player.commandChanged();
  assert.deepEqual(calls, [20, 'start', 51, 'pause']);
  assert.deepEqual(feedback.at(-1), [4, 22, 80, 1, true]);
  player.playing(false);
  player.updated(51);
  assert.deepEqual(feedback.at(-1), [4, 51, 80, 0, true]);

  // ArkUI may update props while tearing down the old keyed component.
  player.command = { ...player.command, id: 5 };
  player.updated(52);
  assert.equal(feedback.at(-1)![0], 4);
  player.finished();
  player.finished();
  assert.deepEqual(finished, [4]);
  player.aboutToDisappear();
  const count = feedback.length;
  player.updated(72);
  player.prepared(90);
  assert.equal(feedback.length, count);
});
