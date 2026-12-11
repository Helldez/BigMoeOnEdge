<script lang="ts">
  // What a record's run was, before what it did: the model and its answers' speeds, then every
  // key the file's preamble carries, folded, and each answer's summary as the file writes it.
  import { speeds, type MetricsRecord } from '../../lib/records';
  import { t, tp } from '../../lib/text';

  let { record }: { record: MetricsRecord } = $props();
  let info = $derived(Object.entries(record.info));
</script>

{#if info.length === 0}
  <p class="muted">{t('metrics.records.config.unknown')}</p>
{:else}
  <p class="lead">
    <strong>{record.info.model ?? '?'}</strong>
    {#if speeds(record)}<span class="figure">{speeds(record)}</span>{/if}
    {#if record.info.streaming}<span class="badge">{record.info.streaming === '1' ? t('metrics.records.streamed') : t('metrics.records.notStreamed')}</span>{/if}
  </p>
  <details>
    <summary>{tp('metrics.records.config.show', info.length)}</summary>
    <dl>
      {#each info as [k, v] (k)}<dt>{k}</dt><dd>{v}</dd>{/each}
    </dl>
  </details>
{/if}
{#if record.summaries.length}
  <details>
    <summary>{tp('metrics.records.answers', record.summaries.length)}</summary>
    <pre>{record.summaries.map((s) => Object.entries(s).map(([k, v]) => `${k}=${v}`).join('  ')).join('\n')}</pre>
  </details>
{/if}

<style>
  .lead {
    display: flex;
    flex-wrap: wrap;
    align-items: baseline;
    gap: var(--s2);
    margin: 0 0 var(--s2);
    overflow-wrap: anywhere;
  }
  details {
    margin-bottom: var(--s2);
    font-size: var(--fs-md);
  }
  dl {
    display: grid;
    grid-template-columns: max-content 1fr;
    gap: 2px var(--s4);
    margin: var(--s2) 0 0;
    font-family: var(--mono);
    font-size: var(--fs-sm);
  }
  dd {
    margin: 0;
    overflow-wrap: anywhere;
  }
  pre {
    overflow-x: auto;
    margin: var(--s2) 0 0;
    font-size: var(--fs-sm);
  }
</style>
