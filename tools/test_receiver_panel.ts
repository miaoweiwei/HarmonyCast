import assert from 'node:assert/strict';
import test from 'node:test';
import { pairingModeFromSetting, panelVisible, sessionPhase, serviceText, discoveryStatus } from '../entry/src/main/ets/services/ReceiverPanel.ts';

test('idle status distinguishes an offline receiver from a pending or sent advertisement', () => {
  assert.equal(discoveryStatus(0), '正在检查广播状态');
  assert.equal(discoveryStatus(1), '离线，等待局域网');
  assert.equal(discoveryStatus(2), '正在发布 AirPlay 服务');
  assert.equal(discoveryStatus(3), '正在广播，等待连接');
});

test('only a running receiver without a sender advertises waiting instructions', () => {
  const name = '客厅屏幕 (2)';
  const message = serviceText('WAITING', name, true);
  assert.ok(message.startsWith('AirPlay 名称：' + name + '\n'));
  assert.match(message, /Mac.*iPhone.*iPad/);
  assert.match(message, /屏幕镜像/);
  assert.match(message, /扩展显示器/);
  assert.equal(serviceText('WAITING', '', true), '');
  assert.equal(serviceText('STOPPED', name, true), '');
  assert.equal(serviceText('WAITING', name, false), 'AirPlay 名称：' + name);
  for (const phase of ['CONNECTED', 'MIRRORING']) {
    assert.equal(serviceText(phase, name, true), 'AirPlay 名称：' + name);
  }
});

test('a discovery connection does not enter full screen and only a live mirror can keep it', () => {
  let phase = sessionPhase('WAITING', 1);
  assert.equal(phase, 'CONNECTED');
  phase = sessionPhase(phase, 1, true);
  assert.equal(phase, 'MIRRORING');
  assert.equal(sessionPhase(phase, 2), 'MIRRORING');
  assert.equal(sessionPhase(phase, 1, false), 'CONNECTED');
  assert.equal(sessionPhase(phase, 0), 'WAITING');
});

test('late session events cannot revive a disconnected or stopped display', () => {
  assert.equal(sessionPhase('WAITING', 0, true), 'WAITING');
  assert.equal(sessionPhase('WAITING', 0, false), 'WAITING');
  assert.equal(sessionPhase('STOPPED', 1, true), 'STOPPED');
  assert.equal(sessionPhase('STOPPED', 0, false), 'STOPPED');
});

test('hiding controls requires a live picture; reopening always works', () => {
  for (const phase of ['STOPPED', 'WAITING', 'CONNECTED']) {
    assert.equal(panelVisible(false, phase), true);
  }
  assert.equal(panelVisible(false, 'MIRRORING'), false);
  assert.equal(panelVisible(true, 'MIRRORING'), true);
});

test('pairing policy preserves existing receiver preferences and all three choices', () => {
  assert.equal(pairingModeFromSetting(false), 0);
  assert.equal(pairingModeFromSetting(true), 1);
  for (const mode of [0, 1, 2]) assert.equal(pairingModeFromSetting(mode), mode);
  assert.throws(() => pairingModeFromSetting(3));
});
