import { describe, expect, it } from 'vitest';
import {
  advisorRow,
  groupOfKey,
  heldBytes,
  heldRows,
  hideDominated,
  hostPool,
  machineGroups,
  machineParts,
  outsideWalk,
  memoryBand,
  modelSpan,
  paramsShort,
  runSettings,
  shortValue,
  tabTitle,
  sortAdvisor,
  type AdvisorRow,
} from './machine';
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

describe('the host pool', () => {
  it('is the pool named host, else the first, and holds its rows outside a turn', () => {
    expect(hostPool(plan())?.name).toBe('host');
    const unnamed = plan({ memory: { pools: [{ ...plan().memory!.pools![0], name: 'ram' }] } as PlanAvailable['memory'] });
    expect(hostPool(unnamed)?.name).toBe('ram');
    expect(heldRows(plan()).map((r) => r.name)).toEqual(['dense', 'expert cache', 'kv']);
    expect(heldBytes(plan())).toBe(7 * GiB);
  });
});

describe('machineParts', () => {
  it('lists the storage, the memory and the devices, or only the used ones', () => {
    const devices = [
      { name: 'CPU', cpu: true, status: 'used' },
      { name: 'GPU0', cpu: false, status: 'unused' },
    ] as unknown as PlanAvailable['devices'];
    expect(machineParts(plan({ devices })).map((p) => p.key)).toEqual(['storage', 'memory', 'CPU', 'GPU0']);
    expect(machineParts(plan({ devices }), 'used').map((p) => p.role)).toEqual(['storage', 'memory', 'compute']);
    expect(machineParts(plan({ devices, host: undefined })).map((p) => p.key)).toEqual(['CPU', 'GPU0']);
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

describe('machineGroups', () => {
  const row = (key: string, group: string, extra: Partial<ParamSpec> = {}) =>
    ({ key, group, group_label: group.toUpperCase(), group_place: 'machine', group_part: 'compute', level: 'advanced', type: 'int', ...extra }) as ParamSpec;
  const dec = (knob: string) => ({ knob, group: 'set', source: 'derived' }) as PlanDecision;
  it('walks the machine groups in order, rows in table order, the deeper ones apart, whoever set them', () => {
    const params = [
      row('think', 'generation', { group_place: 'answer' }),
      row('cache', 'cache', { group_order: 6, form: true }),
      row('threads', 'devices', { group_order: 2, form: true }),
      row('devices', 'devices', { group_order: 2 }),
      row('lanes', 'devices', { group_order: 2, level: 'experimental' }),
      row('model', 'model', { group_read_only: true }),
    ];
    const g = machineGroups({ decisions: [dec('devices'), dec('think')] }, params, new Set(['lanes']));
    expect(g.map((x) => x.group)).toEqual(['devices', 'cache']);
    expect(g[0].rows.map((p) => p.key)).toEqual(['threads', 'devices']);
    expect(g[0].more.map((p) => p.key)).toEqual(['lanes']);
    expect(g[0].yours).toBe(1);
    expect(g[1].rows.map((p) => p.key)).toEqual(['cache']);
    expect(groupOfKey(g, 'cache')).toBe(1);
    expect(groupOfKey(g, 'think')).toBe(-1);
    expect(outsideWalk([dec('devices'), dec('think')], params).map((p) => p.key)).toEqual(['think']);
  });
  it('shows every row the server says the plan settled, whatever its level', () => {
    const params = [row('threads', 'devices', { form: true }), row('lanes', 'devices', { level: 'experimental' }), row('deep', 'devices', { level: 'debug' })];
    const g = machineGroups({ decisions: [], settled: ['lanes'] }, params, new Set());
    expect(g[0].rows.map((p) => p.key)).toEqual(['threads', 'lanes']);
    expect(g[0].more.map((p) => p.key)).toEqual(['deep']);
  });
});

describe('advisor', () => {
  const row = (id: string, tone: string, tokS: number | null, params: number, good = false, bytes = params / 2): AdvisorRow =>
    ({ id, title: id, quant: '', bytes, check: { verdict: { runs_here: tone !== 'err' } }, tokS, params, tone, good }) as AdvisorRow;
  const rows = [row('slow-big', 'ok', 3, 200e9), row('fast-small', 'ok', 40, 4e9, true), row('mid', 'ok', 15, 35e9, true), row('no', 'err', null, 700e9)];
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
    expect([r.tokS, r.params, r.tone, r.good]).toEqual([12, 35e9, 'warn', false]);
  });
  it('orders by the server\'s good_here, never a pace of its own', () => {
    // 'quick' is fast but the server did not call it good here: it falls behind the good ones.
    const g = [row('quick', 'ok', 50, 2e9), row('big', 'ok', 9, 30e9, true), row('small', 'ok', 20, 8e9, true)];
    expect(sortAdvisor(g, 'balanced').map((r) => r.id)).toEqual(['big', 'small', 'quick']);
  });
  it('shows a discovered family as the variant the server picked', () => {
    const r = advisorRow({ id: 'hf:a/b', title: 'b-Q4.gguf', quant: 'Q4', bytes: 10 }, {
      title: 'b-Q8.gguf',
      picked: { id: 'hf:a/b/b-Q8.gguf', name: 'b-Q8.gguf', quant: 'Q8_0', bytes: 20 },
      model: { n_params: 1e9 },
      verdict: { tone: 'ok', good_here: true },
    } as never);
    expect([r.id, r.title, r.quant, r.bytes, r.good]).toEqual(['hf:a/b', 'b-Q8.gguf', 'Q8_0', 20, true]);
  });
  it('hides a row another that runs here beats on speed, size and bits a weight', () => {
    const d = [
      row('best', 'ok', 20, 30e9, true, 18e9),
      row('beaten', 'ok', 10, 8e9, true, 4e9),
      row('faster', 'ok', 40, 4e9, true, 2e9),
      row('tie', 'ok', 20, 30e9, true, 18e9),
      row('unpriced', 'ok', null, 1e9),
      row('refused', 'err', 90, 100e9, false, 80e9),
    ];
    expect(hideDominated(d).map((r) => r.id)).toEqual(['best', 'faster', 'tie', 'unpriced', 'refused']);
  });
  it('keeps one row of a file two publishers offer', () => {
    const a = { ...row('a', 'ok', 20, 1e9, true, 1e9), title: 'm-Q8_0.gguf', quant: 'Q8_0' };
    const b = { ...a, id: 'b' };
    expect(hideDominated([a, b]).map((r) => r.id)).toEqual(['a']);
  });
  it('keeps one row of a model offered by the catalog and a publisher, the one the order puts first', () => {
    const cat = { ...row('catalog', 'ok', 12, 35e9, false, 20e9), title: 'Qwen4-35B-A3B' };
    const hf = { ...row('hf', 'ok', 18, 35e9, true, 18e9), title: 'Qwen4-35B-A3B-Q8_0.gguf' };
    expect(hideDominated([cat, hf]).map((r) => r.id)).toEqual(['hf']);
  });
  it('puts the smaller first before the machine is measured', () => {
    const g = [row('giant', 'ok', null, 100e9, false, 60e9), row('small', 'ok', null, 4e9, false, 3e9)];
    expect(sortAdvisor(g, 'balanced').map((r) => r.id)).toEqual(['small', 'giant']);
  });
  it('says parameter counts as people do', () => {
    expect([paramsShort(35e9), paramsShort(4.5e9), paramsShort(6e8), paramsShort(0)]).toEqual(['35B', '4.5B', '600M', '']);
  });
  it('names the computer first in the tab, and nothing where it has no name', () => {
    expect(tabTitle('App', 'studio')).toBe('studio · App');
    expect([tabTitle('App', ''), tabTitle('App', undefined)]).toEqual(['App', 'App']);
  });
  it('marks the tab of a computer that is answering, named or not', () => {
    expect(tabTitle('App', 'studio', true)).toBe('● studio · App');
    expect(tabTitle('App', undefined, true)).toBe('● App');
  });
  it('cuts a long setting value short, and leaves the others alone', () => {
    expect([shortValue(''), shortValue('x'.repeat(120))]).toEqual(['', 'x'.repeat(120)]);
    expect(shortValue('x'.repeat(121))).toBe('x'.repeat(119) + '…');
  });
  it('returns non_default run settings when present and falls back to changed', () => {
    const base = { model: 'm.gguf', started: 1, auto: true, measured_tok_s: 10, tokens: 64, changed: [{ key: 'k', label: 'K', value_text: '1' }] };
    expect(runSettings(base)).toEqual([{ key: 'k', label: 'K', value_text: '1', source: 'user' }]);
    const detailed = { ...base, non_default: [{ key: 'p', label: 'P', value_text: '2', default_text: '1', source: 'plan' as const }] };
    expect(runSettings(detailed)).toEqual(detailed.non_default);
    expect(runSettings({ ...base, non_default: [] })).toEqual([]);
  });
});
