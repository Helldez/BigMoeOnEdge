<script lang="ts">
  import { untrack } from 'svelte';
  import { coerceInput, displayValue } from '../../lib/coerce';
  import { AUTOMATIC, automaticNow, automaticSelection, choiceOf, choiceValues, multiSelected, multiValue, withBackend, differsFromPlan, helpParts, isDefault, specialLabel, typicalText, valueSource } from '../../lib/schema';
  import type { ParamChoice, ParamSpec, ParamValue, PlanDecision } from '../../lib/types';
  import { settings } from '../../stores/settings.svelte';
  import Segmented from './Segmented.svelte';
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
    /** Say when the row is experimental or a debug aid (Advanced settings, where those rows live). */
    showLevel?: boolean;
  } = $props();

  const id = $derived(`param-${spec.key}`);
  let draft = $state('');
  let localError = $state('');
  let focused = false;

  // Follow the server's value, except while the user is typing in this field.
  $effect(() => {
    const v = displayValue(value);
    untrack(() => {
      if (!focused) {
        draft = v;
        localError = '';
      }
    });
  });

  let modified = $derived(!isDefault(spec, value));
  let numeric = $derived(spec.type === 'int' || spec.type === 'float');
  let named = $derived(specialLabel(spec, value));
  let usually = $derived(typicalText(spec));
  let help = $derived(helpParts(spec.help ?? ''));
  // One chip says where the value came from; the plan's own value is offered when the person's
  // differs from it, and taking it is removing the person's value (the plan layer is beneath).
  let source = $derived(valueSource(userSet, decision));
  let planOffer = $derived(userSet && differsFromPlan(value, decision));
  let planText = $derived(decision?.value_text || decision?.value || '');
  // A row that offers "Automatic" (the machine's devices): selected until the person sets a value,
  // and taking it removes theirs, so the plan decides again.
  let automatic = $derived(spec.type === 'choice' && !!spec.automatic && !!spec.choices);
  let automaticText = $derived.by(() => {
    const label = spec.automatic_label || t('param.auto');
    const now = automaticNow(spec, value, decision);
    return now && !userSet ? t('param.automatic.now', { label, value: now }) : label;
  });

  // A device's value goes in as it is: a card's other backend is not one of the listed values.
  function choose(v: string) {
    if (v === AUTOMATIC) settings.reset(spec.key);
    else settings.set(spec.key, v);
  }

  // The choice in force (a card by whichever backend drives it) and, for a card two backends drive,
  // which of them: the value's own where it is one of them, else the one the card starts on.
  let chosen = $derived(automatic && !spec.multiple ? choiceOf(spec, value) : undefined);
  function backendOf(c: ParamChoice, held: string[]): string {
    return choiceValues(c).find((v) => held.includes(v)) ?? c.value;
  }
  function optionText(c: ParamChoice): string {
    return c.verdict?.badge ? `${c.label} (${c.verdict.badge})` : c.label;
  }

  // A row whose choices may hold together (the cards the answer is written on): ticked, not picked.
  // Automatic ticked leaves them to the plan and shows what it holds; unticked, they are the person's,
  // starting from what was in force.
  let ticked = $derived(automatic && spec.multiple ? multiSelected(spec, value) : []);

  function tickAutomatic(on: boolean) {
    if (on) settings.reset(spec.key);
    else settings.set(spec.key, multiValue(spec, ticked));
  }

  function tick(c: ParamChoice, on: boolean) {
    const mine = choiceValues(c);
    const next = on ? [...ticked, c.value] : ticked.filter((x) => !mine.includes(x) && x !== c.value);
    settings.set(spec.key, multiValue(spec, next));
  }
  let sourceTitle = $derived(
    source === 'you'
      ? 'You set this value; defaults and plans do not change it'
      : source === 'plan'
        ? decision?.brief || decision?.reason || ''
        : `The server's default: ${displayValue(spec.default)}`,
  );

  function commit(raw: string | boolean) {
    const r = coerceInput(spec, raw);
    if (!r.ok) {
      localError = r.error;
      return;
    }
    localError = '';
    settings.set(spec.key, r.value);
  }

  function onText(e: Event & { currentTarget: HTMLInputElement }) {
    draft = e.currentTarget.value;
    commit(draft);
  }

  function onBlur() {
    focused = false;
    settings.flush();
  }

</script>

