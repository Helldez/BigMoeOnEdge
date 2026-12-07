import { describe, expect, it } from 'vitest';
import { advisorRow, memoryBand, modelSpan, paramsShort, planSteps, sortAdvisor, worstTone, type AdvisorRow } from './machine';
import type { ParamSpec, PlanAvailable, PlanDecision } from './types';

const GiB = 1024 ** 3;
const plan = (over: Partial<PlanAvailable> = {}): PlanAvailable =>
  ({
    available: true,
    regime: 'experts-stream',
    streaming_declined: false,
    host: { memory_total: 16 * GiB, memory_installed: 16 * GiB, holdable: 8 * GiB, cores: 10, storage_mibs: 6000, text: '' },
    model_facts: { file_bytes: 20 * GiB },
    memory: {
      pools: [
        {
          name: 'host',
          label: 'This computer',
          cap_bytes: 8 * GiB,
          rows: [
            { name: 'dense', label: 'Dense', bytes: 1 * GiB, in_turn: false, weights: true },
            { name: 'expert cache', label: 'Expert cache', bytes: 5 * GiB, in_turn: false, weights: true },
            { name: 'kv', label: 'Context', bytes: 1 * GiB, in_turn: false, weights: false },
            { name: 'slots', label: 'Slots', bytes: 1 * GiB, in_turn: true, weights: false },
          ],
        },
      ],
    },
    ...over,
  }) as unknown as PlanAvailable;

describe('memoryBand', () => {
  it('draws other apps, the held rows and the free rest over the whole memory', () => {
    const parts = memoryBand(plan(), 'other', 'free');
    expect(parts.map((p) => p.key)).toEqual(['other', 'row-dense', 'row-expert cache', 'row-kv', 'free']);
    expect(parts[0].bytes).toBe(8 * GiB);
    expect(parts.at(-1)!.bytes).toBe(1 * GiB);
    expect(parts.reduce((a, p) => a + p.frac, 0)).toBeCloseTo(1);
  });
  it('is empty without the machine facts', () => {
    expect(memoryBand(plan({ host: undefined }), 'o', 'f')).toEqual([]);
  });
});

describe('modelSpan', () => {
  it('splits a streamed model into what memory keeps and what storage serves', () => {
    expect(modelSpan(plan())).toEqual({ inMemory: 6 * GiB, onStorage: 14 * GiB, file: 20 * GiB, scale: 16 * GiB });
  });
  it('counts the whole file as mapped when nothing streams', () => {
    expect(modelSpan(plan({ regime: 'resident' }))!.onStorage).toBe(0);
  });
});

describe('planSteps', () => {
  const spec = (key: string, level: string, extra: Partial<ParamSpec> = {}) => ({ key, level, ...extra }) as ParamSpec;
  const dec = (knob: string, group: string, source = 'derived') => ({ knob, group, source }) as PlanDecision;
  it('keeps parameters only, splits by level, marks the person’s own', () => {
    const { main, more } = planSteps(
      [dec('a', 'set'), dec('b', 'kept', 'operator'), dec('c', 'set'), dec('note', 'notes'), dec('unknown', 'set'), dec('a', 'set')],
      [spec('a', 'basic'), spec('b', 'advanced'), spec('c', 'expert'), spec('note', 'basic')],
      new Set(),
    );
    expect(main.map((s) => [s.spec.key, s.yours])).toEqual([['a', false], ['b', true]]);
    expect(more.map((s) => s.spec.key)).toEqual(['c']);
  });
});

describe('worstTone', () => {
  it('picks the worst', () => {
    expect(worstTone([{ tone: 'ok' }, { tone: 'err' }, { tone: 'warn' }] as never)).toBe('err');
    expect(worstTone([])).toBe('');
  });
});

describe('advisor', () => {
  const row = (id: string, tone: string, tokS: number | null, params: number): AdvisorRow =>
    ({ id, title: id, quant: '', bytes: params / 2, check: null, tokS, params, tone }) as AdvisorRow;
  const rows = [row('slow-big', 'ok', 3, 200e9), row('fast-small', 'ok', 40, 4e9), row('mid', 'ok', 15, 35e9), row('no', 'err', null, 700e9)];
  it('orders what runs first, then by the chosen sort', () => {
    expect(sortAdvisor(rows, 'quality').map((r) => r.id)).toEqual(['slow-big', 'mid', 'fast-small', 'no']);
    expect(sortAdvisor(rows, 'speed').map((r) => r.id)).toEqual(['fast-small', 'mid', 'slow-big', 'no']);
    expect(sortAdvisor(rows, 'balanced').map((r) => r.id)).toEqual(['mid', 'fast-small', 'slow-big', 'no']);
  });
  it('reads the check', () => {
    const r = advisorRow({ id: 'x', title: 'X', quant: 'Q4', bytes: 1 }, {
      model: { n_params: 35e9 },
      verdict: { tone: 'warn' },
      estimate: { tok_s: 12 },
    } as never);
    expect([r.tokS, r.params, r.tone]).toEqual([12, 35e9, 'warn']);
  });
  it('says parameter counts as people do', () => {
    expect([paramsShort(35e9), paramsShort(4.5e9), paramsShort(6e8), paramsShort(0)]).toEqual(['35B', '4.5B', '600M', '']);
  });
});
