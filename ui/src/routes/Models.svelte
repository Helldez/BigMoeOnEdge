<script lang="ts">
  import { onMount } from 'svelte';
  import HuggingFace from '../components/models/HuggingFace.svelte';
  import ModelAdvisor from '../components/advisor/ModelAdvisor.svelte';
  import ModelFolders from '../components/models/ModelFolders.svelte';
  import UrlImport from '../components/models/UrlImport.svelte';
  import PlanProgress from '../components/plan/PlanProgress.svelte';
  import ProgressBar from '../components/ProgressBar.svelte';
  import StreamingBadge from '../components/StreamingBadge.svelte';
  import { api } from '../lib/api';
  import { formatBytes, resumeLabel } from '../lib/format';
  import { libraryRows, type LibraryRow, type RowState } from '../lib/library';
  import { router } from '../stores/router.svelte';
  import { href } from '../lib/route';
  import { roleLabel, splitByRole } from '../lib/roles';
  import type { CatalogEntry, ModelsResponse } from '../lib/types';
  import { server } from '../stores/server.svelte';

  let data = $state<ModelsResponse | null>(null);
  let error = $state('');
  let actionError = $state('');
  let pending = $state<Record<string, boolean>>({});
  // The row a delete waits on a second press for, by key.
  let confirming = $state('');
  // The entry the person just started: its row is scrolled to, now and again when it lands on disk.
  let focusId = $state('');

  let loadedPath = $derived(server.info?.model?.path ?? null);
  // Projectors and draft heads (by their headers) are no model to load: listed apart, after the models.
  let localGroups = $derived(splitByRole(data?.local ?? []));
  let rows = $derived(data ? libraryRows(data, localGroups.models, server.downloads, loadedPath) : []);
  let yours = $derived(rows.filter((r) => !r.suggested));
  let suggested = $derived(rows.filter((r) => r.suggested));
  // Nothing here and nothing coming: the screen is the three steps to a first model.
  let empty = $derived(!!data && yours.length === 0 && localGroups.companions.length === 0);
  let planning = $derived(server.info?.state === 'planning');
  let loading = $derived(server.info?.state === 'loading' || planning);

  async function refresh() {
    try {
      data = await api.models();
      error = '';
    } catch (e) {
      error = e instanceof Error ? e.message : String(e);
    }
  }

  onMount(refresh);

  // A download that ends (done, error or cancelled) changes the local list and the statuses.
  let seenFinished = server.downloadsFinished;
  $effect(() => {
    if (server.downloadsFinished !== seenFinished) {
      seenFinished = server.downloadsFinished;
      refresh();
    }
  });

  async function act(key: string, fn: () => Promise<unknown>) {
    pending = { ...pending, [key]: true };
    actionError = '';
    try {
      await fn();
    } catch (e) {
      actionError = e instanceof Error ? e.message : String(e);
    } finally {
      pending = { ...pending, [key]: false };
    }
  }

  function download(entry: CatalogEntry) {
    focusId = entry.id;
    act(`dl:${entry.id}`, async () => {
      await api.download(entry.id);
      await refresh();
    });
  }

  // A model added from a repository or a link is a catalog entry like the others, downloaded in
  // the same breath, and its row is where the person follows it. A download that does not start
  // throws back to the card that asked, which shows why where the person is looking.
  async function added(id: string) {
    focusId = id;
    await refresh();
    pending = { ...pending, [`dl:${id}`]: true };
    try {
      await api.download(id);
    } finally {
      pending = { ...pending, [`dl:${id}`]: false };
      await refresh();
    }
  }

  function deletePartial(entry: CatalogEntry) {
    act(`part:${entry.id}`, async () => {
      await api.deletePartial(entry.id);
      server.forgetDownload(entry.id);
      await refresh();
    });
  }

  function forget(entry: CatalogEntry) {
    act(`rm:${entry.id}`, async () => {
      await api.removeAdded(entry.id);
      await refresh();
    });
  }

  function deleteModel(row: LibraryRow) {
    const name = row.deleteName;
    if (!name) return;
    if (confirming !== row.key) {
      confirming = row.key;
      return;
    }
    confirming = '';
    act(`del:${row.key}`, async () => {
      await api.deleteModel(name);
      if (row.entry) server.forgetDownload(row.entry.id);
      await refresh();
    });
  }

  // A load started here ends in a conversation, as the first-run setup's does: the person loaded a
  // model to talk to it. Only while this screen is open, and not after a failed load.
  let goChatAfter = $state('');
  // Seen planning or loading since the click: an "empty" before that is the state the click found.
  let sawLoad = false;
  $effect(() => {
    if (!goChatAfter) return;
    const st = server.info?.state;
    if (st === 'planning' || st === 'loading') sawLoad = true;
    else if (st === 'ready' && sawLoad && server.info?.model?.path === goChatAfter) {
      goChatAfter = '';
      location.hash = href('chat');
    } else if (st === 'error' || (st === 'empty' && sawLoad)) goChatAfter = '';
  });

  function load(path: string) {
    sawLoad = false;
    goChatAfter = path;
    act(`load:${path}`, () => api.load(path));
  }

  // Scrolls a row into view when it is the one being followed (an action, so it runs again when the
  // row is replaced: a finished download moves from the catalog's row to the file's).
  function follow(node: HTMLElement, on: boolean) {
    const go = (v: boolean) => {
      if (v) node.scrollIntoView({ block: 'nearest', behavior: 'smooth' });
    };
    go(on);
    return { update: go };
  }

  const stateClass: Record<RowState, string> = {
    available: '',
    downloading: 'info',
    partial: 'warn',
    on_disk: 'ok',
    loaded: 'ok',
    incomplete: 'err',
  };
  import { t, tp } from '../lib/text';

  // "Already have models?": the folders section opened on adding one, from the first-model card or
  // a link (`#/models/add-folder`, the first-run setup's).
  let whereOpen = $state(false);
  let whereEl: HTMLDetailsElement | undefined = $state();
  let addNow = $state(0);
  function addFolder() {
    whereOpen = true;
    addNow++;
    queueMicrotask(() => whereEl?.scrollIntoView({ block: 'start', behavior: 'smooth' }));
  }
  // Once per arrival on the link, not again each time the list refreshes.
  let handled = false;
  $effect(() => {
    const wanted = router.target === 'add-folder' && !!data;
    if (wanted && !handled) addFolder();
    handled = wanted;
  });
