import { describe, expect, it } from 'vitest';
import {
  advancedCards,
  automaticNow,
  choiceOf,
  helpParts,
  inForm,
  isDefault,
  resettableKeys,
  sameValue,
  settingsCards,
  valueText,
  yoursIn,
  specialLabel,
  typicalText,
} from './schema';
import type { ParamSpec, PlanDecision } from './types';

// Synthetic rows: the tests must not depend on the engine's real parameter table.
function spec(key: string, group: string, level: string, extra: Partial<ParamSpec> = {}): ParamSpec {
  return {
    key,
    label: key.toUpperCase(),
    type: 'int',
    group,
    group_label: `${group} label`,
    level,
    scope: 'session',
    help: '',
    flag: `--${key}`,
    default: 0,
    ...extra,
  };
}

const rows = [
  spec('a', 'g1', 'basic'),
  spec('b', 'g2', 'advanced', { form: true }),
  spec('c', 'g1', 'debug'),
  spec('d', 'g3', 'experimental'),
  spec('e', 'g2', 'basic'),
  spec('f', 'g2', 'advanced', { form: false }),
];

const keys = (ps: ParamSpec[]) => ps.map((p) => p.key);

describe('yoursIn', () => {
  it('counts what the person set, less a read-only group a form cannot set back', () => {
    expect(yoursIn(rows, new Set(['f', 'a']))).toBe(2);
    expect(yoursIn([spec('m', 'model', 'basic', { group_read_only: true })], new Set(['m']))).toBe(0);
  });
});

describe('inForm', () => {
  it('follows the table, and takes the basic rows from a server that does not say', () => {
    expect(inForm(spec('x', 'g', 'advanced', { form: true }))).toBe(true);
    expect(inForm(spec('x', 'g', 'basic', { form: false }))).toBe(false);
    expect(inForm(spec('x', 'g', 'basic'))).toBe(true);
    expect(inForm(spec('x', 'g', 'advanced'))).toBe(false);
  });
});

describe('advancedCards', () => {
  it('leaves the rows about how this machine runs it to the Machine screen', () => {
    const m = [spec('a', 'g1', 'basic'), spec('t', 'g2', 'basic', { group_place: 'machine' }), spec('u', 'g2', 'debug', { group_place: 'machine' })];
    expect([...settingsCards(m), ...advancedCards(m)].flatMap((x) => keys(x.params))).toEqual(['a']);
  });

  it('holds every row the form leaves out, cut into the same groups in the same order', () => {
    const ordered = rows.map((p) => ({ ...p, group_order: Number(p.group.slice(1)) }));
    const c = advancedCards(ordered);
    expect(c.map((x) => x.group)).toEqual(['g1', 'g2', 'g3']);
    expect(keys(c[0].params)).toEqual(['c']);
    expect(keys(c[1].params)).toEqual(['f']);
    expect(keys(c[2].params)).toEqual(['d']);
    // With the form's cards, every row appears exactly once.
    const all = [...settingsCards(rows), ...c].flatMap((x) => keys(x.params)).sort();
    expect(all).toEqual(keys(rows).sort());
  });

  it('leaves out a launch-only path and a read-only group', () => {
    const t = [
      ...rows,
      spec('p', 'g3', 'experimental', { type: 'path' }),
      spec('m', 'model', 'advanced', { type: 'path', group_read_only: true }),
    ];
    const c = advancedCards(t);
    expect(c.map((x) => x.group)).toEqual(['g1', 'g3', 'g2']);
    expect(keys(c[1].params)).toEqual(['d']);
  });
});

describe('settingsCards', () => {
  it('gives every group with a form row one card, its rows in table order', () => {
    const c = settingsCards(rows);
    expect(c.map((x) => x.group)).toEqual(['g1', 'g2']);
    expect(keys(c[0].params)).toEqual(['a']);
    expect(keys(c[1].params)).toEqual(['b', 'e']);
    expect(c[0].label).toBe('g1 label');
  });

  it('orders cards by the table group order, not by where a group first appears', () => {
    const ordered = [
      spec('x', 'late', 'basic', { group_order: 2 }),
      spec('y', 'early', 'basic', { group_order: 0 }),
      spec('z', 'mid', 'basic', { group_order: 1 }),
    ];
    expect(settingsCards(ordered).map((x) => x.group)).toEqual(['early', 'mid', 'late']);
  });

  it('carries the group help and the read-only mark from the table', () => {
    const c = settingsCards([spec('m', 'picked', 'basic', { group_help: 'One line.', group_read_only: true })]);
    expect(c[0].help).toBe('One line.');
    expect(c[0].readOnly).toBe(true);
  });

  it('falls back to the group key when group_label is empty', () => {
    const g = settingsCards([spec('x', 'raw', 'basic', { group_label: '' })]);
    expect(g[0].label).toBe('raw');
  });
});

