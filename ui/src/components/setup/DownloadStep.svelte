<script lang="ts">
  // The first run's download: its progress with the time left, from the pace the server's progress
  // shows, or, paused part way, what is there with Resume and a way back to the pick.
  import { untrack } from 'svelte';
  import Icon from '../Icon.svelte';
  import ProgressBar from '../ProgressBar.svelte';
  import { addSample, humanDuration, rate, secondsLeft, type Sample } from '../../lib/eta';
  import { formatBytes, resumeLabel } from '../../lib/format';
  import type { CatalogEntry, DownloadEvent } from '../../lib/types';
  import { t } from '../../lib/text';

  let {
    chosen,
    dl,
    paused,
    busy,
    onresume,
    onpause,
    onrepick,
  }: {
    chosen: CatalogEntry;
    /** The server's progress for the download, once it has sent one. */
    dl: DownloadEvent | undefined;
    paused: boolean;
    busy: boolean;
    onresume: () => void;
    onpause: () => void;
    onrepick: () => void;
  } = $props();

  // The download's pace, from the progress the server reports, for the time left.
  let samples = $state<Sample[]>([]);
  $effect(() => {
    const got = dl?.received ?? 0;
    // The samples are written here, never a reason to run again: read them untracked.
    untrack(() => {
      if (got > 0) samples = addSample(samples, { at: performance.now(), received: got });
    });
  });
  let total = $derived(dl?.total || chosen.bytes || 0);
  let left = $derived(secondsLeft(samples, total));
  let speed = $derived(rate(samples));
</script>

{#if paused}
  <h1 class="title">{t('setup.paused', { name: chosen.title })}</h1>
  <ProgressBar received={chosen.received ?? 0} {total} label={t('setup.paused', { name: chosen.title })} />
  <p class="muted small">{t('setup.paused.help')}</p>
  {#if dl?.state === 'error'}<p class="banner error" role="alert">{t('setup.downloadFailed')} {dl.error}</p>{/if}
  <div class="actions">
    <button type="button" class="primary" disabled={busy} onclick={onresume}>
      <Icon name="download" size={16} />{resumeLabel(chosen.received ?? 0, chosen.bytes)}
    </button>
    <button type="button" onclick={onrepick}>{t('setup.repick')}</button>
  </div>
{:else}
  <h1 class="title">{t('setup.downloading', { name: chosen.title })}</h1>
  <ProgressBar received={dl?.received ?? chosen.received ?? 0} {total} label={t('setup.downloading', { name: chosen.title })} />
  <p class="eta">
    {#if left !== null}
      <strong>{t('setup.left', { time: humanDuration(left) })}</strong>{#if speed}<span class="muted">, {t('setup.speed', { rate: formatBytes(speed) })}</span>{/if}
    {:else}
      <span class="muted">{t('setup.measuring')}</span>
    {/if}
  </p>
  <p class="muted small">{t('setup.download.keep')}</p>
  {#if dl?.error}<p class="muted small">{dl.error}</p>{/if}
  <div class="actions">
    <button type="button" onclick={onpause}>{t('action.pause')}</button>
  </div>
{/if}

<style>
  .eta {
    margin: 0;
  }
</style>
