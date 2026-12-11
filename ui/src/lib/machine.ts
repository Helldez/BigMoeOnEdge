// The Machine screen's arithmetic: how the machine's memory, the model and the plan's ledger are drawn
// against each other, which of the plan's decisions a person may change, and how the model advisor
// orders what fits. Pure, over the API's shapes: every word comes from the server or the dictionary.
import { modelTitle } from './modelName';
import { groupCards, inForm, onMachine, settable } from './schema';
import type { CatalogCheck, DevicePicture, ParamSpec, PlanAvailable, PlanDecision, PlanDevice, PlanEffect, PlanMemoryPool, PlanMemoryRow } from './types';

/** A part of the machine's memory bar. `kind` picks the colour; `label` is the server's word or the dictionary's. */
export interface BandPart {
  key: string;
  kind: 'other' | 'held' | 'free';
  label: string;
  bytes: number;
  frac: number;
}

/** The ledger's pool for the host's memory: the one named `host`, else the first (a ledger from a
 *  server that names no pool lists the host's alone). */
export function hostPool(plan: PlanAvailable): PlanMemoryPool | undefined {
  return plan.memory?.pools?.find((p) => p.name === 'host') ?? plan.memory?.pools?.[0];
}

/** The host's rows the run holds for its whole life: not lent for a turn, and not empty. */
export function heldRows(plan: PlanAvailable): PlanMemoryRow[] {
  return (hostPool(plan)?.rows ?? []).filter((r) => !r.in_turn && r.bytes > 0);
}

/** What the run holds in the host's memory: the ledger's rows outside a turn, the Machine screen's figure. */
export function heldBytes(plan: PlanAvailable): number {
  return heldRows(plan).reduce((a, r) => a + r.bytes, 0);
}

/** One part of the machine as the server pictured it: the storage, the memory, or a device. */
export interface MachinePart {
  key: string;
  role: 'storage' | 'memory' | 'compute';
  picture?: DevicePicture;
  /** The device, for a part that computes. */
  device?: PlanDevice;
}

/**
 * The machine's parts, for a screen that draws them: the storage and the memory (when the plan saw
 * the host), then the devices, every one or only those the plan uses. The words are the screen's.
 */
export function machineParts(plan: PlanAvailable, devices: 'all' | 'used' = 'all'): MachinePart[] {
  const parts: MachinePart[] = [];
  const host = plan.host;
  if (host) {
    parts.push({ key: 'storage', role: 'storage', picture: host.storage_picture });
    parts.push({ key: 'memory', role: 'memory', picture: host.memory_picture });
  }
  for (const d of plan.devices ?? [])
    if (devices === 'all' || d.status === 'used') parts.push({ key: d.name, role: 'compute', picture: d.picture, device: d });
  return parts;
}

/** The backend a device is driven by, when its description does not already say it; "" otherwise. */
export function deviceBackend(d: PlanDevice): string {
  return d.backend && d.backend !== d.description ? d.backend : '';
}

/**
 * The machine's whole memory as one bar: what the system and other apps hold (all of it less what a
 * model may hold now), every row the plan holds for the run, then what stays free. Empty without the
 * machine's facts. The rows are the ledger's own, labelled by the server.
 */
export function memoryBand(plan: PlanAvailable, otherLabel: string, freeLabel: string): BandPart[] {
  const host = plan.host;
  const pool = hostPool(plan);
  if (!host || host.memory_total <= 0) return [];
  const total = host.memory_total;
  const cap = Math.min(pool?.cap_bytes || host.holdable, total);
  const rows = heldRows(plan);
  const held = rows.reduce((a, r) => a + r.bytes, 0);
  const whole = Math.max(total, total - cap + held);
  const parts: BandPart[] = [];
  const other = total - cap;
  if (other > 0) parts.push({ key: 'other', kind: 'other', label: otherLabel, bytes: other, frac: other / whole });
  for (const r of rows) parts.push({ key: `row-${r.name}`, kind: 'held', label: r.label ?? r.name, bytes: r.bytes, frac: r.bytes / whole });
  const free = cap - held;
  if (free > 0) parts.push({ key: 'free', kind: 'free', label: freeLabel, bytes: free, frac: free / whole });
  return parts;
}

