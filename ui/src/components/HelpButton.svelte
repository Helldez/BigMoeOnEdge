<script lang="ts">
  // The "?" beside a setting or a step: what it is, in a dialog the person opens. The page itself
  // carries names and controls only, so every explanation of a setting is behind one of these.
  import type { Snippet } from 'svelte';
  import Dialog from './Dialog.svelte';
  import { t } from '../lib/text';

  let { title, children }: { title: string; children: Snippet } = $props();

  let open = $state(false);
  // The dialog is made the first time it is asked for, and kept: closing it gives the focus back here.
  let made = $state(false);
</script>

<button
  type="button"
  class="help"
  aria-haspopup="dialog"
  aria-label={t('param.help.about', { label: title })}
  onclick={() => {
    made = true;
    open = true;
  }}>?</button>
{#if made}<Dialog bind:open {title} {children} />{/if}

<style>
  .help {
    position: relative;
    flex: none;
    display: inline-grid;
    place-items: center;
    width: 1.375rem;
    height: 1.375rem;
    min-height: 0;
    padding: 0;
    border: var(--edge) solid var(--line-strong);
    border-radius: 50%;
    background: none;
    color: var(--muted);
    font-size: var(--fs-sm);
    font-weight: 600;
    line-height: 1;
    cursor: pointer;
  }
  /* A finger needs more than the mark is wide. */
  .help::after {
    content: '';
    position: absolute;
    inset: -11px;
  }
  .help:hover {
    color: var(--accent-ink);
    border-color: var(--accent);
  }
</style>
