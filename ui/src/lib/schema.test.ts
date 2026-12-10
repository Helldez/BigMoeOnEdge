import { describe, expect, it } from 'vitest';
import {
  AUTOMATIC,
  advancedCards,
  automaticNow,
  automaticSelection,
  choiceOf,
  withBackend,
  multiSelected,
  multiValue,
  differsFromPlan,
  helpParts,
  inForm,
  isDefault,
  resettableKeys,
  setByYou,
  sameValue,
  settingsCards,
  specialLabel,
  typicalText,
  valueSource,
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

describe('setByYou', () => {
  it('lists every row the person set, in or out of the form, in table order', () => {
    expect(keys(setByYou(rows, new Set(['f', 'a', 'd'])))).toEqual(['a', 'd', 'f']);
    expect(setByYou(rows, new Set())).toEqual([]);
    const ro = [spec('m', 'model', 'basic', { group_read_only: true }), spec('x', 'g', 'basic')];
    expect(keys(setByYou(ro, new Set(['m', 'x'])))).toEqual(['x']);
    expect(settingsCards(ro, new Set(['m', 'x'])).map((c) => c.group)).toEqual(['model']);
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

  it('leaves out what Set by you lists, a launch-only path and a read-only group', () => {
    const t = [
      ...rows,
      spec('p', 'g3', 'experimental', { type: 'path' }),
      spec('m', 'model', 'advanced', { type: 'path', group_read_only: true }),
    ];
    const c = advancedCards(t, new Set(['f']));
    expect(c.map((x) => x.group)).toEqual(['g1', 'g3']);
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

  it('leaves the rows the person set to Set by you, so each row appears once', () => {
    const c = settingsCards(rows, new Set(['b', 'd']));
    expect(c.map((x) => x.group)).toEqual(['g1', 'g2']);
    expect(keys(c[1].params)).toEqual(['e']);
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

describe('where a value came from', () => {
  const planned: PlanDecision = { knob: 'k', value: '703', source: 'derived', reason: '', group: 'set' };
  const kept: PlanDecision = { knob: 'k', value: '8', source: 'operator', reason: '', group: 'kept' };

  it('is the person, else the plan that decided it, else the default', () => {
    expect(valueSource(true, planned)).toBe('you');
    expect(valueSource(false, planned)).toBe('plan');
    expect(valueSource(false, kept)).toBe('default');
    expect(valueSource(false, undefined)).toBe('default');
  });

  it('differs from the plan only where the plan decided a different value', () => {
    expect(differsFromPlan(703, planned)).toBe(false);
    expect(differsFromPlan(512, planned)).toBe(true);
    expect(differsFromPlan(true, { ...planned, value: 'true' })).toBe(false);
    expect(differsFromPlan(512, kept)).toBe(false);
    expect(differsFromPlan(512, undefined)).toBe(false);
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


describe('automatic choices', () => {
  const devices: ParamSpec = {
    key: 'prefill-device',
    label: 'Reading your message',
    type: 'choice',
    group: 'devices',
    group_label: 'Where it runs',
    level: 'advanced',
    scope: 'session',
    help: '',
    flag: '--prefill-device',
    default: 'cpu',
    automatic: true,
    automatic_label: 'Automatic',
    choices: [
      { value: 'cpu', label: 'Processor' },
      { value: 'NPU0', label: 'The NPU' },
    ],
  };

  it('is selected until the person sets a value', () => {
    expect(automaticSelection(false, 'NPU0')).toBe(AUTOMATIC);
    expect(automaticSelection(true, 'cpu')).toBe('cpu');
  });

  it('names what Automatic comes to by the row\'s own labels', () => {
    expect(automaticNow(devices, 'NPU0', undefined)).toBe('The NPU');
    const planned: PlanDecision = { knob: 'prefill-device', value: 'NPU0', source: 'measured', reason: '' };
    expect(automaticNow(devices, '', planned)).toBe('The NPU');
    expect(automaticNow(devices, '', { ...planned, value: 'off', value_text: 'off' })).toBe('off');
    expect(automaticNow(devices, '', undefined)).toBe('');
  });
});

describe('cards ticked together', () => {
  const cards: ParamSpec = {
    key: 'devices',
    label: 'Writing the answer',
    type: 'choice',
    group: 'devices',
    group_label: 'Where it runs',
    level: 'advanced',
    scope: 'session',
    help: '',
    flag: '--devices',
    default: 'auto',
    automatic: true,
    automatic_label: 'Automatic',
    multiple: true,
    empty_value: 'cpu',
    empty_label: 'Processor only',
    choices: [
      { value: 'GPU0', label: 'Card (1)' },
      { value: 'GPU1', label: 'Card (2)' },
    ],
  };

  it('reads a value as the cards it holds', () => {
    expect(multiSelected(cards, 'GPU1')).toEqual(['GPU1']);
    expect(multiSelected(cards, 'GPU0,GPU1')).toEqual(['GPU0', 'GPU1']);
    expect(multiSelected(cards, 'all')).toEqual(['GPU0', 'GPU1']);
    expect(multiSelected(cards, 'cpu')).toEqual([]);
    expect(multiSelected(cards, 'auto')).toEqual([]);
  });

  it('stores the ticked cards in the row\'s order, the empty value with none', () => {
    expect(multiValue(cards, ['GPU1', 'GPU0'])).toBe('GPU0,GPU1');
    expect(multiValue(cards, ['GPU1'])).toBe('GPU1');
    expect(multiValue(cards, [])).toBe('cpu');
    expect(multiSelected(cards, multiValue(cards, ['GPU1']))).toEqual(['GPU1']);
  });

  it('names what Automatic comes to by the cards\' labels', () => {
    expect(automaticNow(cards, 'GPU0,GPU1', undefined)).toBe('Card (1), Card (2)');
    expect(automaticNow(cards, 'cpu', undefined)).toBe('Processor only');
    expect(automaticNow(cards, 'auto', { knob: 'devices', value: 'cpu only', source: 'derived', reason: '', value_text: 'cpu only' })).toBe('cpu only');
  });
});

describe('a card two backends drive', () => {
  const cards: ParamSpec = {
    key: 'devices',
    label: 'Writing the answer',
    type: 'choice',
    group: 'devices',
    group_label: 'Where it runs',
    level: 'advanced',
    scope: 'session',
    help: '',
    flag: '--devices',
    default: 'auto',
    automatic: true,
    multiple: true,
    empty_value: 'cpu',
    empty_label: 'Processor only',
    choices: [
      { value: 'A0', label: 'Card (1)', backends: [{ value: 'A0', label: 'One' }, { value: 'B0', label: 'Two' }] },
      { value: 'A1', label: 'Card (2)', verdict: { badge: 'Wrong results', why: 'It did not match.' } },
    ],
  };

  it('is one choice whichever backend the value names', () => {
    expect(choiceOf(cards, 'B0')?.label).toBe('Card (1)');
    expect(choiceOf(cards, 'A1')?.label).toBe('Card (2)');
    expect(choiceOf(cards, 'C9')).toBeUndefined();
  });

  it('ticks and stores the backend in force, one per card', () => {
    expect(multiSelected(cards, 'B0,A1')).toEqual(['B0', 'A1']);
    expect(multiValue(cards, ['A1', 'B0'])).toBe('B0,A1');
    const moved = withBackend(cards, ['A0', 'A1'], cards.choices![0], 'B0');
    expect(multiValue(cards, moved)).toBe('B0,A1');
    expect(automaticNow(cards, 'B0', undefined)).toBe('Card (1)');
  });

  it('says who the plan runs it on before anything else', () => {
    const d: PlanDecision = { knob: 'prefill-device', value: 'off', source: 'derived', reason: '', now_text: 'Card (1), Card (2)' };
    expect(automaticNow(cards, 'cpu', d)).toBe('Card (1), Card (2)');
  });
});
