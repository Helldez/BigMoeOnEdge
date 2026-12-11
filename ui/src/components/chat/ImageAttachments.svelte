<script lang="ts">
  // The images going with the next message, as data URLs: thumbnails, each removable, and the first
  // file refused and why. The server's limits (GET /api/agent) refuse a file here, before the send.
  // The composer adds files through `pick()` (the file dialog) and `add()` (a paste).
  import Icon from '../Icon.svelte';
  import type { ImageLimits } from '../../lib/agent';
  import { t } from '../../lib/text';

  let { images = $bindable([]), limits }: { images?: string[]; limits: ImageLimits } = $props();
  let error = $state('');
  let fileInput: HTMLInputElement | undefined = $state();

  /** Opens the file dialog. */
  export function pick(): void {
    fileInput?.click();
  }

  /** Takes what the limits allow. The first refusal is the one shown, as on the phones: a later
   *  file that is fine does not hide it. */
  export function add(files: Iterable<File>): void {
    error = '';
    const refuse = (why: string) => {
      if (!error) error = why;
    };
    for (const f of files) {
      if (!f.type.startsWith('image/')) {
        refuse(t('composer.image.notImage'));
        continue;
      }
      if (f.size > limits.max_bytes) {
        refuse(t('composer.image.tooLarge', { mb: String(Math.floor(limits.max_bytes / (1024 * 1024))) }));
        continue;
      }
      if (images.length >= limits.max_images) {
        refuse(t('composer.image.max', { n: String(limits.max_images) }));
        break;
      }
      const reader = new FileReader();
      reader.onload = () => {
        if (typeof reader.result === 'string' && images.length < limits.max_images) images = [...images, reader.result];
      };
      reader.readAsDataURL(f);
    }
  }

  function picked(e: Event) {
    const input = e.currentTarget as HTMLInputElement;
    if (input.files) add(input.files);
    input.value = '';
  }
  function remove(i: number) {
    images = images.filter((_, k) => k !== i);
  }
</script>

<input type="file" accept="image/*" multiple hidden bind:this={fileInput} onchange={picked} />
{#if images.length}
  <ul class="attachments" aria-label={t('composer.image')}>
    {#each images as src, i (src + i)}
      <li>
        <img {src} alt="" />
        <button type="button" class="ghost icon small remove" aria-label={t('composer.image.remove')} title={t('composer.image.remove')} onclick={() => remove(i)}>
          <Icon name="close" size={13} />
        </button>
      </li>
    {/each}
  </ul>
{/if}
{#if error}<p class="err small" role="alert">{error}</p>{/if}

<style>
  /* Small, removable, above the chips. */
  .attachments {
    display: flex;
    flex-wrap: wrap;
    gap: var(--s2);
    list-style: none;
    margin: 0;
    padding: 0 var(--s3) var(--s2);
  }
  .attachments li {
    position: relative;
  }
  .attachments img {
    display: block;
    width: 64px;
    height: 64px;
    object-fit: cover;
    border-radius: var(--radius);
    border: 1px solid var(--line);
  }
  .attachments .remove {
    position: absolute;
    top: -6px;
    right: -6px;
    background: var(--surface);
    border: 1px solid var(--line);
    border-radius: 50%;
  }
  .err {
    color: var(--err);
  }
</style>
