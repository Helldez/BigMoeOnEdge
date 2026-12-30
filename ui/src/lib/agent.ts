// Wire types for the agent (docs/agent.md) and the desktop app's server routes (docs/desktop-app.md):
// conversations and their items, workspaces, skills, tasks, providers, connected apps, backend packs
// and updates. Shapes and guards only, no behaviour. Fields the contracts leave open are typed open
// (a state the UI does not know yet is shown as its word, never dropped).
import { isObject } from './guards';

export type Mode = 'ask' | 'read_only' | 'full';
export const MODES: readonly Mode[] = ['ask', 'read_only', 'full'];

export type ConversationState = 'idle' | 'running' | 'waiting' | 'error' | (string & {});

/** A time the server reports: an ISO 8601 string or seconds since the epoch. */
export type WireTime = string | number | null | undefined;

export interface Workspace {
  id: string;
  name: string;
  path: string;
}

/** One row of `GET /api/conversations`. */
export interface ConversationSummary {
  id: string;
  title: string;
  /** The workspace's id, or null / "" for a plain chat. */
  workspace: string | null;
  mode: Mode | (string & {});
  /** `local`, or `<provider id>/<model>`. */
  route: string;
  /** Who does the work: `builtin`, or another coding agent's catalog id (GET /api/agent). */
  agent?: string;
  state: ConversationState;
  updated: WireTime;
  /** The task whose run this conversation is, when it is one. */
  task?: string | null;
  /** The person's own system prompt ('' for none). */
  system?: string;
}

/** `composing`: the model is still writing the call (docs/agent.md, "Items"); it runs once written. */
export type ToolState = 'composing' | 'running' | 'waiting' | 'done' | 'denied' | 'error' | (string & {});
export type NoticeLevel = 'info' | 'warn' | 'error' | (string & {});

interface ItemBase {
  id: string;
}
export interface UserItem extends ItemBase {
  kind: 'user';
  text: string;
  /** The images sent with the text, as data URLs. */
  images?: string[];
}
export interface AssistantItem extends ItemBase {
  kind: 'assistant';
  text: string;
  reasoning?: string;
  streaming?: boolean;
}
export interface ToolItem extends ItemBase {
  kind: 'tool';
  tool: string;
  title: string;
  args?: Record<string, unknown>;
  state: ToolState;
  result?: string;
  diff?: string;
  file?: string;
  /** The MCP server whose tool this is (`tool` is then `<server>_<tool>`). */
  mcp?: string;
  /** While composing: how much of the call's arguments the model has written so far, in bytes. */
  bytes?: number;
  /** While composing: the arguments as written so far (a JSON object cut anywhere), from `delta`s. */
  draft?: string;
}
export interface NoticeItem extends ItemBase {
  kind: 'notice';
  text: string;
  level: NoticeLevel;
}
export type Item = UserItem | AssistantItem | ToolItem | NoticeItem;

/** `GET /api/conversations/<id>`: the summary and its items. */
export interface Conversation extends ConversationSummary {
  items: Item[];
}

export interface ConversationEvent {
  id: string;
  title?: string;
  state?: ConversationState;
  updated?: WireTime;
}
export interface ItemEvent {
  conversation: string;
  item: Item;
}
export interface DeltaEvent {
  conversation: string;
  item: string;
  text?: string;
  reasoning?: string;
  /** What a tool call the model is writing adds to its arguments (the card is in state `composing`). */
  arguments?: string;
}

export type SkillSource = 'bundled' | 'user' | 'workspace' | (string & {});
export interface Skill {
  name: string;
  title?: string;
  description: string;
  source: SkillSource;
  enabled: boolean;
  body: string;
}

export type ScheduleKind = 'once' | 'interval' | 'daily' | 'weekly';
export interface Schedule {
  kind: ScheduleKind | (string & {});
  /** `once`: a date and time (ISO 8601); `daily` / `weekly`: a time of day, `HH:MM`. */
  at?: string | null;
  every_minutes?: number | null;
  /** `weekly`: the days, 0 = Sunday to 6 = Saturday. */
  weekdays?: number[] | null;
}
export interface TaskRun {
  at: WireTime;
  conversation?: string | null;
  /** running | done | needs_approval | error | stopped */
  outcome?: string | null;
  /** Steps refused for want of an approval (needs_approval). */
  denied?: number | null;
}
export interface Task {
  id: string;
  title: string;
  prompt: string;
  workspace: string | null;
  mode: Mode | (string & {});
  route: string;
  schedule: Schedule;
  enabled: boolean;
  last_run?: TaskRun | null;
  next_run?: WireTime;
}
export type TaskDraft = Omit<Task, 'id' | 'last_run' | 'next_run'>;

