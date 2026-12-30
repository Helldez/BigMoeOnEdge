// Typed client for the bmoe-server HTTP API. Paths are relative so the UI works from any mount.
import { SseParser } from './sse';
import type { SseEvent } from './sse';
import { auth } from './auth';
import {
  isConfig,
  isDecideResult,
  isDiscoverResponse,
  isHfAdded,
  isCatalogCheck,
  isHfFacts,
  isHfModelsResponse,
  isHfSearchResponse,
  isInfo,
  isModelsResponse,
  isParamSpecList,
  isPlan,
} from './guards';
import type {
  CatalogCheck,
  Config,
  ConfigUpdate,
  DecideResult,
  DiscoveredModel,
  DiscoverResponse,
  HfAdded,
  HfFacts,
  HfModelsResponse,
  HfPick,
  HfSearchResponse,
  Info,
  MetricsRecords,
  ModelsResponse,
  ParamSpec,
  Plan,
  RunEntry,
} from './types';

/** The code a full context is reported with: the fix is a new chat, and the screen says so. */
export const CODE_CONTEXT_FULL = 'context_full';
/** The code a turn is refused with when no model is loaded: the fix is on Models. */
export const CODE_NO_MODEL = 'no_model';
/** This client's own code for an answer that is not the documented shape (never sent by a server). */
export const CODE_BAD_RESPONSE = 'bad_response';
/** The text was not a repository id or URL: the UI searches for it instead. */
export const CODE_NOT_A_REPO = 'not_a_repo';
/** A load a person stopped (`POST /api/cancel` while it measured or loaded): no error to show. */
export const CODE_STOPPED = 'stopped';
/** Refused while the server is busy with another run. */
export const CODE_BUSY = 'busy';
/** Refused to a client that is not on this machine. */
export const CODE_LOCAL_ONLY = 'local_only';
/** A workspace path that is not a folder. */
export const CODE_NOT_A_FOLDER = 'not_a_folder';

/** The codes the UI says in its own words, by dictionary key; any other shows the server's message. */
const ERROR_KEYS: Record<string, string> = {
  [CODE_BUSY]: 'error.busy',
  [CODE_NO_MODEL]: 'error.noModel',
  [CODE_LOCAL_ONLY]: 'error.localOnly',
  [CODE_CONTEXT_FULL]: 'error.contextFull',
  [CODE_NOT_A_FOLDER]: 'error.notAFolder',
};

/** The dictionary key for `code`, or undefined when the UI has no words of its own for it. */
export function errorKey(code: string): string | undefined {
  return ERROR_KEYS[code];
}

/** The request failed only because the person stopped the load it asked for. */
export function isStopped(e: unknown): boolean {
  return e instanceof ApiError && e.code === CODE_STOPPED;
}

/** What went wrong, in the words the error carries: an Error's message, anything else as text. */
export function errorText(e: unknown): string {
  return e instanceof Error ? e.message : String(e);
}

export class ApiError extends Error {
  readonly status: number;
  /** The parsed JSON body, when there was one (a 400 on load carries the config error). */
  readonly body: unknown;
  /** The body's `code`, what the UI decides on; empty when it carried none. */
  readonly code: string;
  constructor(status: number, message: string, body: unknown) {
    super(message);
    this.name = 'ApiError';
    this.status = status;
    this.body = body;
    const code = (body as { code?: unknown } | null)?.code;
    this.code = typeof code === 'string' ? code : '';
  }
}

async function errorFrom(res: Response): Promise<ApiError> {
  let body: unknown = null;
  let message = `${res.status} ${res.statusText}`.trim();
  try {
    const text = await res.text();
    if (text) {
      try {
        body = JSON.parse(text);
        const e = (body as { error?: unknown }).error;
        if (typeof e === 'string' && e) message = e;
      } catch {
        message = text;
      }
    }
  } catch {
    // keep the status line
  }
  return new ApiError(res.status, message, body);
}

// A 401 means the server wants a key this page has not got (or has got wrong): the app asks for
// one. Every call reports it the same way, so no caller has to.
export async function failed(res: Response): Promise<ApiError> {
  if (res.status === 401) auth.unauthorized();
  return errorFrom(res);
}

