// The conversations the earlier web UI kept in this browser, moved to the server once. The server
// now holds conversations (docs/agent.md), so a person who upgrades finds their old chats in the
// sidebar instead of losing them; each is sent as a new conversation with its messages, and the
// browser's copy is removed only after the server took it. Nothing writes this format any more:
// what is here only reads it and removes it.
import type { NewConversation } from './agentApi';
import { readKey, removeKey, writeKey, type KeyStore } from './storage';
import type { ChoiceScore } from './types';

/** The list of the earlier UI's conversations; its absence means there is nothing to move. */
export const LEGACY_INDEX_KEY = 'bmoe.conversations';
/** Each conversation was kept whole under this prefix and its id. */
const ITEM_PREFIX = 'bmoe.conversation.';

/** One turn as the earlier UI kept it. */
export interface StoredTurn {
  role: 'user' | 'assistant';
  content: string;
  reasoning: string;
  /** The one-line figure shown under a finished answer. */
  metrics: string;
  /** A decision's answer: the options with their probabilities, `best` the one picked. */
  choices?: ChoiceScore[];
  best?: number;
}

/** One conversation as the earlier UI kept it. */
export interface Conversation {
  id: string;
  title: string;
  createdAt: number;
  updatedAt: number;
  /** The model it was last answered by, for the list. */
  model: string;
  turns: StoredTurn[];
}

/** What the index kept of each conversation. */
interface ConversationMeta {
  id: string;
  updatedAt: number;
}

function index(storage: KeyStore): ConversationMeta[] {
  const raw = readKey(LEGACY_INDEX_KEY, storage);
  if (!raw) return [];
  try {
    const v: unknown = JSON.parse(raw);
    return Array.isArray(v) ? (v as ConversationMeta[]).filter((m) => m && typeof m.id === 'string') : [];
  } catch {
    return [];
  }
}

function load(storage: KeyStore, id: string): Conversation | null {
  const raw = readKey(ITEM_PREFIX + id, storage);
  if (!raw) return null;
  try {
    const c = JSON.parse(raw) as Conversation;
    return c && typeof c === 'object' && Array.isArray(c.turns) ? c : null;
  } catch {
    return null;
  }
}

function remove(storage: KeyStore, id: string): void {
  removeKey(ITEM_PREFIX + id, storage);
  writeKey(LEGACY_INDEX_KEY, JSON.stringify(index(storage).filter((m) => m.id !== id)), storage);
}

/** One stored conversation as the body `POST /api/conversations` takes; null when it holds nothing. */
export function importBody(c: Conversation): NewConversation | null {
  const items: NonNullable<NewConversation['items']> = [];
  for (const turn of c.turns) {
    if (turn.choices) {
      // A decision was an answer with probabilities: kept as the option picked, in words.
      const best = turn.best !== undefined ? turn.choices[turn.best] : undefined;
      if (best) items.push({ kind: 'assistant', text: `${best.label}) ${best.text} (${Math.round(best.prob * 100)}%)` });
      continue;
    }
    if (!turn.content.trim() && !turn.reasoning.trim()) continue;
    if (turn.role === 'user') items.push({ kind: 'user', text: turn.content });
    else items.push(turn.reasoning ? { kind: 'assistant', text: turn.content, reasoning: turn.reasoning } : { kind: 'assistant', text: turn.content });
  }
  if (items.length === 0) return null;
  return { title: c.title || undefined, items };
}

/** Every stored conversation with something in it, oldest first so the server's order matches. */
export function legacyConversations(storage: KeyStore): { id: string; body: NewConversation | null }[] {
  return index(storage)
    .sort((a, b) => b.updatedAt - a.updatedAt)
    .reverse()
    .map((m) => {
      const c = load(storage, m.id);
      return { id: m.id, body: c ? importBody(c) : null };
    });
}

/**
 * Sends each stored conversation with `create`, removing it from the browser once the server has it.
 * A failure leaves that one (and the rest) for the next start. Answers how many moved.
 */
export async function importLegacy(storage: KeyStore, create: (b: NewConversation) => Promise<unknown>): Promise<number> {
  let moved = 0;
  for (const { id, body } of legacyConversations(storage)) {
    if (body) {
      try {
        await create(body);
      } catch {
        return moved;
      }
      moved++;
    }
    remove(storage, id);
  }
  return moved;
}
