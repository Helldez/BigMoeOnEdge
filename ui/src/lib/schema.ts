// Schema helpers: everything the settings form knows about parameters comes from here, and all
// of it is derived from the `GET /api/params` rows. No parameter is named in this module.
import type { ParamChoice, ParamSpec, ParamValue, PlanDecision } from './types';

/** Whether a settings form offers a row: the table says so (`form`); a server too old to say, its basic rows. */
export function inForm(p: ParamSpec): boolean {
  return p.form ?? p.level === 'basic';
}

/** One settings card: a group of the table and the rows of it a form offers. */
export interface SettingsCard {
  group: string;
  label: string;
  help: string;
  /** Shown, not edited: a front-end sets it with a control of its own. */
  readOnly: boolean;
  params: ParamSpec[];
}

/**
 * The settings form: one card per group, in the table's group order (`group_order`, else the order
 * groups first appear), rows in table order: the rows the table puts in forms. A row keeps its place
 * whoever set it, so it never moves from under the person changing it. Nothing here names a group
 * or a parameter.
 */
/** A row about how this machine runs the model: the Machine screen holds it, beside the plan. */
export function onMachine(p: ParamSpec): boolean {
  return p.group_place === 'machine';
}

export function settingsCards(params: readonly ParamSpec[]): SettingsCard[] {
  return groupCards(params, (p) => !onMachine(p) && inForm(p));
}

/**
 * Whether a client may set a row over the API: every row but a path, which is given at launch, except
 * where its group is read-only (the model a load chose, shown with no control).
 */
export function settable(p: ParamSpec): boolean {
  return p.type !== 'path' || p.group_read_only === true;
}

/**
 * Advanced settings: every row a client may set that is not in the cards above them, cut into the
 * same group cards in the same order. The rows about how this machine runs the model are here too,
 * beside the Wizard that walks through them with the plan's reasons: one page holds every setting.
 */
export function advancedCards(params: readonly ParamSpec[]): SettingsCard[] {
  return groupCards(params, (p) => (onMachine(p) || !inForm(p)) && settable(p) && p.group_read_only !== true);
}

/** The rows of `params` the person set, wherever each belongs: the "Set by you" card, and the count a
 * closed card shows, so nothing they set is out of sight. */
export function yoursIn(params: readonly ParamSpec[], userKeys: ReadonlySet<string>): ParamSpec[] {
  return params.filter((p) => settable(p) && p.group_read_only !== true && userKeys.has(p.key));
}

/** The file a load opens now: the value of the read-only group's path row. The files that go with a
 * model are its own, so the table is read again when this changes. */
export function loadTarget(params: readonly ParamSpec[], values: Readonly<Record<string, ParamValue>>): string {
  return params.filter((p) => p.group_read_only && p.type === 'path').map((p) => String(values[p.key] ?? '')).find(Boolean) ?? '';
}

/** One card per group of the rows `keep` takes, groups in the table's order, rows in table order. */
export function groupCards(params: readonly ParamSpec[], keep: (p: ParamSpec) => boolean): SettingsCard[] {
  const cards = new Map<string, { card: SettingsCard; order: number; first: number }>();
  params.forEach((p, i) => {
    if (!keep(p)) return;
    let entry = cards.get(p.group);
    if (!entry) {
      entry = {
        card: {
          group: p.group,
          label: p.group_label || p.group,
          help: p.group_help ?? '',
          readOnly: p.group_read_only === true,
          params: [],
        },
        order: p.group_order ?? Number.MAX_SAFE_INTEGER,
        first: i,
      };
      cards.set(p.group, entry);
    }
    entry.card.params.push(p);
  });
  return [...cards.values()].sort((a, b) => a.order - b.order || a.first - b.first).map((e) => e.card);
}

/**
 * What "reset all my values" removes: the person's own values, never a key the server was launched
 * with (the operator's choice for this run) and never a row of a read-only group, which a client
 * sets with a control of its own (the model a load chose) and the form could not set back.
 */
export function resettableKeys(
  userKeys: readonly string[],
  launchKeys: readonly string[],
  params: readonly ParamSpec[],
): string[] {
  const launch = new Set(launchKeys);
  const readOnly = new Set(params.filter((p) => p.group_read_only).map((p) => p.key));
  return userKeys.filter((k) => !launch.has(k) && !readOnly.has(k));
}

/** Value equality across the JSON types a parameter can take ("auto" vs 4096, 8 vs "8"). */
export function sameValue(a: ParamValue | undefined, b: ParamValue | undefined): boolean {
  if (a === b) return true;
  if (a === undefined || b === undefined) return false;
  if (typeof a === 'number' && typeof b === 'string') return b.trim() !== '' && Number(b) === a;
  if (typeof a === 'string' && typeof b === 'number') return a.trim() !== '' && Number(a) === b;
  return false;
}

