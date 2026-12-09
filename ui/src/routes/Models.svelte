<script lang="ts">
  import { onMount } from 'svelte';
  import HuggingFace from '../components/models/HuggingFace.svelte';
  import ModelAdvisor from '../components/advisor/ModelAdvisor.svelte';
  import AddFolder from '../components/models/AddFolder.svelte';
  import ModelFolders from '../components/models/ModelFolders.svelte';
  import UrlImport from '../components/models/UrlImport.svelte';
  import PlanProgress from '../components/plan/PlanProgress.svelte';
  import ProgressBar from '../components/ProgressBar.svelte';
  import StreamingBadge from '../components/StreamingBadge.svelte';
  import { api, isStopped } from '../lib/api';
  import { formatBytes, resumeLabel } from '../lib/format';
  import { deleteTarget, foldedRows, libraryRows, type LibraryRow, type RowState } from '../lib/library';
  import { router } from '../stores/router.svelte';
  import { href } from '../lib/route';
  import { roleLabel, splitByRole } from '../lib/roles';
  import type { CatalogEntry, DiscoveredModel, ModelsResponse } from '../lib/types';
  import { advisor } from '../stores/advisor.svelte';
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
  // A long list of the person's own models folds to the ones in use lately (foldedRows): opened
  // on asking, and kept as the person left it while the page is open.
  let showAll = $state(false);
  let folded = $derived(foldedRows(yours, data?.recent ?? []));
  let shownYours = $derived(showAll || !folded ? yours : folded);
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

  // The catalog and, after it, what the server found at its sources (GET /api/discover): nobody
  // edits a list for a new model to be offered. A found model is a row like the catalog's, with the
  // same check; Get adds it at the commit it was found at, then downloads it.
  onMount(() => {
    refresh();
    advisor.discover();
    return server.subscribe((ev) => {
      if (ev.event === 'discover') advisor.discover();
    });
  });
  let found = $derived(
    new Map(
      (advisor.discovered?.models ?? [])
        .filter((m) => !data?.catalog.some((c) => c.id === m.id || (m.variants ?? []).some((v) => v.id === c.id)))
        .map((m) => [m.id, m]),
    ),
  );
  let offered = $derived<CatalogEntry[]>([
    ...(data?.catalog ?? []),
    ...[...found.values()].map(
      (m): CatalogEntry => ({ id: m.id, title: m.title, quant: m.quant, file: m.name, bytes: m.bytes, blurb: m.blurb, status: 'available', note: t('advisor.foundAt', { publisher: m.publisher }) }),
    ),
  ]);

  // A found family is added as the variant its check picked for this machine; before the check
  // answers, the variant shown.
  function getFound(m: DiscoveredModel) {
    focusId = m.id;
    const c = advisor.checks[m.id];
    const name = c?.state === 'done' && c.check.picked ? c.check.picked.name : m.name;
    act(`dl:${m.id}`, async () => {
      const a = await api.discoverAdd({ ...m, name });
      await added(a.id);
    });
  }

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
      // A load the person stopped is said by the status bar, not as this action's error.
      if (!isStopped(e)) actionError = e instanceof Error ? e.message : String(e);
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
      await api.deleteModel(name, row.deleteDir);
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

  // "Already have models?": a dialog where the person asked, from the page's head, the first-model
  // card, the folders below, or a link (`#/models/add-folder`, the first-run setup's).
  let folderOpen = $state(false);
  function addFolder() {
    folderOpen = true;
  }
  // The catalog row the panel beside the table speaks of: the one picked, else the loaded one.
  let pickedId = $state('');
  let rowByEntry = $derived(new Map(rows.filter((r) => r.entry).map((r) => [r.entry!.id, r])));
  let loadedEntry = $derived(rows.find((r) => r.state === 'loaded' && r.entry)?.entry?.id ?? '');

  // Once per arrival on the link, not again each time the list refreshes.
  let handled = false;
  $effect(() => {
    const wanted = router.target === 'add-folder' && !!data;
    if (wanted && !handled) addFolder();
    handled = wanted;
  });
</script>