describe('resettableKeys', () => {
  it('leaves launch keys and read-only rows, and keeps the rest of what the person set', () => {
    const table = [
      spec('file', 'picked', 'basic', { group_read_only: true }),
      spec('threads', 'g', 'basic'),
      spec('temp', 'g', 'basic'),
    ];
    expect(resettableKeys(['file', 'threads', 'temp'], ['threads'], table)).toEqual(['temp']);
    expect(resettableKeys(['file'], [], table)).toEqual([]);
    expect(resettableKeys(['temp', 'unknown'], [], table)).toEqual(['temp', 'unknown']);
  });
});

describe('default comparison', () => {
  it('compares across JSON types', () => {
    expect(sameValue(8, 8)).toBe(true);
    expect(sameValue(8, '8')).toBe(true);
    expect(sameValue('auto', 'auto')).toBe(true);
    expect(sameValue('auto', 0)).toBe(false);
    expect(sameValue(true, 'true')).toBe(false);
    expect(sameValue('', 0)).toBe(false);
  });

  it('isDefault uses the schema default', () => {
    const s = spec('k', 'g', 'basic', { default: 'auto', accepts_auto: true });
    expect(isDefault(s, 'auto')).toBe(true);
    expect(isDefault(s, 4096)).toBe(false);
  });
});

describe('special values and the typical range', () => {
  const lanes = spec('lanes', 'g', 'advanced', {
    unit: 'lanes',
    typical: { min: 2, max: 8 },
    special: [{ value: 0, label: 'off' }],
  });

  it('names a special value whatever JSON type carries it', () => {
    expect(specialLabel(lanes, 0)).toBe('off');
    expect(specialLabel(lanes, '0')).toBe('off');
    expect(specialLabel(lanes, 4)).toBeUndefined();
    expect(specialLabel(spec('x', 'g', 'basic'), 0)).toBeUndefined();
  });

  it('says the typical range in words', () => {
    expect(typicalText(lanes)).toBe('usually 2 to 8');
    expect(typicalText(spec('x', 'g', 'basic', { typical: { min: 3, max: 3 } }))).toBe('usually 3');
    expect(typicalText(spec('x', 'g', 'basic'))).toBe('');
  });
});

describe('helpParts', () => {
  it('keeps the first sentence and folds the rest', () => {
    expect(helpParts('Parallel expert-read lanes, including the calling thread. 1 is the serial baseline.')).toEqual({
      lead: 'Parallel expert-read lanes, including the calling thread.',
      rest: '1 is the serial baseline.',
    });
  });

  it('does not split on an abbreviation or a short opening', () => {
    expect(helpParts('Run it on this device (e.g. HTP0) while decode stays.').rest).toBe('');
    expect(helpParts('Compute threads.').lead).toBe('Compute threads.');
  });
});


describe('the menu', () => {
  const planned: PlanDecision = { knob: 'prefill-device', value: 'NPU0', source: 'measured', reason: '' };
  const devices = spec('prefill-device', 'devices', 'advanced', {
    type: 'choice',
    automatic_label: 'Automatic',
    choices: [
      { value: 'cpu', label: 'Processor' },
      { value: 'NPU0', label: 'The NPU', verdict: { badge: 'Wrong results', why: 'It did not match.' } },
    ],
  });
  const cache = spec('size', 'cache', 'basic', {
    unit: 'MiB',
    custom: true,
    special: [{ value: 0, label: 'off' }],
    choices: [
      { value: '0', label: 'off' },
      { value: '4096', label: '4 GiB' },
    ],
  });

  it('finds a value among the choices, a number by its text', () => {
    expect(choiceOf(devices, 'NPU0')?.label).toBe('The NPU');
    expect(choiceOf(cache, 4096)?.label).toBe('4 GiB');
    expect(choiceOf(cache, 5000)).toBeUndefined();
  });

  it('words a value by its choice, its name, or itself with its unit', () => {
    expect(valueText(cache, 4096)).toBe('4 GiB');
    expect(valueText(cache, 5000)).toBe('5000 MiB');
    expect(valueText(cache, 'auto')).toBe('auto');
    expect(valueText(cache, undefined)).toBe('');
  });

  it('says what Automatic comes to: who computes it, the value in force, the plan\'s words', () => {
    expect(automaticNow(devices, 'cpu', { ...planned, now_text: 'Card (1)' })).toBe('Card (1)');
    expect(automaticNow(devices, 'NPU0', undefined)).toBe('The NPU');
    expect(automaticNow(devices, 'auto', { ...planned, value_text: 'cpu only' })).toBe('cpu only');
    expect(automaticNow(cache, 5000, undefined)).toBe('5000 MiB');
    expect(automaticNow(devices, '', undefined)).toBe('');
    expect(automaticNow(devices, 'auto', undefined)).toBe('');
  });
});
