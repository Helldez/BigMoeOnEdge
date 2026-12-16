<script lang="ts">
  // The first run (docs/screens.md, "First run"): one path to the first private answer, in three
  // plain steps, machine first. Step one is this computer as the planner found it: what it can hold
  // in memory (the planner's figure, or a plain "not measured yet"), its parts as pictures, and,
  // where a graphics pack applies and is missing, the pack to install (or the processor). Step two
  // picks a model from the same table the Models screen shows; step three downloads it with the
  // time left, and the model loads by itself when the download ends; the conversation opens with a
  // few questions to try. Skip and "Already have gguf files?" stay one click away throughout.
  import { onMount, untrack } from 'svelte';
  import Icon from '../components/Icon.svelte';
  import Moe from '../components/Moe.svelte';
  import DownloadStep from '../components/setup/DownloadStep.svelte';
  import GraphicsPackStep from '../components/setup/GraphicsPackStep.svelte';
  import MachineStep from '../components/setup/MachineStep.svelte';
  import PickStep from '../components/setup/PickStep.svelte';
  import StartStep from '../components/setup/StartStep.svelte';
  import { advisor } from '../stores/advisor.svelte';
  import { api, isStopped, errorText } from '../lib/api';
  import type { Backends } from '../lib/agent';
  import { agentApi } from '../lib/agentApi';
  import { desktop, isDesktop } from '../lib/desktop';
  import { graphicsState } from '../lib/graphics';
  import { readProgress, type Progress } from '../lib/progressEvent';
  import { libraryRows, recommendedEntry, setupChoices } from '../lib/library';
  import type { LogoMood } from '../lib/logo';
  import { href, keyHref } from '../lib/route';
  import type { CatalogEntry } from '../lib/types';
  import { agent } from '../stores/agent.svelte';
  import { t } from '../lib/text';
  import { server } from '../stores/server.svelte';
  import { library } from '../stores/library.svelte';

  let data = $derived(library.data);
  let error = $derived(library.error);
  const refresh = () => library.refresh();
  let pick = $state('');
  let busy = $state(false);
  let actionError = $state('');

  // The graphics: read with the release feed, since a first run is online anyway (it downloads a
  // model), so the pack a card needs is known before the model is picked.
  let backends = $state<Backends | null>(null);
  async function readBackends(fromNetwork: boolean) {
    try {
      backends = await agentApi.backends(fromNetwork);
    } catch {
      backends = null; // a server without packs: the step never shows
    }
  }
  onMount(() => {
    const stop = library.follow();
    readBackends(true);
    const off = server.subscribe((ev) => {
      if (ev.event !== 'backend' || !installing) return;
      const p = readProgress(ev.data);
      if (p && (!p.id || p.id === installing)) packProgress = p;
    });
    return () => {
      stop();
      off();
    };
  });
  let gfx = $derived(backends ? graphicsState(backends) : null);
  // The graphics step is on the path when a pack was offered at the start of this visit; it is done
  // once the pack is installed or the person chose the processor.
  let offered = $state(false);
  $effect(() => {
    if (gfx?.kind === 'offer') offered = true;
  });
  let skipped = $state(false);
  let installing = $state('');
  let packProgress = $state<Progress | null>(null);
  let packError = $state('');
  let packDone = $state(false);
  let graphicsPending = $derived(offered && !skipped && !packDone && gfx?.kind === 'offer');
  async function installPack(id: string) {
    installing = id;
    packProgress = null;
    packError = '';
    try {
      await agentApi.installBackend(id);
      packDone = true;
      // The pack loads at the engine's next start: the app restarts it; a browser cannot.
      if (isDesktop()) await desktop.restartServer();
      await readBackends(false);
    } catch (e) {
      packError = errorText(e);
    } finally {
      installing = '';
    }
  }

  let host = $derived(server.info?.host ?? null);
  let ramBytes = $derived((host?.ram_total_mib ?? 0) * 1024 * 1024);
  let plan = $derived(server.plan && server.plan.available ? server.plan : null);
  let suggested = $derived(data ? recommendedEntry(data.catalog, ramBytes) : null);
  // Without a pick of this visit: a download that runs, then one that stopped part way, then the
  // suggestion; so the screen reopens where the person left it.
  let inFlight = $derived(
    data?.catalog.find((e) => server.downloads[e.id]?.state === 'running') ?? data?.catalog.find((e) => e.partial) ?? null,
  );
  let chosen = $derived<CatalogEntry | null>(data?.catalog.find((e) => e.id === pick) ?? inFlight ?? suggested);
  let rows = $derived(data ? libraryRows(data, data.local, server.downloads, server.info?.model?.path ?? null) : []);
  let row = $derived(chosen ? rows.find((r) => r.entry?.id === chosen.id) : undefined);
  let dl = $derived(chosen ? server.downloads[chosen.id] : undefined);
  // Every model the catalog ships, the smallest first, the suggested one picked. No speed is
  // promised for any: nothing is measured before a model is on disk.
  let choices = $derived(setupChoices(data?.catalog ?? []));

  // What the picked model is on this computer, by the server's check of its header (the one the
  // Models screen runs before a Hugging Face download): asked when a model becomes the pick, the
  // suggested one included, and kept for the visit, so going back to a card costs nothing.
  $effect(() => {
    const id = step === 1 ? chosen?.id : undefined;
    if (id) untrack(() => advisor.want([], id));
  });

  let loadingNow = $derived(server.info?.state === 'loading' || server.info?.state === 'planning');
  // Where the person is on the path: the step follows the model's state, never a button.
  // A paused download is still the download step (with Resume), unless the person asked to pick again.
  let repick = $state(false);
  // Picking another model goes back past the machine step: it has been seen.
  $effect(() => {
    if (repick) machineSeen = true;
  });
  let paused = $derived(!!chosen?.partial && row?.state !== 'downloading');
  let modelStep = $derived<1 | 2 | 3>(
    loadingNow || row?.state === 'on_disk' || row?.state === 'loaded'
      ? 3
      : row?.state === 'downloading' || (paused && !repick)
        ? 2
        : 1,
  );
  // The three steps along the top: this machine (and its graphics pack, when one is on the path),
  // a model, its download (which ends in the load). The machine is shown until the person moves on,
  // unless a download already runs: the screen reopens where the person left it.
  const STEPS = ['setup.step.machine', 'setup.step.model', 'setup.step.download'] as const;
  let machineSeen = $state(false);
  let current = $derived<1 | 2 | 3>(graphicsPending || (!machineSeen && modelStep === 1) ? 1 : modelStep === 1 ? 2 : 3);
  // The model's own step, for the panels below (1 pick, 2 download, 3 start).
  let step = $derived(modelStep);

  async function download() {
    if (!chosen) return;
    busy = true;
    actionError = '';
    try {
      await api.download(chosen.id);
      await refresh();
    } catch (e) {
      actionError = errorText(e);
    } finally {
      busy = false;
    }
  }

  // Step 3 starts by itself: a downloaded model is loaded and the conversation opens, so the first
  // answer is one question away. Once per visit, and never over a load already running.
  let started = $state(false);
  async function start() {
    const path = row?.local?.path;
    if (!path || started) return;
    started = true;
    busy = true;
    actionError = '';
    try {
      await api.load(path);
    } catch (e) {
      // A load the person stopped is no failure, and is not started again by itself (below).
      if (isStopped(e)) return;
      started = false;
      actionError = errorText(e);
    } finally {
      busy = false;
    }
  }
  // Stopped: the step says so and waits for the person to start again.
  let stoppedHere = $derived(started && !busy && !loadingNow && server.stopped === 'load');
  function startAgain() {
    server.dismissStopped();
    actionError = '';
    started = false;
    start();
  }
  $effect(() => {
    if (step === 3 && !loadingNow && row?.state === 'on_disk' && !actionError && !server.stopped) start();
  });
  // The conversation opens when the model can answer, not while it still loads.
  $effect(() => {
    if (started && server.ready) {
      agent.newConversation();
      location.hash = href('chat');
    }
  });

  // Moe says the engine's state beside the title: working, in trouble, or asleep with no model yet.
  let mood = $derived<LogoMood>(
    error || packError || actionError || dl?.state === 'error'
      ? 'alert'
      : installing || loadingNow || dl?.state === 'running'
        ? 'load'
        : server.ready
          ? 'idle'
          : 'sleep',
  );

  // What the graphics are, said under the machine's facts when there is no step to take.
  let gfxLine = $derived(
    !gfx
      ? ''
      : gfx.kind === 'ready'
        ? gfx.cards.length
          ? t('setup.graphics.using', { names: gfx.cards.join(', ') })
          : t('setup.graphics.cpu')
        : gfx.kind === 'installed'
          ? packDone && !isDesktop()
            ? t('setup.graphics.restart', { name: gfx.pack.title })
            : t('setup.graphics.installed', { name: gfx.pack.title })
          : gfx.kind === 'unchecked'
            ? t('setup.graphics.unknown')
            : '',
  );
