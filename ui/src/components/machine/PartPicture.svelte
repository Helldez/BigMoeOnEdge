<script lang="ts">
  // A part of the machine as the server pictures it (catalog/devices.json): a photograph as it is,
  // or a drawing, which is an outline drawn as a mask so it takes the ink of the page, never its own.
  // It fills the box its parent gives it; a photo that fails to load leaves the box empty.
  import type { DevicePicture } from '../../lib/types';
  import { fileUrl } from '../../lib/route';

  let { picture, alt }: { picture: DevicePicture; alt: string } = $props();
  let broken = $state(false);
</script>

{#if !broken}
  {#if picture.credit}
    <img src={picture.src} alt={picture.alt ?? alt} loading="lazy" onerror={() => (broken = true)} />
  {:else}
    <span class="drawn" role="img" aria-label={picture.alt ?? alt} style:--pic="url('{fileUrl(picture.src)}')"></span>
  {/if}
{/if}

<style>
  /* Block boxes: the parent may be a plain block (a stage plate), where an inline span sized in
     percent collapses to nothing. */
  img {
    display: block;
    width: 100%;
    height: 100%;
    object-fit: contain;
  }
  .drawn {
    display: block;
    width: 100%;
    height: 100%;
    background: currentColor;
    -webkit-mask: var(--pic) center / contain no-repeat;
    mask: var(--pic) center / contain no-repeat;
  }
</style>
