// Settings form state: the writes, one at a time in the order they were made, and the per-field
// rejection reasons from the last response.
import { api, errorText } from '../lib/api';
import type { ParamValue } from '../lib/types';
import { server } from './server.svelte';

class SettingsStore {
  rejected = $state<Record<string, string>>({});
  saving = $state(false);
  requestError = $state('');

  // A change waits for the one before it, so the last one made is the last one stored.
  private tail: Promise<void> = Promise.resolve();

  /** Saves one value: a field calls it once the person is done with it, never on each key. */
  set(key: string, value: ParamValue): Promise<void> {
    return this.queue({ values: { [key]: value } }, [key]);
  }

  /** Removes the person's value for each key: the row falls back to the plan's value, else the default. */
  async reset(...keys: string[]): Promise<void> {
    if (keys.length) await this.queue({ reset: keys }, keys);
  }

  /** Every change made so far, stored. */
  flush(): Promise<void> {
    return this.tail;
  }

  private queue(update: { values?: Record<string, ParamValue>; reset?: string[] }, keys: string[]): Promise<void> {
    this.tail = this.tail.then(() => this.send(update, keys));
    return this.tail;
  }

  private async send(update: { values?: Record<string, ParamValue>; reset?: string[] }, keys: string[]): Promise<void> {
    this.saving = true;
    try {
      const cfg = await api.updateConfig(update);
      const rejected = { ...this.rejected };
      for (const k of keys) delete rejected[k];
      Object.assign(rejected, cfg.rejected ?? {});
      this.rejected = rejected;
      this.requestError = '';
      server.setConfig(cfg);
    } catch (e) {
      this.requestError = errorText(e);
    } finally {
      this.saving = false;
    }
  }
}

export const settings = new SettingsStore();
