// The API key, when the server was started with one (`--api-key`). Kept in this browser and sent
// as a bearer token on every request to the API; a 401 is how the app learns it needs one.
import { readKey, removeKey, writeKey } from './storage';

const STORAGE_KEY = 'bmoe.apiKey';

// No storage (a private window, a blocked origin): the key lasts as long as the page.
let key = readKey(STORAGE_KEY) ?? '';

const listeners = new Set<() => void>();

export const auth = {
  key(): string {
    return key;
  },
  set(k: string): void {
    key = k.trim();
    if (key) writeKey(STORAGE_KEY, key);
    else removeKey(STORAGE_KEY);
  },
  /** What to add to a request's headers: the bearer token, when a key is known. */
  headers(): Record<string, string> {
    return key ? { Authorization: `Bearer ${key}` } : {};
  },
  /** Runs `fn` on every 401 the client sees. Returns the unsubscribe. */
  onUnauthorized(fn: () => void): () => void {
    listeners.add(fn);
    return () => {
      listeners.delete(fn);
    };
  },
  unauthorized(): void {
    for (const fn of listeners) fn();
  },
};
