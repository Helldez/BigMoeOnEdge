<script lang="ts">
  import { untrack } from 'svelte';
  import { coerceInput, displayValue } from '../../lib/coerce';
  import { AUTOMATIC, automaticNow, choiceOf, choiceValues, multiSelected, multiValue, withBackend, differsFromPlan, helpParts, isDefault, specialLabel, typicalText, valueSource } from '../../lib/schema';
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

  // A row whose choices may hold together (the cards the answer is written on): ticked, not picked.
  // Automatic ticked leaves them to the plan and shows what it holds; ticking any other option makes
  // them the person's, starting from what was in force.
  let ticked = $derived(automatic && spec.multiple ? multiSelected(spec, value) : []);
  // "Processor only" (the row's empty_value) is in force: what is held names no device at all.
  let emptyOn = $derived(
    automatic && !!spec.multiple && spec.empty_value !== undefined && value !== undefined && String(value) === spec.empty_value,
  );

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

  // A small set of short choices reads as a segmented control; a longer or wordier one is a menu.
  let fewChoices = $derived(
    spec.type === 'choice' && !!spec.choices && spec.choices.length <= 3 && spec.choices.every((c) => c.label.length <= 14),
  );
  // The row is a sentence with its control at the end; a control that needs the width (a list of
  // devices to tick, a path) goes under the words instead. A switch or a choice stays at the end
  // even on a phone.
  let blockControl = $derived(automatic || (!readOnly && (spec.type === 'path' || spec.type === 'text')));
  let inlineControl = $derived(!readOnly && (spec.type === 'bool' || fewChoices));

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

<div class="field" class:modified class:block={blockControl} class:inline={inlineControl}>
  <div class="what">
    <div class="head">
      {#if readOnly}
        <span class="label">{spec.label}</span>
      {:else}
        <label class="label" for={id}>{spec.label}</label>
      {/if}
      {#if (showLevel && (spec.level === 'experimental' || spec.level === 'debug')) || spec.lossy || spec.scope === 'request' || needsReload || !readOnly}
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
      {/if}
    </div>
    {#if help.lead}
      <p class="lead muted">{help.lead}</p>
    {/if}
    {#if !readOnly && (named || usually || userSet)}
      <p class="meta">
        {#if named}<span class="named">= {named}</span>{/if}
        {#if usually}<span class="muted">{usually}</span>{/if}
        {@render undo()}
      </p>
    {/if}
    {#if localError || rejected}
      <p class="err" role="alert">{localError || rejected}</p>
    {/if}
  </div>

  <div class="control">
    {#if readOnly}
      <output id={id} class="readonly figure" tabindex="-1">{displayValue(value) || t('param.none')}</output>
    {:else if spec.type === 'bool'}
      <input
        id={id}
        type="checkbox"
        class="switch"
        role="switch"
        checked={value === true}
        onchange={(e) => commit(e.currentTarget.checked)}
      />
    {:else if automatic && spec.choices}
      <!-- Every row of devices is one list, drawn the same way: Automatic first, then each option;
           ticks where several may hold together, one pick otherwise. The processor alone is an
           option of its own (empty_label), never what unticking every card leaves. -->
      <fieldset class="ticks" id={id}>
        <legend class="visually-hidden">{spec.label}</legend>
        <label class="tick">
          <input
            type={spec.multiple ? 'checkbox' : 'radio'}
            name={id}
            checked={!userSet}
            onchange={(e) => (spec.multiple ? tickAutomatic(e.currentTarget.checked) : choose(AUTOMATIC))}
          />
          {automaticText}
        </label>
        {#if spec.multiple && spec.empty_label}
          <label class="tick" class:off={!userSet}>
            <input
              type="checkbox"
              checked={emptyOn}
              onchange={(e) => {
                if (e.currentTarget.checked) settings.set(spec.key, spec.empty_value ?? '');
                else e.currentTarget.checked = true; // a person leaves it by ticking a device or Automatic
              }}
            />
            {spec.empty_label}
          </label>
        {/if}
        {#if !spec.multiple && userSet && value !== undefined && !chosen}
          <label class="tick">
            <input type="radio" name={id} checked />
            {displayValue(value)}
          </label>
        {/if}
        {#each spec.choices as c (c.value)}
          {@const on = spec.multiple ? choiceValues(c).some((v) => ticked.includes(v)) : userSet && chosen?.value === c.value}
          <div class="tickrow">
            <label class="tick" class:off={!userSet}>
              <input
                type={spec.multiple ? 'checkbox' : 'radio'}
                name={id}
                checked={on}
                onchange={(e) => (spec.multiple ? tick(c, e.currentTarget.checked) : choose(c.value))}
              />
              {c.label}
            </label>
            {#if c.verdict?.badge}<span class="badge warn" title={c.verdict.why}>{c.verdict.badge}</span>{/if}
            {#if c.backends && c.backends.length > 1 && on && userSet}
              <Segmented
                options={c.backends}
                value={spec.multiple ? backendOf(c, ticked) : backendOf(c, [String(value)])}
                label={c.label}
                onchange={(v) => settings.set(spec.key, spec.multiple ? multiValue(spec, withBackend(spec, ticked, c, v)) : v)}
              />
            {/if}
          </div>
          {#if c.verdict?.why}<p class="muted verdict">{c.verdict.why}</p>{/if}
        {/each}
      </fieldset>
    {:else if spec.type === 'choice' && spec.choices && fewChoices}
      <Segmented
        {id}
        options={spec.choices.map((c) => ({ value: c.value, label: c.label }))}
        value={displayValue(value)}
        label={spec.label}
        onchange={(v) => commit(v)}
      />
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
        class="figure"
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
        class:figure={numeric}
        class:wide={spec.type === 'path' || spec.type === 'text'}
      />
      {#if numeric && spec.accepts_auto && draft.trim().toLowerCase() !== 'auto'}
        <button type="button" onclick={() => { draft = 'auto'; commit('auto'); settings.flush(); }}>{t('param.auto')}</button>
      {/if}
    {/if}
    {#if !readOnly && spec.unit && numeric}<span class="muted unit">{spec.unit}</span>{/if}
  </div>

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
  .badges {
    display: inline-flex;
    gap: var(--s1);
    flex-wrap: wrap;
  }
  .lead {
    margin: 2px 0 0;
    font-size: var(--fs-sm);
  }
  .meta {
    display: flex;
    flex-wrap: wrap;
    align-items: baseline;
    gap: var(--s1) var(--s3);
    margin: var(--s1) 0 0;
    font-size: var(--fs-sm);
  }
  .named {
    font-weight: 600;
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
  .control input[type='number'],
  .control input[type='text'] {
    width: 9rem;
  }
  .control input.wide {
    width: 100%;
    max-width: 40rem;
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
  .ticks {
    display: flex;
    flex-direction: column;
    gap: var(--s1);
    border: 0;
    margin: 0;
    padding: 0;
  }
  .tick {
    display: inline-flex;
    align-items: center;
    gap: var(--s2);
    cursor: pointer;
  }
  .tickrow {
    display: flex;
    align-items: center;
    gap: var(--s2);
    flex-wrap: wrap;
  }
  .verdict {
    margin: 0 0 var(--s1) 1.6rem;
    font-size: var(--fs-sm);
  }
  .tick.off {
    opacity: 0.6;
    cursor: default;
  }
  .badge.source.you,
  .badge.source.plan {
    background: var(--accent-tint);
    border-color: transparent;
    color: var(--accent-ink);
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
