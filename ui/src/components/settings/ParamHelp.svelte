<script lang="ts">
  // What a setting's "?" opens: what it does, what more and less of it do, why it holds the value it
  // holds, and what it adds to the command line.
  import HelpButton from '../HelpButton.svelte';
  import { displayValue } from '../../lib/coerce';
  import type { ParamSpec } from '../../lib/types';
  import { t } from '../../lib/text';

  let { spec, flag = '', why = '' }: { spec: ParamSpec; flag?: string; why?: string } = $props();

  const numeric = $derived(spec.type === 'int' || spec.type === 'float');
  // With no value to write on a command line, the flag alone names the setting there.
  const command = $derived(flag || spec.flag || (spec.switches ?? []).map((s) => s.flag).join(' '));
  const refused = $derived((spec.choices ?? []).filter((c) => c.verdict?.why));
</script>

<HelpButton title={spec.label}>
  {#if spec.help}<p>{spec.help}</p>{/if}
  {#if spec.effects?.length}
    <dl>
      {#each spec.effects as e (e.label)}<dt>{e.label}</dt><dd>{e.text}</dd>{/each}
    </dl>
  {/if}
  {#if spec.details}<p class="details">{spec.details}</p>{/if}
  {#each refused as c (c.value)}<p class="warn-text">{c.label}: {c.verdict?.why}</p>{/each}
  {#if why}
    <h3>{t('param.help.why')}</h3>
    <p>{why}</p>
  {/if}
  {#if command}
    <h3>{t('param.help.command')}</h3>
    <pre>{command}</pre>
    <p class="muted">{t('param.default')} <code>{displayValue(spec.default) || t('param.none')}</code>{#if spec.min !== undefined && numeric}{spec.max !== undefined ? t('param.range', { min: spec.min, max: spec.max }) : t('param.rangeFrom', { min: spec.min })}{/if}</p>
  {/if}
</HelpButton>

<style>
  p {
    margin: 0 0 var(--s3);
  }
  .details {
    white-space: pre-line;
  }
  .warn-text {
    color: var(--warn);
  }
  h3 {
    margin: var(--s4) 0 var(--s1);
    font-size: var(--fs-body);
  }
  dl {
    display: grid;
    grid-template-columns: auto minmax(0, 1fr);
    gap: var(--s1) var(--s3);
    margin: 0 0 var(--s3);
  }
  dt {
    font-weight: 600;
  }
  dd {
    margin: 0;
  }
  pre {
    margin: 0 0 var(--s1);
    white-space: pre-wrap;
    overflow-wrap: anywhere;
    user-select: all;
  }
</style>