{#snippet undo()}
  {#if planOffer}
    <button type="button" class="link" onclick={() => settings.reset(spec.key)}>{planText ? t('param.usePlan.value', { value: planText }) : t('param.usePlan')}</button>
  {:else if userSet && decision && source === 'you' && (decision.group ?? 'set') === 'set'}
    <button type="button" class="link" onclick={() => settings.reset(spec.key)}>{t('param.letPlan')}</button>
  {:else if userSet}
    <button type="button" class="link" onclick={() => settings.reset(spec.key)}>{t('param.reset')}</button>
  {/if}
{/snippet}

<div class="field" class:modified>
  <div class="head">
    {#if readOnly}
      <span class="label">{spec.label}</span>
    {:else if spec.type === 'bool'}
      <label class="toggle">
        <input
          id={id}
          type="checkbox"
          class="switch"
          role="switch"
          checked={value === true}
          onchange={(e) => commit(e.currentTarget.checked)}
        />
        <span class="label">{spec.label}</span>
      </label>
    {:else}
      <label class="label" for={id}>{spec.label}</label>
    {/if}
    <span class="badges">
      {#if showLevel && (spec.level === 'experimental' || spec.level === 'debug')}
        <span class="badge warn" title={t(`param.level.${spec.level}.title`)}>{t(`param.level.${spec.level}`)}</span>
      {/if}
      {#if spec.lossy}<span class="badge warn" title={t('param.lossy.title')}>{t('param.lossy')}</span>{/if}
      {#if spec.scope === 'request'}<span class="badge info" title={t('param.request.title')}>{t('param.request')}</span>{/if}
      {#if needsReload}<span class="badge warn" title={t('param.reload.title')}>{t('param.reload')}</span>{/if}
      {#if !readOnly}
        <span class="badge source {source}" title={sourceTitle}>{t(`param.source.${source === 'you' || source === 'plan' ? source : 'default'}`)}</span>
      {/if}
    </span>
  </div>

  {#if readOnly}
    <div class="control">
      <output id={id} class="readonly figure" tabindex="-1">{displayValue(value) || t('param.none')}</output>
    </div>
  {:else if spec.type !== 'bool'}
    <div class="control">
      {#if automatic && spec.multiple && spec.choices}
        <fieldset class="ticks" id={id}>
          <legend class="visually-hidden">{spec.label}</legend>
          <label class="tick">
            <input type="checkbox" checked={!userSet} onchange={(e) => tickAutomatic(e.currentTarget.checked)} />
            {automaticText}
          </label>
          {#each spec.choices as c (c.value)}
            {@const on = choiceValues(c).some((v) => ticked.includes(v))}
            <div class="tickrow">
              <label class="tick" class:off={!userSet}>
                <input type="checkbox" checked={on} disabled={!userSet} onchange={(e) => tick(c, e.currentTarget.checked)} />
                {c.label}
              </label>
              {#if c.verdict?.badge}<span class="badge warn" title={c.verdict.why}>{c.verdict.badge}</span>{/if}
              {#if c.backends && c.backends.length > 1 && on && userSet}
                <Segmented
                  options={c.backends}
                  value={backendOf(c, ticked)}
                  label={c.label}
                  onchange={(v) => settings.set(spec.key, multiValue(spec, withBackend(spec, ticked, c, v)))}
                />
              {/if}
            </div>
            {#if c.verdict?.why}<p class="muted verdict">{c.verdict.why}</p>{/if}
          {/each}
          {#if userSet && ticked.length === 0 && spec.empty_label}<span class="muted">{spec.empty_label}</span>{/if}
        </fieldset>
      {:else if automatic && spec.choices}
        <select id={id} value={userSet ? (chosen?.value ?? String(value)) : automaticSelection(false, value)} onchange={(e) => choose(e.currentTarget.value)}>
          <option value={AUTOMATIC}>{automaticText}</option>
          {#if userSet && value !== undefined && !chosen}
            <option value={String(value)}>{displayValue(value)}</option>
          {/if}
          {#each spec.choices as c (c.value)}
            <option value={c.value}>{optionText(c)}</option>
          {/each}
        </select>
        {#if userSet && chosen?.backends && chosen.backends.length > 1}
          <Segmented
            options={chosen.backends}
            value={backendOf(chosen, [String(value)])}
            label={chosen.label}
            onchange={(v) => settings.set(spec.key, v)}
          />
        {/if}
        {#if userSet && chosen?.verdict?.why}<p class="muted verdict">{chosen.verdict.why}</p>{/if}
      {:else if spec.type === 'choice' && spec.choices}
        <select id={id} value={displayValue(value)} onchange={(e) => commit(e.currentTarget.value)}>
          {#each spec.choices as c (c.value)}
            <option value={c.value}>{c.label}</option>
          {/each}
        </select>
      {:else if numeric && !spec.accepts_auto}
        <input
          id={id}
          type="number"
          min={spec.min}
          max={spec.max}
          step={spec.type === 'int' ? 1 : 'any'}
          value={draft}
          oninput={onText}
          onfocus={() => (focused = true)}
          onblur={onBlur}
        />
      {:else}
        <input
          id={id}
          type="text"
          inputmode={numeric ? 'decimal' : undefined}
          placeholder={numeric ? t('param.numberOrAuto') : ''}
          value={draft}
          oninput={onText}
          onfocus={() => (focused = true)}
          onblur={onBlur}
          class:wide={spec.type === 'path' || spec.type === 'text'}
        />
        {#if numeric && spec.accepts_auto && draft.trim().toLowerCase() !== 'auto'}
          <button type="button" onclick={() => { draft = 'auto'; commit('auto'); settings.flush(); }}>{t('param.auto')}</button>
        {/if}
      {/if}
      {#if spec.unit && numeric}<span class="muted unit">{spec.unit}</span>{/if}
      {#if named}<span class="named">= {named}</span>{/if}
      {#if usually}<span class="muted range">{usually}</span>{/if}
      {@render undo()}
    </div>
  {:else if userSet}
    <div class="control">{@render undo()}</div>
  {/if}

  {#if localError || rejected}
    <p class="err" role="alert">{localError || rejected}</p>
  {/if}
  {#if help.lead}
    <p class="lead muted">{help.lead}</p>
  {/if}
  <details class="help">
    <summary>{t('param.more')} <span class="visually-hidden">{t('param.more.about', { label: spec.label })}</span></summary>
    {#if help.rest}<p>{help.rest}</p>{/if}
    {#if spec.details}<p>{spec.details}</p>{/if}
    {#if spec.special?.length}
      <p>{spec.special.map((s) => `${displayValue(s.value)} = ${s.label}`).join('; ')}</p>
    {/if}
    <p class="muted flag"><code>{spec.flag || (spec.switches ?? []).map((s) => s.flag).join(' ')}</code> {t('param.default')} <code>{displayValue(spec.default)}</code>{#if spec.min !== undefined && numeric}{spec.max !== undefined ? t('param.range', { min: spec.min, max: spec.max }) : t('param.rangeFrom', { min: spec.min })}{/if}</p>
  </details>
</div>

<style>
  .field {
    padding: 0.65rem 0;
    border-bottom: 1px solid var(--line);
    border-left: 2px solid transparent;
    padding-left: var(--s3);
  }
  .field.modified {
    border-left-color: var(--accent);
  }
  .head {
    display: flex;
    align-items: center;
    gap: 0.5rem 0.75rem;
    flex-wrap: wrap;
  }
  .label {
    font-weight: 600;
  }
  .toggle {
    display: inline-flex;
    align-items: center;
    gap: 0.5rem;
    cursor: pointer;
  }
  .badges {
    display: inline-flex;
    gap: 0.3rem;
    flex-wrap: wrap;
  }
  .control {
    display: flex;
    align-items: center;
    gap: 0.5rem;
    flex-wrap: wrap;
    margin-top: 0.35rem;
  }
  .ticks {
    display: flex;
    flex-direction: column;
    gap: 0.25rem;
    border: 0;
    margin: 0;
    padding: 0;
  }
  .tick {
    display: inline-flex;
    align-items: center;
    gap: 0.4rem;
    cursor: pointer;
  }
  .tickrow {
    display: flex;
    align-items: center;
    gap: 0.5rem;
    flex-wrap: wrap;
  }
  .verdict {
    margin: 0 0 0.2rem 1.6rem;
    font-size: 0.8rem;
  }
  .tick.off {
    opacity: 0.6;
    cursor: default;
  }
  .control input[type='number'],
  .control input[type='text'] {
    width: 12rem;
  }
  .control input.wide {
    width: 100%;
    max-width: 40rem;
  }
  .range,
  .unit {
    font-size: 0.8rem;
  }
  .named {
    font-size: 0.85rem;
    font-weight: 600;
  }
  .lead {
    margin: 0.3rem 0 0;
    font-size: 0.85rem;
  }
  .err {
    color: var(--err);
    font-size: 0.85rem;
    margin: 0.3rem 0 0;
  }
  .help {
    margin-top: 0.3rem;
    font-size: 0.85rem;
  }
  .help summary {
    cursor: pointer;
    color: var(--muted);
  }
  .help p {
    margin: 0.3rem 0;
    white-space: pre-line;
  }
  .flag {
    font-size: 0.8rem;
  }
  .badge.source.you,
  .badge.source.plan {
    background: var(--accent-tint);
    border-color: transparent;
    color: var(--accent-ink);
  }
  .readonly {
    overflow-wrap: anywhere;
  }
</style>
