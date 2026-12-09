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
  import ProgressBar from '../components/ProgressBar.svelte';
  import ModelAdvisor from '../components/advisor/ModelAdvisor.svelte';
  import { advisor } from '../stores/advisor.svelte';
  import { api, isStopped } from '../lib/api';
  import type { Backends } from '../lib/agent';
  import { agentApi } from '../lib/agentApi';
  import { desktop, isDesktop } from '../lib/desktop';
  import { graphicsState } from '../lib/graphics';
  import { readProgress, type Progress } from '../lib/progressEvent';
  import { addSample, humanDuration, rate, secondsLeft, type Sample } from '../lib/eta';
  import { formatBytes, resumeLabel } from '../lib/format';
  import { libraryRows, recommendedEntry, setupChoices } from '../lib/library';
  import { checkSentence, checkTone, mayDownload } from '../lib/modelCheck';
  import { fileUrl, href } from '../lib/route';
  import type { CatalogEntry, ModelsResponse } from '../lib/types';
  import { agent } from '../stores/agent.svelte';
  import { t } from '../lib/text';
  import { server } from '../stores/server.svelte';

  let data = $state<ModelsResponse | null>(null);
  let error = $state('');
  let pick = $state('');
  let busy = $state(false);
  let actionError = $state('');

  async function refresh() {
    try {
      data = await api.models();
      error = '';
    } catch (e) {
      error = e instanceof Error ? e.message : String(e);
    }
  }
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
    refresh();
    readBackends(true);
    return server.subscribe((ev) => {
      if (ev.event !== 'backend' || !installing) return;
      const p = readProgress(ev.data);
      if (p && (!p.id || p.id === installing)) packProgress = p;
    });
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
      packError = e instanceof Error ? e.message : String(e);
    } finally {
      installing = '';
    }
  }
  let seenFinished = server.downloadsFinished;
  $effect(() => {
    if (server.downloadsFinished !== seenFinished) {
      seenFinished = server.downloadsFinished;
      refresh();
    }
  });

  let host = $derived(server.info?.host ?? null);
  let ramBytes = $derived((host?.ram_total_mib ?? 0) * 1024 * 1024);
  let plan = $derived(server.plan && server.plan.available ? server.plan : null);
  let gpus = $derived((plan?.devices ?? []).filter((d) => !d.cpu).map((d) => d.description || d.name));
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
  let check = $derived(chosen ? advisor.checks[chosen.id] : undefined);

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

  // The download's pace, from the progress the server reports, for the time left.
  let samples = $state<Sample[]>([]);
  $effect(() => {
    const got = dl?.received ?? 0;
    const downloading = step === 2;
    // The samples are written here, never a reason to run again: read them untracked.
    untrack(() => {
      if (downloading && got > 0) samples = addSample(samples, { at: performance.now(), received: got });
      else if (!downloading && samples.length) samples = [];
    });
  });
  let total = $derived(dl?.total || chosen?.bytes || 0);
  let left = $derived(secondsLeft(samples, total));
  let speed = $derived(rate(samples));

  async function download() {
    if (!chosen) return;
    busy = true;
    actionError = '';
    try {
      await api.download(chosen.id);
      await refresh();
    } catch (e) {
      actionError = e instanceof Error ? e.message : String(e);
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
      actionError = e instanceof Error ? e.message : String(e);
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

  // This computer as the planner found it: what a model may hold, and its parts as pictures, each
  // picture the server's (a photo, or a drawing it names); no part is named here.
  let holdable = $derived(plan?.host?.holdable ?? 0);
  interface Part {
    key: string;
    name: string;
    sub: string;
    picture?: { src: string; alt?: string; credit?: string };
  }
  let parts = $derived.by<Part[]>(() => {
    if (!plan) return [];
    const out: Part[] = [];
    const devs = [...(plan.devices ?? [])].sort((a, b) => Number(a.cpu) - Number(b.cpu));
    for (const d of devs)
      out.push({
        key: d.name,
        name: d.description || d.name,
        sub: d.cpu
          ? plan.host?.cores
            ? t('setup.part.threads', { n: plan.host.cores })
            : ''
          : [d.own_memory && d.memory_total > 0 ? formatBytes(d.memory_total) : '', d.backend && d.backend !== d.description ? d.backend : ''].filter(Boolean).join(', '),
        picture: d.picture,
      });
    const h = plan.host;
    if (h) {
      out.push({ key: 'memory', name: t('setup.part.memory'), sub: t('setup.part.memory.sub', { total: formatBytes(h.memory_total), free: formatBytes(h.holdable) }), picture: h.memory_picture });
      out.push({ key: 'storage', name: t('machine.storage'), sub: h.storage_mibs > 0 ? t('machine.storage.rate', { rate: ((h.storage_mibs * 1048576) / 1e9).toFixed(1) }) : '', picture: h.storage_picture });
    }
    return out;
  });
  let brokenPictures = $state<Record<string, boolean>>({});
  // Moe says the engine's state beside the title: working, in trouble, or asleep with no model yet.
  let mood = $derived<'idle' | 'busy' | 'alert' | 'sleep'>(
    error || packError || actionError || dl?.state === 'error'
      ? 'alert'
      : installing || loadingNow || dl?.state === 'running'
        ? 'busy'
        : server.ready
          ? 'idle'
          : 'sleep',
  );

  const gb = (mib: number) => Math.round(mib / 1024);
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
      <!-- Step one: this computer, as the planner found it. -->
      <h1 class="claim">{holdable > 0 ? t('setup.machine.title', { size: formatBytes(holdable) }) : t('setup.machine.unknown')}</h1>
      <div class="lead">
        {#if plan?.host?.text}<p>{plan.host.text}</p>{/if}
        <p>{t('setup.machine.streams')}</p>
        <p class="muted">{t('setup.lead')}</p>
      </div>
      {#if parts.length}
        <ul class="parts">
          {#each parts as p (p.key)}
            <li>
              <div class="pic" class:drawing={!!p.picture && !p.picture.credit}>
                {#if p.picture && !brokenPictures[p.key]}
                  {#if p.picture.credit}
                    <img src={p.picture.src} alt={p.picture.alt ?? p.name} loading="lazy" onerror={() => (brokenPictures = { ...brokenPictures, [p.key]: true })} />
                  {:else}
                    <!-- A drawing takes the ink of the words, as Moe does: drawn as a mask. -->
                    <span class="mask" role="img" aria-label={p.picture.alt ?? p.name} style:--pic="url('{fileUrl(p.picture.src)}')"></span>
                  {/if}
                {/if}
              </div>
              <strong>{p.name}</strong>
              {#if p.sub}<span class="sub figure">{p.sub}</span>{/if}
            </li>
          {/each}
        </ul>
      {:else if host}
        <p class="muted small">{[t('setup.memory', { gb: gb(host.ram_total_mib) }), t('setup.cores', { n: host.cpu_threads }), ...gpus].join(', ')}</p>
      {/if}
      {#if gfxLine && !graphicsPending}<p class="muted small">{gfxLine}</p>{/if}

      {#if graphicsPending && gfx?.kind === 'offer'}
        <!-- The graphics pack: what it is, what it needs, what happens next; or the processor. -->
        <div class="gfx">
          <h2>{t('setup.graphics.title')}</h2>
          <p>{t('setup.graphics.lead', { name: gfx.pack.title })}</p>
          <p class="muted small">{isDesktop() ? t('setup.graphics.after.app') : t('setup.graphics.after.browser')}</p>
          {#if installing}
            {#if packProgress && packProgress.total > 0}
              <ProgressBar received={packProgress.received} total={packProgress.total} label={t('backends.installing', { name: gfx.pack.title })} />
            {:else}
              <p class="muted" role="status">{t('backends.installing', { name: gfx.pack.title })}</p>
            {/if}
          {:else}
            <div class="actions">
              <button type="button" class="primary" onclick={() => installPack(gfx.pack.id)}>
                <Icon name="download" size={16} />{gfx.pack.size ? t('setup.graphics.install.size', { name: gfx.pack.title, size: formatBytes(gfx.pack.size) }) : t('setup.graphics.install', { name: gfx.pack.title })}
              </button>
              <button type="button" onclick={() => (skipped = true)}>{t('setup.graphics.skip')}</button>
            </div>
          {/if}
          {#if packError}<p class="banner error" role="alert">{t('backends.installFailed')} {packError}</p>{/if}
        </div>
      {:else}
        <div class="actions">
          <button type="button" class="primary" onclick={() => (machineSeen = true)}>{t('setup.machine.choose')}</button>
          <a class="button" href="{href('models')}/add-folder">{t('setup.machine.have')}</a>
        </div>
      {/if}
    {:else if error}
      <p class="banner error" role="alert">{t('setup.modelsFailed')} {error} <button type="button" class="small" onclick={refresh}>{t('action.retry')}</button></p>
    {:else if !data}
      <span class="skeleton line"></span><span class="skeleton line"></span>
    {:else if !chosen}
      <p>{t('setup.noCatalog')} <a href={href('models')}>{t('nav.models')}</a></p>
    {:else if step === 1}
      <h1 class="title">{t('setup.pick.title')}</h1>
      <!-- Said before the list, with the two ways around it as buttons: the list is a suggestion,
           and a person with a gguf of their own must not have to find a link under the sheet. -->
      <p class="note">{t('setup.pick.any')}</p>
      <div class="actions">
        <a class="button" href="{href('models')}/add-folder"><Icon name="folder" size={16} />{t('setup.other.have')}</a>
        <a class="button" href={href('models')}><Icon name="search" size={16} />{t('setup.other.find')}</a>
      </div>
      <h2 class="sub-title">{t('setup.pick.suggested')}</h2>
      {#if choices.length}
        <ModelAdvisor entries={choices} selected={chosen.id} onPick={(id) => (pick = id)} compact />
      {:else}
        <div class="single">
          <strong>{chosen.title}</strong>
          <span class="muted small">{formatBytes(chosen.bytes)}</span>
        </div>
      {/if}
      <!-- The server's answer for the pick, in its words and its tone. -->
      <div class="check" aria-live="polite">
        {#if !check || check.state === 'pending'}
          <p class="muted"><span class="spinner" aria-hidden="true"></span>{t('setup.check.pending', { name: chosen.title })}</p>
        {:else if check.state === 'failed'}
          <p class="verdict">{t('setup.check.failed', { name: chosen.title })}</p>
          <p class="muted small">{check.why}</p>
        {:else}
          {@const v = check.check.verdict}
          <p class="verdict {checkTone(check)}">{chosen.title}: {checkSentence(check.check)}</p>
          <p class="small" class:muted={v.downloadable} class:bad={!v.downloadable}>{v.disk}</p>
          <details>
            <summary class="small">{t('setup.check.how')}</summary>
            {#if v.headline}<p class="small">{v.headline}</p>{/if}
            <p class="muted small">{v.memory}</p>
          </details>
        {/if}
      </div>
      <div class="actions">
        <button type="button" class="primary" disabled={busy || !mayDownload(check)} onclick={() => { repick = false; download(); }}>
          <Icon name="download" size={16} />{chosen.partial ? resumeLabel(chosen.received ?? 0, chosen.bytes) : t('setup.download.size', { size: formatBytes(chosen.bytes) })}
        </button>
        <button type="button" onclick={() => (machineSeen = false)}>{t('setup.back')}</button>
        <span class="muted small">{t('setup.download.help')}</span>
      </div>
      {#if dl?.state === 'error'}<p class="banner error" role="alert">{t('setup.downloadFailed')} {dl.error}</p>{/if}
    {:else if step === 2 && paused}
      <h1 class="title">{t('setup.paused', { name: chosen.title })}</h1>
      <ProgressBar received={chosen.received ?? 0} {total} label={t('setup.paused', { name: chosen.title })} />
      <p class="muted small">{t('setup.paused.help')}</p>
      {#if dl?.state === 'error'}<p class="banner error" role="alert">{t('setup.downloadFailed')} {dl.error}</p>{/if}
      <div class="actions">
        <button type="button" class="primary" disabled={busy} onclick={download}>
          <Icon name="download" size={16} />{resumeLabel(chosen.received ?? 0, chosen.bytes)}
        </button>
        <button type="button" onclick={() => (repick = true)}>{t('setup.repick')}</button>
      </div>
    {:else if step === 2}
      <h1 class="title">{t('setup.downloading', { name: chosen.title })}</h1>
      <ProgressBar received={dl?.received ?? chosen.received ?? 0} {total} label={t('setup.downloading', { name: chosen.title })} />
      <p class="eta">
        {#if left !== null}
          <strong>{t('setup.left', { time: humanDuration(left) })}</strong>{#if speed}<span class="muted">, {t('setup.speed', { rate: formatBytes(speed) })}</span>{/if}
        {:else}
          <span class="muted">{t('setup.measuring')}</span>
        {/if}
      </p>
      <p class="muted small">{t('setup.download.keep')}</p>
      {#if dl?.error}<p class="muted small">{dl.error}</p>{/if}
      <div class="actions">
        <button type="button" onclick={() => api.cancelDownload(chosen.id).then(refresh)}>{t('action.pause')}</button>
      </div>
    {:else}
      <h1 class="title">{t('setup.starting', { name: chosen.title })}</h1>
      <p class="muted">{t('setup.starting.help')}</p>
      {#if actionError}
        <p class="banner error" role="alert">{actionError}</p>
        <div class="actions"><button type="button" class="primary" onclick={() => { actionError = ''; start(); }}>{t('action.retry')}</button></div>
      {:else if stoppedHere}
        <p class="banner info" role="status">{t('status.stopped.load')}</p>
        <div class="actions"><button type="button" class="primary" onclick={startAgain}>{t('setup.startAgain')}</button></div>
      {:else}
        <span class="skeleton line"></span>
      {/if}
    {/if}
    {#if actionError && step !== 3}<p class="banner error" role="alert">{actionError}</p>{/if}
  </section>

  <p class="aside small">
    <!-- The machine and pick steps offer these two themselves, as buttons. -->
    {#if current === 3 || !chosen}
      <a href="{href('models')}/add-folder">{t('setup.have')}</a>
      <a href={href('models')}>{t('setup.more')}</a>
    {/if}
    <a href="#/chat">{t('setup.skip')}</a>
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
    font-size: 1rem;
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
    font-size: 0.875rem;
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
  .claim {
    overflow-wrap: break-word;
    min-width: 0;
    margin: 0;
    font-size: clamp(1.75rem, 1.2rem + 2.2vw, 2.5rem);
    font-weight: 700;
    letter-spacing: -0.025em;
    line-height: 1.12;
    max-width: 28em;
  }
  .title {
    overflow-wrap: break-word;
    min-width: 0;
    margin: 0;
    font-size: 1.5rem;
    letter-spacing: -0.02em;
  }
  .lead {
    max-width: 40rem;
    color: var(--muted);
    font-size: 1.0625rem;
  }
  .lead p {
    margin: 0 0 var(--s1);
  }
  .lead p:first-child {
    color: var(--text);
  }
  .parts {
    list-style: none;
    margin: var(--s2) 0 0;
    padding: 0;
    display: grid;
    grid-template-columns: repeat(auto-fill, minmax(min(11rem, calc(50% - var(--s2))), 1fr));
    gap: var(--s4);
  }
  .parts li {
    display: flex;
    flex-direction: column;
    gap: 2px;
    min-width: 0;
  }
  .pic {
    position: relative;
    aspect-ratio: 16 / 9;
    border-radius: var(--radius);
    background: var(--surface-2);
    display: grid;
    place-items: center;
    overflow: hidden;
    margin-bottom: var(--s2);
  }
  /* Laid over the tile, not in its grid track, so a square photo cannot grow past the tile. */
  .pic img {
    position: absolute;
    inset: 0;
    width: 100%;
    height: 100%;
    object-fit: contain;
    padding: var(--s2);
    box-sizing: border-box;
    border-radius: var(--radius-sm);
  }
  /* The server's drawings are coloured files: shown in the ink of the words instead. */
  .mask {
    width: 60%;
    height: 60%;
    background: var(--muted);
    mask: var(--pic) center / contain no-repeat;
    -webkit-mask: var(--pic) center / contain no-repeat;
  }
  .parts strong {
    font-weight: 650;
    overflow-wrap: anywhere;
  }
  .sub {
    color: var(--muted);
    font-size: 0.8125rem;
  }
  .gfx {
    display: flex;
    flex-direction: column;
    gap: var(--s2);
    padding: var(--s4) var(--s5);
    background: var(--surface);
    border: var(--edge) solid var(--line);
    border-radius: var(--radius);
    max-width: 44rem;
  }
  .gfx h2 {
    margin: 0;
    font-size: 1.125rem;
  }
  .gfx p {
    margin: 0;
  }
  .note {
    margin: 0;
    max-width: 44rem;
  }
  .sub-title {
    margin: var(--s2) 0 0;
    font-size: 1rem;
  }
  .check {
    display: flex;
    flex-direction: column;
    gap: var(--s1);
    padding: var(--s3) var(--s4);
    background: var(--surface);
    border: var(--edge) solid var(--line);
    border-radius: var(--radius);
  }
  .check p {
    margin: 0;
  }
  .verdict {
    font-weight: 650;
    font-size: 1.0625rem;
  }
  .verdict.ok {
    color: var(--ok);
  }
  .verdict.warn {
    color: var(--warn);
  }
  .verdict.err,
  .bad {
    color: var(--err);
  }
  .spinner {
    display: inline-block;
    width: 0.9em;
    height: 0.9em;
    margin-right: 0.5em;
    border: 2px solid currentColor;
    border-right-color: transparent;
    border-radius: 50%;
    vertical-align: -0.1em;
    animation: spin 0.8s linear infinite;
  }
  @keyframes spin {
    to {
      transform: rotate(360deg);
    }
  }
  @media (prefers-reduced-motion: reduce) {
    .spinner {
      animation: none;
    }
  }
  .single {
    display: flex;
    flex-direction: column;
    gap: var(--s1);
  }
  .actions {
    display: flex;
    align-items: center;
    gap: var(--s3);
    flex-wrap: wrap;
    margin-top: var(--s2);
  }
  .eta {
    margin: 0;
  }
  .line {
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
