<script lang="ts">
  // Connect apps (docs/agent.md, "Connecting other apps"). On the computer that runs the server, a
  // coding agent is connected in one click: the server changes only the settings that point it here,
  // and Disconnect gives them back. From any other device the page says so plainly, and shows the
  // settings to copy, already with the server's address as that device reaches it: nothing on this
  // device can be changed from a server elsewhere.
  import { onMount } from 'svelte';
  import { COPIED_FEEDBACK_MS, copyText } from '../lib/clipboard';
  import { href } from '../lib/route';
  import Icon from '../components/Icon.svelte';
  import Network from '../components/settings/Network.svelte';
  import { desktopState } from '../stores/desktop.svelte';
  import { ApiError } from '../lib/api';
  import type { ConnectClient, ConnectList, ConnectResult, DisconnectResult, Serving } from '../lib/agent';
  import { agentApi } from '../lib/agentApi';
  import { t } from '../lib/text';

  type Outcome = { kind: 'on'; r: ConnectResult } | { kind: 'off'; r: DisconnectResult };

  let list = $state<ConnectList | null>(null);
  let error = $state('');
  let copied = $state('');
  let busy = $state<{ id: string; action: 'connect' | 'update' | 'disconnect' } | null>(null);
  let outcome = $state<Record<string, Outcome>>({});
  let failure = $state<Record<string, string>>({});

  // Connect is offered where it can do something: on the server's own computer, with a home folder.
  const canConnect = $derived(!!list && list.local && list.home);
  const agents = $derived(list ? list.clients.filter((c) => c.kind === 'agent') : []);
  // On the server's computer, the agents found there (or already connected) come first, in full; the
  // ones not installed are one compact list below, so the page leads with what can be used now.
  const here = $derived(canConnect ? agents.filter((c) => c.installed !== false || c.state !== 'off') : agents);
  const missing = $derived(canConnect ? agents.filter((c) => c.installed === false && c.state === 'off') : []);
  const apps = $derived(list ? list.clients.filter((c) => c.kind !== 'agent') : []);
  // What this server serves, said first: the engine is a server any app may use, not only this window.
  // It is also the one source of the loaded model, the key and the address the page names, so no two
  // lines of one render can disagree.
  let serving = $state<Serving | null>(null);
  // How the server is served on the network, for a page open where it can only be reached locally.
  const NETWORK_DOC = 'https://github.com/Helldez/BigMoeOnEdge/blob/main/docs/server-api.md#security-model';

  async function load() {
    try {
      list = await agentApi.connections();
      error = '';
    } catch (e) {
      error = e instanceof ApiError && e.status === 404 ? t('connect.unavailable') : e instanceof Error ? e.message : String(e);
    }
  }
  onMount(() => {
    load();
    agentApi.serving().then((s) => (serving = s), () => {});
  });

  // `key` names the button that says it copied; the text stays selectable on the page if this fails.
  async function copy(key: string, text: string) {
    try {
      await copyText(text);
      copied = key;
      setTimeout(() => (copied = copied === key ? '' : copied), COPIED_FEEDBACK_MS);
    } catch {
      copied = '';
    }
  }

  async function act(c: ConnectClient, action: 'connect' | 'update' | 'disconnect') {
    busy = { id: c.id, action };
    failure = { ...failure, [c.id]: '' };
    try {
      const o: Outcome = action === 'disconnect' ? { kind: 'off', r: await agentApi.disconnect(c.id) } : { kind: 'on', r: await agentApi.connect(c.id) };
      outcome = { ...outcome, [c.id]: o };
      await load();
    } catch (e) {
      const msg = e instanceof ApiError && e.code === 'local_only' ? t('error.localOnly') : e instanceof Error ? e.message : String(e);
      failure = { ...failure, [c.id]: msg };
    } finally {
      busy = null;
    }
  }

  function badge(c: ConnectClient): { cls: string; text: string } {
    if (c.state === 'connected' && c.outdated) return { cls: 'warn', text: t('connect.state.outdated') };
    if (c.state === 'connected') return { cls: 'ok', text: t('connect.state.connected') };
    if (c.state === 'changed') return { cls: 'info', text: t('connect.state.changed') };
    return { cls: '', text: t('connect.state.off') };
  }
  const isBusy = (c: ConnectClient, a: string) => busy?.id === c.id && busy.action === a;
</script>

