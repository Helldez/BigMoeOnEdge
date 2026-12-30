// Choose from options (docs/decide.md): the model picks one of the options from one prefill. A
// decision is no conversation turn, so it is the page's own, shown under the open conversation and
// never saved: opening another conversation clears them.
import { api, errorText } from '../lib/api';
import { decideMetrics, decideRequest, parseOptions, scores } from '../lib/decide';
import { t } from '../lib/text';
import type { ChoiceScore } from '../lib/types';

export interface Decision {
  id: number;
  question: string;
  options: string[];
  choices: ChoiceScore[] | null;
  best: number;
  metrics: string;
  error: string;
  pending: boolean;
}

let nextDecision = 1;

class Decisions {
  list = $state<Decision[]>([]);

  /** Asks the model; the decision shows at once and fills in when the answer comes. */
  async decide(question: string, optionsText: string): Promise<void> {
    const options = parseOptions(optionsText);
    const d: Decision = { id: nextDecision++, question, options, choices: null, best: -1, metrics: '', error: '', pending: true };
    if (options.length < 2) {
      d.error = t('choose.needTwo');
      d.pending = false;
      this.list = [...this.list, d];
      return;
    }
    this.list = [...this.list, d];
    const set = (patch: Partial<Decision>) => (this.list = this.list.map((x) => (x.id === d.id ? { ...x, ...patch } : x)));
    try {
      const r = await api.decide(decideRequest(question, options));
      if (r.cancelled) set({ pending: false, error: t('choose.cancelled') });
      else set({ pending: false, choices: scores(r, options), best: r.best, metrics: decideMetrics(r) });
    } catch (e) {
      set({ pending: false, error: errorText(e) });
    }
  }

  dismiss(id: number): void {
    this.list = this.list.filter((d) => d.id !== id);
  }

  clear(): void {
    this.list = [];
  }
}

export const decisions = new Decisions();
