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

  private measured = '';

  /** The machine's measurement the answers were priced with (empty before any): a new one forgets
   *  them, so a list checked before the first load is asked again with its speeds. */
  measuredAs(key: string): void {
    // A plan missing for a moment (refreshed, a load that failed) is no new measurement: only another
    // measurement forgets the answers, or every refresh would ask every model again, without end.
    if (key === this.measured || key === '') return;
    const had = this.measured !== '' || Object.keys(this.checks).length > 0;
    this.measured = key;
    if (had) this.checks = {};
  }

  private pump(): void {
    while (this.running < PARALLEL && this.queue.length) {
      const id = this.queue.shift()!;
      if (this.checks[id]) continue;
      this.checks[id] = { state: 'pending' };
      this.running++;
      api.inspectEntry(id).then(
        (check) => (this.checks[id] = { state: 'done', check }),
        (e) => (this.checks[id] = { state: 'failed', why: e instanceof Error ? e.message : String(e) }),
      ).finally(() => {
        this.running--;
        this.pump();
      });
    }
  }
}

export const advisor = new AdvisorStore();