</script>
<div class="page-col setup">
  <header class="top">
    <span class="who">
      <Moe {mood} size={40} />
      <strong>{t('setup.title')}</strong>
    </span>
    <ol class="steps" aria-label={t('setup.steps')}>
      {#each STEPS as key, i (key)}
        <li class:done={current > i + 1} class:now={current === i + 1} aria-current={current === i + 1 ? 'step' : undefined}>
          <span class="figure">{i + 1}</span> {t(key)}{#if current > i + 1}<Icon name="check" size={14} />{/if}
        </li>
      {/each}
    </ol>
  </header>

  <section class="body" aria-live="polite">
    {#if current === 1}
      <!-- Step one: this computer, as the planner found it, then the graphics pack or the way on. -->
      <MachineStep {plan} {host} gfxLine={graphicsPending ? '' : gfxLine}>
        {#if graphicsPending && gfx?.kind === 'offer'}
          {@const pack = gfx.pack}
          <GraphicsPackStep {pack} installing={!!installing} progress={packProgress} error={packError} oninstall={() => installPack(pack.id)} onskip={() => (skipped = true)} />
        {:else}
          <div class="actions">
            <button type="button" class="primary" onclick={() => (machineSeen = true)}>{t('setup.machine.choose')}</button>
            <a class="button" href={keyHref('models', 'add-folder')}>{t('setup.machine.have')}</a>
          </div>
        {/if}
      </MachineStep>
    {:else if error}
      <p class="banner error" role="alert">{t('setup.modelsFailed')} {error} <button type="button" class="small" onclick={refresh}>{t('action.retry')}</button></p>
    {:else if !data}
      <span class="skeleton line"></span><span class="skeleton line"></span>
    {:else if !chosen}
      <p>{t('setup.noCatalog')} <a href={href('models')}>{t('nav.models')}</a></p>
    {:else if step === 1}
      <PickStep
        {chosen}
        {choices}
        {busy}
        {dl}
        onpick={(id) => (pick = id)}
        ondownload={() => {
          repick = false;
          download();
        }}
        onback={() => (machineSeen = false)}
      />
    {:else if step === 2}
      {@const c = chosen}
      <DownloadStep chosen={c} {dl} {paused} {busy} onresume={download} onpause={() => api.cancelDownload(c.id).then(refresh)} onrepick={() => (repick = true)} />
    {:else}
      <StartStep
        title={chosen.title}
        error={actionError}
        stopped={stoppedHere}
        onretry={() => {
          actionError = '';
          start();
        }}
        onstartAgain={startAgain}
      />
    {/if}
    {#if actionError && step !== 3}<p class="banner error" role="alert">{actionError}</p>{/if}
  </section>

  <p class="aside small">
    <!-- The machine and pick steps offer these two themselves, as buttons. -->
    {#if current === 3 || !chosen}
      <a href={keyHref('models', 'add-folder')}>{t('setup.have')}</a>
      <a href={href('models')}>{t('setup.more')}</a>
    {/if}
    <a href={href('chat')}>{t('setup.skip')}</a>
  </p>
</div>

<style>
  .setup {
    max-width: 68rem;
  }
  .top {
    display: flex;
    align-items: center;
    justify-content: space-between;
    gap: var(--s3) var(--s5);
    flex-wrap: wrap;
    margin: var(--s2) 0 var(--s6);
  }
  .who {
    display: inline-flex;
    align-items: center;
    gap: var(--s3);
    font-size: var(--fs-base);
  }
  /* Where the person is: three plain steps, the current one in ink, no numbered circles. */
  .steps {
    list-style: none;
    margin: 0;
    padding: 0;
    display: flex;
    gap: var(--s5);
    flex-wrap: wrap;
    color: var(--muted);
    font-size: var(--fs-md);
  }
  .steps li {
    display: inline-flex;
    align-items: center;
    gap: var(--s1);
  }
  .steps .now {
    color: var(--text);
    font-weight: 650;
  }
  .body {
    display: flex;
    flex-direction: column;
    gap: var(--s4);
  }
  /* What every step sets the same way (the steps are setup/*): its title, its buttons, a line
     waiting. */
  .body :global(.title) {
    overflow-wrap: break-word;
    min-width: 0;
    margin: 0;
    font-size: var(--fs-2xl);
    letter-spacing: -0.02em;
  }
  .body :global(.actions) {
    display: flex;
    align-items: center;
    gap: var(--s3);
    flex-wrap: wrap;
    margin-top: var(--s2);
  }
  .body :global(.line) {
    height: 1rem;
  }
  .aside {
    display: flex;
    gap: var(--s4);
    flex-wrap: wrap;
    margin-top: var(--s6);
    color: var(--muted);
  }
  .body :global(.section) {
    margin: 0;
  }
</style>
