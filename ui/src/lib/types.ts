// Wire types for the bmoe-server HTTP API (docs/server-api.md). Shapes only, no behaviour.

export type ParamType = 'bool' | 'int' | 'float' | 'choice' | 'path' | 'text';
export type ParamLevel = 'basic' | 'advanced' | 'experimental' | 'debug';
export type ParamScope = 'request' | 'session';
export type ParamValue = boolean | number | string;

export interface ParamChoice {
  value: string;
  label: string;
  /** A plan's finding against it, in the server's words: short, and the sentence. */
  verdict?: { badge: string; why: string };
  /** Entries of one physical card (one per backend that drives it) share this: of them, one is ticked. */
  card?: string;
}

export interface ParamSwitch {
  flag: string;
  value: ParamValue;
  deprecated?: boolean;
}

/** One row of `GET /api/params`. `type`, `level` and `scope` stay open strings for forward compatibility. */
export interface ParamSpec {
  key: string;
  label: string;
  type: ParamType | (string & {});
  group: string;
  group_label: string;
  /** The group in one line, under its title. */
  group_help?: string;
  /** The group's place in the form; groups sort by it. */
  group_order?: number;
  /** A form shows the group's values without a control: a front-end sets them elsewhere. */
  group_read_only?: boolean;
  /** Where a front-end shows the group: what the reply is (Settings), or how this machine runs it
   *  (the Machine screen, beside the plan). Absent from an older server: the answer's. */
  group_place?: 'answer' | 'machine' | (string & {});
  /** The part of the machine a machine group is about, whose picture goes beside it. */
  group_part?: 'compute' | 'memory' | 'storage' | (string & {});
  level: ParamLevel | (string & {});
  /** A settings form offers the row; the rest are the CLI's (the plan sets them). */
  form?: boolean;
  scope: ParamScope | (string & {});
  help: string;
  /** The longer explanation a form folds under the help; absent where the table has none. */
  details?: string;
  flag: string;
  default: ParamValue;
  short?: string;
  switches?: ParamSwitch[];
  choices?: ParamChoice[];
  min?: number;
  max?: number;
  unit?: string;
  /** What a person usually sets: guidance, not a limit. */
  typical?: { min: number; max: number };
  /** Values that mean something other than their number (0 = off). */
  special?: ParamSpecial[];
  lossy?: boolean;
  accepts_auto?: boolean;
  /** Another value than the listed `choices` may be typed. */
  custom?: boolean;
  /** The value is a file that goes with the model: `choices` are the ones found, and another is picked
   * with the system's file dialog. */
  file?: boolean;
  /** Several choices may hold at once: a form ticks them and stores their values joined by ',', or
   * `empty_value` (named `empty_label`) with none ticked. */
  multiple?: boolean;
  empty_value?: string;
  empty_label?: string;
  /** What having no value of the person's is called ("Automatic", "Default"): a form offers it first,
   * and taking it removes theirs. Absent on a row no form edits. */
  automatic_label?: string;
  /** What raising the value does and what lowering it does; on and off, for a switch. */
  effects?: { label: string; text: string }[];
}

export interface ParamSpecial {
  value: ParamValue;
  label: string;
}

export type ServerState = 'empty' | 'planning' | 'loading' | 'ready' | 'error';

export interface ModelInfo {
  path: string;
  name: string;
  arch: string;
  n_ctx: number;
  n_expert_used: number;
  think_ctl: string;
  load_s: number;
  /** Expert streaming is on for this session; off, the engine is plain llama.cpp on mmap. */
  streaming: boolean;
  /** A projector is loaded beside the model: a message may carry images. */
  vision?: boolean;
  /** The projector file's name, "" without one. */
  projector?: string;
  /** The LoRA adapter file that changes its answers, "" without one. */
  lora?: string;
  /** What a CPU figure is read against: compute threads, and every thread busy in a decode. */
  compute_threads: number;
  busy_threads: number;
  /** The context against what a client of the server sends; absent from an older server. `refused`:
   * a request did not fit since the load; `warn`: short, and served on the network or refused
   * (both absent before 0.35.1). */
  ctx_advice?: { recommended: number; short: boolean; param: string; refused?: boolean; warn?: boolean };
}

