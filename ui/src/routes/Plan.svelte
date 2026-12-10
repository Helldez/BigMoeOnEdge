<script lang="ts">
  // The machine as the plan uses it: the verdict in one sentence beside Measure again and Apply plan,
  // then the stage (storage, memory, every device, the speed of the last answer, joined by flows
  // in their role colours), then the plan in detail as tabs: the choices to change, the last runs,
  // and why the plan is what it is. One layout for every machine (docs/screens.md): each block is a
  // list of whatever the plan holds. The plan itself lives in the server store, which reads it
  // again when a session opens and when a turn ends, so this page only draws it.
  import { onMount } from 'svelte';
  import { COPIED_FEEDBACK_MS, copyText } from '../lib/clipboard';
  import PlanDecisions from '../components/plan/PlanDecisions.svelte';
  import PlanProgress from '../components/plan/PlanProgress.svelte';
  import MachineStory from '../components/machine/MachineStory.svelte';
  import MemoryBand from '../components/machine/MemoryBand.svelte';
  import DeviceBoard from '../components/machine/DeviceBoard.svelte';
  import DecisionWizard from '../components/machine/DecisionWizard.svelte';
  import RecentRuns from '../components/machine/RecentRuns.svelte';
  import { api, isStopped } from '../lib/api';
  import { commandLine } from '../lib/format';
  import { appliedChanges, diagnosticText, planDecisions, type AppliedChange } from '../lib/plan';
  import { href, settingHref } from '../lib/route';
  import { server } from '../stores/server.svelte';
  import { router } from '../stores/router.svelte';

  let error = $state('');
  let applying = $state(false);
  let applied = $state<AppliedChange[] | null>(null);

  async function measure() {
    error = '';
    applied = null;
    await server.measurePlan();
  }

  async function apply() {
    applying = true;
    applied = null;
    error = '';
    const before = { ...(server.config?.values ?? {}) };
    try {
      // Applying is using: the plan's model runs on it now. Whether that needs a load (nothing open,
      // another model open, a value taken only at load moved) is the server's decision.
      const cfg = await api.applyPlan({ load: true });
      server.setConfig(cfg);
      applied = appliedChanges(before, cfg.values, server.params ?? []);
    } catch (e) {
      if (!isStopped(e)) error = e instanceof Error ? e.message : String(e);
    } finally {
      applying = false;
    }
  }

  let savingAuto = $state(false);
  async function setAuto(on: boolean) {
    savingAuto = true;
    error = '';
    try {
      server.setConfig(await api.updateConfig({ auto_plan: on }));
    } catch (e) {
      error = e instanceof Error ? e.message : String(e);
    } finally {
      savingAuto = false;
    }
  }

  // The store reads the plan when it reaches the server; a page opened before that asks once.
  onMount(() => {
    if (!server.plan && server.connected) server.refreshPlan();
  });

  const plan = $derived(server.plan);
  // While a model loads, the plan the server holds is the previous session's: this load's comes
  // when the session opens.
  const loading = $derived(server.info?.state === 'loading' || server.info?.state === 'planning');
  // The model the page is about: the one the shown plan measured, else the one a load would open.
  const modelPath = $derived(
    (plan?.available ? plan.model : '') || String(server.config?.values?.model ?? '') || server.info?.model?.path || '',
  );
  const modelName = $derived(modelPath.split(/[\\/]/).pop() ?? '');
  const measuring = $derived(server.measuring);
  const avail = $derived(plan?.available && !plan.error ? plan : null);
  const showProgress = $derived(measuring || server.planProgress !== null);
  // One banner for whatever went wrong: the request, Apply, or a plan the server could not make.
  const shownError = $derived(error || server.planError || (plan?.available ? (plan.error ?? '') : ''));
  // With nothing to show, what the settings carry from the last applied plan: never an empty page.
  const carried = $derived(planDecisions(server.config?.plan));
  const showCarried = $derived(!server.ready && carried.length > 0 && (!plan || !plan.available || plan.none || !!plan.error));

  // The planner's whole account stays in the API for a bug report; it is copied, not shown.
  let diag = $state<'idle' | 'ok' | 'failed'>('idle');
  async function copyDiagnostic() {
    if (!avail) return;
    try {
      await copyText(diagnosticText(avail.args ?? [], avail.explain ?? ''));
      diag = 'ok';
    } catch {
      diag = 'failed';
    }
    setTimeout(() => (diag = diag === 'ok' ? 'idle' : diag), COPIED_FEEDBACK_MS);
  }
  // The plan in detail, one view at a time: the choices to change, the runs it made, its reasons.
  // Why the plan is what it is reads under the board, never behind a tab: the tabs are what a
  // person does next with it.
  const TABS = ['choices', 'runs'] as const;
  let tab = $state<(typeof TABS)[number]>('choices');
  // A link to one setting opens the choices, where its step is.
  $effect(() => {
    if (router.target) tab = 'choices';
  });
  function tabKey(e: KeyboardEvent) {
    const step = e.key === 'ArrowRight' ? 1 : e.key === 'ArrowLeft' ? -1 : 0;
    if (!step) return;
    e.preventDefault();
    tab = TABS[(TABS.indexOf(tab) + step + TABS.length) % TABS.length];
    document.getElementById(`mtab-${tab}`)?.focus();
  }
  const PLANNING_DOC = 'https://github.com/Helldez/BigMoeOnEdge/blob/main/docs/hardware-planning.md';
  import { t, tp } from '../lib/text';
