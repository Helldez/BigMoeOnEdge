<script lang="ts">
  // A value to try for one parameter, drawn from its row in the parameter table (GET /api/params):
  // on/off, one of its choices, several of them, a number within its bounds, or text. Nothing is
  // saved here: the value goes to the plan as a question first.
  import type { ParamSpec } from '../../lib/types';
  import { formatMib } from '../../lib/format';
  import { t } from '../../lib/text';

  let { spec, value = $bindable() }: { spec: ParamSpec; value: string } = $props();

  const numeric = $derived(spec.type === 'int' || spec.type === 'float');
  const bounded = $derived(numeric && typeof spec.min === 'number' && typeof spec.max === 'number' && spec.max > spec.min);
  // A slider over a range that spans orders of magnitude moves on a log scale, so the small end is reachable.
  const logScale = $derived(bounded && (spec.min ?? 0) >= 0 && (spec.max ?? 0) / Math.max(1, spec.min ?? 0) > 200);
  const toSlider = (v: number) => (logScale ? Math.log2(Math.max(1, v)) : v);
  const fromSlider = (s: number) => (logScale ? Math.round(2 ** s) : spec.type === 'int' ? Math.round(s) : s);
  const lo = $derived(logScale ? 0 : (spec.min ?? 0));
  const hi = $derived(logScale ? Math.log2(Math.max(2, spec.max ?? 2)) : (spec.max ?? 0));
  const ticked = $derived(spec.multiple ? value.split(',').filter((v) => v && v !== spec.empty_value) : []);
  function tick(v: string, on: boolean) {
    const next = on ? [...ticked, v] : ticked.filter((x) => x !== v);
    value = next.length ? next.join(',') : (spec.empty_value ?? '');
  }
  const gib = $derived(spec.unit === 'MiB' && Number(value) >= 1024 ? formatMib(Number(value)) : '');
</script>

<div class="try">
  {#if spec.type === 'bool'}
    <div class="seg" role="radiogroup" aria-label={spec.label}>
      <button type="button" role="radio" aria-checked={value === 'true'} class:on={value === 'true'} onclick={() => (value = 'true')}>{t('machine.on')}</button>
      <button type="button" role="radio" aria-checked={value === 'false'} class:on={value === 'false'} onclick={() => (value = 'false')}>{t('machine.off')}</button>
    </div>
  {:else if spec.choices?.length && spec.multiple}
    <div class="ticks">
      {#if spec.empty_label}
        <!-- the processor alone, an option of its own: ticking it clears the devices -->
        <label><input type="checkbox" checked={ticked.length === 0} onchange={(e) => { if ((e.currentTarget as HTMLInputElement).checked) value = spec.empty_value ?? ''; else (e.currentTarget as HTMLInputElement).checked = true; }} />{spec.empty_label}</label>
      {/if}
      {#each spec.choices as c (c.value)}
        <label><input type="checkbox" checked={ticked.includes(String(c.value))} onchange={(e) => tick(String(c.value), (e.currentTarget as HTMLInputElement).checked)} />{c.label}</label>
      {/each}
    </div>
  {:else if spec.choices?.length && spec.automatic}
    <!-- a row of devices is a list here as in the settings, one pick -->
    <div class="ticks" role="radiogroup" aria-label={spec.label}>
      {#each spec.choices as c (c.value)}
        <label><input type="radio" name={spec.key} checked={value === String(c.value)} onchange={() => (value = String(c.value))} />{c.label}</label>
      {/each}
    </div>
  {:else if spec.choices?.length}
    <select bind:value aria-label={spec.label}>
      {#each spec.choices as c (c.value)}<option value={String(c.value)}>{c.label}</option>{/each}
    </select>
  {:else if numeric}
    <div class="num">
      {#if bounded}
        <input
          type="range"
          min={lo}
          max={hi}
          step={logScale ? 0.05 : spec.type === 'int' ? 1 : 0.01}
          value={toSlider(Number(value) || 0)}
          oninput={(e) => (value = String(fromSlider(Number((e.currentTarget as HTMLInputElement).value))))}
          aria-label={spec.label}
        />
      {/if}
      <input class="figure" type="number" bind:value min={spec.min} max={spec.max} aria-label={spec.label} />
      {#if spec.unit}<span class="muted">{spec.unit}</span>{/if}
      {#if gib}<span class="muted figure">= {gib}</span>{/if}
    </div>
    {#if spec.special?.length}
      <p class="specials">
        {#each spec.special as sp (String(sp.value))}<button type="button" class="link" onclick={() => (value = String(sp.value))}>{sp.label}</button>{/each}
      </p>
    {/if}
  {:else}
    <input type="text" bind:value aria-label={spec.label} />
  {/if}
</div>

<style>
  .try {
    display: flex;
    flex-direction: column;
    gap: var(--s2);
  }
  .seg {
    display: inline-flex;
    border: var(--edge) solid var(--line);
    border-radius: var(--pill);
    padding: 2px;
    width: fit-content;
  }
  .seg button {
    border: 0;
    background: transparent;
    border-radius: var(--pill);
    padding: 0.3rem 0.9rem;
  }
  .seg button.on {
    background: var(--accent-fill);
    color: var(--on-accent);
  }
  .num {
    display: flex;
    align-items: center;
    gap: var(--s3);
    flex-wrap: wrap;
  }
  .num input[type='range'] {
    flex: 1 1 14rem;
    accent-color: var(--accent);
  }
  .num input[type='number'] {
    width: 8rem;
  }
  .ticks {
    display: flex;
    flex-wrap: wrap;
    gap: var(--s2) var(--s4);
  }
  .ticks label {
    display: inline-flex;
    gap: 0.4rem;
    align-items: center;
  }
  .specials {
    margin: 0;
    display: flex;
    gap: var(--s3);
    font-size: var(--fs-md);
  }
  .link {
    border: 0;
    background: none;
    padding: 0;
    color: var(--accent-ink);
    text-decoration: underline;
    cursor: pointer;
  }
</style>