/**
 * The model's file against the memory a model may hold: the part the run keeps in memory (the rows
 * the ledger marks as the model's weights, on the host and on each card), and the part left on
 * storage, read as it is needed. `scale` is the width of the memory bar in bytes, so the two bars
 * share one ruler and a model larger than the memory reads as longer than it.
 */
export interface ModelSpan {
  inMemory: number;
  onStorage: number;
  file: number;
  /** Bytes of the memory bar's ruler: the model bar's width is `file / scale` of it, capped by the caller. */
  scale: number;
}
export function modelSpan(plan: PlanAvailable): ModelSpan | null {
  const file = plan.model_facts?.file_bytes ?? 0;
  const total = plan.host?.memory_total ?? 0;
  if (file <= 0 || total <= 0) return null;
  // Every pool's rows that hold the model's weights: the host's and each card's.
  const rows = (plan.memory?.pools ?? []).flatMap((p) => p.rows).filter((r) => !r.in_turn && r.weights);
  const kept = Math.min(file, rows.reduce((a, r) => a + r.bytes, 0));
  // Not streamed: the whole file is the model's, mapped, whatever the ledger charged.
  const streamed = plan.regime === 'experts-stream' && !plan.streaming_declined;
  const inMemory = streamed ? kept : file;
  return { inMemory, onStorage: file - inMemory, file, scale: total };
}

/** A decision a person may change from the Machine screen: a parameter the plan set or left. */
export interface Step {
  decision: PlanDecision;
  spec: ParamSpec;
  /** The person set it: the plan left it alone. */
  yours: boolean;
}

/**
 * The plan's decisions that are parameters, in the plan's order, with their specs: the ones a
 * settings form offers first (`basic`, `advanced`), then the deeper ones (`more`). A note is not a
 * step; nor is a parameter the table does not know.
 */
export function planSteps(
  decisions: readonly PlanDecision[],
  params: readonly ParamSpec[],
  userKeys: ReadonlySet<string>,
): { main: Step[]; more: Step[] } {
  const byKey = new Map(params.map((p) => [p.key, p]));
  const main: Step[] = [];
  const more: Step[] = [];
  const seen = new Set<string>();
  for (const d of decisions) {
    if (d.group !== 'set' && d.group !== 'kept') continue;
    const spec = byKey.get(d.knob);
    if (!spec || seen.has(d.knob) || spec.group_read_only) continue;
    seen.add(d.knob);
    const step = { decision: d, spec, yours: userKeys.has(d.knob) || d.source === 'operator' };
    (spec.level === 'basic' || spec.level === 'advanced' ? main : more).push(step);
  }
  return { main, more };
}

/**
 * One step of the Machine screen's walk through the settings: a group of the table about how this
 * machine runs the model (`group_place: machine`), with the part of the machine it is about. Its
 * decisions come first, in the plan's order, as steps to try; then the group's other rows a person
 * may set: the ones a form offers (or the person set) in `rows`, the deeper ones in `more`.
 */
export interface MachineGroup {
  group: string;
  label: string;
  help: string;
  part: string;
  steps: Step[];
  rows: ParamSpec[];
  more: ParamSpec[];
  /** How many of its rows the person set. */
  yours: number;
}

export function machineGroups(
  decisions: readonly PlanDecision[],
  params: readonly ParamSpec[],
  userKeys: ReadonlySet<string>,
): MachineGroup[] {
  const { main, more } = planSteps(decisions, params, userKeys);
  const steps = [...main, ...more];
  const cards = groupCards(params, (p) => onMachine(p) && settable(p) && p.group_read_only !== true);
  return cards.map((c) => {
    const decided = steps.filter((s) => s.spec.group === c.group);
    const keys = new Set(decided.map((s) => s.spec.key));
    const left = c.params.filter((p) => !keys.has(p.key));
    const offered = (p: ParamSpec) => inForm(p) || userKeys.has(p.key);
    return {
      group: c.group,
      label: c.label,
      help: c.help,
      part: c.params[0].group_part ?? '',
      steps: decided,
      rows: left.filter(offered),
      more: left.filter((p) => !offered(p)),
      yours: c.params.filter((p) => userKeys.has(p.key)).length,
    };
  });
}