<div class="page-col models-page">
<div class="page-head">
  <h1>{t('nav.models')}</h1>
  <div class="head-actions">
    <button type="button" onclick={addFolder}>{t('models.addFolder')}</button>
  </div>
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
        <span class="name">{r.title}</span>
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
        {formatBytes(size)}{#if m?.arch}, {m.arch}{/if}{#if m && m.shards > 1}, {t('models.shards', { n: m.shards })}{:else if e?.note}, {e.note}{/if}{#if m && m.name !== r.title}, <code>{m.name}</code>{:else if !m && e}, <code>{e.file}</code>{/if}{#if m?.folder}, {t('models.in')} <code>{m.folder}</code>{/if}{#if m && data && m.dir !== data.models_dir}, {t('models.in')} <code>{m.dir}</code>{/if}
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
  <!-- The row's one action, by the state the library gives it: what the list below offers in full. -->
  {@const r = rowByEntry.get(e.id)}
  {@const st = r?.state ?? (e.status === 'on_disk' ? 'on_disk' : e.status === 'downloading' ? 'downloading' : 'available')}
  {#if st === 'loaded'}
    <span class="muted state-word">{t('advisor.loaded')}</span>
  {:else if st === 'on_disk' && r?.local}
    {@const path = r.local.path}
    <button type="button" class="small" disabled={loading || pending[`load:${path}`]} onclick={() => load(path)}>{t('models.load')}<span class="visually-hidden"> {e.title}</span></button>
  {:else if st === 'on_disk'}
    <span class="muted state-word">{t('advisor.onDisk')}</span>
  {:else if st === 'downloading'}
    {@const dl = server.downloads[e.id]}
    {@const got = dl?.received ?? e.received ?? 0}
    {@const of = dl?.total || e.bytes}
    <span class="muted state-word figure">{of > 0 ? `${Math.floor((100 * got) / of)}%` : t('advisor.downloading')}</span>
  {:else if found.has(e.id)}
    {@const m = found.get(e.id)!}
    {@const fc = advisor.checks[e.id]}
    {@const size = fc?.state === 'done' && fc.check.picked ? fc.check.picked.bytes : e.bytes}
    <button type="button" class="small" disabled={pending[`dl:${e.id}`]} onclick={() => getFound(m)} title={t('advisor.download', { size: formatBytes(size) })}>
      {t('advisor.get')}<span class="visually-hidden"> {fc?.state === 'done' && fc.check.picked ? fc.check.picked.name : e.title}, {formatBytes(size)}</span>
    </button>
  {:else}
    <button type="button" class="small" disabled={pending[`dl:${e.id}`]} onclick={() => download(e)} title={e.partial ? resumeLabel(e.received ?? 0, e.bytes) : t('advisor.download', { size: formatBytes(e.bytes) })}>
      {e.partial ? t('advisor.resume') : t('advisor.get')}<span class="visually-hidden"> {e.title}, {formatBytes(e.bytes)}</span>
    </button>
  {/if}
{/snippet}

{#if data}
  {#if !empty}
    <!-- The files on this computer. -->
    <section class="block" aria-labelledby="yours-title">
    <h2 id="yours-title">{t('models.yours')}{#if folded && !showAll}<span class="muted sub">{t('models.yours.recent')}</span>{/if}</h2>
    <ul class="rows" aria-label={t('models.yours')}>
      {#each shownYours as r (r.key)}{@render row(r)}{/each}
    </ul>
    {#if folded}
      <button type="button" class="link fold" aria-expanded={showAll} onclick={() => (showAll = !showAll)}>
        {showAll ? t('models.yours.fewer') : tp('models.yours.all', yours.length)}
      </button>
    {/if}
    {#if localGroups.companions.length}
      <details class="companions">
        <summary class="muted">{tp('models.companions', localGroups.companions.length)}</summary>
        <ul>
          {#each localGroups.companions as m (m.path)}
            {@const del = deleteTarget(m, data)}
            <li>
              <span class="name">{m.name}</span>
              <span class="badge">{roleLabel(m.role ?? '')}</span>
              <span class="muted">{formatBytes(m.bytes)}{m.arch ? `, ${m.arch}` : ''}{m.folder ? `, ${t('models.in')} ${m.folder}` : ''}</span>
              {#if del}
                <button type="button" class="danger small" disabled={pending[`del:${m.path}`]} onclick={() => deleteModel({ key: m.path, title: m.name, local: m, entry: null, state: 'on_disk', suggested: false, deleteName: del.name, deleteDir: del.dir })}>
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
    </section>
  {/if}
  {#if !empty}
    <!-- Any model on the site, first on the page: the list below is what this computer is offered,
         never all there is. -->
    <section class="block search" aria-labelledby="another-title">
      <h2 id="another-title">{t('models.another')}</h2>
      <HuggingFace onAdded={added} />
      <details class="more">
        <summary>{t('models.anyLink')}</summary>
        <UrlImport onAdded={added} />
      </details>
    </section>
  {/if}
  {#if offered.length}
    <section class="block" aria-labelledby="advisor-title">
      <h2 id="advisor-title">{t('advisor.title')}</h2>
      <p class="muted lead">{t('advisor.lead')}</p>
      <ModelAdvisor entries={offered} selected={pickedId || loadedEntry} onPick={(id) => (pickedId = id)} action={advAction} dominated="hide" />
    </section>
  {/if}
  {#if empty}
    <section class="block first">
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
  {/if}

  <details class="where">
    <summary class="muted">{t('models.where')}</summary>
    <ModelFolders {data} onChanged={(next) => (data = next)} onAdd={addFolder} />
  </details>
  <AddFolder bind:open={folderOpen} {data} onChanged={(next) => (data = next)} />
{:else if !error}
  <div class="skel" aria-hidden="true">{#each [0, 1, 2] as i (i)}<span class="skeleton"></span>{/each}</div>
{/if}

</div>

<style>
  /* The table and the panel beside it want more width than a page of reading. */
  .models-page {
    max-width: 76rem;
  }
  .page-head h1 {
    flex: 1 0 auto;
  }
  .head-actions {
    display: flex;
    gap: var(--s2);
    flex-wrap: wrap;
  }
  .block {
    margin-top: var(--s6);
  }
  .block:first-of-type {
    margin-top: var(--s4);
  }
  .block > h2 {
    margin: 0 0 var(--s1);
    font-size: 1.125rem;
  }
  .lead {
    margin: 0 0 var(--s4);
    max-width: 44rem;
  }
  .state-word {
    font-size: 0.8125rem;
  }
  .name {
    overflow-wrap: anywhere;
  }
  /* Your models: one sheet, a row each, hairlines between: a list, not a stack of cards. */
  .rows {
    list-style: none;
    padding: 0;
    margin: var(--s3) 0 0;
    display: flex;
    flex-direction: column;
    background: var(--surface);
    border: var(--edge) solid var(--line);
    border-radius: var(--radius);
    overflow: hidden;
  }
  .row {
    display: flex;
    flex-wrap: wrap;
    gap: var(--s2) var(--s4);
    align-items: center;
    padding: var(--s3) var(--s4);
    border-bottom: var(--edge) solid var(--line);
  }
  .row:last-child {
    border-bottom: 0;
  }
  .row.loaded,
  .row.followed {
    background: var(--accent-tint);
  }
  .skel {
    display: flex;
    flex-direction: column;
    gap: var(--s2);
  }
  .skel .skeleton {
    height: 3.5rem;
    border-radius: var(--radius-sm);
  }
  .what {
    flex: 1 1 20rem;
    min-width: 0;
  }
  /* A row's head is set one way: the file's name in one weight, its badges at their own. */
  .title {
    display: flex;
    align-items: center;
    gap: var(--s2);
    flex-wrap: wrap;
    font-weight: 650;
  }
  .meta,
  .blurb,
  .note,
  .err {
    margin: var(--s1) 0 0;
    font-size: 0.8125rem;
    overflow-wrap: anywhere;
  }
  .err {
    color: var(--err);
  }
  .actions {
    display: flex;
    flex-wrap: wrap;
    gap: var(--s2);
    align-items: center;
  }
  .companions {
    margin-top: var(--s3);
  }
  .companions summary,
  .where summary,
  .more summary {
    cursor: pointer;
  }
  .companions ul {
    list-style: none;
    padding: 0;
    margin: var(--s2) 0 0;
    display: flex;
    flex-direction: column;
    gap: var(--s1);
  }
  .companions li {
    display: flex;
    flex-wrap: wrap;
    gap: var(--s2);
    align-items: center;
  }
  .small {
    min-height: 2rem;
    padding: 0 var(--s2);
    font-size: 0.8125rem;
  }
  .suggested-title {
    font-size: 0.9375rem;
    margin: var(--s5) 0 0;
  }
  .have {
    margin: 0 0 var(--s3);
  }
  .first h3 {
    font-size: 0.9375rem;
    margin: var(--s4) 0 var(--s2);
  }
  .three {
    margin: 0 0 var(--s4);
    padding-left: var(--s5);
  }
  .three li {
    margin: var(--s1) 0;
  }
  .suggestions {
    display: flex;
    flex-wrap: wrap;
    gap: var(--s2);
  }
  .more {
    margin-top: var(--s3);
  }
  .more :global(form) {
    margin-top: var(--s2);
  }
  .where {
    margin-top: var(--s6);
  }
  .fold {
    margin-top: var(--s2);
  }
  .sub {
    margin-left: var(--s2);
    font-weight: 400;
    font-size: 0.875rem;
  }
</style>
