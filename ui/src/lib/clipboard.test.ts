// @vitest-environment jsdom
import { afterEach, describe, expect, it, vi } from 'vitest';
import { COPIED_FEEDBACK_MS, copier, copyText } from './clipboard';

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

describe('copier', () => {
  afterEach(() => {
    vi.useRealTimers();
    vi.restoreAllMocks();
  });

  it('says it copied, then goes back, and only for the newest copy', async () => {
    setContext(true, vi.fn(async () => {}));
    vi.useFakeTimers();
    const seen: string[] = [];
    const copy = copier((key, state) => seen.push(`${key}:${state}`));
    await copy('a');
    await copy('b text', 'b');
    vi.advanceTimersByTime(COPIED_FEEDBACK_MS);
    expect(seen).toEqual(['a:ok', 'b:ok', 'b:idle']);
  });

  it('keeps a failure until the next copy, unless told to let it go', async () => {
    setContext(false);
    document.execCommand = () => false;
    vi.useFakeTimers();
    const kept: string[] = [];
    await copier((_, state) => kept.push(state))('x');
    vi.advanceTimersByTime(COPIED_FEEDBACK_MS);
    expect(kept).toEqual(['failed']);
    const gone: string[] = [];
    await copier((_, state) => gone.push(state), { failureStays: false })('x');
    vi.advanceTimersByTime(COPIED_FEEDBACK_MS);
    expect(gone).toEqual(['failed', 'idle']);
  });
});