</script>

<div class="page-col">
<div class="page-head">
  <h1>{t('nav.models')}</h1>
  <p>{t('models.lead')}</p>
</div>

{#if error}
  <p class="banner error" role="alert">{t('models.listFailed')} {error} <button type="button" onclick={refresh}>{t('action.retry')}</button></p>
{/if}
{#if actionError}
  <p class="banner error" role="alert">{actionError}</p>
{/if}
{#if server.info?.state === 'error'}
  <p class="banner error">{t('models.loadFailed')} {server.info.error}</p>
{/if}

{#if server.info?.model && !rows.some((r) => r.state === 'loaded')}
  <!-- A model opened from outside the listed folders has no row: the banner carries it. A listed
       one is said on its own row, not twice. -->
  <div class="banner info">
    <span>{t('models.loaded')} <strong>{server.info.model.name}</strong> ({server.info.model.arch}, {t('models.loadTime', { s: server.info.model.load_s.toFixed(1) })})</span>
    <StreamingBadge streaming={server.info.model.streaming} />
    <button type="button" onclick={() => act('unload', api.unload)} disabled={pending.unload}>{t('models.unload')}</button>
    <a class="button primary" href={href('chat')}>{t('models.goToChat')}</a>
  </div>
{:else if loading}
  {#if planning}<PlanProgress progress={server.planProgress} />{/if}
{/if}

{#snippet row(r: LibraryRow)}
  {@const e = r.entry}
  {@const m = r.local}
  {@const dl = e ? server.downloads[e.id] : undefined}
  {@const size = m ? m.bytes : (e?.bytes ?? 0)}
  <li class="row" class:loaded={r.state === 'loaded'} class:followed={!!e && e.id === focusId} use:follow={!!e && e.id === focusId}>
    <div class="what">
      <div class="title">
        <strong class="name">{r.title}</strong>
        {#if e?.quant}<span class="badge">{e.quant}</span>{/if}
        <span class="badge {stateClass[r.state]}">{t(`models.state.${r.state}`)}</span>
        {#if m}
          <!-- How it runs is the header's to say: nothing while shards are missing or it is unread. -->
          {#if m.complete && m.arch}
            {#if m.streamable}
              <span class="badge ok">{t('models.streamable')}</span>
            {:else}
              <span class="badge warn" title={t('models.notStreamable.title')}>{t('models.notStreamable')}</span>
            {/if}
          {/if}
          {#if m.projector}
            <span class="badge" title={t('models.vision.title', { file: m.projector })}>{t('models.vision')}</span>
          {/if}
        {/if}
        {#if e?.added}<span class="badge" title={t('models.added.title')}>{t('models.added')}</span>{/if}
      </div>
      <p class="muted meta">
        {formatBytes(size)}{#if m?.arch}, {m.arch}{/if}{#if m && m.shards > 1}, {t('models.shards', { n: m.shards })}{:else if e?.note}, {e.note}{/if}
        {#if m && m.name !== r.title}· <code>{m.name}</code>{:else if !m && e}· <code>{e.file}</code>{/if}
        {#if m?.folder}· {t('models.in')} <code>{m.folder}</code>{/if}
        {#if m && data && m.dir !== data.models_dir}· {t('models.in')} <code>{m.dir}</code>{/if}
      </p>
      {#if e?.blurb && !m}<p class="blurb">{e.blurb}</p>{/if}
      {#if r.state === 'downloading'}
        <ProgressBar received={dl?.received ?? e?.received ?? 0} total={dl?.total || e?.bytes || 0} label={t('models.progress', { name: r.title })} />
        {#if dl?.state === 'running' && dl.error}<p class="muted note">{dl.error}</p>{/if}
      {:else if r.state === 'partial' && e}
        <ProgressBar received={e.received ?? 0} total={e.bytes} label={t('models.partial', { name: r.title })} />
      {/if}
      {#if dl?.state === 'error'}
        <p class="err">{t('models.downloadFailed', { error: dl.error })}</p>
      {:else if dl?.state === 'cancelled' && r.state !== 'available'}
        <p class="muted note">{t('models.cancelled')}</p>
      {/if}
      {#if confirming === r.key && m}
        <p class="err" role="alert">
          {tp('models.confirmDelete', m.files.length, { size: formatBytes(m.bytes) })}
        </p>
      {/if}
    </div>
    <div class="actions">
      {#if r.state === 'loaded' && m}
        <button type="button" disabled={loading || pending[`load:${m.path}`]} onclick={() => load(m.path)}>{t('models.reload')}<span class="visually-hidden"> {r.title}</span></button>
        <button type="button" disabled={pending.unload} onclick={() => act('unload', api.unload)}>{t('models.unload')}</button>
        <a class="button primary" href={href('chat')}>{t('models.goToChat')}</a>
      {:else if r.state === 'on_disk' && m}
        <button type="button" disabled={loading || pending[`load:${m.path}`]} onclick={() => load(m.path)}>{t('models.load')}<span class="visually-hidden"> {r.title}</span></button>
      {:else if r.state === 'downloading' && e}
        <button type="button" class="danger" disabled={pending[`cancel:${e.id}`]} onclick={() => act(`cancel:${e.id}`, () => api.cancelDownload(e.id))}>
          {t('action.cancel')}<span class="visually-hidden"> {t('models.downloadOf', { name: r.title })}</span>
        </button>
      {:else if (r.state === 'partial' || r.state === 'available' || r.state === 'incomplete') && e}
        <button type="button" disabled={pending[`dl:${e.id}`]} onclick={() => download(e)}>
          {e.partial ? resumeLabel(e.received ?? 0, e.bytes) : t('hf.download')}<span class="visually-hidden"> {r.title}</span>
        </button>
        {#if e.partial}
          <button type="button" class="danger" disabled={pending[`part:${e.id}`]} onclick={() => deletePartial(e)} title={t('models.deletePartial.title')}>
            {t('models.deletePartial')}<span class="visually-hidden"> {t('models.downloadOf', { name: r.title })}</span>
          </button>
        {/if}
      {/if}
      {#if r.deleteName && r.state !== 'loaded' && r.state !== 'downloading'}
        <button type="button" class="danger" disabled={pending[`del:${r.key}`]} onclick={() => deleteModel(r)}>
          {confirming === r.key ? t('action.delete') : t('models.deleteAsk')}<span class="visually-hidden"> {t('models.fromDisk', { name: r.title })}</span>
        </button>
        {#if confirming === r.key}<button type="button" onclick={() => (confirming = '')}>{t('action.keep')}</button>{/if}
      {/if}
      {#if e?.added && r.state !== 'downloading'}
        <button type="button" disabled={pending[`rm:${e.id}`]} onclick={() => forget(e)} title={t('models.forget.title')}>
          {t('models.forget')}<span class="visually-hidden"> {r.title}</span>
        </button>
      {/if}
    </div>
  </li>
{/snippet}

{#snippet advAction(e: CatalogEntry)}
  {#if e.status === 'on_disk'}
    <span class="badge ok">{t('advisor.onDisk')}</span>
  {:else if e.status === 'downloading'}
    <span class="badge">{t('advisor.downloading')}</span>
  {:else}
    <button type="button" class="small" disabled={pending[`dl:${e.id}`]} onclick={() => download(e)}>
      {e.partial ? resumeLabel(e.received ?? 0, e.bytes) : t('advisor.download', { size: formatBytes(e.bytes) })}
    </button>
  {/if}
{/snippet}

{#if data}
  {#if data.catalog.length}
    <h2>{t('advisor.title')}</h2>
    <p class="muted advisor-lead">{t('advisor.lead')}</p>
    <ModelAdvisor entries={data.catalog} action={advAction} />
  {/if}
  {#if empty}
    <section class="card first">
      <h2>{t('models.first')}</h2>
      <p class="have">{t('models.have')} <button type="button" class="link" onclick={addFolder}>{t('models.have.add')}</button></p>
      <ol class="three">
        <li><strong>{t('models.first.find')}</strong>{t('models.first.find.how')}</li>
        <li><strong>{t('hf.check')}</strong>{t('models.first.check.how')}</li>
        <li><strong>{t('models.first.download')}</strong>{t('models.first.download.how')}</li>
      </ol>
      <HuggingFace onAdded={added} />
      {#if suggested.length}
        <h3>{t('models.fromSuggestion')}</h3>
        <div class="suggestions">
          {#each suggested as r (r.key)}
            {#if r.entry}
              {@const e = r.entry}
              <button type="button" disabled={pending[`dl:${e.id}`]} onclick={() => download(e)} title={e.blurb}>
                {t('models.downloadSuggestion', { name: e.quant ? `${e.title} (${e.quant})` : e.title, size: formatBytes(e.bytes) })}
              </button>
            {/if}
          {/each}
        </div>
        <!-- A suggestion whose download failed before a byte landed is still a suggestion: its
             failure is said here, beside the button that started it. -->
        {#each suggested as r (r.key)}
          {@const dl = r.entry ? server.downloads[r.entry.id] : undefined}
          {#if dl?.state === 'error'}
            <p class="err" role="alert">{t('models.suggestionFailed', { name: r.title })} {dl.error}</p>
          {/if}
        {/each}
      {/if}
      <details class="more">
        <summary>{t('models.orLink')}</summary>
        <UrlImport onAdded={added} />
      </details>
    </section>
  {:else}
    <!-- Finding a model is what a person comes here for once they have one: first, above the list. -->
    <h2>{t('models.another')}</h2>
    <HuggingFace onAdded={added} />

    <h2>{t('models.yours')}</h2>
    <ul class="rows" aria-label={t('models.yours')}>
      {#each yours as r (r.key)}{@render row(r)}{/each}
    </ul>
    {#if localGroups.companions.length}
      <details class="companions">
        <summary class="muted">{tp('models.companions', localGroups.companions.length)}</summary>
        <ul>
          {#each localGroups.companions as m (m.path)}
            {@const name = m.dir === data.models_dir ? (m.folder ? `${m.folder}/${m.name}` : m.name) : ''}
            <li>
              <span class="name">{m.name}</span>
              <span class="badge">{roleLabel(m.role ?? '')}</span>
              <span class="muted">{formatBytes(m.bytes)}{m.arch ? `, ${m.arch}` : ''}{m.folder ? `, ${t('models.in')} ${m.folder}` : ''}</span>
              {#if name}
                <button type="button" class="danger small" disabled={pending[`del:${m.path}`]} onclick={() => deleteModel({ key: m.path, title: m.name, local: m, entry: null, state: 'on_disk', suggested: false, deleteName: name })}>
                  {confirming === m.path ? t('action.delete') : t('models.deleteAsk')}<span class="visually-hidden"> {m.name}</span>
                </button>
                {#if confirming === m.path}<button type="button" class="small" onclick={() => (confirming = '')}>{t('action.keep')}</button>{/if}
              {/if}
            </li>
          {/each}
        </ul>
      </details>
    {/if}
    {#if suggested.length}
      <h3 class="suggested-title">{t('models.suggested')}</h3>
      <ul class="rows" aria-label={t('models.suggested.label')}>
        {#each suggested as r (r.key)}{@render row(r)}{/each}
      </ul>
    {/if}

    <details class="card more">
      <summary>{t('models.anyLink')}</summary>
      <UrlImport onAdded={added} />
    </details>
  {/if}

  <details class="where" bind:open={whereOpen} bind:this={whereEl}>
    <summary class="muted">{t('models.where')}</summary>
    <ModelFolders {data} onChanged={(next) => (data = next)} {addNow} />
  </details>
{:else if !error}
  <div class="skel" aria-hidden="true">{#each [0, 1, 2] as i (i)}<span class="skeleton"></span>{/each}</div>
{/if}

</div>

<style>
  .advisor-lead {
    margin: calc(-1 * var(--s2)) 0 var(--s3);
  }
  .name {
    overflow-wrap: anywhere;
  }
  .rows {
    list-style: none;
    padding: 0;
    margin: 0;
    display: flex;
    flex-direction: column;
    gap: 0.5rem;
  }
  .row {
    display: flex;
    flex-wrap: wrap;
    gap: var(--s2) var(--s4);
    align-items: center;
    padding: var(--s3) var(--s4);
    border: var(--edge) solid var(--line);
    border-radius: var(--radius);
    background: var(--surface);
  }
  .skel {
    display: flex;
    flex-direction: column;
    gap: var(--s2);
  }
  .skel .skeleton {
    height: 4.5rem;
    border-radius: var(--radius);
  }
  .row.loaded {
    border-color: var(--ok);
  }
  .row.followed {
    border-color: var(--accent);
  }
  .what {
    flex: 1 1 20rem;
    min-width: 0;
  }
  .title {
    display: flex;
    align-items: center;
    gap: 0.4rem;
    flex-wrap: wrap;
  }
  .meta,
  .blurb,
  .note,
  .err {
    margin: 0.3rem 0 0;
    font-size: 0.85rem;
    overflow-wrap: anywhere;
  }
  .err {
    color: var(--err);
  }
  .actions {
    display: flex;
    flex-wrap: wrap;
    gap: 0.5rem;
    align-items: center;
  }
  .companions {
    margin-top: 0.5rem;
  }
  .companions summary,
  .where summary,
  .more summary {
    cursor: pointer;
  }
  .companions ul {
    list-style: none;
    padding: 0;
    margin: 0.4rem 0 0;
    display: flex;
    flex-direction: column;
    gap: 0.25rem;
  }
  .companions li {
    display: flex;
    flex-wrap: wrap;
    gap: 0.4rem;
    align-items: center;
  }
  .small {
    font-size: 0.8rem;
    padding: 0.1rem 0.5rem;
  }
  .suggested-title {
    font-size: 0.95rem;
    margin: 1rem 0 0.5rem;
  }
  .have {
    margin: 0 0 var(--s3);
  }
  .first h2 {
    margin-top: 0;
  }
  .first h3 {
    font-size: 0.95rem;
    margin: 1rem 0 0.5rem;
  }
  .three {
    margin: 0 0 0.75rem;
    padding-left: 1.25rem;
  }
  .three li {
    margin: 0.2rem 0;
  }
  .suggestions {
    display: flex;
    flex-wrap: wrap;
    gap: 0.5rem;
  }
  .more {
    margin-top: 0.75rem;
  }
  .more :global(form) {
    margin-top: 0.5rem;
  }
  .where {
    margin-top: 1.5rem;
  }
</style>
