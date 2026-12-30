import { describe, expect, it, vi } from 'vitest';
import { LEGACY_INDEX_KEY, importBody, importLegacy, legacyConversations, type Conversation } from './legacyImport';
import { memoryStore, type KeyStore } from './storage';

const turn = (role: 'user' | 'assistant', content: string, reasoning = '') => ({ role, content, reasoning, metrics: '' });
const conversation = (over: Partial<Conversation>): Conversation => ({ id: 'c', title: '', createdAt: 0, updatedAt: 0, model: '', turns: [], ...over });

/** Writes conversations as the earlier UI did: each whole under its id, and an index of them. */
function seed(storage: KeyStore, cs: Conversation[]): void {
  for (const c of cs) storage.setItem(`bmoe.conversation.${c.id}`, JSON.stringify(c));
  storage.setItem(LEGACY_INDEX_KEY, JSON.stringify(cs.map((c) => ({ id: c.id, title: c.title, updatedAt: c.updatedAt, turnCount: c.turns.length, model: c.model }))));
}

describe('legacy import', () => {
  it('turns stored turns into user and assistant items', () => {
    const c = conversation({ title: 'Hi', turns: [turn('user', 'hello'), turn('assistant', 'hey', 'thinking'), turn('assistant', '  ')] });
    expect(importBody(c)).toEqual({
      title: 'Hi',
      items: [
        { kind: 'user', text: 'hello' },
        { kind: 'assistant', text: 'hey', reasoning: 'thinking' },
      ],
    });
  });

  it('keeps a decision as the option picked', () => {
    const c = conversation({
      turns: [{ ...turn('assistant', ''), choices: [{ label: 'A', text: 'tea', prob: 0.2 }, { label: 'B', text: 'coffee', prob: 0.8 }], best: 1 }],
    });
    expect(importBody(c)?.items).toEqual([{ kind: 'assistant', text: 'B) coffee (80%)' }]);
  });

  it('moves every conversation oldest first and empties the browser', async () => {
    const storage = memoryStore();
    seed(storage, [
      conversation({ id: 'n', title: 'new', updatedAt: 2, turns: [turn('user', 'b')] }),
      conversation({ id: 'o', title: 'old', updatedAt: 1, turns: [turn('user', 'a')] }),
      conversation({ id: 'e', title: 'empty', updatedAt: 3, turns: [] }),
    ]);
    const create = vi.fn().mockResolvedValue({});
    expect(await importLegacy(storage, create)).toBe(2);
    expect(create.mock.calls.map((c) => c[0].title)).toEqual(['old', 'new']);
    expect(legacyConversations(storage)).toEqual([]);
    expect(storage.getItem('bmoe.conversation.o')).toBeNull();
  });

  it('keeps what the server did not take, for the next start', async () => {
    const storage = memoryStore();
    seed(storage, [conversation({ id: 'a', title: 'a', updatedAt: 1, turns: [turn('user', 'a')] }), conversation({ id: 'b', title: 'b', updatedAt: 2, turns: [turn('user', 'b')] })]);
    const create = vi.fn().mockResolvedValueOnce({}).mockRejectedValueOnce(new Error('offline'));
    expect(await importLegacy(storage, create)).toBe(1);
    expect(legacyConversations(storage).map((x) => x.body?.title)).toEqual(['b']);
  });

  it('survives a storage that throws', async () => {
    const no = () => {
      throw new Error('no');
    };
    const broken = { getItem: no, setItem: no, removeItem: no };
    expect(legacyConversations(broken)).toEqual([]);
    expect(await importLegacy(broken, vi.fn())).toBe(0);
  });
});
