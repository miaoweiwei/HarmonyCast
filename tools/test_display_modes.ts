import assert from 'node:assert/strict';
import test from 'node:test';
import { detectDisplayModes } from '../entry/src/main/ets/services/DisplayModes.ts';
import type { DecoderProbe } from '../entry/src/main/ets/services/DisplayModes.ts';

test('default advertises maximum input while the legacy screen preference retains physical dimensions', () => {
  const modes = detectDisplayModes(1280, 2848, () => true, true);
  assert.deepEqual(modes.choices[0], { id: 'maximum', label: '自动', w: 3840, h: 2160 });
  assert.deepEqual(modes.choices.find(mode => mode.id === 'auto'), { id: 'auto', label: '本机屏幕', w: 1280, h: 2848 });
  assert.equal(modes.maxFps, 60);
  assert.equal(modes.hevc, true);
});

test('an AVC-only 1080p30 decoder offers tested input sizes and omits 4K and an unsupported panel target', () => {
  const modes = detectDisplayModes(3840, 2160, (w, h, fps, hevc) => !hevc && w <= 1920 && h <= 1080 && fps <= 30, true);
  assert.deepEqual(modes.choices.map(m => m.id), ['maximum', 'smooth', '720p', '1080p']);
  assert.equal(modes.choices[0].w, 1920);
  assert.equal(modes.maxFps, 30);
  assert.equal(modes.hevc, false);
});

test('failure to find any usable decoder never advertises a made-up size', () => {
  assert.deepEqual(detectDisplayModes(0, 0, () => false, false).choices, []);
});

test('smooth can use 720p60 while legacy modes retain their shared 30 fps base', () => {
  const modes = detectDisplayModes(0, 0, (w, _h, fps, hevc) =>
    w <= 1920 && (fps === 30 || (w === 1280 && !hevc)), true);
  assert.deepEqual(modes.choices.find(mode => mode.id === 'smooth'),
    { id: 'smooth', label: '流畅优先', w: 1280, h: 720 });
  assert.equal(modes.maxFps, 30);
  assert.equal(modes.smoothFps, 60);
  assert.equal(modes.hevc, true);
  assert.equal(modes.smoothHevc, false);
});

test('smooth selects the largest eligible size, then falls back to 30 fps or the smallest oversize target', () => {
  const smoothSize = (width: number, height: number, probe: DecoderProbe) => {
    const modes = detectDisplayModes(width, height, probe, true);
    const smooth = modes.choices.find(mode => mode.id === 'smooth');
    return [smooth?.w, smooth?.h, modes.smoothFps];
  };
  assert.deepEqual(smoothSize(1080, 1920, () => true), [1080, 1920, 60]);
  assert.deepEqual(smoothSize(1280, 2560, (_w, _h, fps) => fps === 30),
    [1920, 1080, 30]);
  assert.deepEqual(smoothSize(0, 0, (_w, h, fps) => h >= 1440 && fps === 30),
    [2560, 1440, 30]);
});
