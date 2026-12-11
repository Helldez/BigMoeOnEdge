<script lang="ts">
  // The first run's model step: the catalog's models as the Models screen's table shows them, the
  // suggested one picked, and the server's check of the pick (the header against this machine) in
  // its words and its tone, before anything is downloaded.
  import Icon from '../Icon.svelte';
  import ModelAdvisor from '../advisor/ModelAdvisor.svelte';
  import { formatBytes, resumeLabel } from '../../lib/format';
  import { checkSentence, checkTone, mayDownload } from '../../lib/modelCheck';
  import { href, keyHref } from '../../lib/route';
  import type { CatalogEntry, DownloadEvent } from '../../lib/types';
  import { advisor } from '../../stores/advisor.svelte';
  import { t } from '../../lib/text';

  let {
    chosen,
    choices,
    busy,
    dl,
    onpick,
    ondownload,
    onback,
  }: {
    chosen: CatalogEntry;
    choices: CatalogEntry[];
    busy: boolean;
    /** The server's progress for the pick's download, once it has sent one. */
    dl: DownloadEvent | undefined;
    onpick: (id: string) => void;
    ondownload: () => void;
    onback: () => void;
  } = $props();

  let check = $derived(advisor.checks[chosen.id]);
</script>

<h1 class="title">{t('setup.pick.title')}</h1>
<!-- Said before the list, with the two ways around it as buttons: the list is a suggestion,
     and a person with a gguf of their own must not have to find a link under the sheet. -->
<p class="note">{t('setup.pick.any')}</p>
<div class="actions">
  <a class="button" href={keyHref('models', 'add-folder')}><Icon name="folder" size={16} />{t('setup.other.have')}</a>
  <a class="button" href={href('models')}><Icon name="search" size={16} />{t('setup.other.find')}</a>
</div>
<h2 class="sub-title">{t('setup.pick.suggested')}</h2>
{#if choices.length}
  <ModelAdvisor entries={choices} selected={chosen.id} onPick={onpick} compact />
{:else}
  <div class="single">
    <strong>{chosen.title}</strong>
    <span class="muted small">{formatBytes(chosen.bytes)}</span>
  </div>
{/if}
<!-- The server's answer for the pick, in its words and its tone. -->
<div class="check" aria-live="polite">
  {#if !check || check.state === 'pending'}
    <p class="muted"><span class="spinner" aria-hidden="true"></span>{t('setup.check.pending', { name: chosen.title })}</p>
  {:else if check.state === 'failed'}
    <p class="verdict">{t('setup.check.failed', { name: chosen.title })}</p>
    <p class="muted small">{check.why}</p>
  {:else}
    {@const v = check.check.verdict}
    <p class="verdict {checkTone(check)}">{chosen.title}: {checkSentence(check.check)}</p>
    <p class="small" class:muted={v.downloadable} class:bad={!v.downloadable}>{v.disk}</p>
    <details>
      <summary class="small">{t('setup.check.how')}</summary>
      {#if v.headline}<p class="small">{v.headline}</p>{/if}
      <p class="muted small">{v.memory}</p>
    </details>
  {/if}
</div>
<div class="actions">
  <button type="button" class="primary" disabled={busy || !mayDownload(check)} onclick={ondownload}>
    <Icon name="download" size={16} />{chosen.partial ? resumeLabel(chosen.received ?? 0, chosen.bytes) : t('setup.download.size', { size: formatBytes(chosen.bytes) })}
  </button>
  <button type="button" onclick={onback}>{t('setup.back')}</button>
  <span class="muted small">{t('setup.download.help')}</span>
</div>
{#if dl?.state === 'error'}<p class="banner error" role="alert">{t('setup.downloadFailed')} {dl.error}</p>{/if}

<style>
  .note {
    margin: 0;
    max-width: 44rem;
  }
  .sub-title {
    margin: var(--s2) 0 0;
    font-size: var(--fs-base);
  }
  .check {
    display: flex;
    flex-direction: column;
    gap: var(--s1);
    padding: var(--s3) var(--s4);
    background: var(--surface);
    border: var(--edge) solid var(--line);
    border-radius: var(--radius);
  }
  .check p {
    margin: 0;
  }
  .verdict {
    font-weight: 650;
    font-size: var(--fs-lg);
  }
  .verdict.ok {
    color: var(--ok);
  }
  .verdict.warn {
    color: var(--warn);
  }
  .verdict.err,
  .bad {
    color: var(--err);
  }
  .single {
    display: flex;
    flex-direction: column;
    gap: var(--s1);
  }
</style>