export function isDefault(spec: ParamSpec, value: ParamValue | undefined): boolean {
  return value === undefined || sameValue(spec.default, value);
}

/** The name of a value that means something other than its number ("off" for 0), or undefined. */
export function specialLabel(spec: ParamSpec, value: ParamValue | undefined): string | undefined {
  return spec.special?.find((s) => sameValue(s.value, value))?.label;
}

/** What a person usually sets, in words: "usually 2 to 8". The unit sits by the field already. */
export function typicalText(spec: ParamSpec): string {
  if (!spec.typical) return '';
  const { min, max } = spec.typical;
  return `usually ${min === max ? `${min}` : `${min} to ${max}`}`;
}

/**
 * The help split into its first sentence, always shown, and the rest, shown on demand. A sentence
 * ends at a full stop followed by a space and a capital or a digit, outside parentheses (where
 * "e.g. HTP0" lives), once the lead is long enough to stand alone.
 */
export function helpParts(help: string): { lead: string; rest: string } {
  const text = help.trim();
  const re = /[.!?]\s+(?=[A-Z0-9])/g;
  for (let m = re.exec(text); m; m = re.exec(text)) {
    const before = text.slice(0, m.index);
    const depth = (before.match(/\(/g)?.length ?? 0) - (before.match(/\)/g)?.length ?? 0);
    const end = m.index + 1;
    if (depth <= 0 && end >= 24) return { lead: text.slice(0, end), rest: text.slice(m.index + m[0].length) };
  }
  return { lead: text, rest: '' };
}

/** The menu entries that are no value of any row: the person's value removed, and one to type. */
export const AUTOMATIC = '\u0000automatic';
export const CUSTOM = '\u0000custom';

/** The listed choice a value is, or undefined. */
export function choiceOf(spec: ParamSpec, value: ParamValue | undefined): ParamChoice | undefined {
  if (value === undefined || value === null) return undefined;
  return spec.choices?.find((c) => c.value === String(value) || sameValue(value, c.value));
}

/** The values a `multiple` row's value holds: its names split at ',', every card once for `all`, none
 * for its `empty_value` or anything that names no choice ("auto"). */
export function tickedIn(spec: ParamSpec, value: ParamValue | undefined): string[] {
  const choices = spec.choices ?? [];
  if (value === 'all') return choices.filter((c, i) => !c.card || choices.findIndex((o) => o.card === c.card) === i).map((c) => c.value);
  const names = String(value ?? '').split(',');
  return choices.filter((c) => names.includes(c.value)).map((c) => c.value);
}

/** What a `multiple` row stores once `choice` is ticked or cleared: the values in the row's order, one
 * per card, or its `empty_value` with none. */
export function withTick(spec: ParamSpec, ticked: readonly string[], choice: ParamChoice, on: boolean): string {
  const kept = (spec.choices ?? []).filter((c) =>
    c.value === choice.value ? on : ticked.includes(c.value) && !(on && c.card && c.card === choice.card),
  );
  return kept.map((c) => c.value).join(',') || (spec.empty_value ?? '');
}

/** The words of the choice a value is, of each of them on a `multiple` row, or ''. */
function choiceText(spec: ParamSpec, value: ParamValue | undefined): string {
  if (!spec.multiple) return choiceOf(spec, value)?.label ?? '';
  if (value === spec.empty_value) return spec.empty_label ?? '';
  return tickedIn(spec, value).map((v) => choiceOf(spec, v)?.label ?? v).join(' + ');
}

/** A path's last part, whichever system wrote it. */
export function fileName(path: string): string {
  return path.split(/[\\/]/).pop() ?? path;
}

/** A value as a person reads it: its choice's words, its name ("off"), a file by its name, else itself
 * with its unit. */
export function valueText(spec: ParamSpec, value: ParamValue | undefined): string {
  if (value === undefined || value === null) return '';
  const named = choiceText(spec, value) || specialLabel(spec, value);
  if (named) return named;
  const text = spec.file ? fileName(String(value)) : String(value);
  return text && spec.unit && typeof value === 'number' ? `${text} ${spec.unit}` : text;
}

/** What Automatic currently comes to: who the plan says computes it (`now_text`), else the words for
 * the value in force, else the plan's; '' when nothing says. */
export function automaticNow(spec: ParamSpec, value: ParamValue | undefined, decision: PlanDecision | undefined): string {
  const planned = decision && (decision.group ?? 'set') === 'set' ? decision : undefined;
  const text = decision?.now_text || choiceText(spec, value) || planned?.value_text || valueText(spec, value);
  return text === 'auto' ? '' : text; // "Automatic (now: auto)" says nothing
}

/** Whether a row is set from a menu: it lists choices, or a file to pick. A row without them is typed. */
export function hasMenu(spec: ParamSpec): boolean {
  return !!spec.file || !!spec.choices?.length;
}