export interface Info {
  version: string;
  overlap_available: boolean;
  planner_available: boolean;
  /** `name`: the computer's own, "" when it has none to tell (absent from an older server). */
  host: { name?: string; ram_total_mib: number; ram_available_mib: number; cpu_threads: number; backend_warnings?: string[] };
  state: ServerState;
  error: string;
  model: ModelInfo | null;
  generating: boolean;
  /** While `planning` or `loading`: seconds since that load began (absent from an older server). */
  load_elapsed_s?: number;
  /** The model a load would open now (the settings' model), "" for none. */
  load_model: string;
  /** What came of the last load that did not open the model, until the next load or a dismissal
   * (`POST /api/last-load/dismiss`); null for none, absent from an older server. */
  last_load?: LastLoad | null;
}

/** A load that did not open the model: it failed (`failed`, `message` says why), or the engine itself
 * stopped while it ran (`ended_engine`, said by the next start). `model` is the file name, `at` unix seconds. */
export interface LastLoad {
  model: string;
  outcome: 'failed' | 'ended_engine' | (string & {});
  message: string;
  at: number;
}

export type PlanSource = 'measured' | 'derived' | 'policy' | 'operator' | 'unprobed';

export interface PlanDecision {
  knob: string;
  value: string;
  source: PlanSource | (string & {});
  reason: string;
  /** The decision in one short line for a person; `reason` is the full account. */
  brief?: string;
  /** `value` as a person reads it ("4.6 GiB", "pinned in memory"); `value` stays the raw one. */
  value_text?: string;
  /** Who computes what this setting decides in this plan, in the words its choices use ("Where it runs"). */
  now_text?: string;
  /** The knob's settings label, empty when the knob is not a parameter. */
  label?: string;
  /** A setting the plan decided, one it left (the person's, or unmeasured), or a note that is no setting. */
  group?: 'set' | 'kept' | 'notes' | (string & {});
}

/** One line of the memory ledger: something the run holds, and how. */
export interface PlanMemoryRow {
  name: string;
  /** The row in words; every word on the Plan screen comes from the server. */
  label?: string;
  bytes: number;
  locked: boolean;
  /** Held in turn with the expert cache (during a prompt), not beside it. */
  in_turn: boolean;
  /** The row holds the model's own weights (the dense set, the expert cache, a card's layers). */
  weights?: boolean;
}

/** One memory pool: the host's, or a device's that is its own. */
export interface PlanMemoryPool {
  name: string;
  label?: string;
  /** The figures are an even share of a sum the placement reports over several devices. */
  estimated?: boolean;
  cap_bytes: number;
  lockable_cap_bytes: number;
  /** False when the system did not publish a complete lock ceiling. Absent in older replies. */
  lockable_cap_known?: boolean;
  /** The cache will try to lock pages at runtime; the plan has not established a grant. */
  cache_lock_unverified?: boolean;
  held_bytes: number;
  locked_bytes: number;
  rows: PlanMemoryRow[];
}

export type PlanDeviceUse = 'prompt' | 'tokens' | 'layers';

export interface PlanDevice {
  name: string;
  description: string;
  cpu: boolean;
  own_memory: boolean;
  memory_total: number;
  /** Rate against the host at prompt width, 0 when unmeasured. */
  prompt_ratio: number;
  token_ratio: number;
  /** The rate in words ("40x the host on a prompt"). */
  rate_text?: string;
  /** Codes: they pick a colour, never a word. */
  uses: (PlanDeviceUse | (string & {}))[];
  status: 'used' | 'unused' | 'refused' | 'unusable' | (string & {});
  /** What the device does, or why it does nothing, in words. */
  badge?: string;
  why: string;
  /** The backend that drives it, by its own name ("CUDA", "Metal"): shown, never branched on. */
  backend?: string;
  /** A code for a picture and a colour: the processor, a card with memory of its own, or a device
   *  computing in the host's memory. */
  kind?: 'cpu' | 'card' | 'shared' | (string & {});
  /** Its picture, chosen by the server from catalog/devices.json. */
  picture?: DevicePicture;
}

/** A device's picture: `src` under the UI's folder, with its credit where it is a photo. */
export interface DevicePicture {
  src: string;
  alt?: string;
  credit?: string;
  source?: string;
  license?: string;
}

/** The machine before any decision (`GET /api/plan`, `host`). */
export interface PlanHost {
  memory_total: number;
  memory_installed: number;
  /** What a model may hold now. */
  holdable: number;
  cores: number;
  /** The storage's read rate, MiB/s; 0 when unmeasured. */
  storage_mibs: number;
  /** The machine in a sentence: the first line of the plan's account. */
  text: string;
  memory_picture?: DevicePicture;
  storage_picture?: DevicePicture;
}

