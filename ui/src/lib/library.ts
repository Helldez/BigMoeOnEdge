// The Models screen's one list (docs/screens.md, "Models"): the files on this machine and the
// catalog's entries, merged by file, each row in one state with one primary action. Everything a
// row says comes from `GET /api/models` and the `download` events: no model, size or architecture
// is named here, and what a row may do is decided by the state the server reported.
import type { CatalogEntry, DownloadEvent, LocalModel, ModelsResponse } from './types';

export type RowState =
  /** In the catalog, nothing of it here yet: Download. */
  | 'available'
  /** Its download runs: progress and Cancel. */
  | 'downloading'
  /** A stopped download left partial files: Resume, or Delete partial. */
  | 'partial'
  /** On this machine, ready to load. */
  | 'on_disk'
  /** The model the engine has open: Reload, Unload. */
  | 'loaded'
  /** A split set with shards missing: not loadable; the download (when it has an entry) fetches the rest. */
  | 'incomplete';

export interface LibraryRow {
  /** Stable across refreshes: the local path, or the catalog id for an entry with nothing here. */
  key: string;
  title: string;
  local: LocalModel | null;
  entry: CatalogEntry | null;
  state: RowState;
  /** The catalog's suggestion, nothing of it here and nothing started: listed after the others. */
  suggested: boolean;
  /** The listing's own name for the model (`folder/name`), for a delete; null when the server
   *  would not delete it (a folder the launch named, or nothing on disk). */
  deleteName: string | null;
  /** The folder the name is in, for the delete: "" for the models folder, else a folder the person
   *  added. */
  deleteDir: string;
}

/** Where a model on disk may be deleted from: the models folder, or a folder the person added
 *  (never one the server was launched with, nor the Hugging Face cache, which other programs share
 *  and whose files are links). Null when neither. */
export function deleteTarget(
  m: LocalModel,
  data: Pick<ModelsResponse, 'models_dir' | 'folders'>,
): { name: string; dir: string } | null {
  if (m.repo) return null;
  const name = m.folder ? `${m.folder}/${m.name}` : m.name;
  if (m.dir === data.models_dir) return { name, dir: '' };
  if (data.folders?.chosen_scan_dirs.includes(m.dir)) return { name, dir: m.dir };
  return null;
}

/** The row of a file on disk: its delete target read from the listing, the title the entry's when
 *  one made it. */
function diskRow(
  m: LocalModel,
  data: Pick<ModelsResponse, 'models_dir' | 'folders'>,
  entry: CatalogEntry | null,
  state: RowState,
): LibraryRow {
  const del = deleteTarget(m, data);
  return {
    key: m.path,
    title: entry?.title ?? m.name,
    local: m,
    entry,
    state,
    suggested: false,
    deleteName: del?.name ?? null,
    deleteDir: del?.dir ?? '',
  };
}

/** A companion file (a projector, a draft head) as a row, so it is deleted the way a model is; it is
 *  never one of `libraryRows`. */
export function companionRow(m: LocalModel, data: Pick<ModelsResponse, 'models_dir' | 'folders'>): LibraryRow {
  return diskRow(m, data, null, 'on_disk');
}

/** A running download, as the events report it or, before the first event, as the listing does. */
export function isDownloading(entry: CatalogEntry, dl: DownloadEvent | undefined): boolean {
  return dl ? dl.state === 'running' : entry.status === 'downloading';
}

function entryState(entry: CatalogEntry, dl: DownloadEvent | undefined): RowState {
  if (isDownloading(entry, dl)) return 'downloading';
  if (entry.status === 'on_disk') return 'on_disk';
  return entry.partial ? 'partial' : 'available';
}

/** The local model a catalog entry's download made: its first file, at the top of the models folder. */
function matchesEntry(m: LocalModel, entry: CatalogEntry, modelsDir: string): boolean {
  return m.dir === modelsDir && !m.folder && m.name === entry.file;
}

/**
 * The merged list: one row per model on this machine (catalog entries that made it folded in),
 * then the entries whose download has begun, then the suggestions. Companion files (a projector,
 * a draft head) are not rows: pass `local` already split (lib/roles.ts).
 */
/** A file name reduced to what tells models apart: letters and digits, lower case, no extension. */
function nameKey(file: string): string {
  return file.replace(/\.gguf$/i, '').toLowerCase().replace(/[^a-z0-9]/g, '');
}

/**
 * Whether a file on disk is the catalog entry's model under another publisher's name: the same
 * model and quantization ("Qwen_Qwen3.6-35B-A3B-Q4_K_M" for "Qwen3.6-35B-A3B-Q4_K_M"), which a
 * person would not download twice. Only the end of the name is compared, so a prefix (an owner, a
 * repository) is allowed and a different quantization is not.
 */
export function sameModelOnDisk(entryFile: string, local: readonly LocalModel[]): boolean {
  const want = nameKey(entryFile);
  return want !== '' && local.some((m) => m.complete && nameKey(m.name).endsWith(want));
}