export interface Provider {
  id: string;
  name: string;
  base_url: string;
  models: string[];
  has_key: boolean;
}
export interface ProviderDraft {
  name: string;
  base_url: string;
  models: string[];
  /** Written once, never read back: absent leaves the saved key as it is. */
  api_key?: string;
}

/** One coding agent or app of `GET /api/connect` (docs/agent.md, "Connecting other apps"). */
export interface ConnectClient {
  id: string;
  name: string;
  /** `agent`: its settings live in files Connect can change; `app`: set up by hand only. */
  kind: 'agent' | 'app';
  /** What it is, in one line. */
  about: string;
  /** How to set it up by hand, in words. */
  how: string;
  /** The settings to set by hand, already pointing at this server as the client reaches it. */
  snippet: string;
  /** The command that starts it, once connected. */
  start: string;
  /** Where to get it, when it is not here. */
  install: string;
  /** Connect can change its settings: an agent, asked from the computer that runs the server. */
  writable: boolean;
  /** Whether it was found on this computer; null when not known (an app, or a client on the network). */
  installed: boolean | null;
  /** `changed`: connected, and a setting Connect wrote was changed by hand since. */
  state: 'off' | 'connected' | 'changed';
  /** Connected for another model or context than the server serves now. */
  outdated: boolean;
  /** This server has a key and the agent cannot read it from its environment: it is set by hand. */
  needs_key: boolean;
  /** This server has a key the agent reads from this environment variable. */
  key_env: string | null;
  /** The settings files Connect changes. */
  files: string[];
}
export interface ConnectList {
  /** The page is open on the computer that runs the server. */
  local: boolean;
  /** That computer has a home folder with agents' settings (a phone has none). */
  home: boolean;
  /** The server asks for an API key. */
  key: boolean;
  /** The loaded model, null when none. */
  model: string | null;
  /** Other devices on the network can reach the server. */
  network: boolean;
  clients: ConnectClient[];
}
export interface ConnectFile {
  path: string;
  /** The copy of the file kept on the first Connect, when there was a file. */
  backup: string | null;
  changed: boolean;
}
export interface ConnectResult {
  state: ConnectClient['state'];
  files: ConnectFile[];
  /** Settings left for the person: `key`, the server's key; `login`, the agent's own sign-in kept. */
  skipped: { file: string; key: string; why: string }[];
}
export interface DisconnectResult {
  state: ConnectClient['state'];
  files: string[];
  /** Settings changed by hand since Connect, left as they are. */
  kept: { file: string; key: string }[];
}

/** One backend pack of `GET /api/backends`. */
export interface BackendPack {
  id: string;
  title: string;
  size?: number;
  applies: boolean;
  installed: boolean;
  /** The release the installed copy was made for, or null when none is installed. */
  installed_version?: string | null;
  /** The installed copy is of this engine's release, so the engine uses it; absent from an older server. */
  loads?: boolean;
}
/** A local graphics card a registered backend offers, as the device describes itself. */
export interface GraphicsDevice {
  backend: string;
  description: string;
}
export interface Backends {
  /** This engine's release; absent from an older server. */
  version?: string;
  /** The verified feed last read, or null when none was. */
  feed?: { version: string; published?: string } | null;
  /** The backends that registered in this server, by name. */
  registered: string[];
  /** Of their devices, the local graphics cards (discrete or integrated); absent from an older server. */
  graphics?: GraphicsDevice[];
  packs: BackendPack[];
  /** Why the feed could not be read, when it could not. */
  feed_error?: string;
}

export interface UpdateInfo {
  current: string;
  latest: string;
  /** A newer release is out, whether or not this build can download it. */
  available: boolean;
  notes?: string;
  /** This build's installer in the feed; null where the release ships none for it. */
  installer?: { url: string; sha256: string; size: number; file: string } | null;
}
export interface UpdateDownloaded {
  /** The checked installer, for `bmoeDesktop.applyUpdate`. */
  path: string;
}

const isStr = (v: unknown): v is string => typeof v === 'string';

const ITEM_KINDS = new Set(['user', 'assistant', 'tool', 'notice']);

export function isItem(v: unknown): v is Item {
  return isObject(v) && isStr(v.id) && isStr(v.kind) && ITEM_KINDS.has(v.kind);
}

/** An agent a conversation may use (GET /api/agent), and whether its program is installed here. */
export interface AgentChoice {
  id: string;
  name: string;
  available: boolean;
  /** The programs it needs that are not on this computer. */
  missing?: string[];
}

/** One MCP server of `GET /api/agent` (local clients only): its tools as the model calls them. */
export interface McpServerInfo {
  name: string;
  command: string;
  state: 'running' | 'stopped' | 'failed' | (string & {});
  error?: string;
  tools: { name: string; description: string }[];
}