/** The model a plan was made for, as a person compares models. */
export interface ModelFacts {
  file_bytes: number;
  /** The facts its check showed before the download; absent from an older server. */
  arch?: string;
  n_layer?: number;
  n_moe_layer?: number;
  /** What stays in memory while the experts stream. */
  resident_bytes?: number;
  dense_bytes: number;
  expert_bytes: number;
  token_cycle_bytes: number;
  is_moe: boolean;
  n_expert: number;
  n_expert_used: number;
  n_params: number;
  n_params_active: number;
  /** "35B parameters, 3.0B of them used for each token, 4.9 bits each". */
  size_text: string;
}

/** One non-default or operator-pinned setting that a run used (`GET /api/runs`). */
export interface RunSetting {
  key: string;
  label: string;
  group?: string;
  group_label?: string;
  value_text: string;
  default_text?: string;
  source?: 'user' | 'plan' | 'auto' | 'launch' | (string & {});
}

/** One run this server made (`GET /api/runs`). */
export interface RunEntry {
  /** What `POST /api/runs/load` takes (absent from an older server). */
  id?: string;
  model: string;
  started: number;
  auto: boolean;
  sentence?: string;
  predicted_tok_s?: number;
  measured_tok_s: number;
  tokens: number;
  cache_hit_pct?: number;
  changed: { key: string; label: string; value_text: string }[];
  non_default?: RunSetting[];
  /** The run the loaded model is. */
  current?: boolean;
  /** Its model's file is still there, so it can be loaded again. */
  loadable?: boolean;
}

/** One per-token metrics record the server keeps (`GET /api/metrics/records`). */
export interface MetricsRecordEntry {
  name: string;
  bytes: number;
  /** Unix seconds. */
  modified: number;
  /** The record being written now, for the model loaded. */
  current: boolean;
}

/** Whether the server records, and what it kept, newest first. */
export interface MetricsRecords {
  recording: boolean;
  records: MetricsRecordEntry[];
}

/** What the rules would make of a model here, before it is downloaded. */
export interface ModelEstimate {
  regime: string;
  sentence?: string;
  s_per_token?: number;
  tok_s?: number;
  /** The reader's pace the server judges `good_here` by, the same on every machine. */
  reading_tok_s?: number;
  text: string;
  /** `host`: priced on the processor alone, on a machine with cards. */
  scope: 'host' | 'machine' | (string & {});
  scope_text?: string;
  /** The rules' own price, before `calibration` set it right; absent when nothing was measured. */
  planned_tok_s?: number;
  /** Measured over predicted on this machine's runs (`tok_s` = `planned_tok_s` x this). */
  calibration?: number;
  /** Served from the last priced check, kept across a restart, before anything was measured again. */
  kept?: boolean;
}

export interface PlanLane {
  phase: 'prompt' | 'tokens' | (string & {});
  label?: string;
  on: string[];
}

/** What the last turn of the loaded model measured, beside what the plan predicted. */
export interface PlanMeasured {
  s_per_token: number;
  cache_hit_pct: number;
  tokens: number;
}

/** A `plan_progress` event: a stage of the measurement starting, or `done`. */
export interface PlanProgress {
  step: string;
  label?: string;
  index?: number;
  count?: number;
}

export interface Config {
  /** Resolved Thinking switch for the built-in agent. Absent on servers without the budget fallback. */
  agent_think?: boolean;
  values: Record<string, ParamValue>;
  user_keys: string[];
  /** The keys the server was launched with (also in `user_keys`); absent from an older server. */
  launch_keys?: string[];
  args: string[];
  valid: boolean;
  error: string;
  reload_required: boolean;
  /** The session-scoped keys whose value differs from the loaded session's. */
  reload_keys?: string[];
  /** Each setting as a person types it on the command line, where it has a flag. */
  flags?: Record<string, string>;
  /** The settings the plan could not follow, each with why and what runs instead. */
  unmet?: Record<string, string>;
  /** The last applied plan's decisions, or null. */
  plan: PlanDecision[] | { decisions: PlanDecision[] } | null;
  /** Every load plans first (only true where the planner is built in). */
  auto_plan?: boolean;
  /** Only on a `PUT /api/config` response. */
  rejected?: Record<string, string>;
}

