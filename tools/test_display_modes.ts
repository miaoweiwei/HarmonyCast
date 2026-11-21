import assert from 'node:assert/strict';
import test from 'node:test';
import { detectDisplayModes } from '../entry/src/main/ets/services/DisplayModes.ts';

test('default advertises maximum input while the legacy screen preference retains physical dimensions', () => {
  const modes = detectDisplayModes(1280, 2848, () => true);
  assert.deepEqual(modes.choices[0], { id: 'maximum', label: '自动', w: 3840, h: 2160 });
  assert.deepEqual(modes.choices[1], { id: 'auto', label: '本机屏幕', w: 1280, h: 2848 });
  assert.equal(modes.maxFps, 60);
  assert.equal(modes.hevc, true);
});

test('an AVC-only 1080p30 decoder offers tested input sizes and omits 4K and an unsupported panel target', () => {
  const modes = detectDisplayModes(3840, 2160, (w, h, fps, hevc) => !hevc && w <= 1920 && h <= 1080 && fps <= 30);
  assert.deepEqual(modes.choices.map(m => m.id), ['maximum', '720p', '1080p']);
  assert.equal(modes.choices[0].w, 1920);
  assert.equal(modes.maxFps, 30);
  assert.equal(modes.hevc, false);
});

test('failure to find any usable decoder never advertises a made-up size', () => {
  assert.deepEqual(detectDisplayModes(0, 0, () => false).choices, []);
});