/** The images one message may carry: how many, and the bytes of each. The server's limits, so
 *  the composer refuses a file before sending it rather than after. */
export interface ImageLimits {
  max_images: number;
  max_bytes: number;
}

/** What a conversation on this server can do (GET /api/agent). */
export interface AgentCapabilities {
  tools: boolean;
  commands: boolean;
  agents: AgentChoice[];
  image_limits: ImageLimits;
  mcp?: McpServerInfo[];
}

export const BUILTIN_AGENT = 'builtin';

export function isAgentCapabilities(v: unknown): v is AgentCapabilities {
  return (
    isObject(v) &&
    typeof v.tools === 'boolean' &&
    typeof v.commands === 'boolean' &&
    Array.isArray(v.agents) &&
    v.agents.every((a) => isObject(a) && isStr(a.id) && isStr(a.name) && typeof a.available === 'boolean') &&
    isObject(v.image_limits) &&
    typeof v.image_limits.max_images === 'number' &&
    typeof v.image_limits.max_bytes === 'number'
  );
}

export function isConversationSummary(v: unknown): v is ConversationSummary {
  return isObject(v) && isStr(v.id);
}

export function isConversationList(v: unknown): v is ConversationSummary[] {
  return Array.isArray(v) && v.every(isConversationSummary);
}

export function isConversation(v: unknown): v is Conversation {
  return isConversationSummary(v) && Array.isArray((v as { items?: unknown }).items);
}

export function isItemEvent(v: unknown): v is ItemEvent {
  return isObject(v) && isStr(v.conversation) && isItem(v.item);
}

export function isDeltaEvent(v: unknown): v is DeltaEvent {
  return isObject(v) && isStr(v.conversation) && isStr(v.item);
}

/** How far a round's prompt is read (`prefill` event): `processed` reaches `total - cached`. */
export interface PrefillEvent {
  conversation: string;
  total: number;
  cached: number;
  processed: number;
}

export function isPrefillEvent(v: unknown): v is PrefillEvent {
  return isObject(v) && isStr(v.conversation) && typeof v.total === 'number' && typeof v.cached === 'number' && typeof v.processed === 'number';
}

/** The share of a prompt read so far, 0..1; a prompt the context already held is read whole. */
export function prefillShare(p: PrefillEvent): number {
  const todo = p.total - p.cached;
  if (todo <= 0) return 1;
  return Math.min(1, Math.max(0, p.processed / todo));
}

export function isConversationEvent(v: unknown): v is ConversationEvent {
  return isObject(v) && isStr(v.id);
}

export const isListOf =
  <T>(each: (v: unknown) => boolean) =>
  (v: unknown): v is T[] =>
    Array.isArray(v) && v.every(each);

export const isWorkspace = (v: unknown): v is Workspace => isObject(v) && isStr(v.id) && isStr(v.path);
export const isSkill = (v: unknown): v is Skill => isObject(v) && isStr(v.name);
export const isTask = (v: unknown): v is Task => isObject(v) && isStr(v.id) && isObject(v.schedule);
export const isProvider = (v: unknown): v is Provider => isObject(v) && isStr(v.id) && Array.isArray(v.models);
/** What the server serves to other apps (`GET /api/serving`): where, with a key or not, and how. */
export interface Serving {
  origin: string;
  /** The OpenAI-style base URL, `<origin>/v1`. */
  base_url: string;
  key_required: boolean;
  /** The loaded model's name, "" with none. */
  model: string;
  apis: { id: string; label: string; path: string }[];
}
export const isServing = (v: unknown): v is Serving => isObject(v) && isStr(v.base_url) && Array.isArray(v.apis);

export const isConnectClient = (v: unknown): v is ConnectClient =>
  isObject(v) && isStr(v.id) && isStr(v.name) && isStr(v.snippet) && typeof v.writable === 'boolean' && Array.isArray(v.files);
export const isConnectList = (v: unknown): v is ConnectList =>
  isObject(v) && typeof v.local === 'boolean' && Array.isArray(v.clients) && v.clients.every(isConnectClient);
export const isConnectResult = (v: unknown): v is ConnectResult => isObject(v) && isStr(v.state) && Array.isArray(v.files);
export const isBackends = (v: unknown): v is Backends => isObject(v) && Array.isArray(v.packs);
export const isUpdateInfo = (v: unknown): v is UpdateInfo => isObject(v) && typeof v.available === 'boolean';

/** A wire time as milliseconds since the epoch; NaN when there is none. Seconds and ISO both read. */
export function timeMs(t: WireTime): number {
  if (t === null || t === undefined || t === '') return NaN;
  if (typeof t === 'number') return t < 1e12 ? t * 1000 : t;
  if (/^\d+(\.\d+)?$/.test(t)) return timeMs(Number(t));
  return Date.parse(t);
}
