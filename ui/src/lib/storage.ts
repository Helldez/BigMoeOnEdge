// Values kept in this browser. Storage can be missing or refuse (a private window, a blocked origin,
// a full quota): a read then answers null and a failed write is lost, while the page keeps the value
// in memory. Every access goes through here so no caller guards it its own way.

/** The subset of Storage this uses; `localStorage` is one, and so is a Map-backed stub in tests. */
export type KeyStore = Pick<Storage, 'getItem' | 'setItem' | 'removeItem'>;

/** The browser's storage, or undefined where there is none (reading it can itself throw). */
export function browserStorage(): KeyStore | undefined {
  try {
    return globalThis.localStorage ?? undefined;
  } catch {
    return undefined;
  }
}

/** `key`'s value, or null when it is unset or the storage refuses. */
export function readKey(key: string, store: Pick<Storage, 'getItem'> | undefined = browserStorage()): string | null {
  try {
    return store?.getItem(key) ?? null;
  } catch {
    return null;
  }
}

/** Keeps `value` under `key`; a refusal loses this write and nothing else. */
export function writeKey(key: string, value: string, store: Pick<Storage, 'setItem'> | undefined = browserStorage()): void {
  try {
    store?.setItem(key, value);
  } catch {
    // remembered for this page only
  }
}

/** Forgets `key`; a refusal leaves it where it was. */
export function removeKey(key: string, store: Pick<Storage, 'removeItem'> | undefined = browserStorage()): void {
  try {
    store?.removeItem(key);
  } catch {
    // nothing to remove
  }
}

/** A store that keeps nothing past the page, for tests. */
export function memoryStore(): KeyStore {
  const m = new Map<string, string>();
  return {
    getItem: (k) => m.get(k) ?? null,
    setItem: (k, v) => void m.set(k, v),
    removeItem: (k) => void m.delete(k),
  };
}
