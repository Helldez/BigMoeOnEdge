<script lang="ts">
  // How this machine runs the model, as a walk through its parts: one step per group of the table
  // the server places on the machine (`group_place`), each with the picture of the part it is about.
  // A step lists the plan's decisions in it first, each to try with the plan's answer beside it before
  // anything is kept, then the group's other settings, the deeper ones folded. The plan's notes - the
  // facts it stood on - close the walk. Every word is the server's or the dictionary's.
  import { tick } from 'svelte';
  import DecisionStep from './DecisionStep.svelte';
  import ConfigField from '../settings/ConfigField.svelte';
  import Icon from '../Icon.svelte';
  import PartPicture from './PartPicture.svelte';
  import { groupOfKey, machineGroups, outsideWalk, partPicture, planNotes } from '../../lib/machine';
  import type { PlanAvailable } from '../../lib/types';
  import { server } from '../../stores/server.svelte';
  import { t } from '../../lib/text';

  let { plan, target = '' }: { plan: PlanAvailable; target?: string } = $props();

  const params = $derived(server.params ?? []);
  const userKeys = $derived(new Set(server.config?.user_keys ?? []));
  const groups = $derived(machineGroups(plan.decisions, params, userKeys));
  const others = $derived(outsideWalk(plan.decisions, params, userKeys, groups));
  const notes = $derived(planNotes(plan.decisions));
  let at = $state(0);
  const g = $derived(groups[Math.min(at, Math.max(0, groups.length - 1))]);
  let message = $state('');

  // A link to one setting (`#/plan/<key>`, or a Settings link to a machine row) opens its step and
  // brings the row into view. Once per link, so saving a value does not jump back.
  let landedOn = '';
  $effect(() => {
    if (!target) landedOn = '';
    if (!target || target === landedOn || groups.length === 0) return;
    const i = groupOfKey(groups, target);
    if (i < 0 && !others.some((s) => s.spec.key === target)) return;
    landedOn = target;
    if (i >= 0) at = i;
    tick().then(() => {
      const el = document.getElementById(`step-${target}`) ?? document.getElementById(`param-${target}`);
      el?.scrollIntoView({ block: 'center' });
    });
  });

  function go(i: number) {
    at = i;
    message = '';
    tick().then(() => document.getElementById('machine-step')?.scrollIntoView({ block: 'nearest' }));
  }
</script>

