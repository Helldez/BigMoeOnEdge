import { describe, expect, it } from 'vitest';
import type { ConversationSummary, Item, ToolItem } from './agent';
import { t } from './text';
import {
  applyAgentEvent,
  applyDelta,
  blocks,
  dateBucket,
  diffStat,
  groupConversations,
  latestFile,
  runSummary,
  summaryText,
  truncateFrom,
  upsertItem,
  upsertSummary,
  waitingApproval,
  type AgentView,
} from './items';

const tool = (id: string, name: string, extra: Partial<ToolItem> = {}): ToolItem => ({ id, kind: 'tool', tool: name, title: name, state: 'done', ...extra });

describe('the item reducer', () => {
  it('appends a new item and replaces a known one where it stands', () => {
    let items: Item[] = [];
    items = upsertItem(items, { id: 'u1', kind: 'user', text: 'hi' });
    items = upsertItem(items, { id: 'a1', kind: 'assistant', text: '', streaming: true });
    items = upsertItem(items, tool('t1', 'read_file', { state: 'running' }));
    items = upsertItem(items, { id: 'a1', kind: 'assistant', text: 'done', streaming: false });
    expect(items.map((i) => i.id)).toEqual(['u1', 'a1', 't1']);
    expect(items[1]).toMatchObject({ text: 'done', streaming: false });
  });

  it('appends deltas to the answer, and starts one it has not seen', () => {
    let items: Item[] = [{ id: 'u1', kind: 'user', text: 'hi' }];
    items = applyDelta(items, { conversation: 'c', item: 'a1', reasoning: 'Let me ' });
    items = applyDelta(items, { conversation: 'c', item: 'a1', reasoning: 'think.' });
    items = applyDelta(items, { conversation: 'c', item: 'a1', text: 'Hel' });
    items = applyDelta(items, { conversation: 'c', item: 'a1', text: 'lo' });
    expect(items[1]).toEqual({ id: 'a1', kind: 'assistant', text: 'Hello', reasoning: 'Let me think.', streaming: true });
    // The whole item that follows the deltas wins.
    items = upsertItem(items, { id: 'a1', kind: 'assistant', text: 'Hello!', reasoning: 'Let me think.', streaming: false });
    expect(items[1]).toMatchObject({ text: 'Hello!', streaming: false });
  });

  it('turns a card the model is still writing into the call that runs, in place', () => {
    let items: Item[] = [{ id: 'a1', kind: 'assistant', text: '', streaming: true }];
    items = upsertItem(items, tool('t1', 'write_file', { state: 'composing', title: 'write_file', bytes: 0 }));
    items = upsertItem(items, tool('t1', 'write_file', { state: 'composing', title: 'Write page.html', bytes: 12000 }));
    expect(items[1]).toMatchObject({ state: 'composing', title: 'Write page.html', bytes: 12000 });
    expect(runSummary(items)).toMatchObject({ pending: 1, created: 0 });
    items = upsertItem(items, tool('t1', 'write_file', { state: 'done', title: 'Write page.html', args: { path: 'page.html' } }));
    expect(items.map((i) => i.id)).toEqual(['a1', 't1']);
    expect(runSummary(items)).toMatchObject({ pending: 0, created: 1 });
  });

  it('counts the question whether to keep going as a wait, never as something done (#947)', () => {
    const items: Item[] = [tool('k1', 'keep_going', { state: 'waiting', title: 'Keep going?' })];
    expect(runSummary(items)).toMatchObject({ pending: 1, other: 0 });
    expect(runSummary([tool('k1', 'keep_going', { state: 'done', title: 'Keep going?' })])).toMatchObject({ pending: 0, other: 0 });
  });

  it("grows a card's arguments from its deltas, through the item that refreshes it, until it runs", () => {
    let items: Item[] = [tool('t1', 'write_file', { state: 'composing', title: 'write_file', bytes: 0 })];
    items = applyDelta(items, { conversation: 'c', item: 't1', arguments: '{"path":"p.html","content":"<p' });
    items = upsertItem(items, tool('t1', 'write_file', { state: 'composing', title: 'Write p.html', bytes: 31 }));
    items = applyDelta(items, { conversation: 'c', item: 't1', arguments: '>hi' });
    expect(items[0]).toMatchObject({ title: 'Write p.html', draft: '{"path":"p.html","content":"<p>hi' });
    items = upsertItem(items, tool('t1', 'write_file', { state: 'done', title: 'Write p.html' }));
    expect((items[0] as ToolItem).draft).toBeUndefined();
  });

  it('makes no card from an arguments piece alone, and none on a card that runs', () => {
    expect(applyDelta([], { conversation: 'c', item: 't1', arguments: '{' })).toEqual([]);
    const running: Item[] = [tool('t1', 'write_file', { state: 'running' })];
    expect(applyDelta(running, { conversation: 'c', item: 't1', arguments: 'x' })).toEqual(running);
  });

  it('ignores a delta for an item that is not an answer', () => {
    const items: Item[] = [{ id: 'u1', kind: 'user', text: 'hi' }];
    expect(applyDelta(items, { conversation: 'c', item: 'u1', text: 'x' })).toEqual(items);
  });

  it('drops an edited question and everything after it', () => {
    const items: Item[] = [
      { id: 'u1', kind: 'user', text: 'a' },
      { id: 'a1', kind: 'assistant', text: 'b' },
      { id: 'u2', kind: 'user', text: 'c' },
      { id: 'a2', kind: 'assistant', text: 'd' },
    ];
    expect(truncateFrom(items, 'u2').map((i) => i.id)).toEqual(['u1', 'a1']);
    expect(truncateFrom(items, 'nope')).toHaveLength(4);
  });
});

