// What each catalog entry is on this machine, asked of the server once per visit and shared by every
// screen that shows it (the first run's pick, the Models screen's advisor): the header check, the
// fit and, once this machine has been measured, the speed the plan would price it at. Asked a few at
// a time, so a catalog of twenty does not open twenty range requests at once.
import { api } from '../lib/api';
import type { CheckState } from '../lib/modelCheck';
import type { DiscoverResponse } from '../lib/types';

// Each check is a few range requests of a header: four at a time keeps a long list moving without
// opening a request per model at once.
const PARALLEL = 4;

class AdvisorStore {
  checks = $state<Record<string, CheckState>>({});
  /** The models found at the server's sources (`GET /api/discover`); null until asked. */
  discovered = $state<DiscoverResponse | null>(null);
  private queue: string[] = [];
  private running = 0;

  /** Ask for `ids` not asked yet; `first` goes ahead of the queue (the entry a person just picked). */
  want(ids: readonly string[], first?: string): void {
    if (first && !this.checks[first]) this.queue.unshift(first);
    for (const id of ids) if (!this.checks[id] && !this.queue.includes(id)) this.queue.push(id);
    this.pump();
  }

  /** Ask the server what its sources hold now, and queue each model for the same check a catalog
   *  entry gets (by id, through `POST /api/models/inspect`). The answer is the server's kept one;
   *  while it refreshes, ask again on its `discover` event. */
  async discover(refresh = false): Promise<void> {
    try {
      this.discovered = await api.discover(refresh);
      this.want(this.discovered.models.map((m) => m.id));
    } catch {
      // Discovery is an extra: the catalog and the search stand without it.
    }
  }

  private warmed = false;
  /** Why the opening check could not list the catalog, "" when it did: the screens' own asks still
   *  run, so this is a fact to show, not a stop. */
  warmError = $state('');

  /** Once per page life, when the app opens: every model the Models screen offers is checked in the
   *  background (catalog entries, then what the sources hold), so the list is priced by the time
   *  someone opens it. A screen that shows the list asks again only for what is missing. */
  warm(): void {
    if (this.warmed) return;
    this.warmed = true;
    api
      .models()
      .then((m) => {
        this.warmError = '';
        this.want(m.catalog.map((e) => e.id));
      })
      .catch((e) => {
        // Asked again on the next warm: one failed listing does not settle the page life.
        this.warmed = false;
        this.warmError = e instanceof Error ? e.message : String(e);
      })
      .finally(() => this.discover());
  }

  private measured = '';

  // Answers priced before the latest measurement: asked again, but shown until the new one lands.
  private stale = new Set<string>();
  private generation = 0;

  /** The machine's measurement the answers were priced with (empty before any): a new one asks every
   *  model again, so a list checked before the first load gets its speeds. The answers already
   *  there stay on screen meanwhile: a load or an answer reprices the list, it does not blank it. */
  measuredAs(key: string): void {
    // A plan missing for a moment (refreshed, a load that failed) is no new measurement.
    if (key === this.measured || key === '') return;
    const had = this.measured !== '' || Object.keys(this.checks).length > 0;
    this.measured = key;
    if (!had) return;
    this.generation++;
    for (const id of Object.keys(this.checks)) this.stale.add(id);
    this.queue = [...this.stale, ...this.queue.filter((id) => !this.stale.has(id))];
    this.pump();
  }

  private pump(): void {
    while (this.running < PARALLEL && this.queue.length) {
      const id = this.queue.shift()!;
      if (this.checks[id] && !this.stale.has(id)) continue;
      const again = this.stale.delete(id) && this.checks[id]?.state === 'done';
      if (!again) this.checks[id] = { state: 'pending' };
      this.running++;
      const asked = this.generation;
      // An answer priced before a newer measurement is dropped if the newer one already asked again.
      const land = (s: CheckState) => {
        if (asked === this.generation || !this.stale.has(id)) this.checks[id] = s;
      };
      api.inspectEntry(id).then(
        (check) => land({ state: 'done', check }),
        (e) => {
          // A recheck that failed keeps the answer it had; a first check says it failed.
          if (!again) land({ state: 'failed', why: e instanceof Error ? e.message : String(e) });
        },
      ).finally(() => {
        this.running--;
        this.pump();
      });
    }
  }
}

export const advisor = new AdvisorStore();