export function libraryRows(
  data: Pick<ModelsResponse, 'models_dir' | 'catalog' | 'folders'>,
  local: readonly LocalModel[],
  downloads: Readonly<Record<string, DownloadEvent>>,
  loadedPath: string | null,
): LibraryRow[] {
  const rows: LibraryRow[] = [];
  const claimed = new Set<string>();
  for (const m of local) {
    const entry = data.catalog.find((e) => !claimed.has(e.id) && matchesEntry(m, e, data.models_dir)) ?? null;
    if (entry) claimed.add(entry.id);
    const dl = entry ? downloads[entry.id] : undefined;
    let state: RowState;
    if (m.path === loadedPath) state = 'loaded';
    else if (entry && isDownloading(entry, dl)) state = 'downloading';
    else if (!m.complete) state = entry?.partial ? 'partial' : 'incomplete';
    else state = 'on_disk';
    rows.push(diskRow(m, data, entry, state));
  }
  const started: LibraryRow[] = [];
  const suggested: LibraryRow[] = [];
  for (const e of data.catalog) {
    if (claimed.has(e.id)) continue;
    const state = entryState(e, downloads[e.id]);
    const row: LibraryRow = {
      key: `catalog:${e.id}`,
      title: e.title,
      local: null,
      entry: e,
      state,
      suggested: state === 'available' && !e.added,
      deleteName: null,
      deleteDir: '',
    };
    // A suggestion this machine already has under another name is not offered again.
    if (row.suggested && sameModelOnDisk(e.file, local)) continue;
    (row.suggested ? suggested : started).push(row);
  }
  return [...rows, ...started, ...suggested];
}

/** How many of the person's models a folded list shows: past this many, the list folds. */
export const FOLDED_ROWS = 5;

/**
 * The rows a long list of the person's own models folds to: the loaded one, any still arriving or
 * incomplete (never hidden), then the ones loaded lately in the order `recent` gives (newest first),
 * filled from the top of the list up to FOLDED_ROWS. Null when the list is short enough to show
 * whole.
 */
export function foldedRows(rows: readonly LibraryRow[], recent: readonly string[]): LibraryRow[] | null {
  if (rows.length <= FOLDED_ROWS) return null;
  const busy = rows.filter((r) => r.state !== 'on_disk' && r.state !== 'available');
  const rank = (r: LibraryRow) => {
    const i = r.local ? recent.indexOf(r.local.path) : -1;
    return i < 0 ? recent.length : i;
  };
  const rest = rows
    .filter((r) => !busy.includes(r))
    .map((r, i) => ({ r, i }))
    .sort((a, b) => rank(a.r) - rank(b.r) || a.i - b.i)
    .map((x) => x.r);
  const shown = [...busy, ...rest.slice(0, Math.max(0, FOLDED_ROWS - busy.length))];
  return shown.length < rows.length ? shown : null;
}

export interface DownloadSummary {
  count: number;
  received: number;
  total: number;
  /** Over every running download whose size is known, in [0, 1]; null when none is. */
  fraction: number | null;
}

/** The running downloads at a glance, for the status line; null when none runs. */
export function downloadSummary(downloads: Readonly<Record<string, DownloadEvent>>): DownloadSummary | null {
  let count = 0;
  let received = 0;
  let total = 0;
  for (const d of Object.values(downloads)) {
    if (d.state !== 'running') continue;
    count++;
    if (d.total > 0) {
      received += Math.min(d.received, d.total);
      total += d.total;
    }
  }
  if (count === 0) return null;
  return { count, received, total, fraction: total > 0 ? received / total : null };
}

/** The verdict's colour, by the code the server sent (`verdict.fit`); the words are the server's. */
export function fitTone(fit: string | undefined): 'ok' | 'warn' | 'err' | '' {
  switch (fit) {
    case 'fits':
      return 'ok';
    case 'no_streaming':
      return 'warn';
    case 'will_not_fit':
    case 'no_disk':
    case 'not_a_model':
      return 'err';
    default:
      return '';
  }
}

/**
 * The catalog entry a first run suggests for a machine with `ramBytes` of memory: the largest one
 * that fits in it, so the experts that stream do so from a cache that holds most of them; with
 * none that fits, the smallest, which streams the most gently. Entries added by the person are not
 * suggestions. Null when the catalog offers nothing.
 */
export function recommendedEntry(catalog: readonly CatalogEntry[], ramBytes: number): CatalogEntry | null {
  const offered = catalog.filter((e) => !e.added && e.bytes > 0);
  if (offered.length === 0) return null;
  const fits = offered.filter((e) => e.bytes <= ramBytes).sort((a, b) => b.bytes - a.bytes);
  if (fits.length) return fits[0];
  return offered.slice().sort((a, b) => a.bytes - b.bytes)[0];
}

/**
 * The catalog entries a first run lets the person choose among: every one the catalog ships, the
 * smallest first. What each is on this machine is the server's check of the one picked
 * (modelCheck.ts), not a guess made here from its size. Empty with fewer than two: the suggestion
 * then stands alone.
 */
export function setupChoices(catalog: readonly CatalogEntry[]): CatalogEntry[] {
  const offered = catalog.filter((e) => !e.added && e.bytes > 0);
  return offered.length < 2 ? [] : offered.sort((a, b) => a.bytes - b.bytes);
}
