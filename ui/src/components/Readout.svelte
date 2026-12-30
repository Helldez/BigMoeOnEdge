<script lang="ts">
  // The one measured figure a view shows large, in the readout face (docs/design.md, "Type"). The
  // face draws a point as a five-dot cross that reads as a plus, so the point is drawn as one cell of
  // the matrix; the figure is read whole by a screen reader.
  let { value, size }: { value: string; size?: string } = $props();
  const parts = $derived(value.split('.'));
</script>

<span class="readout figure" style:--readout-size={size} role="img" aria-label={value}
  >{#each parts as p, i (i)}{#if i > 0}<span class="dp" aria-hidden="true"></span>{/if}<span aria-hidden="true">{p}</span>{/each}</span
>
