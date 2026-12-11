<script lang="ts" generics="T extends string | number">
  // A row of choices where exactly one holds: radio semantics, arrow keys move between them.
  // `id` names the group so a link to its setting can land on it (focus goes to the chosen one).
  let { options, value, label, onchange, id }: { options: { value: T; label: string }[]; value: T; label: string; onchange: (v: T) => void; id?: string } = $props();

  function key(e: KeyboardEvent, i: number) {
    const d = e.key === 'ArrowRight' || e.key === 'ArrowDown' ? 1 : e.key === 'ArrowLeft' || e.key === 'ArrowUp' ? -1 : 0;
    if (!d) return;
    e.preventDefault();
    const next = options[(i + d + options.length) % options.length];
    onchange(next.value);
    const group = (e.currentTarget as HTMLElement).parentElement;
    queueMicrotask(() => group?.querySelector<HTMLElement>('[aria-checked="true"]')?.focus());
  }
</script>

<div class="seg" role="radiogroup" aria-label={label} {id} tabindex={id ? -1 : undefined} onfocus={(e) => { if (e.target === e.currentTarget) e.currentTarget.querySelector<HTMLElement>('[aria-checked="true"]')?.focus(); }}>
  {#each options as o, i (o.value)}
    <button type="button" role="radio" aria-checked={o.value === value} tabindex={o.value === value ? 0 : -1} onclick={() => onchange(o.value)} onkeydown={(e) => key(e, i)}>{o.label}</button>
  {/each}
</div>

<style>
  /* Round-ended like every control: a quiet track, the chosen segment a sheet edged in line-strong. */
  .seg {
    display: inline-flex;
    flex-wrap: wrap;
    gap: 2px;
    padding: var(--s1);
    border-radius: var(--pill);
    background: var(--surface-2);
  }
  button {
    min-height: 2rem;
    padding: 0 var(--s3);
    border: var(--edge) solid transparent;
    background: transparent;
    font-size: var(--fs-md);
    font-weight: 500;
    border-radius: var(--pill);
    color: var(--muted);
  }
  button:hover:not(:disabled) {
    color: var(--text);
    background: transparent;
  }
  button[aria-checked='true'] {
    background: var(--surface);
    color: var(--text);
    font-weight: 600;
    border-color: var(--line-strong);
  }
</style>
