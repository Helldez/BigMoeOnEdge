<script lang="ts">
  // What a tried change does, as the server worded it: speed against the automatic plan, memory
  // against what may be held, the answers' quality, and the settings the plan moved around it.
  import type { PlanEffect } from '../../lib/types';
  import Icon from '../Icon.svelte';

  let { effects }: { effects: PlanEffect[] } = $props();
  const icon = (e: PlanEffect) => (e.tone === 'err' ? 'alert' : e.tone === 'warn' ? 'alert' : e.tone === 'ok' ? 'check' : 'info');
</script>

<ul class="effects">
  {#each effects as e, i (i)}
    <li class={e.tone}>
      <span class="ic"><Icon name={icon(e)} size={15} /></span>
      <span class="txt">
        {e.text}
        {#if e.code === 'speed' && e.before && e.after}
          <span class="meter" aria-hidden="true">
            <span class="b" style:width="{Math.min(100, (100 * e.before) / Math.max(e.before, e.after))}%"></span>
            <span class="a" style:width="{Math.min(100, (100 * e.after) / Math.max(e.before, e.after))}%"></span>
          </span>
        {/if}
        {#if e.moved?.length}
          <span class="moved">
            {#each e.moved as m (m.knob)}<span>{m.label}: <span class="figure muted">{m.before}</span> → <span class="figure">{m.after}</span></span>{/each}
          </span>
        {/if}
      </span>
    </li>
  {/each}
</ul>

<style>
  .effects {
    list-style: none;
    margin: 0;
    padding: 0;
    display: flex;
    flex-direction: column;
    gap: var(--s2);
  }
  li {
    display: flex;
    gap: var(--s2);
    align-items: flex-start;
    font-size: var(--fs-md);
    line-height: 1.4;
  }
  .ic {
    flex: none;
    margin-top: 0.1rem;
    color: var(--muted);
  }
  li.ok .ic {
    color: var(--ok);
  }
  li.warn .ic {
    color: var(--warn);
  }
  li.err .ic {
    color: var(--err);
  }
  li.err {
    color: var(--err);
  }
  .txt {
    display: flex;
    flex-direction: column;
    gap: var(--s1);
    min-width: 0;
  }
  .meter {
    display: flex;
    flex-direction: column;
    gap: var(--s1);
    max-width: 18rem;
  }
  .meter span {
    height: 5px;
    border-radius: 3px;
  }
  .meter .b {
    background: var(--line-strong);
  }
  .meter .a {
    background: var(--accent);
  }
  .moved {
    display: flex;
    flex-direction: column;
    gap: 0.1rem;
    font-size: var(--fs-md);
  }
</style>