export interface ConfigUpdate {
  values?: Record<string, ParamValue>;
  reset?: string[];
  auto_plan?: boolean;
}

export interface PlanUnavailable {
  available: false;
  reason: string;
}

export interface PlanAvailable {
  available: true;
  regime: string;
  streaming_declined: boolean;
  decline_reason: string;
  decisions: PlanDecision[];
  values: Record<string, ParamValue>;
  /** The settings the plan changed, decided on or kept for the person: shown in the open. */
  settled?: string[];
  args: string[];
  explain: string;
  /** The model file the plan was measured for. */
  model?: string;
  machine?: string;
  not_applicable?: string[];
  /** Set when the plan was measured with a model loaded, which makes it pessimistic. */
  warning?: string;
  /** The plan applied at the last load, served without measuring again. */
  /** `GET /api/plan?cached=1` held no plan: nothing was measured yet. */
  none?: boolean;
  /** The last plan held, read without measuring. */
  cached?: boolean;
  from_last_load?: boolean;
  summary?: { sentence: string; lanes: PlanLane[] };
  /** Decode as the plan priced it: the prediction and the hit rate it credited. The API also carries
   * `s_per_token_worst`, the cost model's bound with nothing resident, which no screen draws. */
  predicted?: { s_per_token?: number; cache_hit_pct?: number };
  /** What the loaded model's last turn measured; compared to `predicted` only under `from_last_load`. */
  measured?: PlanMeasured;
  /** `measured` against `predicted` in words, sent only when the loaded model runs this plan:
   *  `tone` (`ok`, `warn`) only picks the badge's colour. */
  speed_check?: { badge: string; against: string; tone: 'ok' | 'warn' | (string & {}) };
  memory?: { pools: PlanMemoryPool[] };
  devices?: PlanDevice[];
  host?: PlanHost;
  model_facts?: ModelFacts;
  /** Why there is no device beyond the host: '' when there is one. */
  devices_none?: 'build' | 'machine' | 'not_probed' | '' | (string & {});
  /** The same, in words; empty when there is a device. */
  devices_none_text?: string;
  /** Set instead of the fields above when there is nothing to plan (no model selected). */
  error?: string;
  /** A measurement stopped on request (`POST /api/cancel`): nothing else is set, nothing was kept. */
  cancelled?: boolean;
}

export type Plan = PlanUnavailable | PlanAvailable;

/** A plan with a change tried on it, and what the change does. */

export interface LocalModel {
  name: string;
  path: string;
  /** The directory it was found in: the models directory or one of `scan_dirs`. */
  dir: string;
  /** The folder directly inside `dir` it sits in, "" when it is in `dir` itself. */
  folder?: string;
  /** The Hugging Face repository it was downloaded from, when it is in that cache; "" otherwise. */
  repo?: string;
  /** What the header says it is for: "model", "projector", "draft", "adapter", "other"; "" when unreadable. */
  role?: string;
  /** Every file of the model that is present, in shard order. */
  files: string[];
  bytes: number;
  shards: number;
  arch: string;
  streamable: boolean;
  /** The projector file beside it that goes with it, by header; "" when there is none. */
  projector?: string;
  /** A companion file: the names of the models listed that it goes with. */
  goes_with?: string[];
  /** The models a projector fits that no load pairs it with by itself: chosen in Settings. */
  fits?: string[];
  /** A companion used only where the person chooses it: the setting that names it, and whether it does. */
  setting?: { key: string; chosen: boolean };
  complete: boolean;
}

export type CatalogStatus = 'on_disk' | 'downloading' | 'available';

export interface CatalogEntry {
  id: string;
  title: string;
  quant: string;
  file: string;
  bytes: number;
  blurb: string;
  status: CatalogStatus | (string & {});
  /** Bytes of the entry already in the models directory: complete files plus partial ones. */
  received?: number;
  /** Not downloading, and a partial file is on disk: downloading resumes it. */
  partial?: boolean;
  note: string;
  /** Added at run time, from a repository (`POST /api/hf/add`) or a link (`POST /api/models/url`);
   *  it can be removed. */
  added?: boolean;
}

/** One gguf file of a Hugging Face repository (`POST /api/hf/models`). */
export interface HfFile {
  path: string;
  bytes: number;
}