/** The picture of the part a step is about, as the stage draws it; undefined for none. */
export function partPicture(plan: PlanAvailable, part: string): DevicePicture | undefined {
  if (part === 'memory') return plan.host?.memory_picture;
  if (part === 'storage') return plan.host?.storage_picture;
  if (part === 'compute') return (plan.devices?.find((d) => d.status === 'used') ?? plan.devices?.[0])?.picture;
  return undefined;
}

/**
 * The plan's decisions no step of the walk holds: a parameter of the answer the plan decided (the
 * context, say). They follow the walk, so every decision stays in view where it can be tried.
 */
export function outsideWalk(
  decisions: readonly PlanDecision[],
  params: readonly ParamSpec[],
  userKeys: ReadonlySet<string>,
  groups: readonly MachineGroup[],
): Step[] {
  const walked = new Set(groups.flatMap((g) => g.steps.map((s) => s.spec.key)));
  const { main, more } = planSteps(decisions, params, userKeys);
  return [...main, ...more].filter((s) => !walked.has(s.spec.key));
}

/** The step a parameter lives in, by its index in `groups`; -1 when no step holds it. */
export function groupOfKey(groups: readonly MachineGroup[], key: string): number {
  return groups.findIndex(
    (g) => g.steps.some((s) => s.spec.key === key) || g.rows.some((p) => p.key === key) || g.more.some((p) => p.key === key),
  );
}

/** The decisions that are no setting: the facts and the reasoning the plan stands on. */
export function planNotes(decisions: readonly PlanDecision[]): PlanDecision[] {
  return decisions.filter((d) => d.group === 'notes');
}

/** The worst tone among a tried change's effects: what colours the panel's edge. */
export function worstTone(effects: readonly PlanEffect[]): 'ok' | 'warn' | 'err' | '' {
  const rank = { err: 3, warn: 2, ok: 1 } as Record<string, number>;
  let best = 0;
  for (const e of effects) best = Math.max(best, rank[e.tone] ?? 0);
  return best === 3 ? 'err' : best === 2 ? 'warn' : best === 1 ? 'ok' : '';
}

/** A run's pace against the plan's: the measured rate over the predicted one, or null. */
export function pace(measured: number, predicted: number | undefined): number | null {
  return measured > 0 && predicted && predicted > 0 ? measured / predicted : null;
}

// ── the model advisor ──────────────────────────────────────────────────────────────────────────

export type AdvisorSort = 'balanced' | 'quality' | 'speed';

export interface AdvisorRow {
  id: string;
  title: string;
  quant: string;
  bytes: number;
  check: CatalogCheck | null;
  /** Tokens a second here, priced by the server; null before a measurement or when not priced. */
  tokS: number | null;
  params: number;
  /** ok/warn/err from the server's verdict, '' while unknown. */
  tone: string;
  /** The server's word: it runs here at a reader's pace or faster (`verdict.good_here`). */
  good: boolean;
}

/** The reader's pace the server judged by (`estimate.reading_tok_s`), null where nothing was priced. */
export function readingPace(rows: readonly AdvisorRow[]): number | null {
  for (const r of rows) {
    const p = r.check?.estimate?.reading_tok_s;
    if (typeof p === 'number' && p > 0) return p;
  }
  return null;
}

const toneRank = (tone: string) => (tone === 'ok' ? 0 : tone === 'warn' ? 1 : tone === 'err' ? 3 : 2);

/**
 * The advisor's order. `quality`: what runs here first, the largest first (more parameters, then more
 * bits per weight, usually answer better). `speed`: what runs here first, the fastest first.
 * `balanced`: what runs here first, then the models the server says are good here (a reader's pace or
 * faster), the largest first, then the rest by speed.
 */
