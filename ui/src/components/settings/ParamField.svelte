<script lang="ts">
  // One setting, drawn the same way wherever it appears: its name, whether the person set it, what it
  // does, what more and less of it do, and one control. A switch for on and off, a menu for the rest
  // (Automatic first, then the values that fit this machine, then one to type), ticks for devices that
  // may work together, a field for free text. A switch, a tick or a menu saves at once; a typed value by its button, Enter, or leaving the field.
  import { tick, untrack } from 'svelte';
  import { coerceInput, displayValue } from '../../lib/coerce';
  import { AUTOMATIC, CUSTOM, automaticNow, choiceOf, hasMenu, tickedIn, valueText, withTick } from '../../lib/schema';
  import type { ParamSpec, ParamValue, PlanDecision } from '../../lib/types';
  import { settings } from '../../stores/settings.svelte';
  import { desktop, desktopHas } from '../../lib/desktop';
  import { t } from '../../lib/text';

  let {
    spec,
    value,
    userSet,
    rejected = '',
    decision,
    needsReload = false,
    readOnly = false,
    showLevel = false,
    why = false,
    place = '',
  }: {
    spec: ParamSpec;
    value: ParamValue | undefined;
    userSet: boolean;
    rejected?: string;
    decision?: PlanDecision;
    /** The value differs from the one the loaded session runs with (the server says which). */
    needsReload?: boolean;
    /** Shown, not edited: its group is set elsewhere. */
    readOnly?: boolean;
    /** Say when the row is experimental or a debug aid. */
    showLevel?: boolean;
    /** Say the plan's one-line reason for its value. */
    why?: boolean;
    /** Which list of the page this row is in, so a row on it twice has two ids. */
    place?: string;
  } = $props();

  const id = $derived(`param-${place}${spec.key}`);
  let draft = $state('');
  let localError = $state('');
  let focused = $state(false);
  let menuEl = $state() as HTMLSelectElement;
  // Custom was taken from the menu: the field is open until its value is saved or another is picked.
  let typing = $state(false);

  // Follow the server's value, except while the person is typing in this field.
  $effect(() => {
    const v = displayValue(value);
    untrack(() => {
      if (focused) return;
      draft = v;
      localError = '';
    });
  });

  const numeric = $derived(spec.type === 'int' || spec.type === 'float');
  const menu = $derived(hasMenu(spec));
  const typed = $derived(!readOnly && spec.type !== 'bool' && (!menu || typing));
  const changed = $derived(draft !== displayValue(value));
  const automatic = $derived(spec.automatic_label || t('param.source.default'));
  const automaticText = $derived.by(() => {
    const now = userSet ? '' : automaticNow(spec, value, decision);
    return now ? t('param.automatic.now', { label: automatic, value: now }) : automatic;
  });
  const chosen = $derived(spec.multiple ? undefined : choiceOf(spec, value));
  const selected = $derived(typing ? CUSTOM : userSet ? (chosen?.value ?? displayValue(value)) : AUTOMATIC);

  // Devices that may work together: Automatic ticked leaves them to the plan and shows what it holds;
  // cleared, they are the person's, starting from what was in force.
  const ticked = $derived(spec.multiple ? tickedIn(spec, value) : []);
  function tickAutomatic(on: boolean) {
    if (on) settings.reset(spec.key);
    else settings.set(spec.key, ticked.join(',') || (spec.empty_value ?? ''));
  }

  async function pick(v: string) {
    // The desktop app opens the system's file dialog; a browser cannot name a file of the computer that
    // runs the engine, so there its path is typed.
    if (v === CUSTOM && spec.file && desktopHas('pickFile')) {
      const path = await desktop.pickFile();
      if (path) save(path);
      menuEl.value = selected; // cancelled, the menu shows what is in force again
      return;
    }
    typing = v === CUSTOM;
    if (typing) {
      draft = displayValue(value);
      await tick();
      const field = document.getElementById(`${id}-typed`) as HTMLInputElement | null;
      field?.focus();
      field?.select();
    } else if (v === AUTOMATIC) settings.reset(spec.key);
    else save(v);
  }

  function save(raw: string | boolean): boolean {
    const r = coerceInput(spec, raw);
    localError = r.ok ? '' : r.error;
    if (r.ok) settings.set(spec.key, r.value);
    return r.ok;
  }

  // The button, Enter and leaving the field all end here; a value already stored is not sent again.
  function commit() {
    if (!changed || save(draft)) typing = false;
  }
  function onBlur() {
    focused = false;
    commit();
  }