/** One model a repository offers: a gguf, or a split set listed by its first shard. */
export interface HfModel {
  name: string;
  quant: string;
  /** What the file name suggests it is for; a hint for ordering only, the header decides on inspect. */
  role?: string;
  bytes: number;
  count: number;
  complete: boolean;
  files: HfFile[];
  /** The projector the repository has for it, downloaded with it unless the request says not to. */
  projector?: { path: string; bytes: number };
}

export interface HfModelsResponse {
  repo: string;
  revision: string;
  /** The file the request's URL named, "" when it named none. */
  file: string;
  models: HfModel[];
}

/** One model of a repository, as a request names it. */
export interface HfPick {
  repo: string;
  name: string;
  /** A gated repository's token, used for the request and kept nowhere. */
  token?: string;
  /** False leaves the repository's projector out. */
  projector?: boolean;
}

/** What a model is before a byte of it is downloaded (`POST /api/hf/inspect`). */
export interface HfFacts {
  repo: string;
  revision: string;
  name: string;
  quant: string;
  bytes: number;
  files: number;
  complete: boolean;
  model: {
    readable: boolean;
    arch: string;
    /** What the header says the file is for: "model", "projector", "draft", "adapter", "other". */
    role?: string;
    is_moe: boolean;
    n_expert: number;
    n_expert_used: number;
    n_layer: number;
    n_moe_layer: number;
    n_embd: number;
    dense_bytes: number;
    /** What stays in memory while the experts stream: the dense bytes less the tables read a row at a time. */
    resident_bytes?: number;
    expert_bytes: number;
    token_cycle_bytes: number;
    largest_dense_tensor: number;
    has_mtp: boolean;
    streamable: boolean;
    refusal: string;
    n_params?: number;
    n_params_active?: number;
    size_text?: string;
  };
  /** Its speed here, priced on this machine's measured rates; absent before any measurement. */
  estimate?: ModelEstimate;
  machine: {
    residency_budget: number;
    /** The budget the verdict used: what is free now plus what the loaded model gives back. */
    budget_if_loaded?: number;
    loaded_model?: string;
    loaded_held?: number;
    memory_total: number;
    disk_free: number;
    present_bytes: number;
  };
  verdict: {
    downloadable: boolean;
    mode: string;
    /** The verdict as a code to colour by ("fits", "no_streaming", "will_not_fit", "no_disk",
     *  "companion", "not_a_model", "unknown") and the server's line for it; absent from an older server. */
    fit?: string;
    headline?: string;
    /** The answer in one sentence with no engine term, and the tone it is said in ("ok", "warn",
     *  "err", or ""): what a first run shows. Absent from an older server. */
    summary?: string;
    tone?: string;
    /** It can be downloaded and runs here; and, on top, the plan prices it at a reader's pace or
     *  faster. The server's judgement, one pace for every machine; absent from an older server. */
    runs_here?: boolean;
    good_here?: boolean;
    /** A list offers it here: false for too few bits a weight, or a dense model past memory, with
     *  the reason in `offered_why`. Absent from an older server. */
    offered?: boolean;
    offered_why?: string;
    disk: string;
    memory: string;
  };
}

/** A catalog entry against this machine, before its download (`POST /api/models/inspect`): the
 *  check `HfFacts` carries, asked by the entry's id. */
export interface CatalogCheck extends Pick<HfFacts, 'model' | 'machine' | 'verdict' | 'estimate'> {
  id: string;
  title: string;
  quant: string;
  bytes: number;
  files: number;
  /** A discovered family's check is its picked variant's: the one this machine should take, which
   *  its download adds by `name`. `weighed` variants were priced to pick it. */
  picked?: { id: string; name: string; quant: string; bytes: number };
  weighed?: number;
}

/** One repository a search found (`POST /api/hf/search`). */
export interface HfRepoHit {
  id: string;
  downloads: number;
  likes: number;
  /** When the repository last changed, as the site gives it (ISO 8601). */
  modified: string;
  gated: boolean;
}

export interface HfSearchResponse {
  query: string;
  repos: HfRepoHit[];
}

/** The catalog entry a model became (`POST /api/hf/add`). */
export interface HfAdded {
  id: string;
  title: string;
  quant: string;
  bytes: number;
}

/** One file of a discovered model, as a catalog entry names it. */
export interface DiscoveredFile {
  name: string;
  url: string;
  bytes: number;
  sha256: string;
}