// `guard` checks the parts of the answer the UI reads; an answer that fails it is an error here,
// not an undefined later. Writes whose answer nobody reads have none.
export async function request<T>(method: string, path: string, body?: unknown, guard?: (v: unknown) => v is T): Promise<T> {
  const headers: Record<string, string> = auth.headers();
  // Every write says it is JSON, with or without a body: the server refuses one that does not,
  // which is what keeps an HTML form (it cannot send this type) from calling the API.
  if (method !== 'GET') headers['Content-Type'] = 'application/json';
  const init: RequestInit = { method, headers };
  if (body !== undefined) init.body = JSON.stringify(body);
  const res = await fetch(path, init);
  if (!res.ok) throw await failed(res);
  const text = await res.text();
  let data: unknown = null;
  try {
    data = text ? JSON.parse(text) : null;
  } catch {
    throw new ApiError(res.status, `the server's answer to ${path} is not JSON`, { code: CODE_BAD_RESPONSE });
  }
  if (guard && !guard(data)) {
    throw new ApiError(res.status, `the server's answer to ${path} is not what this UI expects`, {
      code: CODE_BAD_RESPONSE,
    });
  }
  return data as T;
}

/** A text answer (a record, the log), with the key the page holds; fails as `request` does. */
export async function requestText(path: string): Promise<string> {
  const res = await fetch(path, { headers: auth.headers() });
  if (!res.ok) throw await failed(res);
  return res.text();
}

function isMetricsRecords(v: unknown): v is MetricsRecords {
  const o = v as Partial<MetricsRecords> | null;
  return typeof o === 'object' && o !== null && typeof o.recording === 'boolean' && Array.isArray(o.records);
}

const recordPath = (name: string) => `api/metrics/records/${encodeURIComponent(name)}`;