describe('the conversation list', () => {
  const list: ConversationSummary[] = [
    { id: 'a', title: 'A', workspace: null, mode: 'ask', route: 'local', state: 'idle', updated: '2026-10-27T10:00:00Z' },
    { id: 'b', title: 'B', workspace: null, mode: 'ask', route: 'local', state: 'idle', updated: '2026-10-27T09:00:00Z' },
  ];
  it('updates a row in place and keeps newest first', () => {
    const out = upsertSummary(list, { id: 'b', state: 'running', updated: '2026-10-27T11:00:00Z' });
    expect(out.map((c) => c.id)).toEqual(['b', 'a']);
    expect(out[0]).toMatchObject({ title: 'B', state: 'running' });
  });
  it('adds a conversation it did not list', () => {
    expect(upsertSummary(list, { id: 'c', title: 'C', updated: 1_900_000_000 }).map((c) => c.id)).toEqual(['c', 'a', 'b']);
  });
  it('groups by workspace first, then plain chats by date', () => {
    const now = Date.parse('2026-10-27T12:00:00');
    const rows: ConversationSummary[] = [
      { ...list[0], id: '1', updated: Date.parse('2026-10-27T08:00:00') },
      { ...list[0], id: '2', updated: Date.parse('2026-10-26T08:00:00') },
      { ...list[0], id: '3', workspace: 'w', updated: Date.parse('2026-10-01T08:00:00') },
      { ...list[0], id: '4', workspace: 'gone', updated: Date.parse('2026-01-01T08:00:00') },
    ];
    const g = groupConversations(rows, [{ id: 'w', name: 'site', path: '/p/site' }], now);
    expect(g.map((x) => x.key)).toEqual(['ws:w', 'date:today', 'date:yesterday', 'date:older']);
    expect(groupConversations(rows, [], now, 'zzz')).toEqual([]);
  });
  it('buckets dates', () => {
    const now = Date.parse('2026-10-27T12:00:00');
    expect(dateBucket(Date.parse('2026-10-24T12:00:00'), now)).toBe('week');
    expect(dateBucket(Date.parse('2026-10-10T12:00:00'), now)).toBe('month');
    expect(dateBucket(NaN, now)).toBe('older');
  });
});

