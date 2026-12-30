<script lang="ts">
  // The Models screen's own models: a row a file on this computer (lib/library), each in one state
  // with its actions, folded to the ones in use lately when the list is long, and the companions
  // (projectors, LoRA adapters, draft heads) apart, after the models.
  import ProgressBar from '../ProgressBar.svelte';
  import { formatBytes, resumeLabel } from '../../lib/format';
  import { companionRow, foldedRows, type LibraryRow, type RowState } from '../../lib/library';
  import { href } from '../../lib/route';
  import { goesWith, roleLabel } from '../../lib/roles';
  import type { LocalModel, ModelsResponse } from '../../lib/types';
  import type { LibraryActions } from '../../stores/library.svelte';
  import { server } from '../../stores/server.svelte';
  import { t, tp } from '../../lib/text';

  let {
    data,
    yours,
    companions,
    loading,
    actions,
  }: {
    data: ModelsResponse;
    /** The person's own rows, the models (the companions apart). */
    yours: LibraryRow[];
    companions: LocalModel[];
    /** A model loads now: no other load starts. */
    loading: boolean;
    actions: LibraryActions;
  } = $props();

  let pending = $derived(actions.pending);
  let confirming = $derived(actions.confirming);
  let focusId = $derived(actions.focusId);
  // A long list folds to the ones in use lately (foldedRows): opened on asking, and kept as the
  // person left it while the page is open.
  let showAll = $state(false);
  let folded = $derived(foldedRows(yours, data.recent ?? []));
  let shownYours = $derived(showAll || !folded ? yours : folded);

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
</script>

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
          {#if r.state === 'loaded' && server.info?.model?.lora}
            <span class="badge" title={t('models.lora.title', { file: server.info.model.lora })}>{t('models.lora')}</span>
          {/if}
        {/if}
        {#if e?.added}<span class="badge" title={t('models.added.title')}>{t('models.added')}</span>{/if}
      </div>
      <p class="muted meta">
        {formatBytes(size)}{#if m?.arch}, {m.arch}{/if}{#if m && m.shards > 1}, {t('models.shards', { n: m.shards })}{:else if e?.note}, {e.note}{/if}{#if m && m.name !== r.title}, <code>{m.name}</code>{:else if !m && e}, <code>{e.file}</code>{/if}{#if m?.repo}, {t('models.inHfCache')} <code>{m.repo}</code>{:else}{#if m?.folder}, {t('models.in')} <code>{m.folder}</code>{/if}{#if m && m.dir !== data.models_dir}, {t('models.in')} <code>{m.dir}</code>{/if}{/if}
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
        <button type="button" disabled={loading || pending[`load:${m.path}`]} onclick={() => actions.load(m.path)}>{t('models.reload')}<span class="visually-hidden"> {r.title}</span></button>
        <button type="button" disabled={pending.unload} onclick={() => actions.unload()}>{t('models.unload')}</button>
        <a class="button primary" href={href('chat')}>{t('models.goToChat')}</a>
      {:else if r.state === 'on_disk' && m}
        <button type="button" disabled={loading || pending[`load:${m.path}`]} onclick={() => actions.load(m.path)}>{t('models.load')}<span class="visually-hidden"> {r.title}</span></button>
      {:else if r.state === 'downloading' && e}
        <button type="button" class="danger" disabled={pending[`cancel:${e.id}`]} onclick={() => actions.cancelDownload(e.id)}>
          {t('action.cancel')}<span class="visually-hidden"> {t('models.downloadOf', { name: r.title })}</span>
        </button>
      {:else if (r.state === 'partial' || r.state === 'available' || r.state === 'incomplete') && e}
        <button type="button" disabled={pending[`dl:${e.id}`]} onclick={() => actions.download(e)}>
          {e.partial ? resumeLabel(e.received ?? 0, e.bytes) : t('hf.download')}<span class="visually-hidden"> {r.title}</span>
        </button>
        {#if e.partial}
          <button type="button" class="danger" disabled={pending[`part:${e.id}`]} onclick={() => actions.deletePartial(e)} title={t('models.deletePartial.title')}>
            {t('models.deletePartial')}<span class="visually-hidden"> {t('models.downloadOf', { name: r.title })}</span>
          </button>
        {/if}
      {/if}
      {#if r.deleteName && r.state !== 'loaded' && r.state !== 'downloading'}
        <button type="button" class="danger" disabled={pending[`del:${r.key}`]} onclick={() => actions.deleteModel(r)}>
          {confirming === r.key ? t('action.delete') : t('models.deleteAsk')}<span class="visually-hidden"> {t('models.fromDisk', { name: r.title })}</span>
        </button>
        {#if confirming === r.key}<button type="button" onclick={() => (actions.confirming = '')}>{t('action.keep')}</button>{/if}
      {/if}
      {#if e?.added && r.state !== 'downloading'}
        <button type="button" disabled={pending[`rm:${e.id}`]} onclick={() => actions.forget(e)} title={t('models.forget.title')}>
          {t('models.forget')}<span class="visually-hidden"> {r.title}</span>
        </button>
      {/if}
    </div>
  </li>
{/snippet}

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
  {#if companions.length}
    <details class="companions">
      <summary class="muted">{tp('models.companions', companions.length)}</summary>
      <ul>
        {#each companions as m (m.path)}
          {@const cr = companionRow(m, data)}
          <li>
            <div class="what">
              <div class="file">
                <span class="name">{m.name}</span>
                <span class="badge">{roleLabel(m.role ?? '')}</span>
                {#if m.setting?.chosen}<span class="badge ok">{t('models.adapter.used')}</span>{/if}
              </div>
              <p class="muted meta">{[formatBytes(m.bytes), goesWith(m.goes_with, m.fits), m.repo ? `${t('models.inHfCache')} ${m.repo}` : m.folder ? `${t('models.in')} ${m.folder}` : ''].filter(Boolean).join(', ')}</p>
              {#if m.setting && (m.setting.chosen || m.goes_with?.length)}<p class="muted note">{t('models.adapter.help')}</p>{/if}
            </div>
            <div class="actions">
              {#if m.setting && (m.setting.chosen || m.goes_with?.length)}
                <button type="button" class="small" disabled={pending[`use:${m.path}`]} onclick={() => actions.toggleCompanion(m)}>
                  {m.setting.chosen ? t('models.adapter.stop') : t('models.adapter.use')}<span class="visually-hidden"> {m.name}</span>
                </button>
              {/if}
              {#if cr.deleteName}
                <button type="button" class="danger small" disabled={pending[`del:${m.path}`]} onclick={() => actions.deleteModel(cr)}>
                  {confirming === m.path ? t('action.delete') : t('models.deleteAsk')}<span class="visually-hidden"> {m.name}</span>
                </button>
                {#if confirming === m.path}<button type="button" class="small" onclick={() => (actions.confirming = '')}>{t('action.keep')}</button>{/if}
              {/if}
            </div>
          </li>
        {/each}
      </ul>
    </details>
  {/if}
</section>

<style>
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
    font-size: var(--fs-sm);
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
  .companions summary {
    cursor: pointer;
  }
  .companions ul {
    list-style: none;
    padding: 0;
    margin: var(--s2) 0 0;
    display: flex;
    flex-direction: column;
    gap: var(--s3);
  }
  .companions li,
  .file {
    display: flex;
    flex-wrap: wrap;
    gap: var(--s2);
    align-items: center;
  }
  .fold {
    margin-top: var(--s2);
  }
  .sub {
    margin-left: var(--s2);
    font-weight: 400;
    font-size: var(--fs-md);
  }
</style>
