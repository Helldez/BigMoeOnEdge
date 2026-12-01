// @vitest-environment jsdom
import { afterEach, describe, expect, it, vi } from 'vitest';
import { copyText } from './clipboard';

function setContext(secure: boolean, writeText?: (t: string) => Promise<void>) {
  Object.defineProperty(window, 'isSecureContext', { value: secure, configurable: true });
  Object.defineProperty(window.navigator, 'clipboard', {
    value: writeText ? { writeText } : undefined,
    configurable: true,
  });
}

describe('copyText', () => {
  afterEach(() => {
    vi.restoreAllMocks();
    document.body.innerHTML = '';
  });

  it('uses the Clipboard API in a secure context', async () => {
    const writeText = vi.fn(async () => {});
    setContext(true, writeText);
    const exec = (document.execCommand = vi.fn(() => true));
    await copyText('fn main() {}');
    expect(writeText).toHaveBeenCalledWith('fn main() {}');
    expect(exec).not.toHaveBeenCalled();
  });

  it('copies over the network, where there is no Clipboard API, and leaves nothing on the page', async () => {
    setContext(false);
    let copied = '';
    document.execCommand = vi.fn(() => {
      copied = (document.activeElement as HTMLTextAreaElement).value;
      return true;
    });
    await copyText('line 1\n  line 2');
    expect(copied).toBe('line 1\n  line 2');
    expect(document.querySelector('textarea')).toBeNull();
  });

  it('falls back when the API refuses, and rejects when nothing copied', async () => {
    setContext(true, vi.fn(async () => Promise.reject(new Error('denied'))));
    document.execCommand = vi.fn(() => true);
    await expect(copyText('x')).resolves.toBeUndefined();
    document.execCommand = vi.fn(() => false);
    await expect(copyText('x')).rejects.toThrow();
  });
});