describe('runs of tool calls', () => {
  const diff = '--- a/x\n+++ b/x\n@@ -1,3 +1,4 @@\n-old\n+new\n+more\n same';
  const run: Item[] = [
    tool('1', 'read_file', { args: { path: 'a.ts' } }),
    tool('2', 'read_file', { args: { path: 'b.ts' } }),
    tool('3', 'read_file', { args: { path: 'a.ts' } }),
    tool('4', 'edit_file', { args: { path: 'a.ts' }, diff }),
    tool('5', 'edit_file', { args: { path: 'c.ts' }, diff }),
  ];

  it('groups consecutive tool calls between messages', () => {
    const items: Item[] = [{ id: 'u', kind: 'user', text: 'go' }, ...run, { id: 'a', kind: 'assistant', text: 'ok' }];
    const b = blocks(items);
    expect(b.map((x) => x.kind)).toEqual(['item', 'run', 'item']);
    expect(b[1].kind === 'run' && b[1].items).toHaveLength(5);
  });

  it('keeps a run whole across the empty turns that only called tools', () => {
    const items: Item[] = [
      { id: 'u', kind: 'user', text: 'go' },
      { id: 'e1', kind: 'assistant', text: '', reasoning: '' },
      run[0],
      { id: 'e2', kind: 'assistant', text: '  ', reasoning: '' },
      run[1],
      { id: 's', kind: 'assistant', text: '', reasoning: '', streaming: true },
    ];
    const b = blocks(items);
    expect(b.map((x) => x.kind)).toEqual(['item', 'run']); // an answer not begun yet is Moe's to say
    expect(b[1].kind === 'run' && b[1].items).toHaveLength(2);
  });

  it('counts files touched once each, and lines changed', () => {
    expect(diffStat(diff)).toEqual({ added: 2, removed: 1 });
    const s = runSummary(run);
    expect(s).toMatchObject({ read: 2, edited: 2, added: 4, removed: 2, pending: 0 });
  });

  it('says a run in one line', () => {
    expect(summaryText(runSummary(run), t)).toBe('Read 2 files, edited 2 files, +4 −2');
    expect(summaryText(runSummary([tool('1', 'exec_shell_command')]), t)).toBe('Ran 1 command');
    expect(
      summaryText(runSummary([tool('1', 'file_glob_search'), tool('2', 'grep_search'), tool('3', 'read_file')]), t),
    ).toBe('Read 1 file, looked in 1 folder, searched the files once');
    expect(summaryText(runSummary([tool('1', 'docs_search')]), t)).toBe('Took 1 other step');
  });

  it("counts another agent's tool calls by their protocol kind", () => {
    expect(summaryText(runSummary([tool('1', 'execute'), tool('2', 'read'), tool('3', 'think'), tool('4', 'fetch')]), t)).toBe(
      'Read 1 file, ran 1 command, opened 1 web page, took 1 other step',
    );
  });

  it('does not count a denied change as made', () => {
    const s = runSummary([tool('1', 'edit_file', { state: 'denied', diff })]);
    expect(s.edited).toBe(0);
    expect(s.added).toBe(0);
  });

  it('finds the call waiting for an answer and the newest file', () => {
    const items: Item[] = [tool('1', 'write_file', { file: 'out/index.html' }), tool('2', 'exec_shell_command', { state: 'waiting' })];
    expect(waitingApproval(items)?.id).toBe('2');
    expect(latestFile(items)).toBe('out/index.html');
  });
});

