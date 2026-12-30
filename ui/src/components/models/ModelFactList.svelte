<script lang="ts">
  // A model's characteristics, read from its header: the same list before its download (the Hugging
  // Face check) and after, in the Wizard, so what was promised can be compared with what runs.
  import { formatBytes } from '../../lib/format';
  import { t } from '../../lib/text';
  import type { ModelFacts } from '../../lib/types';

  type Facts = Pick<ModelFacts, 'file_bytes' | 'arch' | 'is_moe' | 'n_expert' | 'n_expert_used' | 'n_layer' | 'n_moe_layer' | 'resident_bytes' | 'dense_bytes' | 'expert_bytes' | 'token_cycle_bytes'>;
  let { facts, files = 1, streams, across = false }: { facts: Facts; files?: number; streams: boolean; across?: boolean } = $props();
</script>

<dl class:across>
  <div><dt>{t('hf.fact.arch')}</dt>
  <dd>{facts.arch || '?'}</dd></div>
  <div><dt>{t('hf.fact.experts')}</dt>
  <dd>{facts.is_moe ? t('hf.fact.experts.value', { n: facts.n_expert, used: facts.n_expert_used }) : t('hf.fact.dense')}</dd></div>
  {#if streams}
    {#if facts.n_layer}
      <div><dt>{t('hf.fact.layers')}</dt>
      <dd>{t('hf.fact.layers.value', { n: facts.n_layer, moe: facts.n_moe_layer ?? 0 })}</dd></div>
    {/if}
    <div><dt>{t('hf.fact.resident')}</dt>
    <dd>{formatBytes(facts.resident_bytes ?? facts.dense_bytes)}</dd></div>
    <div><dt>{t('hf.fact.flash')}</dt>
    <dd>{t('hf.fact.flash.value', { size: formatBytes(facts.expert_bytes), token: formatBytes(facts.token_cycle_bytes) })}</dd></div>
  {/if}
  <div><dt>{t('hf.fact.disk')}</dt>
  <dd>{files > 1 ? t('hf.fact.disk.files', { size: formatBytes(facts.file_bytes), n: files }) : formatBytes(facts.file_bytes)}</dd></div>
</dl>

<style>
  dl {
    display: flex;
    flex-direction: column;
    gap: 0.2rem;
    margin: 0.5rem 0;
  }
  div {
    display: grid;
    grid-template-columns: 8.5rem minmax(0, 1fr);
    gap: 0.75rem;
  }
  dt {
    color: var(--muted);
  }
  dd {
    margin: 0;
    overflow-wrap: anywhere;
  }
  /* The Wizard's card: the facts side by side, each under its name. */
  .across {
    display: grid;
    grid-template-columns: repeat(auto-fit, minmax(8.5rem, 1fr));
    gap: var(--s3) var(--s4);
    margin: 0;
  }
  .across div {
    display: block;
  }
  .across dt {
    font-size: var(--fs-sm);
  }
  .across dd {
    font-weight: 550;
  }
</style>
