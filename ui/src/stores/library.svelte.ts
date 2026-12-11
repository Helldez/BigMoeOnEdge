// The models list (`GET /api/models`) the Models and Setup screens show: one copy, read again when a
// screen opens and whenever a download ends (done, error or cancelled), which changes the local
// list and the statuses.
import { api, errorText, isStopped } from '../lib/api';
import type { ModelsResponse } from '../lib/types';
import { server } from './server.svelte';

class Library {
  data = $state<ModelsResponse | null>(null);
  /** Why the last read failed; "" once one succeeds. */
  error = $state('');

  async refresh(): Promise<void> {
    try {
      this.data = await api.models();
      this.error = '';
    } catch (e) {
      this.error = errorText(e);
    }
  }

  /** Keeps the list current while a screen shows it: read now, then again after each download that
   *  ends. Call from onMount; the answer stops following. */
  follow(): () => void {
    void this.refresh();
    return $effect.root(() => {
      let seen = server.downloadsFinished;
      $effect(() => {
        if (server.downloadsFinished !== seen) {
          seen = server.downloadsFinished;
          void this.refresh();
        }
      });
    });
  }
}

export const library = new Library();

/** A screen's actions on the library, by key: which run now (their buttons wait) and why the last
 *  one failed. One per screen, so a screen opened again starts clean. */
export class LibraryActions {
  pending = $state<Record<string, boolean>>({});
  error = $state('');

  /** Runs `fn` with `key` pending; its failure becomes this screen's error. */
  async run(key: string, fn: () => Promise<unknown>): Promise<void> {
    this.error = '';
    try {
      await this.pend(key, fn);
    } catch (e) {
      // A load the person stopped is said by the status bar, not as this action's error.
      if (!isStopped(e)) this.error = errorText(e);
    }
  }

  /** Runs `fn` with `key` pending, its failure thrown back to the caller. */
  async pend<T>(key: string, fn: () => Promise<T>): Promise<T> {
    this.pending = { ...this.pending, [key]: true };
    try {
      return await fn();
    } finally {
      this.pending = { ...this.pending, [key]: false };
    }
  }
}
