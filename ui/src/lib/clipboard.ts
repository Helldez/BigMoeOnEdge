/** How long a Copy button says it copied before it reads Copy again: one length for every Copy. */
export const COPIED_FEEDBACK_MS = 1500;

/**
 * Puts text on the clipboard wherever this UI is open, the one way every Copy in it does so. The
 * Clipboard API exists only in a secure context: the desktop app and a browser at 127.0.0.1 have
 * it, but a browser on another device that opens the server over the network (`http://<address>`)
 * does not, and every Copy failed there. Without it, the older copy command on a hidden text area,
 * which those browsers still honour during a click, does the same. Rejects when neither did.
 */
export async function copyText(text: string, doc: Document = document): Promise<void> {
  const win = doc.defaultView;
  if (win?.isSecureContext && win.navigator.clipboard) {
    try {
      await win.navigator.clipboard.writeText(text);
      return;
    } catch {
      // A context that has the API can still refuse it (a permission): try the command.
    }
  }
  const focused = doc.activeElement as HTMLElement | null;
  const area = doc.createElement('textarea');
  area.value = text;
  area.setAttribute('readonly', '');
  area.style.position = 'fixed';
  area.style.top = '0';
  area.style.opacity = '0';
  doc.body.appendChild(area);
  area.focus();
  area.select();
  try {
    if (!doc.execCommand('copy')) throw new Error('the browser refused to copy');
  } finally {
    area.remove();
    focused?.focus?.();
  }
}

/** What a Copy button shows: its own label, that it copied, or that it could not. */
export type CopyState = 'idle' | 'ok' | 'failed';

/**
 * A Copy action that reports how it went, the one way every Copy button says so: `ok` for
 * COPIED_FEEDBACK_MS, then `idle` again unless a newer copy took over. A failure stays until the
 * next copy (a banner says to copy by hand), or goes back to `idle` with the same delay when
 * `failureStays` is false (a button that only changes its own label). `key` names which of several
 * buttons the report is for; it defaults to the text.
 */
export function copier(report: (key: string, state: CopyState) => void, opts: { failureStays?: boolean } = {}) {
  const failureStays = opts.failureStays ?? true;
  let timer: ReturnType<typeof setTimeout> | undefined;
  return async (text: string, key: string = text): Promise<void> => {
    clearTimeout(timer);
    let state: CopyState = 'ok';
    try {
      await copyText(text);
    } catch {
      state = 'failed';
    }
    report(key, state);
    if (state === 'ok' || !failureStays) timer = setTimeout(() => report(key, 'idle'), COPIED_FEEDBACK_MS);
  };
}