export function sortAdvisor(rows: readonly AdvisorRow[], sort: AdvisorSort): AdvisorRow[] {
  const bpw = (r: AdvisorRow) => (r.params > 0 ? (8 * r.bytes) / r.params : 0);
  const byQuality = (a: AdvisorRow, b: AdvisorRow) => b.params - a.params || bpw(b) - bpw(a);
  const bySpeed = (a: AdvisorRow, b: AdvisorRow) => (b.tokS ?? -1) - (a.tokS ?? -1);
  return [...rows].sort((a, b) => {
    const t = toneRank(a.tone) - toneRank(b.tone);
    if (t !== 0) return t;
    if (sort === 'quality') return byQuality(a, b) || bySpeed(a, b);
    if (sort === 'speed') return bySpeed(a, b) || byQuality(a, b);
    const fa = a.good ? 0 : 1;
    const fb = b.good ? 0 : 1;
    if (fa !== fb) return fa - fb;
    // Before the machine is measured no speed is known: the smaller first, a quick first run.
    if (a.tokS === null && b.tokS === null) return a.bytes - b.bytes;
    return fa === 0 ? byQuality(a, b) : bySpeed(a, b) || byQuality(a, b);
  });
}

/** One catalog entry and its check as an advisor row. A discovered family is the variant the server
 *  picked for this machine (`check.picked`): its file, quantization and size. */
export function advisorRow(entry: { id: string; title: string; quant: string; bytes: number }, check: CatalogCheck | null): AdvisorRow {
  const picked = check?.picked;
  return {
    id: entry.id,
    title: picked ? check.title : entry.title,
    quant: picked ? picked.quant : entry.quant || check?.quant || '',
    bytes: picked ? picked.bytes : entry.bytes,
    check,
    tokS: check?.estimate?.tok_s ?? null,
    params: check?.model?.n_params ?? 0,
    tone: check?.verdict?.tone ?? '',
    good: check?.verdict?.good_here === true,
  };
}

/**
 * The rows another row beats on every count, left out of a list of models to choose from: `r` goes
 * when a row `s` that runs here is as fast, as large and as many bits a weight, and more on one of
 * them. Only rows whose speed and size are both known are compared, so nothing is hidden before the
 * machine is measured. A row for a model another row already offers goes too.
 */
export function hideDominated(rows: readonly AdvisorRow[]): AdvisorRow[] {
  // One model is one choice, however many entries offer it (the catalog's and a publisher's, or two
  // quantizations): the one the balanced order puts first stays, in its place.
  const groups = new Map<string, AdvisorRow[]>();
  for (const r of rows) groups.set(modelKey(r.title), [...(groups.get(modelKey(r.title)) ?? []), r]);
  const kept = new Set([...groups.values()].map((g) => sortAdvisor(g, 'balanced')[0]));
  rows = rows.filter((r) => kept.has(r));
  const bpw = (r: AdvisorRow) => (8 * r.bytes) / r.params;
  const known = (r: AdvisorRow) => r.tokS !== null && r.tokS > 0 && r.params > 0;
  const runs = (r: AdvisorRow) => r.check?.verdict?.runs_here === true;
  const beats = (s: AdvisorRow, r: AdvisorRow) =>
    s.tokS! >= r.tokS! &&
    s.params >= r.params &&
    bpw(s) >= bpw(r) &&
    (s.tokS! > r.tokS! || s.params > r.params || bpw(s) > bpw(r));
  return rows.filter((r) => !known(r) || !rows.some((s) => s !== r && known(s) && runs(s) && beats(s, r)));
}

/** A model's name as two entries for it agree on, its quantization off: "Qwen4-35B-A3B" and
 *  "Qwen4-35B-A3B-Q8_0.gguf" are one model. */
export function modelKey(title: string): string {
  return modelTitle(title).toLowerCase().replace(/[^a-z0-9.]+/g, '');
}

/** A parameter count as people say it: "35B", "4.5B", "600M". */
export function paramsShort(n: number): string {
  if (!(n > 0)) return '';
  const g = n / 1e9;
  if (g >= 10) return `${Math.round(g)}B`;
  if (g >= 1) return `${Number(g.toFixed(1))}B`;
  return `${Math.round(n / 1e6)}M`;
}