/** A model found at a publisher `catalog/sources.json` names (`GET /api/discover`): shaped like a
 *  catalog entry, its files pinned to the commit the repository was at. Checked by
 *  `inspectEntry(id)`, added by `discoverAdd`; what it is (MoE, fit) is the check's to say. */
export interface DiscoveredModel {
  id: string;
  title: string;
  quant: string;
  bytes: number;
  blurb: string;
  files: DiscoveredFile[];
  publisher: string;
  repo: string;
  revision: string;
  /** The shown variant's first file in the repository: the `name` `/api/hf/add` takes, until the
   *  family's check names the variant picked for this machine. */
  name: string;
  /** Every complete model of the repository, smallest first. */
  variants?: { id: string; name: string; quant: string; bytes: number }[];
  downloads: number;
  likes: number;
  modified: string;
  pipeline_tag: string;
}

export interface DiscoverResponse {
  /** A sources file was read; false, nothing is ever discovered. */
  configured: boolean;
  /** Unix seconds of the answer shown, 0 when there is none yet. */
  fetched_at: number;
  stale: boolean;
  /** A refresh runs in the background; a `discover` event says when it ends. */
  refreshing: boolean;
  /** Why the last refresh found nothing, "" when it did. */
  error: string;
  ttl_s: number;
  models: DiscoveredModel[];
}

/** Which folders the person chose and which the server was launched with (those stay). */
export interface ModelFolders {
  default_models_dir: string;
  /** "" when the default is used. */
  chosen_models_dir: string;
  /** The launch named the models folder (`--models-dir`): it is not changed from here. */
  models_dir_at_launch: boolean;
  launch_scan_dirs: string[];
  chosen_scan_dirs: string[];
  /** This computer's Hugging Face cache, when it holds models and is not listed yet; "" otherwise. */
  hf_cache?: string;
}

export interface ModelsResponse {
  models_dir: string;
  /** Other directories whose models are listed and loaded in place: the launch's, then the chosen ones. */
  scan_dirs: string[];
  local: LocalModel[];
  catalog: CatalogEntry[];
  /** Absent from a server older than the folder setting. */
  folders?: ModelFolders;
  /** The models loaded here, newest first, by path (absent from an older server). */
  recent?: string[];
}

export interface TokenEvent {
  step: number;
  steps: number;
  wall_ms: number;
  io_ms: number;
  compute_ms: number;
  mgmt_ms: number;
  stall_ms: number;
  /** The flash term that is a share of wall_ms, chosen for the run's mode (io serial, stall overlap); absent from an older server. */
  flash_wait_ms?: number;
  read_mib: number;
  cache_hit_pct: number;
  cache_budget_mib: number;
  rss_mib: number;
  mem_available_mib: number;
  majflt: number;
  cpu_ms: number;
  dense_resident_frac: number;
  mtp_batch: number;
  /** The part of wall_ms spent drafting beside the decode, on a pass's first token; absent from an older server. */
  mtp_draft_ms?: number;
  /** The mean of the CPU's thermal sensors in °C; absent where the platform publishes none. */
  cpu_temp_c?: number;
}

export interface DoneSummary {
  cancelled: boolean;
  tokens: number;
  tok_s: number;
  prefill_s: number;
  prefill_tps: number;
  n_prompt: number;
  n_past: number;
  cache_hit_pct: number;
  read_mib: number;
  io_s_tok: number;
  compute_s_tok: number;
  stall_s_tok: number;
  /** Per token, the flash term that is a share of the wall (as TokenEvent.flash_wait_ms). */
  flash_wait_s_tok?: number;
  mgmt_s_tok: number;
  cache_resident_mib: number;
  cache_budget_mib: number;
  /** Reads that went to an expert the cache had held before and let go: the cache was too small for them. */
  cache_rereads?: number;
  ttft_s: number;
}

export type DownloadState = 'running' | 'done' | 'error' | 'cancelled';

export interface DownloadEvent {
  id: string;
  file: string;
  received: number;
  total: number;
  state: DownloadState | (string & {});
  error: string;
}

/** `POST /api/decide`: which of the choices the model would answer next, from one prefill. */
export interface DecideResult {
  cancelled: boolean;
  best: number;
  choice_logp: (number | null)[];
  n_tokens: number;
  n_reused: number;
  n_prefilled: number;
  prefill_s: number;
  prefix_state_mib: number;
}

/** One option of a decision, with the probability the model put on it. */
export interface ChoiceScore {
  label: string;
  text: string;
  prob: number;
}
