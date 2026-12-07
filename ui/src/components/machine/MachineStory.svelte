<script lang="ts">
  // Why the plan is what it is, in the order the planner reasons: the memory this machine has free,
  // the model against it, what follows from the two, and the speed that comes of it. Each step is
  // the server's own sentence; the figures are the plan's.
  import { formatBytes } from '../../lib/format';
  import { rateText, speedCheck } from '../../lib/plan';
  import type { PlanAvailable } from '../../lib/types';
  import { t } from '../../lib/text';

  let { plan }: { plan: PlanAvailable } = $props();

  const host = $derived(plan.host);
  const facts = $derived(plan.model_facts);
  const regime = $derived(plan.decisions.find((d) => d.knob === 'regime'));
  const check = $derived(speedCheck(plan.predicted, plan.measured));
  const rate = $derived(check.measuredTokS ?? check.predictedTokS);
</script>

<ol class="story">
  {#if host && host.memory_total > 0}
    <li>
      <span class="k">{t('machine.story.memory')}</span>
      <span class="fig figure">{formatBytes(host.holdable)} <span class="of">/ {formatBytes(host.memory_total)}</span></span>
      <span class="txt">{host.text}</span>
    </li>
  {/if}
  {#if facts && facts.file_bytes > 0}
    <li>
      <span class="k">{t('machine.story.model')}</span>
      <span class="fig figure">{formatBytes(facts.file_bytes)}</span>
      <span class="txt">{facts.size_text}</span>
    </li>
  {/if}
  <li class="so">
    <span class="k">{t('machine.story.so')}</span>
    <span class="fig sentence">{plan.summary?.sentence ?? plan.regime}</span>
    {#if regime?.brief}<span class="txt">{regime.brief}</span>{/if}
  </li>
  {#if rate !== null}
    <li>
      <span class="k">{check.measuredTokS !== null ? t('machine.story.measured') : t('machine.story.expected')}</span>
      <span class="fig figure">{rateText(rate)} <span class="of">{t('machine.wordsPerSecond')}</span></span>
      <span class="txt">
        {#if plan.speed_check}<span class="badge {plan.speed_check.tone === 'ok' ? 'ok' : 'warn'}">{plan.speed_check.badge}</span> {plan.speed_check.against}
        {:else if check.measuredTokS === null}{t('machine.story.afterLoad')}{/if}
      </span>
    </li>
  {/if}
</ol>

<style>
  .story {
    list-style: none;
    margin: 0;
    padding: 0;
    display: grid;
    grid-template-columns: repeat(auto-fit, minmax(12rem, 1fr));
    gap: var(--s3);
    counter-reset: step;
  }
  li {
    position: relative;
    display: flex;
    flex-direction: column;
    gap: var(--s1);
    padding: var(--s4);
    background: var(--surface);
    border: var(--edge) solid var(--line);
    border-radius: var(--radius);
    counter-increment: step;
    min-width: 0;
  }
  /* The chain reads as one argument: each step hands on to the next. */
  li:not(:last-child)::after {
    content: '→';
    position: absolute;
    right: calc(-0.5 * var(--s3) - 0.45rem);
    top: 50%;
    transform: translateY(-50%);
    font-size: 0.9rem;
    color: var(--accent);
    background: var(--bg);
    width: 0.9rem;
    text-align: center;
    z-index: 1;
  }
  .k {
    font-size: 0.72rem;
    letter-spacing: 0.06em;
    text-transform: uppercase;
    color: var(--muted);
  }
  .k::before {
    content: counter(step) ' · ';
    color: var(--accent);
  }
  .fig {
    font-size: 1.6rem;
    line-height: 1.15;
    font-weight: 600;
  }
  .fig.sentence {
    font-size: 1.05rem;
    font-weight: 600;
    line-height: 1.3;
  }
  .so {
    background: var(--accent-tint);
    border-color: color-mix(in srgb, var(--accent) 35%, var(--line));
  }
  .of {
    font-size: 0.85rem;
    font-weight: 400;
    color: var(--muted);
  }
  .txt {
    font-size: 0.85rem;
    color: var(--muted);
    line-height: 1.4;
  }
</style>
