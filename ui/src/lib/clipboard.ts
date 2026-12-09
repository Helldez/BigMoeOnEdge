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
