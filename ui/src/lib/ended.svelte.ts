// What has just ended: `now` is true for `ms` after `active` goes from true to false, so a screen can
// say so and let it go; `since` stays true until the next start, so what said it can keep its place
// and nothing jumps. A change of `key` (another conversation opened) is not an end.
export function justEnded(active: () => boolean, key: () => unknown, ms: number): { readonly now: boolean; readonly since: boolean } {
  let now = $state(false);
  let since = $state(false);
  let was = false;
  let of: unknown;
  $effect(() => {
    const on = active();
    const k = key();
    const ended = was && !on && k === of;
    was = on;
    of = k;
    now = since = ended;
    if (!ended) return;
    const timer = setTimeout(() => (now = false), ms);
    return () => clearTimeout(timer);
  });
  return {
    get now() {
      return now;
    },
    get since() {
      return since;
    },
  };
}
