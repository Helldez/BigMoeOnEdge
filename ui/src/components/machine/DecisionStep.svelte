<script lang="ts">
  // One decision of the plan as a step a person may change: what was decided and why, then, opened,
  // a value to try, what the plan says that value does (speed, memory, quality, what else moves),
  // and the choice to keep it as their own setting or leave the plan's. The planner prices the
  // change on the facts it measured: nothing is kept until the person says so.
  import TryValue from './TryValue.svelte';
  import EffectList from './EffectList.svelte';
  import { api } from '../../lib/api';
  import { worstTone, type Step } from '../../lib/machine';
  import type { PlanTry } from '../../lib/types';
  import { server } from '../../stores/server.svelte';
  import { t } from '../../lib/text';

  let { step, onKept }: { step: Step; onKept: (msg: string) => void } = $props();

  let open = $state(false);
  let draft = $state('');
  let tried = $state<PlanTry | null>(null);
  let busy = $state(false);
  let error = $state('');

  const d = $derived(step.decision);
  const source = $derived(step.yours ? 'operator' : d.source);
  function start() {
    open = true;
    draft = d.value;
    tried = null;
    error = '';
  }
  async function tryIt() {
    busy = true;
    error = '';
    try {
      tried = await api.tryPlan({ [step.spec.key]: draft });
    } catch (e) {
      error = e instanceof Error ? e.message : String(e);
      tried = null;
    } finally {
      busy = false;
    }
  }
  // A value settles a moment after the last change, then the plan is asked: the answer follows the slider.
  let timer: ReturnType<typeof setTimeout> | undefined;
  $effect(() => {
    const v = draft;
    if (!open || v === '' || v === d.value) return;
    clearTimeout(timer);
    timer = setTimeout(tryIt, 350);
    return () => clearTimeout(timer);
  });
  async function keep() {
    busy = true;
    try {
      server.setConfig(await api.updateConfig({ values: { [step.spec.key]: draft } }));
      open = false;
      onKept(t('machine.kept', { label: step.spec.label }));
    } catch (e) {
      error = e instanceof Error ? e.message : String(e);
    } finally {
      busy = false;
    }
  }
  async function backToAuto() {
    busy = true;
    try {
      server.setConfig(await api.updateConfig({ reset: [step.spec.key] }));
      open = false;
      onKept(t('machine.reset', { label: step.spec.label }));
    } catch (e) {
      error = e instanceof Error ? e.message : String(e);
    } finally {
      busy = false;
    }
  }
  const tone = $derived(tried ? worstTone(tried.effects) : '');
</script>

<li class="step" class:open id="step-{step.spec.key}">
  <div class="what">
    <h3>{step.spec.label}</h3>
    <p class="brief">{d.brief}</p>
  </div>
  <span class="value figure">{d.now_text || d.value_text || d.value}</span>
  <span class="src {source}">{t(`machine.source.${source}`)}</span>
  <span class="act">
    {#if !open}<button type="button" class="small change" onclick={start}>{t('machine.change')}</button>{/if}
  </span>
  {#if open}
    <div class="editor {tone}">
      {#if step.spec.help}<p class="help">{step.spec.help}</p>{/if}
      <TryValue spec={step.spec} bind:value={draft} />
      {#if busy && !tried}<p class="muted"><span class="spinner" aria-hidden="true"></span>{t('machine.asking')}</p>{/if}
      {#if error}<p class="err-text" role="alert">{error}</p>{/if}
      {#if tried}
        <div class="answer" aria-live="polite">
          <p class="lead">{t('machine.wouldBe')} <strong>{tried.summary?.sentence}</strong></p>
          <EffectList effects={tried.effects} />
        </div>
      {/if}
      <div class="actions">
        <button type="button" class="primary" disabled={busy || !tried || draft === d.value} onclick={keep}>{t('machine.keep')}</button>
        {#if step.yours}<button type="button" disabled={busy} onclick={backToAuto}>{t('machine.backToAuto')}</button>{/if}
        <button type="button" class="ghost" onclick={() => (open = false)}>{t('machine.cancel')}</button>
        {#if step.spec.lossy}<span class="warn-text">{t('machine.lossy')}</span>{/if}
      </div>
    </div>
  {/if}
</li>

<style>
  /* One row of the choices table: the decision and its one-line reason, its value, where it came
     from, and Change. Opened, the row grows the setting's own control and the plan's price for it. */
  .step {
    display: grid;
    grid-template-columns: minmax(0, 1fr) minmax(7rem, 13rem) 8.5rem 6rem;
    gap: var(--s1) var(--s4);
    align-items: center;
    padding: var(--s3) 0;
    border-bottom: var(--edge) solid var(--line);
  }
  .what {
    min-width: 0;
  }
  h3 {
    margin: 0;
    font-size: 1rem;
    font-weight: 600;
  }
  .brief {
    margin: 0.125rem 0 0;
    color: var(--muted);
    font-size: 0.875rem;
    line-height: 1.4;
  }
  .value {
    font-weight: 650;
    overflow-wrap: anywhere;
  }
  .src {
    font-size: 0.875rem;
    color: var(--muted);
  }
  .src.measured {
    color: var(--ok);
  }
  .src.operator {
    color: var(--text);
    font-weight: 600;
  }
  .act {
    justify-self: end;
  }
  .editor {
    grid-column: 1 / -1;
    margin-top: var(--s2);
    padding: var(--s4);
    border-radius: var(--radius-sm);
    background: var(--surface-2);
    border-left: 3px solid var(--line-strong);
    display: flex;
    flex-direction: column;
    gap: var(--s3);
  }
  .editor.ok {
    border-left-color: var(--ok);
  }
  .editor.warn {
    border-left-color: var(--warn);
  }
  .editor.err {
    border-left-color: var(--err);
  }
  .help {
    margin: 0;
    font-size: 0.875rem;
  }
  .answer {
    display: flex;
    flex-direction: column;
    gap: var(--s2);
  }
  .lead {
    margin: 0;
    font-size: 0.9rem;
  }
  .actions {
    display: flex;
    gap: var(--s2);
    align-items: center;
    flex-wrap: wrap;
  }
  .warn-text {
    color: var(--warn);
    font-size: 0.85rem;
  }
  .err-text {
    color: var(--err);
    margin: 0;
  }
  @media (max-width: 720px) {
    .step {
      grid-template-columns: minmax(0, 1fr) auto;
      grid-template-areas: 'what what' 'value act' 'src act';
    }
    .what {
      grid-area: what;
    }
    .value {
      grid-area: value;
    }
    .src {
      grid-area: src;
    }
    .act {
      grid-area: act;
    }
    .change {
      min-height: 2.75rem;
    }
  }
</style>
