// The models list (`GET /api/models`) the Models and Setup screens show: one copy, read again when a
// screen opens and whenever a download ends (done, error or cancelled), which changes the local
// list and the statuses.
import { api, errorText, isStopped } from '../lib/api';
import type { LibraryRow } from '../lib/library';
import type { CatalogEntry, DiscoveredModel, LocalModel, ModelsResponse } from '../lib/types';
import { advisor } from './advisor.svelte';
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

/** A screen's actions on the library, by key: which run now (their buttons wait), why the last one
 *  failed, the row being followed and the delete waiting on a second press. One per screen, so a
 *  screen opened again starts clean. */
export class LibraryActions {
  pending = $state<Record<string, boolean>>({});
  error = $state('');
  /** The entry the person just started: its row is scrolled to, now and again when it lands on disk. */
  focusId = $state('');
  /** The row a delete waits on a second press for, by key. */
  confirming = $state('');
  /** The model a load started here opens; the screen goes to the conversation when it is ready. */
  loading = $state('');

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

  download(entry: CatalogEntry): void {
    this.focusId = entry.id;
    void this.run(`dl:${entry.id}`, async () => {
      await api.download(entry.id);
      await library.refresh();
    });
  }

  /** A model added from a repository or a link is a catalog entry like the others, downloaded in
   *  the same breath, and its row is where the person follows it. A download that does not start
   *  throws back to the card that asked, which shows why where the person is looking. */
  async added(id: string): Promise<void> {
    this.focusId = id;
    await library.refresh();
    try {
      await this.pend(`dl:${id}`, () => api.download(id));
    } finally {
      await library.refresh();
    }
  }

  /** A found family is added as the variant its check picked for this machine; before the check
   *  answers, the variant shown. */
  getFound(m: DiscoveredModel): void {
    this.focusId = m.id;
    const c = advisor.checks[m.id];
    const name = c?.state === 'done' && c.check.picked ? c.check.picked.name : m.name;
    void this.run(`dl:${m.id}`, async () => {
      const a = await api.discoverAdd({ ...m, name });
      await this.added(a.id);
    });
  }

  /** Uses a companion file that is used only where it is chosen, or stops using it: the setting the
   *  server names for it, which the next load reads. */
  toggleCompanion(m: LocalModel): void {
    const setting = m.setting;
    if (!setting) return;
    void this.run(`use:${m.path}`, async () => {
      server.setConfig(
        await api.updateConfig(setting.chosen ? { reset: [setting.key] } : { values: { [setting.key]: m.path } }),
      );
      await library.refresh();
    });
  }

  deletePartial(entry: CatalogEntry): void {
    void this.run(`part:${entry.id}`, async () => {
      await api.deletePartial(entry.id);
      server.forgetDownload(entry.id);
      await library.refresh();
    });
  }

  forget(entry: CatalogEntry): void {
    void this.run(`rm:${entry.id}`, async () => {
      await api.removeAdded(entry.id);
      await library.refresh();
    });
  }

  /** The first press asks; the second deletes. */
  deleteModel(row: LibraryRow): void {
    const name = row.deleteName;
    if (!name) return;
    if (this.confirming !== row.key) {
      this.confirming = row.key;
      return;
    }
    this.confirming = '';
    void this.run(`del:${row.key}`, async () => {
      await api.deleteModel(name, row.deleteDir);
      if (row.entry) server.forgetDownload(row.entry.id);
      await library.refresh();
    });
  }

  load(path: string): void {
    this.loading = path;
    void this.run(`load:${path}`, () => api.load(path));
  }

  unload(): void {
    void this.run('unload', api.unload);
  }

  cancelDownload(id: string): void {
    void this.run(`cancel:${id}`, () => api.cancelDownload(id));
  }
}
