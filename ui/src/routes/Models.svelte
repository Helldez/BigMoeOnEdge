<script lang="ts">
  // The Models screen (docs/screens.md, "Models"): the person's own models (YourModels), any model
  // on Hugging Face or at a link, the runs made here (RecentRuns, each loadable again), what this
  // computer is offered (FoundModels), and where models are kept. The list is the library store's;
  // the actions on it are this screen's (LibraryActions).
  import { onMount } from 'svelte';
  import HuggingFace from '../components/models/HuggingFace.svelte';
  import AddFolder from '../components/models/AddFolder.svelte';
  import FoundModels from '../components/models/FoundModels.svelte';
  import ModelFolders from '../components/models/ModelFolders.svelte';
  import UrlImport from '../components/models/UrlImport.svelte';
  import YourModels from '../components/models/YourModels.svelte';
  import PlanProgress from '../components/plan/PlanProgress.svelte';
  import RecentRuns from '../components/machine/RecentRuns.svelte';
  import StreamingBadge from '../components/StreamingBadge.svelte';
  import { libraryRows } from '../lib/library';
  import { router } from '../stores/router.svelte';
  import { href } from '../lib/route';
  import { splitByRole } from '../lib/roles';
  import { advisor } from '../stores/advisor.svelte';
  import { server } from '../stores/server.svelte';
  import { LibraryActions, library } from '../stores/library.svelte';
  import { t } from '../lib/text';

  const actions = new LibraryActions();
  let data = $derived(library.data);
  let error = $derived(library.error);
  const refresh = () => library.refresh();
  const added = (id: string) => actions.added(id);

  let loadedPath = $derived(server.info?.model?.path ?? null);
  // Projectors and draft heads (by their headers) are no model to load: listed apart, after the models.
  let localGroups = $derived(splitByRole(data?.local ?? []));
  let rows = $derived(data ? libraryRows(data, localGroups.models, server.downloads, loadedPath) : []);
  let yours = $derived(rows.filter((r) => !r.suggested));
  // Nothing here and nothing coming: the screen is the three steps to a first model.
  // A model loaded from outside the folders (-m on the command line) is one: the first-model steps are not shown.
  let empty = $derived(!!data && yours.length === 0 && localGroups.companions.length === 0 && !server.info?.model);
  let planning = $derived(server.info?.state === 'planning');
  let loading = $derived(server.info?.state === 'loading' || planning);

  // The list, and what the server found at its sources, again whenever it looked anew.
  onMount(() => {
    const stop = library.follow();
    advisor.discover();
    const off = server.subscribe((ev) => {
      if (ev.event === 'discover') advisor.discover();
    });
    return () => {
      stop();
      off();
    };
  });

  // A load started here ends in a conversation, as the first-run setup's does: the person loaded a
  // model to talk to it. Only while this screen is open, and not after a failed load.
  // Seen planning or loading since the load began: an "empty" before that is the state it found.
  let sawLoad = false;
  let following = '';
  $effect(() => {
    const path = actions.loading;
    if (path !== following) {
      following = path;
      sawLoad = false;
    }
    if (!path) return;
    const st = server.info?.state;
    if (st === 'planning' || st === 'loading') sawLoad = true;
    else if (st === 'ready' && sawLoad && server.info?.model?.path === path) {
      actions.loading = '';
      location.hash = href('chat');
    } else if (st === 'error' || (st === 'empty' && sawLoad)) actions.loading = '';
  });

  // "Already have models?": a dialog where the person asked, from the page's head, the first-model
  // card, the folders below, or a link (`#/models/add-folder`, the first-run setup's).
  let folderOpen = $state(false);
  function addFolder() {
    folderOpen = true;
  }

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
{#if actions.error}
  <p class="banner error" role="alert">{actions.error}</p>
{/if}

{#if server.info?.model && !rows.some((r) => r.state === 'loaded')}
  <!-- A model opened from outside the listed folders has no row: the banner carries it. A listed
       one is said on its own row, not twice. -->
  <div class="banner info">
    <span>{t('models.loaded')} <strong>{server.info.model.name}</strong> ({server.info.model.arch}, {t('models.loadTime', { s: server.info.model.load_s.toFixed(1) })})</span>
    <StreamingBadge streaming={server.info.model.streaming} />
    <button type="button" onclick={() => actions.unload()} disabled={actions.pending.unload}>{t('models.unload')}</button>
    <a class="button primary" href={href('chat')}>{t('models.goToChat')}</a>
  </div>
{:else if loading}
  {#if planning}<PlanProgress progress={server.planProgress} />{/if}
{/if}

{#if data}
  {#if !empty}
    <YourModels {data} {yours} companions={localGroups.companions} {loading} {actions} />
    <!-- The runs made here, each loadable again as it ran: one tap, nothing measured again. -->
    <section class="block" aria-labelledby="runs-title">
      <h2 id="runs-title">{t('models.runs')}</h2>
      <RecentRuns />
    </section>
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
  <FoundModels {data} {rows} {loading} {actions} />
  {#if empty}
    <section class="block first">
      <h2>{t('models.first')}</h2>
      <p class="have">{data.folders?.hf_cache ? t('models.have.hfCache') : t('models.have')} <button type="button" class="link" onclick={addFolder}>{data.folders?.hf_cache ? t('addFolder.hfCache.add') : t('models.have.add')}</button></p>
      <ol class="three">
        <li><strong>{t('models.first.find')}</strong>{t('models.first.find.how')}</li>
        <li><strong>{t('hf.check')}</strong>{t('models.first.check.how')}</li>
        <li><strong>{t('models.first.download')}</strong>{t('models.first.download.how')}</li>
      </ol>
      <HuggingFace onAdded={added} />
      <details class="more">
        <summary>{t('models.orLink')}</summary>
        <UrlImport onAdded={added} />
      </details>
    </section>
  {/if}

  <details class="where">
    <summary class="muted">{t('models.where')}</summary>
    <ModelFolders {data} onChanged={(next) => (library.data = next)} onAdd={addFolder} />
  </details>
  <AddFolder bind:open={folderOpen} {data} onChanged={(next) => (library.data = next)} />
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
  /* The sections are this screen's and its parts' (YourModels, FoundModels): spaced the same. */
  .models-page :global(.block) {
    margin-top: var(--s6);
  }
  .models-page :global(.block:first-of-type) {
    margin-top: var(--s4);
  }
  .models-page :global(.block > h2) {
    margin: 0 0 var(--s1);
    font-size: var(--fs-xl);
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
  .where summary,
  .more summary {
    cursor: pointer;
  }
  .have {
    margin: 0 0 var(--s3);
  }
  .three {
    margin: 0 0 var(--s4);
    padding-left: var(--s5);
  }
  .three li {
    margin: var(--s1) 0;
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
</style>