{#snippet picture(part: string, big: boolean)}
  {@const pic = partPicture(plan, part)}
  <span class="pic" class:big aria-hidden="true">
    {#if pic}<PartPicture picture={pic} alt="" />{:else}<Icon name="gear" size={big ? 28 : 18} />{/if}
  </span>
{/snippet}

{#if message}
  <p class="banner ok" role="status">{message} {server.ready ? t('machine.nextLoad') : ''}</p>
{/if}
{#if groups.length === 0 && others.length === 0}
  <p class="muted">{t('plan.decisions.none')}</p>
{:else if groups.length}
  <nav class="path" aria-label={t('machine.path')}>
    <ol>
      {#each groups as s, i (s.group)}
        <li>
          <button type="button" class:on={i === at} aria-current={i === at ? 'step' : undefined} onclick={() => go(i)}>
            {@render picture(s.part, false)}
            <span class="name"><span class="n figure">{i + 1}</span>{s.label}</span>
            {#if s.yours}<span class="yours">{t('machine.step.yours', { n: s.yours })}</span>{/if}
          </button>
        </li>
      {/each}
    </ol>
  </nav>

  {#if g}
    <section class="card step-card" id="machine-step" aria-labelledby="machine-step-title">
      <header>
        {@render picture(g.part, true)}
        <div>
          <p class="count muted figure">{t('machine.step.of', { n: at + 1, total: groups.length })}</p>
          <h3 id="machine-step-title">{g.label}</h3>
          {#if g.help}<p class="muted">{g.help}</p>{/if}
        </div>
      </header>

      {#if g.steps.length}
        <h4>{t('machine.step.decided')}</h4>
        <div class="head" aria-hidden="true">
          <span>{t('machine.col.decision')}</span><span>{t('machine.col.value')}</span><span>{t('machine.col.source')}</span><span></span>
        </div>
        <ol class="steps">
          {#each g.steps as s (s.spec.key)}
            <DecisionStep step={s} onKept={(m) => (message = m)} />
          {/each}
        </ol>
      {/if}

      {#if g.rows.length}
        <h4>{t('machine.step.settings')}</h4>
        <div class="rows">
          {#each g.rows as spec (spec.key)}
            <ConfigField {spec} />
          {/each}
        </div>
      {/if}

      {#if g.more.length}
        <details class="more" open={g.more.some((p) => p.key === target)}>
          <summary>{t('machine.step.more', { n: g.more.length })}</summary>
          <div class="rows">
            {#each g.more as spec (spec.key)}
              <ConfigField {spec} showLevel />
            {/each}
          </div>
        </details>
      {/if}

      <div class="walk">
        {#if at > 0}<button type="button" onclick={() => go(at - 1)}>{t('machine.step.back', { label: groups[at - 1].label })}</button>{/if}
        <span></span>
        {#if at < groups.length - 1}<button type="button" class="primary" onclick={() => go(at + 1)}>{t('machine.step.next', { label: groups[at + 1].label })}</button>{/if}
      </div>
    </section>
  {/if}
{/if}

{#if others.length}
  <h4>{t('machine.others')}</h4>
  <ol class="steps">
    {#each others as s (s.spec.key)}
      <DecisionStep step={s} onKept={(m) => (message = m)} />
    {/each}
  </ol>
{/if}

{#if notes.length}
  <details class="more">
    <summary>{t('machine.notes', { n: notes.length })}</summary>
    <dl class="notes">
      {#each notes as n (n.knob)}
        <dt>{n.label ?? n.knob}{#if n.value_text}<span class="figure nv">{n.value_text}</span>{/if}</dt>
        <dd>{n.brief}</dd>
      {/each}
    </dl>
  </details>
{/if}

<style>
  /* The walk: the parts of the machine as numbered steps, each with its picture; the open one inked. */
  .path ol {
    list-style: none;
    margin: 0 0 var(--s4);
    padding: 0;
    display: flex;
    flex-wrap: wrap;
    gap: var(--s2);
  }
  .path button {
    display: flex;
    align-items: center;
    gap: var(--s2);
    min-height: 44px;
    padding: var(--s1) var(--s3) var(--s1) var(--s1);
    border: var(--edge) solid var(--line);
    border-radius: var(--radius-sm);
    background: var(--surface);
    color: var(--muted);
    font-weight: 550;
  }
  .path button:hover {
    color: var(--text);
    background: var(--hover);
  }
  .path button.on {
    color: var(--text);
    border-color: var(--accent);
    background: var(--surface-2);
  }
  .path .n {
    margin-right: var(--s1);
    color: var(--muted);
  }
  .yours {
    font-size: var(--fs-xs);
    color: var(--accent-ink);
  }
  .pic {
    display: inline-grid;
    place-items: center;
    width: 2rem;
    height: 2rem;
    flex: none;
    color: var(--text);
  }
  .pic.big {
    width: 4.5rem;
    height: 4.5rem;
  }
  .step-card header {
    display: flex;
    gap: var(--s4);
    align-items: center;
    margin-bottom: var(--s3);
  }
  .step-card h3 {
    margin: 0;
  }
  .step-card header p {
    margin: 0;
  }
  .count {
    font-size: var(--fs-sm);
  }
  h4 {
    margin: var(--s4) 0 var(--s2);
    font-size: var(--fs-md);
    color: var(--muted);
    font-weight: 600;
  }
  /* A narrow screen keeps the steps on one line that scrolls sideways, and the picture smaller. */
  @media (max-width: 640px) {
    .path ol {
      flex-wrap: nowrap;
      overflow-x: auto;
      scrollbar-width: none;
    }
    .path button {
      white-space: nowrap;
    }
    .pic.big {
      width: 3rem;
      height: 3rem;
    }
  }
  .walk {
    display: flex;
    justify-content: space-between;
    gap: var(--s3);
    margin-top: var(--s5);
  }
  .head {
    display: grid;
    grid-template-columns: minmax(0, 1fr) minmax(7rem, 13rem) 8.5rem 6rem;
    gap: var(--s4);
    padding-bottom: var(--s2);
    border-bottom: var(--edge) solid var(--line);
    color: var(--muted);
    font-size: var(--fs-sm);
    font-weight: 600;
  }
  .nv {
    margin-left: var(--s2);
    color: var(--muted);
    font-weight: 500;
  }
  @media (max-width: 720px) {
    .head {
      display: none;
    }
  }
  .steps {
    list-style: none;
    margin: 0;
    padding: 0;
  }
  .more {
    margin-top: var(--s4);
  }
  .more summary {
    cursor: pointer;
    color: var(--accent-ink);
    font-size: var(--fs-body);
    font-weight: 550;
  }
  .notes {
    margin: var(--s3) 0 0;
    display: grid;
    grid-template-columns: minmax(10rem, 16rem) minmax(0, 1fr);
    gap: var(--s2) var(--s4);
    font-size: var(--fs-md);
  }
  .notes dt {
    font-weight: 600;
  }
  .notes dd {
    margin: 0;
    color: var(--muted);
  }
  @media (max-width: 640px) {
    .notes {
      grid-template-columns: minmax(0, 1fr);
    }
    .notes dd {
      margin-bottom: var(--s2);
    }
  }
</style>