</script>

<div class="page-col wide">
<header class="head">
  <div class="title">
    <h1>{t('machine.title')}</h1>
    <p class="verdict">{avail?.summary?.sentence || t('machine.lead')}</p>
    {#if modelName}
      <p class="for">
        <span>{t('plan.for')} <strong title={modelPath}>{modelName}</strong></span>
        <a href={href('models')}>{t('plan.change')}</a>
        {#if avail}
          {#if loading}
            <span class="badge">{t('plan.badge.before')}</span>
          {:else if avail.from_last_load}
            <span class="badge">{t('plan.badge.runs')}</span>
          {:else if avail.cached}
            <span class="badge">{t('plan.badge.last')}</span>
          {/if}
        {/if}
      </p>
    {:else if !avail?.none}
      <!-- With no measurement either, the card below says it and gives the way to a model. -->
      <p class="for muted">{t('plan.noModel')}</p>
    {/if}
  </div>
  <!-- Measure again and Apply only once there is a measured plan for a model: before that, the card
       below says what to do first. -->
  {#if avail && !avail.none && modelPath}
    <div class="actions">
      <button type="button" onclick={measure} disabled={measuring}>{measuring ? t('plan.measuring') : t('plan.measureAgain')}</button>
      <button type="button" class="primary" onclick={apply} disabled={applying || measuring} title={t('plan.apply.help')}>{t('plan.apply')}</button>
    </div>
  {/if}
</header>

{#if plan?.available}
  <label class="auto">
    <input
      type="checkbox"
      class="switch"
      role="switch"
      checked={server.config?.auto_plan ?? false}
      disabled={savingAuto}
      onchange={(e) => setAuto((e.currentTarget as HTMLInputElement).checked)}
    />
    <span><strong>{t('plan.auto')}</strong>{t('plan.auto.help')}</span>
  </label>
{/if}

{#if applied}
  <div class="banner ok applied" role="status">
    {#if applied.length === 0}
      <p>{t('plan.applied.none')}</p>
    {:else}
      <p>{tp('plan.applied', applied.length)}</p>
      <ul>
        {#each applied as c (c.key)}
          <li><a href={settingHref(c.key)}>{c.label}</a> <span class="muted figure">{c.from}</span> → <span class="figure">{c.to}</span></li>
        {/each}
      </ul>
    {/if}
  </div>
{/if}

{#if shownError}
  <div class="banner error" role="alert">
    <span>{shownError}</span>
    <button type="button" onclick={measure} disabled={measuring}>{measuring ? t('plan.measuring') : t('plan.measureAgain')}</button>
  </div>
{/if}

{#if showProgress}
  <PlanProgress progress={server.planProgress} />
{/if}

{#if !plan}
  {#if !shownError && !showProgress}<div class="skel" aria-hidden="true"><span class="skeleton"></span><span class="skeleton"></span></div>{/if}
{:else if !plan.available}
  <div class="card">
    <p><strong>{t('plan.unavailable')}</strong></p>
    <p class="muted">{plan.reason}</p>
    <p>{t('plan.unavailable.help')} <a href="#/settings">{t('nav.settings')}</a>.</p>
  </div>
{:else}
  {#if plan.none}
    <section class="card summary">
      <p class="sentence">{t('plan.notMeasured')}</p>
      {#if modelPath}
        <p class="muted">{t('plan.measureFor', { name: modelName })}</p>
        <div class="apply">
          <button type="button" class="primary" onclick={measure} disabled={measuring}>{measuring ? t('plan.measuring') : t('plan.measure')}</button>
        </div>
      {:else}
        <!-- A plan is for one model: with none chosen, measuring has nothing to plan for. -->
        <p class="muted">{t('plan.measureNeedsModel')}</p>
        <div class="apply"><a class="button primary" href={href('models')}>{t('plan.chooseModel')}</a></div>
      {/if}
    </section>
  {:else if avail}
    {#if avail.warning}<p class="banner warn" role="status">{avail.warning}</p>{/if}
    {#if loading}<p class="muted" role="status">{t('plan.loading')}</p>{/if}

    <DeviceBoard plan={avail} />

    <section class="why" aria-labelledby="why-title">
      <h2 id="why-title">{t('machine.why')}</h2>
      <MachineStory plan={avail} />
      {#if avail.host}
        <div class="card band"><MemoryBand plan={avail} /></div>
      {/if}
    </section>

    <div class="tabs" role="tablist" aria-label={t('machine.tabs')}>
      {#each TABS as k (k)}
        <button
          type="button"
          role="tab"
          id="mtab-{k}"
          aria-selected={tab === k}
          aria-controls="mpanel-{k}"
          tabindex={tab === k ? 0 : -1}
          onclick={() => (tab = k)}
          onkeydown={tabKey}>{t(`machine.tab.${k}`)}</button
        >
      {/each}
    </div>

    <div class="panel" role="tabpanel" tabindex="0" id="mpanel-choices" aria-labelledby="mtab-choices" hidden={tab !== 'choices'}>
      <DecisionWizard plan={avail} target={router.target} />
      <p class="muted foot">{t('plan.apply')}: {t('plan.apply.help')}</p>
    </div>
    <div class="panel" role="tabpanel" tabindex="0" id="mpanel-runs" aria-labelledby="mtab-runs" hidden={tab !== 'runs'}>
      <RecentRuns />
    </div>

    <details class="dev">
      <summary>{t('machine.dev')}</summary>
      {#if avail.not_applicable?.length}
        <p class="warn-text">{t('plan.notApplicable')} {avail.not_applicable.join(', ')}</p>
      {/if}
      {#if avail.args?.length}
        <h3>{t('plan.section.command')}</h3>
        <pre>{commandLine(avail.args)}</pre>
      {/if}
      <div class="apply diag">
        <button type="button" onclick={copyDiagnostic}>{t('plan.diagnostic')}</button>
        <span class="muted">{t('plan.diagnostic.help')}</span>
        {#if diag === 'ok'}<span class="ok-text" role="status">{t('plan.diagnostic.copied')}</span>{/if}
        <a class="doc" href={PLANNING_DOC} target="_blank" rel="noopener noreferrer">{t('plan.howItDecides')}</a>
      </div>
      {#if diag === 'failed'}
        <div class="banner warn">
          <span>{t('plan.clipboard')}</span>
          <pre class="cmd">{diagnosticText(avail.args ?? [], avail.explain ?? '')}</pre>
        </div>
      {/if}
    </details>
  {/if}
{/if}

{#if showCarried}
  <h2>{t('plan.carried')}</h2>
  <p class="muted">{t('plan.carried.help')}</p>
  <PlanDecisions decisions={carried} />
{/if}

</div>

<style>
  .wide {
    max-width: 78rem;
  }
  .head {
    display: flex;
    align-items: flex-start;
    justify-content: space-between;
    gap: var(--s3) var(--s5);
    flex-wrap: wrap;
    margin-bottom: var(--s4);
  }
  .title {
    flex: 1 1 28rem;
    min-width: 0;
  }
  .title h1 {
    margin: 0;
  }
  .verdict {
    margin: var(--s1) 0 0;
    font-size: 1.0625rem;
    color: var(--muted);
    max-width: 60ch;
    text-wrap: pretty;
  }
  .for {
    display: flex;
    flex-wrap: wrap;
    align-items: center;
    gap: var(--s1) var(--s3);
    margin: var(--s2) 0 0;
    font-size: 0.875rem;
    overflow-wrap: anywhere;
  }
  .actions {
    display: flex;
    gap: var(--s2);
    flex-wrap: wrap;
  }
  .auto {
    display: flex;
    gap: 0.6rem;
    align-items: flex-start;
    margin: 0 0 var(--s5);
    font-size: 0.9375rem;
  }
  .auto input {
    margin-top: 0.125rem;
  }
  .applied {
    flex-direction: column;
    align-items: flex-start;
  }
  .applied p {
    margin: 0;
  }
  .applied ul {
    margin: 0.3rem 0 0;
    padding-left: 1.2rem;
  }
  .tabs {
    display: flex;
    gap: var(--s1);
    margin: var(--s6) 0 0;
    border-bottom: var(--edge) solid var(--line);
    overflow-x: auto;
  }
  .tabs button {
    border: none;
    border-radius: 0;
    background: none;
    min-height: 2.75rem;
    padding: 0 var(--s3);
    color: var(--muted);
    font-weight: 550;
    border-bottom: 2px solid transparent;
    margin-bottom: -1px;
  }
  .tabs button:hover:not(:disabled) {
    background: none;
    color: var(--text);
  }
  .tabs button[aria-selected='true'] {
    color: var(--text);
    border-bottom-color: var(--text);
  }
  .panel {
    padding-top: var(--s2);
  }
  .why {
    display: flex;
    flex-direction: column;
    gap: var(--s4);
    margin-top: var(--s5);
  }
  .why h2 {
    margin: 0;
    font-size: 1.125rem;
  }
  /* A panel not shown stays mounted (an open change keeps its draft) but takes no room. */
  .panel[hidden] {
    display: none;
  }
  .foot {
    margin: var(--s3) 0 0;
    font-size: 0.875rem;
  }
  .dev {
    margin-top: var(--s6);
  }
  .dev summary {
    cursor: pointer;
    color: var(--muted);
  }
  .skel {
    display: flex;
    flex-direction: column;
    gap: var(--s3);
  }
  .skel .skeleton {
    height: 9rem;
    border-radius: var(--radius);
  }
  .summary {
    display: flex;
    flex-direction: column;
    align-items: flex-start;
    gap: 0.75rem;
  }
  .sentence {
    margin: 0;
    font-size: 1.375rem;
    font-weight: 600;
    letter-spacing: -0.01em;
    line-height: 1.25;
    max-width: 34ch;
    text-wrap: balance;
  }
  .doc {
    font-size: 0.9rem;
  }
  .diag {
    margin-top: 0.75rem;
  }
  .cmd {
    width: 100%;
    white-space: pre-wrap;
    overflow-wrap: anywhere;
    user-select: all;
    margin: 0;
    max-height: 16rem;
    overflow: auto;
  }
  .apply {
    display: flex;
    align-items: center;
    gap: 0.75rem;
    flex-wrap: wrap;
  }
  .warn-text {
    color: var(--warn);
    margin: 0;
  }
  .ok-text {
    color: var(--ok);
    margin: 0;
  }
  @media (max-width: 640px) {
    .actions {
      width: 100%;
    }
    .actions button {
      flex: 1;
      min-height: 2.75rem;
    }
  }
</style>
