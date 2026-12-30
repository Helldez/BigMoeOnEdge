import { describe, expect, it } from 'vitest';
import { appliedChanges, deviceTone, diagnosticText, groupDecisions, rateText, speedCheck } from './plan';
import type { ParamSpec, PlanDecision, PlanDevice } from './types';

describe('appliedChanges', () => {
  const row = (key: string, extra: Partial<ParamSpec> = {}): ParamSpec => ({
    key,
    label: `Label ${key}`,
    type: 'int',
    group: 'g',
    group_label: 'G',
    level: 'basic',
    scope: 'session',
    help: '',
    flag: `--${key}`,
    default: 0,
    ...extra,
  });
  const table = [
    row('size', { unit: 'MiB', special: [{ value: 0, label: 'off' }] }),
    row('mode', { type: 'choice', choices: [{ value: 'a', label: 'first' }, { value: 'b', label: 'second' }] }),
    row('same'),
  ];

  it('lists the rows whose value changed, in table order, worded from the table', () => {
    const out = appliedChanges({ size: 0, mode: 'a', same: 3 }, { size: 703, mode: 'b', same: '3' }, table);
    expect(out).toEqual([
      { key: 'size', label: 'Label size', from: 'off', to: '703 MiB' },
      { key: 'mode', label: 'Label mode', from: 'first', to: 'second' },
    ]);
  });

  it('keeps a key the table does not have under its own name', () => {
    expect(appliedChanges({}, { other: 2 }, table)).toEqual([{ key: 'other', label: 'other', from: 'not set', to: '2' }]);
  });

  it('says a switch as on or off, never as true or false', () => {
    expect(appliedChanges({ flag: false }, { flag: true }, table)).toEqual([{ key: 'flag', label: 'flag', from: 'off', to: 'on' }]);
  });
});

describe('diagnosticText', () => {
  it('is the command, then the account', () => {
    expect(diagnosticText(['--threads', '8'], ' plan: x \n')).toBe('bmoe-cli --threads 8\n\nplan: x\n');
  });
});

const dec = (knob: string, source: string, group?: string): PlanDecision => ({ knob, value: '1', source, reason: 'r', group });

const dev = (over: Partial<PlanDevice>): PlanDevice => ({
  name: 'D0',
  description: '',
  cpu: false,
  own_memory: false,
  memory_total: 0,
  prompt_ratio: 0,
  token_ratio: 0,
  uses: [],
  status: 'unused',
  why: '',
  ...over,
});

describe('groupDecisions', () => {
  it('follows the server group', () => {
    const g = groupDecisions([dec('a', 'measured', 'set'), dec('b', 'derived', 'kept'), dec('regime', 'derived', 'notes')]);
    expect([g.set.length, g.kept.length, g.notes.length]).toEqual([1, 1, 1]);
  });
  it('keeps no grouping policy of its own: an ungrouped decision is with the set ones', () => {
    const g = groupDecisions([dec('storage-rate', 'derived'), dec('a', 'operator')]);
    expect([g.set.length, g.kept.length, g.notes.length]).toEqual([2, 0, 0]);
  });
});

describe('deviceTone', () => {
  it('colours by role alone', () => {
    expect(deviceTone(dev({ status: 'used', uses: ['prompt'] }))).toBe('ok');
    expect(deviceTone(dev({ status: 'refused' }))).toBe('err');
    expect(deviceTone(dev({ status: 'unusable' }))).toBe('err');
    expect(deviceTone(dev({ status: 'unused' }))).toBe('');
    expect(deviceTone(dev({ status: 'a role added later' }))).toBe('');
  });
});

describe('rateText', () => {
  it('keeps one decimal, and two significant digits where one would read 0.0', () => {
    expect(rateText(1.7)).toBe('1.7');
    expect(rateText(0.1)).toBe('0.1');
    expect(rateText(0.0202)).toBe('0.020');
    expect(rateText(0.0049)).toBe('0.0049');
    expect(rateText(0)).toBe('-');
  });
});

describe('speedCheck', () => {
  it('reads the figures the tiles draw', () => {
    const c = speedCheck({ s_per_token: 0.302, cache_hit_pct: 38 }, { s_per_token: 0.24, cache_hit_pct: 63, tokens: 50 });
    expect(c.predictedTokS).toBeCloseTo(3.31, 2);
    expect(c.measuredTokS).toBeCloseTo(4.17, 2);
    expect(c.predictedHitPct).toBe(38);
    expect(c.measuredHitPct).toBe(63);
    // Measured against predicted in words is the server's (`speed_check`), never worked out here.
    expect(c).not.toHaveProperty('delta');
  });
  it('has no measured figures before a turn, and no hit rate without a cache', () => {
    const c = speedCheck({ s_per_token: 0.5 }, undefined);
    expect(c.measuredTokS).toBeNull();
    expect(speedCheck(undefined, { s_per_token: 1, cache_hit_pct: -1, tokens: 1 }).measuredHitPct).toBeNull();
  });
});
