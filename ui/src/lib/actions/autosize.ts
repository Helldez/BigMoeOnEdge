// A text field that grows with what is written, up to a third of the window, then scrolls. Used as
// `use:autosize={value}`: the value is only what makes it measure again.
import { tick } from 'svelte';

// The measurement waits a tick: Svelte writes a bound value into the field after render effects, so
// a value set in code (Send clearing it, a refused message restoring it) would otherwise be measured
// while the field still showed the old text, and the field would keep the old size.
export function autosize(node: HTMLTextAreaElement, _value: string) {
  const fit = () => {
    node.style.height = 'auto';
    node.style.height = `${Math.min(node.scrollHeight, window.innerHeight / 3)}px`;
  };
  fit();
  // The cap is a share of the window: a resize is a new cap, not a reason to wait for a key.
  window.addEventListener('resize', fit);
  return {
    update: () => void tick().then(fit),
    destroy: () => window.removeEventListener('resize', fit),
  };
}
