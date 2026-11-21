import assert from 'node:assert/strict';
import test from 'node:test';
import { panelVisible, sessionPhase, serviceText } from '../entry/src/main/ets/services/ReceiverPanel.ts';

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