describe('applyAgentEvent', () => {
  const conv = (id: string, state: ConversationSummary['state']): ConversationSummary => ({ id, title: id, workspace: null, mode: 'ask', route: 'local', state, updated: '2026-01-01T00:00:00Z' });
  const view = (over: Partial<AgentView> = {}): AgentView => ({
    conversations: [conv('c1', 'running'), conv('c2', 'idle')],
    currentId: 'c1',
    current: conv('c1', 'running'),
    items: [{ id: 'u1', kind: 'user', text: 'hi' }],
    answering: {},
    prefill: { conversation: 'c1', total: 100, cached: 0, processed: 10 },
    metrics: {},
    ...over,
  });
  const ev = (event: string, data: unknown) => ({ event, data: JSON.stringify(data) });
  const ctx = { route: 'local', nCtx: 4096 };

  it('ends the open round: its state, the prefill gone, and a notice for a person away', () => {
    const { patch, notices } = applyAgentEvent(view(), ev('conversation', { id: 'c1', state: 'idle', title: 'Named' }), ctx);
    expect(patch.current).toMatchObject({ state: 'idle', title: 'Named' });
    expect(patch.prefill).toBeNull();
    expect(patch.conversations?.find((c) => c.id === 'c1')?.state).toBe('idle');
    expect(notices).toEqual([{ kind: 'finished', conversation: 'c1', failed: false }]);
  });

  it('tells of no end for a conversation that was not running', () => {
    expect(applyAgentEvent(view(), ev('conversation', { id: 'c2', state: 'error' }), ctx).notices).toEqual([]);
  });

  it('files an item of the open conversation, clears its answered approval, and asks for one that waits', () => {
    const answered = applyAgentEvent(view({ answering: { t1: true } }), ev('item', { conversation: 'c1', item: tool('t1', 'run', { state: 'done' }) }), ctx);
    expect(answered.patch.items?.map((i) => i.id)).toEqual(['u1', 't1']);
    expect(answered.patch.answering).toEqual({});
    expect(answered.patch.prefill).toBeNull();
    const waiting = applyAgentEvent(view(), ev('item', { conversation: 'c2', item: tool('t2', 'run', { state: 'waiting', title: 'Run tests' }) }), ctx);
    expect(waiting.patch).toEqual({});
    expect(waiting.notices).toEqual([{ kind: 'approval', conversation: 'c2', what: 'Run tests' }]);
  });

  it('follows the prefill and the deltas of the open conversation only', () => {
    const p = { conversation: 'c1', total: 100, cached: 0, processed: 50 };
    expect(applyAgentEvent(view(), ev('prefill', p), ctx).patch.prefill).toEqual(p);
    expect(applyAgentEvent(view(), ev('prefill', { ...p, conversation: 'c2' }), ctx).patch).toEqual({});
    const items: Item[] = [{ id: 'a1', kind: 'assistant', text: 'He', streaming: true }];
    const { patch } = applyAgentEvent(view({ items }), ev('delta', { conversation: 'c1', item: 'a1', text: 'llo' }), ctx);
    expect(patch.items?.[0]).toMatchObject({ text: 'Hello' });
    expect(patch.prefill).toBeNull();
  });

  it("files the engine's figures with the newest answer of a local round", () => {
    const items: Item[] = [{ id: 'a1', kind: 'assistant', text: 'x' }, { id: 'u2', kind: 'user', text: 'y' }];
    const done = { cancelled: false, tokens: 10, tok_s: 12.5 };
    expect(Object.keys(applyAgentEvent(view({ items }), ev('done', done), ctx).patch.metrics ?? {})).toEqual(['a1']);
    expect(applyAgentEvent(view({ items }), ev('done', done), { ...ctx, route: 'p/m' }).patch).toEqual({});
  });

  it('changes nothing on another event or a payload that is not JSON', () => {
    expect(applyAgentEvent(view(), ev('token', { wall_ms: 3 }), ctx)).toEqual({ patch: {}, notices: [] });
    expect(applyAgentEvent(view(), { event: 'item', data: '{' }, ctx)).toEqual({ patch: {}, notices: [] });
  });
});
