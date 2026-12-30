<script lang="ts">
  // One setting, drawn the same way wherever it appears: its name, a "?" that explains it (ParamHelp),
  // and one control; set by the person, what it adds to the command line. Words on the row itself are
  // only what went wrong with its value. A switch for on and off, a menu for the rest
  // (Automatic first, then the values that fit this machine, then one to type), ticks for devices that
  // may work together, a field for free text. A switch, a tick or a menu saves at once; a typed value by its button, Enter, or leaving the field.
  import { tick, untrack } from 'svelte';
  import { coerceInput, displayValue } from '../../lib/coerce';
  import { AUTOMATIC, CUSTOM, automaticNow, choiceOf, hasMenu, tickedIn, valueText, withTick } from '../../lib/schema';
  import type { ParamSpec, ParamValue, PlanDecision } from '../../lib/types';
  import { settings } from '../../stores/settings.svelte';
  import ParamHelp from './ParamHelp.svelte';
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
    flag = '',
    unmet = '',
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
    /** The value as a person types it on the command line. */
    flag?: string;
    /** Why the plan could not follow the person's value, and what runs instead. */
    unmet?: string;
    /** Which list of the page this row is in, where a row is on it twice: "Set by you" says whose value it is. */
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
        <span class="name">
          <label class="label" for={id}>{spec.label}</label>
          <ParamHelp {spec} {flag} why={userSet ? '' : (decision?.brief ?? '')} />
        </span>
        {#if userSet && !place}<span class="badge source you">{t('param.source.you')}</span>{/if}
      {/if}
      {#if showLevel && (spec.level === 'experimental' || spec.level === 'debug')}
        <span class="badge warn" title={t(`param.level.${spec.level}.title`)}>{t(`param.level.${spec.level}`)}</span>
      {/if}
      {#if spec.lossy}<span class="badge warn" title={t('param.lossy.title')}>{t('param.lossy')}</span>{/if}
      {#if needsReload}<span class="badge warn" title={t('param.reload.title')}>{t('param.reload')}</span>{/if}
    </div>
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
          {#if c.verdict?.why && userSet && ticked.includes(c.value)}<p class="lead warn-text">{c.verdict.why}</p>{/if}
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

  {#if userSet && flag && !readOnly}<div class="note"><code class="flag">{flag}</code></div>{/if}
  {#if chosen?.verdict?.why}<p class="lead warn-text">{chosen.verdict.why}</p>{/if}
  {#if unmet}<p class="lead warn-text" role="status">{unmet}</p>{/if}
  {#if typing && spec.file}<p class="lead muted">{t('param.file.typed')}</p>{/if}
  {#if localError || rejected}<p class="err" role="alert">{localError || rejected}</p>{/if}
</div>

<style>
  /* A setting is one line: its name on the left, its control at the end. Where the two do not fit, the
     control goes under the name; every other word has the whole width, never a column beside a control. */
  .field {
    display: flex;
    flex-wrap: wrap;
    align-items: center;
    gap: var(--s1) var(--s5);
    padding: var(--s4) 0;
    border-bottom: var(--edge) solid var(--line);
  }
  .field:last-child {
    border-bottom: none;
  }
  .what {
    flex: 1 1 auto;
    min-width: 0;
    max-width: 100%;
  }
  .field.inline .what {
    flex-basis: 0;
  }
  .field > :is(.lead, .err, .note) {
    flex: 0 0 100%;
    max-width: none;
    margin: 0;
  }
  .name {
    display: inline-flex;
    align-items: center;
    gap: var(--s2);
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
  .warn-text {
    color: var(--warn);
  }
  .err {
    color: var(--err);
    font-size: var(--fs-sm);
    margin: var(--s1) 0 0;
  }
  /* What the value adds to the command line. */
  .flag {
    font-size: var(--fs-sm);
    color: var(--muted);
    overflow-wrap: anywhere;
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
    flex-basis: 100%;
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
      flex-basis: 100%;
      justify-content: flex-start;
      max-width: none;
      /* Else a menu is as wide as its longest choice, and leaves the screen. */
      min-width: 0;
    }
    .control select {
      max-width: 100%;
    }
  }
</style>