</script>

<div class="field" class:inline={!readOnly && spec.type === 'bool'} class:block={!readOnly && (spec.multiple || (!menu && (spec.type === 'path' || spec.type === 'text')))}>
  <div class="what">
    <div class="head">
      {#if readOnly}
        <span class="label">{spec.label}</span>
      {:else}
        <label class="label" for={id}>{spec.label}</label>
        <span class="badge source" class:you={userSet}>{userSet ? t('param.source.you') : automatic}</span>
      {/if}
      {#if showLevel && (spec.level === 'experimental' || spec.level === 'debug')}
        <span class="badge warn" title={t(`param.level.${spec.level}.title`)}>{t(`param.level.${spec.level}`)}</span>
      {/if}
      {#if spec.lossy}<span class="badge warn" title={t('param.lossy.title')}>{t('param.lossy')}</span>{/if}
      {#if needsReload}<span class="badge warn" title={t('param.reload.title')}>{t('param.reload')}</span>{/if}
    </div>
    {#if spec.help}<p class="lead">{spec.help}</p>{/if}
    {#if spec.effects?.length && !readOnly}
      <dl class="effects">
        {#each spec.effects as e (e.label)}<div><dt>{e.label}:</dt> <dd>{e.text}</dd></div>{/each}
      </dl>
    {/if}
    {#if why && !userSet && decision?.brief}<p class="lead muted">{t('param.why')} {decision.brief}</p>{/if}
    {#if chosen?.verdict?.why}<p class="lead warn-text">{chosen.verdict.why}</p>{/if}
    {#if typing && spec.file}<p class="lead muted">{t('param.file.typed')}</p>{/if}
    {#if localError || rejected}<p class="err" role="alert">{localError || rejected}</p>{/if}
  </div>

  <div class="control">
    {#if readOnly}
      <output {id} class="readonly figure" tabindex="-1">{displayValue(value) || t('param.none')}</output>
    {:else if spec.type === 'bool'}
      <input {id} type="checkbox" class="switch" role="switch" checked={value === true} onchange={(e) => save(e.currentTarget.checked)} />
    {:else if spec.multiple}
      <fieldset class="ticks" {id}>
        <legend class="visually-hidden">{spec.label}</legend>
        <label><input type="checkbox" checked={!userSet} onchange={(e) => tickAutomatic(e.currentTarget.checked)} /> {automaticText}</label>
        {#each spec.choices ?? [] as c (c.value)}
          <label class:off={!userSet}>
            <input type="checkbox" checked={ticked.includes(c.value)} disabled={!userSet} onchange={(e) => settings.set(spec.key, withTick(spec, ticked, c, e.currentTarget.checked))} />
            {c.label}
            {#if c.verdict?.badge}<span class="badge warn">{c.verdict.badge}</span>{/if}
          </label>
          {#if c.verdict?.why}<p class="lead warn-text">{c.verdict.why}</p>{/if}
        {/each}
        {#if userSet && !ticked.length}<p class="lead muted">{spec.empty_label}</p>{/if}
      </fieldset>
    {:else if menu}
      <select {id} bind:this={menuEl} value={selected} onchange={(e) => pick(e.currentTarget.value)}>
        <option value={AUTOMATIC}>{automaticText}</option>
        {#each spec.choices ?? [] as c (c.value)}
          <option value={c.value}>{c.verdict?.badge ? `${c.label} (${c.verdict.badge})` : c.label}</option>
        {/each}
        {#if userSet && !chosen}<option value={displayValue(value)}>{valueText(spec, value)}</option>{/if}
        {#if spec.custom || spec.file}<option value={CUSTOM}>{t(spec.file ? 'param.file' : 'param.custom')}</option>{/if}
      </select>
    {/if}
    {#if typed}
      <span class="typed">
        <input
          id={menu ? `${id}-typed` : id}
          type="text"
          inputmode={numeric ? 'decimal' : undefined}
          aria-label={spec.label}
          value={draft}
          oninput={(e) => {
            draft = e.currentTarget.value;
            localError = '';
          }}
          onfocus={() => (focused = true)}
          onblur={onBlur}
          onkeydown={(e) => e.key === 'Enter' && commit()}
          class:figure={numeric}
          class:wide={!numeric}
        />
        {#if spec.unit && numeric}<span class="muted unit">{spec.unit}</span>{/if}
        <button type="button" disabled={!changed} onmousedown={(e) => e.preventDefault()} onclick={commit}>{t('param.save')}</button>
      </span>
    {/if}
    {#if userSet && !readOnly && !spec.multiple}
      <button type="button" class="link" onclick={() => pick(AUTOMATIC)}>{t('param.backTo', { label: automatic.toLowerCase() })}</button>
    {/if}
  </div>

  <details class="help">
    <summary>{t('param.more')} <span class="visually-hidden">{t('param.more.about', { label: spec.label })}</span></summary>
    {#if spec.details}<p>{spec.details}</p>{/if}
    <p class="muted flag"><code>{spec.flag || (spec.switches ?? []).map((s) => s.flag).join(' ')}</code> {t('param.default')} <code>{displayValue(spec.default)}</code>{#if spec.min !== undefined && numeric}{spec.max !== undefined ? t('param.range', { min: spec.min, max: spec.max }) : t('param.rangeFrom', { min: spec.min })}{/if}</p>
  </details>
</div>

<style>
  /* A setting is a sentence: its name and one line of help on the left, its control at the end. */
  .field {
    display: grid;
    grid-template-columns: minmax(0, 1fr) auto;
    align-items: start;
    gap: var(--s2) var(--s5);
    padding: var(--s4) 0;
    border-bottom: var(--edge) solid var(--line);
  }
  .field:last-child {
    border-bottom: none;
  }
  .what {
    min-width: 0;
  }
  .head {
    display: flex;
    align-items: center;
    gap: var(--s1) var(--s2);
    flex-wrap: wrap;
  }
  .label {
    font-weight: 600;
    font-size: var(--fs-body);
    cursor: default;
  }
  label.label {
    cursor: pointer;
  }
  .lead {
    margin: 2px 0 0;
    font-size: var(--fs-sm);
  }
  .effects {
    margin: var(--s1) 0 0;
    font-size: var(--fs-sm);
    color: var(--muted);
  }
  .effects dt,
  .effects dd {
    display: inline;
    margin: 0;
  }
  .effects dt {
    font-weight: 600;
    color: var(--text);
  }
  .warn-text {
    color: var(--warn);
  }
  .err {
    color: var(--err);
    font-size: var(--fs-sm);
    margin: var(--s1) 0 0;
  }
  /* The rest of the help comes after the control, so on a phone the field sits under its words. */
  .help {
    grid-column: 1;
    margin-top: calc(-1 * var(--s1));
    font-size: var(--fs-sm);
  }
  .help summary {
    cursor: pointer;
    color: var(--muted);
  }
  .help p {
    margin: var(--s1) 0;
    white-space: pre-line;
  }
  .flag {
    font-size: var(--fs-sm);
  }
  .control {
    display: flex;
    align-items: center;
    justify-content: flex-end;
    gap: var(--s2);
    flex-wrap: wrap;
    max-width: 24rem;
    min-height: 2.25rem;
  }
  .control select {
    max-width: 20rem;
  }
  .control input.wide {
    width: 100%;
    max-width: 40rem;
  }
  .ticks {
    display: grid;
    gap: var(--s1);
    margin: 0;
    padding: 0;
    border: 0;
  }
  .ticks label {
    display: flex;
    align-items: center;
    gap: var(--s2);
    min-height: 2rem;
    cursor: pointer;
  }
  .ticks label.off {
    color: var(--muted);
    cursor: default;
  }
  .typed {
    display: inline-flex;
    align-items: center;
    gap: var(--s2);
    flex-wrap: wrap;
  }
  .typed input {
    width: 8rem;
  }
  .link {
    border: 0;
    background: none;
    padding: 0;
    color: var(--accent-ink);
    font-size: var(--fs-sm);
    text-decoration: underline;
    cursor: pointer;
  }
  .badge.source.you {
    background: var(--accent-tint);
    border-color: transparent;
    color: var(--accent-ink);
  }
  .unit {
    font-size: var(--fs-sm);
  }
  /* A control that needs the width sits under the words, from the left. */
  .field.block .control {
    grid-column: 1 / -1;
    justify-content: flex-start;
    max-width: none;
  }
  .readonly {
    overflow-wrap: anywhere;
    text-align: right;
  }
  /* A phone: a field, a menu or a number goes under the words; a switch or a short choice keeps the
     end of the row. */
  @media (max-width: 640px) {
    .field:not(.inline) .control {
      grid-column: 1 / -1;
      justify-content: flex-start;
      max-width: none;
    }
    .control select {
      max-width: 100%;
    }
  }
</style>