{#snippet startLine(c: ConnectClient)}
  <p class="start small">{t('connect.done.start')} <code>{c.start}</code>
    <button type="button" class="small" onclick={() => copy(`${c.id}:start`, c.start)}><Icon name={copied === `${c.id}:start` ? 'check' : 'copy'} size={12} />{copied === `${c.id}:start` ? t('action.copied') : t('action.copy')}</button>
  </p>
{/snippet}

{#snippet snippetBox(c: ConnectClient)}
  <p class="muted small">{c.how}</p>
  <div class="snippet">
    <pre>{c.snippet}</pre>
    <button type="button" class="small copy" onclick={() => copy(c.id, c.snippet)}><Icon name={copied === c.id ? 'check' : 'copy'} size={14} />{copied === c.id ? t('action.copied') : t('action.copy')}</button>
  </div>
{/snippet}

<div class="page-col">
  <div class="page-head">
    <h1>{t('nav.connect')}</h1>
    <p>{t('connect.lead')}</p>
  </div>

  {#if serving}
    <section class="card server" aria-labelledby="server-title">
      <h2 id="server-title">{t('serving.title')}</h2>
      <p class="muted">{t('serving.lead')}</p>
      <div class="url">
        <span class="muted small">{t('serving.base')}</span>
        <code>{serving.base_url}</code>
        <button type="button" class="small" onclick={() => copy('base', serving!.base_url)}><Icon name={copied === 'base' ? 'check' : 'copy'} size={14} />{copied === 'base' ? t('action.copied') : t('action.copy')}</button>
      </div>
      <ul class="apis" aria-label={t('serving.speaks')}>
        {#each serving.apis as a (a.id)}<li><span class="badge">{a.label}</span> <code class="small">{a.path}</code></li>{/each}
      </ul>
      <p class="small">
        {#if !canConnect}{serving.model ? t('serving.model', { model: serving.model }) : t('serving.noModel')}{/if}
        {serving.key_required ? t('serving.key') : ''}
      </p>
    </section>
    {#if desktopState.present}
      <div class="net"><Network /></div>
    {/if}
  {/if}

  {#if error}<p class="banner error" role="alert">{error} <button type="button" class="small" onclick={load}>{t('action.retry')}</button></p>{/if}

  {#if list === null && !error}
    <div class="stack">{#each [0, 1, 2] as i (i)}<span class="skeleton card-skel"></span>{/each}</div>
  {:else if list && list.clients.length === 0}
    <div class="empty-state card"><Icon name="plug" size={28} /><h2>{t('connect.none')}</h2></div>
  {:else if list}
    {#if !list.local}
      <div class="banner info notice" role="note">
        <Icon name="globe" size={20} />
        <div>
          <strong>{t('connect.remote.title')}</strong>
          <p>{t('connect.remote.body', { origin: serving?.origin ?? '' })}</p>
          {#if serving?.key_required}<p>{t('connect.remote.key')}</p>{/if}
        </div>
      </div>
    {:else if !list.home}
      <p class="banner info" role="note"><Icon name="info" size={18} />{t('connect.nohome')}</p>
    {:else}
      <div class="facts small">
        {#if serving}<p><Icon name="box" size={16} /><span>{serving.model ? t('connect.model', { model: serving.model }) : t('connect.model.none')}</span></p>{/if}
        <p>
          <Icon name={list.network ? 'globe' : 'lock'} size={16} />
          <span>{#if list.network}{t('connect.network')}
          {:else if desktopState.present && serving}{t('connect.local.above', { setting: t('network.title') })}
          {:else if desktopState.present}{t('connect.local.desktop', { setting: t('network.title') })} <a href={href('settings')}>{t('nav.settings')}</a>.
          {:else}{t('connect.local')} <a href={NETWORK_DOC} target="_blank" rel="noopener noreferrer">{t('connect.local.doc')}</a>{/if}</span>
        </p>
      </div>
    {/if}

    {#if here.length}
      <h2 class="section">{t('connect.agents')}</h2>
      <div class="stack">
        {#each here as c (c.id)}
          {@const b = badge(c)}
          {@const o = outcome[c.id]}
          <section class="card client" aria-labelledby="cl-{c.id}">
            <div class="head">
              <div class="title">
                <h3 id="cl-{c.id}">{c.name}</h3>
                <p class="muted small">{c.about}</p>
              </div>
              {#if canConnect}<span class="badge {b.cls}"><span class="dot {b.cls}"></span>{b.text}</span>{/if}
            </div>

            {#if canConnect && c.writable}
              {#if c.state === 'connected' && c.outdated}<p class="small muted">{t('connect.outdated')}</p>{/if}
              {#if c.state === 'changed'}<p class="small muted">{t('connect.changed.hint')}</p>{/if}

              <div class="row wrap actions">
                {#if c.state === 'off'}
                  <button type="button" class="primary" disabled={!!busy} onclick={() => act(c, 'connect')}><Icon name="plug" size={14} />{isBusy(c, 'connect') ? t('connect.connecting') : t('connect.connect')}</button>
                {:else}
                  {#if c.outdated}
                    <button type="button" class="primary" disabled={!!busy} onclick={() => act(c, 'update')}><Icon name="refresh" size={14} />{isBusy(c, 'update') ? t('connect.updating') : t('connect.update')}</button>
                  {/if}
                  <button type="button" disabled={!!busy} onclick={() => act(c, 'disconnect')}>{isBusy(c, 'disconnect') ? t('connect.disconnecting') : t('connect.disconnect')}</button>
                {/if}
              </div>

              {#if c.state !== 'off' && c.start && o?.kind !== 'on'}
                <!-- Connect never makes this engine the agent's default: this command is how it is used. -->
                {@render startLine(c)}
              {/if}
              {#if c.key_env}<p class="small note"><Icon name="key" size={14} />{t('connect.key.env', { env: c.key_env, name: c.name })}</p>{/if}
              {#if c.needs_key}<p class="small note warn"><Icon name="key" size={14} />{t('connect.key.needs', { name: c.name })}</p>{/if}

              {#if o?.kind === 'on'}
                <div class="banner ok result" role="status">
                  <p><Icon name="check" size={16} />{t('connect.done', { name: c.name })}</p>
                  {#if c.start}
                    {@render startLine(c)}
                  {/if}
                  {#each o.r.files.filter((f) => f.backup) as f (f.path)}<p class="small">{t('connect.backup', { file: f.backup ?? '' })}</p>{/each}
                  {#each o.r.skipped.filter((s) => s.why === 'key') as s (s.file + s.key)}<p class="small">{t('connect.key.skipped', { file: s.file })}</p>{/each}
                </div>
              {:else if o?.kind === 'off'}
                <div class="banner ok result" role="status">
                  <p><Icon name="check" size={16} />{t('connect.done.off', { name: c.name })}</p>
                  {#each o.r.kept as k (k.file + k.key)}<p class="small">{t('connect.kept', { key: k.key, file: k.file })}</p>{/each}
                </div>
              {/if}
              {#if failure[c.id]}<p class="banner error small" role="alert">{failure[c.id]}</p>{/if}

              <details>
                <summary class="small">{t('connect.what')}</summary>
                <p class="small muted">{t('connect.what.lead', { name: c.name })}</p>
                <ul class="files small">{#each c.files as f (f)}<li><Icon name="file" size={14} /><code>{f}</code></li>{/each}</ul>
              </details>
              <details>
                <summary class="small">{t('connect.manual')}</summary>
                {@render snippetBox(c)}
              </details>
            {:else}
              {@render snippetBox(c)}
              {#if c.key_env}<p class="small note"><Icon name="key" size={14} />{t('connect.key.remote', { env: c.key_env, name: c.name })}</p>{/if}
              {#if c.install}<a class="small" href={c.install} target="_blank" rel="noreferrer noopener">{t('connect.install', { name: c.name })} <Icon name="external" size={12} /></a>{/if}
            {/if}
          </section>
        {/each}
      </div>
    {/if}

    {#if missing.length}
      <h2 class="section">{t('connect.missing.title')}</h2>
      <p class="muted small sub">{t('connect.missing.lead')}</p>
      <ul class="card missing">
        {#each missing as c (c.id)}
          <li>
            <div class="title">
              <strong>{c.name}</strong>
              <span class="muted small">{c.about}</span>
            </div>
            <div class="row wrap actions">
              {#if c.install}<a class="button small" href={c.install} target="_blank" rel="noreferrer noopener"><Icon name="external" size={12} />{t('connect.install.short')}</a>{/if}
              <button type="button" class="small" disabled={!!busy} onclick={() => act(c, 'connect')}>{isBusy(c, 'connect') ? t('connect.connecting') : t('connect.connect')}</button>
            </div>
            {#if failure[c.id]}<p class="banner error small" role="alert">{failure[c.id]}</p>{/if}
          </li>
        {/each}
      </ul>
    {/if}

    {#if apps.length}
      <h2 class="section">{t('connect.apps')}</h2>
      <p class="muted small sub">{t('connect.apps.lead')}</p>
      <div class="grid">
        {#each apps as c (c.id)}
          <section class="card client" aria-labelledby="cl-{c.id}">
            <h3 id="cl-{c.id}">{c.name}</h3>
            {#if c.about}<p class="muted small">{c.about}</p>{/if}
            {@render snippetBox(c)}
          </section>
        {/each}
      </div>
    {/if}
  {/if}
</div>

<style>
  .server {
    display: flex;
    flex-direction: column;
    gap: var(--s2);
    margin-bottom: var(--s3);
  }
  .server h2 {
    margin: 0;
    font-size: 1.125rem;
  }
  .server p {
    margin: 0;
  }
  .url {
    display: flex;
    flex-wrap: wrap;
    align-items: center;
    gap: var(--s2);
  }
  .url code {
    font-size: 0.9375rem;
  }
  .apis {
    list-style: none;
    padding: 0;
    margin: 0;
    display: flex;
    flex-wrap: wrap;
    gap: var(--s2) var(--s4);
  }
  .net {
    margin-bottom: var(--s3);
  }
  .stack {
    display: flex;
    flex-direction: column;
    gap: var(--s3);
  }
  .grid {
    display: grid;
    grid-template-columns: repeat(auto-fill, minmax(min(100%, 22rem), 1fr));
    gap: var(--s3);
  }
  .card-skel {
    height: 7rem;
    border-radius: var(--radius);
  }
  .section {
    font-size: 1rem;
    margin: var(--s5) 0 var(--s3);
  }
  .sub {
    margin: calc(-1 * var(--s2)) 0 var(--s3);
  }
  .notice {
    align-items: flex-start;
    flex-wrap: nowrap;
  }
  .notice p {
    margin: var(--s1) 0 0;
    color: var(--text);
  }
  .facts {
    display: flex;
    flex-direction: column;
    gap: var(--s1);
    margin-bottom: var(--s2);
  }
  .facts p,
  .note,
  .result p {
    display: flex;
    gap: var(--s2);
    align-items: center;
    flex-wrap: wrap;
    margin: 0;
  }
  .facts p {
    color: var(--muted);
    flex-wrap: nowrap;
    align-items: flex-start;
  }
  /* The icon keeps its place beside the line however narrow the screen. */
  .facts p > :global(svg) {
    flex: none;
    margin-top: 0.15em;
  }
  .note.warn {
    color: var(--warn);
  }
  .missing {
    list-style: none;
    margin: 0;
    padding: 0;
  }
  .missing li {
    display: flex;
    flex-wrap: wrap;
    align-items: center;
    justify-content: space-between;
    gap: var(--s2) var(--s3);
    padding: var(--s3) var(--s4);
  }
  .missing li + li {
    border-top: var(--edge) solid var(--line);
  }
  .missing .title {
    display: flex;
    flex-direction: column;
  }
  .missing .banner {
    flex-basis: 100%;
    margin: 0;
  }
  .client {
    display: flex;
    flex-direction: column;
    gap: var(--s2);
    min-width: 0;
  }
  .head {
    display: flex;
    justify-content: space-between;
    align-items: flex-start;
    gap: var(--s3);
  }
  .title {
    min-width: 0;
  }
  .client h3 {
    margin: 0;
    font-size: 1rem;
  }
  .client p {
    margin: 0;
  }
  .actions {
    gap: var(--s2);
  }
  .result {
    flex-direction: column;
    align-items: stretch;
    gap: var(--s1);
    margin: 0;
  }
  .result .start {
    color: var(--text);
  }
  .start {
    display: flex;
    flex-wrap: wrap;
    align-items: center;
    gap: var(--s2);
    margin: var(--s2) 0 0;
  }
  .files {
    list-style: none;
    padding: 0;
    margin: var(--s2) 0 0;
    display: flex;
    flex-direction: column;
    gap: var(--s1);
  }
  .files li {
    display: flex;
    gap: var(--s2);
    align-items: center;
    min-width: 0;
  }
  details > :global(*:not(summary)) {
    margin-top: var(--s2);
  }
  .snippet {
    position: relative;
  }
  .snippet pre {
    margin: 0;
    padding-right: 5.5rem;
    font-size: 0.75rem;
    max-height: 14rem;
    white-space: pre-wrap;
    overflow-wrap: anywhere;
  }
  .copy {
    position: absolute;
    top: var(--s2);
    right: var(--s2);
  }
  .wrap {
    flex-wrap: wrap;
  }
  code {
    overflow-wrap: anywhere;
  }
</style>