export const api = {
  info: () => request<Info>('GET', 'api/info', undefined, isInfo),
  params: () => request<ParamSpec[]>('GET', 'api/params', undefined, isParamSpecList),
  config: () => request<Config>('GET', 'api/config', undefined, isConfig),
  updateConfig: (update: ConfigUpdate) => request<Config>('PUT', 'api/config', update, isConfig),
  load: (model?: string) => request<unknown>('POST', 'api/session/load', model ? { model } : {}),
  unload: () => request<unknown>('POST', 'api/session/unload'),
  cancel: () => request<unknown>('POST', 'api/cancel'),
  models: () => request<ModelsResponse>('GET', 'api/models', undefined, isModelsResponse),
  /** Where models are kept: `models_dir` "" for the default. Local clients only (the server writes there). */
  setModelFolders: (folders: { models_dir?: string; scan_dirs?: string[] }) =>
    request<ModelsResponse>('PUT', 'api/models/folders', folders, isModelsResponse),
  download: (id: string) => request<unknown>('POST', 'api/models/download', { id }),
  cancelDownload: (id: string) => request<unknown>('DELETE', `api/models/download/${encodeURIComponent(id)}`),
  /** Delete the partial files a stopped download left; by catalog id, never by path. */
  deletePartial: (id: string) => request<unknown>('DELETE', `api/models/partial/${encodeURIComponent(id)}`),
  /** Repositories with gguf files whose name matches, the most downloaded first. */
  hfSearch: (query: string, token?: string) =>
    request<HfSearchResponse>('POST', 'api/hf/search', token ? { query, token } : { query }, isHfSearchResponse),
  /** A Hugging Face repository's gguf files, by the server (docs/server-api.md, "Models"). */
  hfModels: (repo: string, token?: string) =>
    request<HfModelsResponse>('POST', 'api/hf/models', token ? { repo, token } : { repo }, isHfModelsResponse),
  /** One model's header against this machine, before any download. */
  hfInspect: (pick: HfPick) => request<HfFacts>('POST', 'api/hf/inspect', pick, isHfFacts),
  /** A catalog entry's header against this machine, before its download. */
  inspectEntry: (id: string) => request<CatalogCheck>('POST', 'api/models/inspect', { id }, isCatalogCheck),
  /** The model as a catalog entry; the download is then `download(id)`. */
  hfAdd: (pick: HfPick) => request<HfAdded>('POST', 'api/hf/add', pick, isHfAdded),
  /** Models found at the publishers the server's sources name, answered from what it keeps; `refresh`
   *  asks for a new look in the background. */
  discover: (refresh = false) =>
    request<DiscoverResponse>('GET', refresh ? 'api/discover?refresh=1' : 'api/discover', undefined, isDiscoverResponse),
  /** A discovered model as a catalog entry, at the commit it was found at; the download is then `download(id)`.
   *  Without a projector: the size and the speed its row shows are the model's alone. */
  discoverAdd: (m: DiscoveredModel) =>
    request<HfAdded>('POST', 'api/hf/add', { repo: `${m.repo}/tree/${m.revision}`, name: m.name, projector: false }, isHfAdded),
  removeAdded: (id: string) => request<unknown>('DELETE', `api/hf/entry/${encodeURIComponent(id)}`),
  /** A direct https link to a gguf, as a catalog entry; the download is then `download(id)`. */
  addUrl: (url: string) => request<HfAdded>('POST', 'api/models/url', { url }, isHfAdded),
  /** Delete a model from the models folder, named as the listing names it (`folder/name`), never a path. */
  /** `dir`: "" for the models folder, else the added folder the name is in (`deleteTarget`). */
  deleteModel: (name: string, dir = '') =>
    request<unknown>(
      'DELETE',
      `api/models/local/${name.split('/').map(encodeURIComponent).join('/')}${dir ? `?dir=${encodeURIComponent(dir)}` : ''}`,
    ),
  /** The plan in force, or the last one held (`cached`, never a measurement); `measure` runs the
   *  planner's probes again instead. */
  plan: (mode: 'cached' | 'measure' = 'cached') =>
    request<Plan>('GET', mode === 'measure' ? 'api/plan?measure=1' : 'api/plan?cached=1', undefined, isPlan),
  /** Takes the plan's values; `load` asks the server to load (or reload) the plan's model when it
   *  decides that is needed. A load stopped meanwhile answers 400 `stopped`, as `load` does. */
  applyPlan: (opts?: { load?: boolean }) => request<Config>('POST', 'api/plan/apply', opts, isConfig),
  /** The runs this server made, newest first. */
  runs: () =>
    request<{ runs: RunEntry[] }>('GET', 'api/runs', undefined, (v): v is { runs: RunEntry[] } =>
      typeof v === 'object' && v !== null && Array.isArray((v as { runs?: unknown }).runs)),
  /** Load a run again as it was: its settings and the plan it opened on, measuring nothing. A load
   *  stopped meanwhile answers 400 `stopped`, as `load` does. */
  loadRun: (id: string) => request<unknown>('POST', 'api/runs/load', { id }),
  /** The person read what came of the last load (`Info.last_load`): it is not said again. */
  dismissLastLoad: () => request<unknown>('POST', 'api/last-load/dismiss'),
  /** The per-token metrics records the server keeps, and whether it writes one for each load. */
  metricsRecords: () => request<MetricsRecords>('GET', 'api/metrics/records', undefined, isMetricsRecords),
  /** Record (or stop recording) from the next load on; the server keeps the choice. */
  setRecording: (on: boolean) =>
    request<{ recording: boolean }>('POST', 'api/metrics/recording', { on }, (v): v is { recording: boolean } =>
      typeof (v as { recording?: unknown } | null)?.recording === 'boolean'),
  /** One record as the CSV the server wrote. */
  metricsRecord: (name: string) => requestText(recordPath(name)),
  deleteMetricsRecord: (name: string) => request<unknown>('DELETE', recordPath(name)),
  /** The last `lines` lines the engine logged. */
  log: (lines = 400) =>
    request<{ lines: string[] }>('GET', `api/log?lines=${lines}`, undefined, (v): v is { lines: string[] } =>
      Array.isArray((v as { lines?: unknown } | null)?.lines)),
  /** The same lines as one text, for a file. */
  logText: () => requestText('api/log/text'),
  /** A decision: the model picks one of `choices` from a single prefill (docs/decide.md). */
  decide: (body: { prefix: string; suffix: string; choices: string[]; reuse_prefix?: boolean }) =>
    request<DecideResult>('POST', 'api/decide', body, isDecideResult),
};

export const EVENTS_URL = 'api/events';

/**
 * Holds `GET /api/events` open and delivers each event until the server closes the stream or
 * `signal` fires. `onOpen` runs once the server has answered. Rejects with ApiError on a non-2xx
 * status (401 when a key is wanted) and with the fetch error when the connection fails. Done with
 * fetch rather than EventSource, which cannot send the key.
 */
export async function openEvents(
  onOpen: () => void,
  onEvent: (ev: SseEvent) => void,
  signal: AbortSignal,
): Promise<void> {
  const res = await fetch(EVENTS_URL, {
    headers: { ...auth.headers(), Accept: 'text/event-stream' },
    signal,
  });
  if (!res.ok) throw await failed(res);
  if (!res.body) throw new ApiError(res.status, 'empty response body', null);
  onOpen();
  const reader = res.body.getReader();
  const decoder = new TextDecoder();
  const parser = new SseParser();
  try {
    for (;;) {
      const { value, done } = await reader.read();
      if (done) {
        for (const ev of parser.push(decoder.decode())) onEvent(ev);
        for (const ev of parser.end()) onEvent(ev);
        return;
      }
      for (const ev of parser.push(decoder.decode(value, { stream: true }))) onEvent(ev);
    }
  } finally {
    reader.cancel().catch(() => {});
  }
}
