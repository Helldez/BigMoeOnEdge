<script lang="ts">
  // Connect apps (docs/agent.md, "Connecting other apps"): every coding agent or app the server can
  // serve, with the exact settings for this server. For a client whose settings live in a file the
  // server can write them, keeping a backup of the file it replaces.
  import { onMount } from 'svelte';
  import { copyText } from '../lib/clipboard';
  import Icon from '../components/Icon.svelte';
  import Network from '../components/settings/Network.svelte';
  import { desktopState } from '../stores/desktop.svelte';
  import { ApiError } from '../lib/api';
  import type { ConnectClient, ConnectWritten, Serving } from '../lib/agent';
  import { agentApi } from '../lib/agentApi';
  import { t } from '../lib/text';

  let clients = $state<ConnectClient[] | null>(null);
  let error = $state('');
  let copied = $state('');
  let writing = $state('');
  let written = $state<Record<string, ConnectWritten>>({});
  let writeError = $state<Record<string, string>>({});
  let confirm = $state('');
  // What this server serves, said first: the engine is a server any app may use, not only this window.
  let serving = $state<Serving | null>(null);

  async function load() {
    try {
      clients = await agentApi.connect();
      error = '';
    } catch (e) {
      error = e instanceof ApiError && e.status === 404 ? t('connect.unavailable') : e instanceof Error ? e.message : String(e);
    }
  }
  onMount(() => {
    load();
    agentApi.serving().then((s) => (serving = s), () => {});
  });

  async function copyUrl(url: string) {
    try {
      await copyText(url);
      copied = url;
      setTimeout(() => (copied = copied === url ? '' : copied), 1500);
    } catch {
      // The address stays selectable on the page.
    }
  }

  async function copy(c: ConnectClient) {
    try {
      await copyText(c.snippet);
      copied = c.id;
      setTimeout(() => (copied = copied === c.id ? '' : copied), 1500);
    } catch {
      copied = '';
    }
  }

  async function write(c: ConnectClient) {
    if (confirm !== c.id) {
      confirm = c.id;
      return;
    }
    confirm = '';
    writing = c.id;
    writeError = { ...writeError, [c.id]: '' };
    try {
      written = { ...written, [c.id]: await agentApi.writeConnect(c.id) };
    } catch (e) {
      const msg = e instanceof ApiError && e.code === 'local_only' ? t('error.localOnly') : e instanceof Error ? e.message : String(e);
      writeError = { ...writeError, [c.id]: msg };
    } finally {
      writing = '';
    }
  }
</script>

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
        <button type="button" class="small" onclick={() => copyUrl(serving!.base_url)}><Icon name={copied === serving.base_url ? 'check' : 'copy'} size={14} />{copied === serving.base_url ? t('action.copied') : t('action.copy')}</button>
      </div>
      <ul class="apis" aria-label={t('serving.speaks')}>
        {#each serving.apis as a (a.id)}<li><span class="badge">{a.label}</span> <code class="small">{a.path}</code></li>{/each}
      </ul>
      <p class="small">
        {serving.model ? t('serving.model', { model: serving.model }) : t('serving.noModel')}
        {serving.key_required ? t('serving.key') : ''}
      </p>
    </section>
    {#if desktopState.present}
      <div class="net"><Network /></div>
    {/if}
    <h2 class="apps-title">{t('serving.apps')}</h2>
  {/if}

  {#if error}<p class="banner error" role="alert">{error} <button type="button" class="small" onclick={load}>{t('action.retry')}</button></p>{/if}

  {#if clients === null && !error}
    <div class="grid">{#each [0, 1, 2, 3] as i (i)}<span class="skeleton card-skel"></span>{/each}</div>
  {:else if clients && clients.length === 0}
    <div class="empty-state card"><Icon name="plug" size={28} /><h2>{t('connect.none')}</h2></div>
  {:else if clients}
    <div class="grid">
      {#each clients as c (c.id)}
        <section class="card client" aria-labelledby="cl-{c.id}">
          <h2 id="cl-{c.id}">{c.name}</h2>
          <p class="muted small">{c.how}</p>
          {#if c.file}<p class="small">{t('connect.file')} <code>{c.file}</code></p>{/if}
          <div class="snippet">
            <pre>{c.snippet}</pre>
            <button type="button" class="small copy" onclick={() => copy(c)}><Icon name={copied === c.id ? 'check' : 'copy'} size={14} />{copied === c.id ? t('action.copied') : t('action.copy')}</button>
          </div>
          {#if c.writable}
            <div class="row wrap">
              {#if confirm === c.id}
                <span class="small">{t('connect.write.confirm', { file: c.file ?? '' })}</span>
                <button type="button" class="primary small" onclick={() => write(c)}>{t('connect.write')}</button>
                <button type="button" class="small" onclick={() => (confirm = '')}>{t('action.cancel')}</button>
              {:else}
                <button type="button" class="primary" disabled={writing === c.id} onclick={() => write(c)}>{t('connect.write')}</button>
              {/if}
            </div>
          {/if}
          {#if written[c.id]}
            <p class="banner ok small" role="status">
              {t('connect.written', { file: written[c.id].file })}
              {#if written[c.id].backup}<br />{t('connect.backup', { file: written[c.id].backup ?? '' })}{/if}
            </p>
          {/if}
          {#if writeError[c.id]}<p class="banner error small" role="alert">{writeError[c.id]}</p>{/if}
        </section>
      {/each}
    </div>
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
  .apps-title {
    font-size: 1rem;
    margin: var(--s5) 0 var(--s3);
  }
  .grid {
    display: grid;
    grid-template-columns: repeat(auto-fill, minmax(min(100%, 22rem), 1fr));
    gap: var(--s3);
  }
  .card-skel {
    height: 12rem;
    border-radius: var(--radius);
  }
  .client {
    display: flex;
    flex-direction: column;
    gap: var(--s2);
    min-width: 0;
  }
  .client h2 {
    margin: 0;
    font-size: 1rem;
  }
  .client p {
    margin: 0;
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
  .banner {
    margin: 0;
    display: block;
  }
</style>
