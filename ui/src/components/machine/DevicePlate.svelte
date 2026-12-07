<script lang="ts">
  // One part of the machine as a plate: its picture, its name as the system gives it, a line of
  // facts, and what it does in this plan. The picture and every word are the server's; the codes
  // (`status`, `uses`) only pick a colour.
  import type { DevicePicture } from '../../lib/types';
  import { t } from '../../lib/text';

  let {
    picture,
    name,
    sub = '',
    roles = [],
    why = '',
    dim = false,
    tone = '',
  }: {
    picture?: DevicePicture;
    name: string;
    sub?: string;
    roles?: { text: string; tone?: string }[];
    why?: string;
    /** Not used in this plan: drawn quieter. */
    dim?: boolean;
    tone?: string;
  } = $props();
  let broken = $state(false);
</script>

<article class="plate {tone}" class:dim>
  <div class="photo" class:illustration={!picture?.credit}>
    {#if picture && !broken}
      <img src={picture.src} alt={picture.alt ?? name} loading="lazy" onerror={() => (broken = true)} />
    {/if}
  </div>
  <div class="body">
    <h3 title={name}>{name}</h3>
    {#if sub}<p class="sub figure">{sub}</p>{/if}
    {#if roles.length}
      <p class="roles">
        {#each roles as r (r.text)}<span class="badge {r.tone ?? ''}">{r.text}</span>{/each}
      </p>
    {/if}
    {#if why}<p class="why">{why}</p>{/if}
    {#if picture?.credit}
      <p class="credit">
        {#if picture.source}<a href={picture.source} target="_blank" rel="noopener noreferrer">{t('machine.photo')}</a>{:else}{t('machine.photo')}{/if}:
        {picture.credit}{picture.license ? `, ${picture.license}` : ''}
      </p>
    {/if}
  </div>
</article>

<style>
  .plate {
    display: flex;
    flex-direction: column;
    background: var(--surface);
    border: var(--edge) solid var(--line);
    border-radius: var(--radius);
    overflow: hidden;
    min-width: 0;
    transition: opacity var(--slow) var(--ease);
  }
  .plate.ok {
    border-color: color-mix(in srgb, var(--accent) 45%, var(--line));
    box-shadow: 0 0 0 1px color-mix(in srgb, var(--accent) 18%, transparent);
  }
  .plate.dim {
    opacity: 0.62;
  }
  /* A photo sits on a light plate on every palette: product shots are taken on white. */
  .photo {
    aspect-ratio: 3 / 2;
    background: #f4f4f6;
    display: grid;
    place-items: center;
    border-bottom: var(--edge) solid var(--line);
  }
  .photo img {
    width: 100%;
    height: 100%;
    object-fit: contain;
    padding: var(--s3);
    box-sizing: border-box;
  }
  .photo.illustration {
    background: var(--surface-2);
  }
  .photo.illustration img {
    padding: var(--s4) var(--s5);
  }
  .body {
    padding: var(--s3) var(--s4) var(--s4);
    display: flex;
    flex-direction: column;
    gap: var(--s2);
    min-width: 0;
  }
  h3 {
    margin: 0;
    font-size: 1rem;
    font-weight: 600;
    line-height: 1.25;
    overflow-wrap: anywhere;
  }
  .sub {
    margin: 0;
    color: var(--muted);
    font-size: 0.82rem;
  }
  .roles {
    margin: 0;
    display: flex;
    flex-wrap: wrap;
    gap: var(--s1);
  }
  .why {
    margin: 0;
    font-size: 0.85rem;
    color: var(--muted);
    line-height: 1.4;
  }
  .credit {
    margin: 0;
    font-size: 0.7rem;
    color: var(--muted);
    overflow-wrap: anywhere;
  }
</style>
