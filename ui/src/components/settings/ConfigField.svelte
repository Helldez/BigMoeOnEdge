<script lang="ts">
  // One parameter's field, bound to the server's config: its value, whether the person set it, the
  // plan's decision for it, a value the server refused, and whether it waits for a reload. Every
  // screen that offers a setting draws it through here, so each reads the config the same way.
  import ParamField from './ParamField.svelte';
  import { decisionsByKnob, planDecisions } from '../../lib/plan';
  import type { ParamSpec } from '../../lib/types';
  import { server } from '../../stores/server.svelte';
  import { settings } from '../../stores/settings.svelte';

  // `why`: say the plan's one-line reason for the value it chose.
  // `place`: which list of the page this is, where a row may be on it twice.
  let { spec, readOnly = false, showLevel = false, why = false, place = '' }: { spec: ParamSpec; readOnly?: boolean; showLevel?: boolean; why?: boolean; place?: string } = $props();

  const config = $derived(server.config);
  const decision = $derived(decisionsByKnob(planDecisions(config?.plan)).get(spec.key));
</script>

{#if config}
  <ParamField
    {spec}
    value={config.values[spec.key]}
    userSet={(config.user_keys ?? []).includes(spec.key)}
    rejected={settings.rejected[spec.key]}
    {decision}
    needsReload={(config.reload_keys ?? []).includes(spec.key)}
    {readOnly}
    {showLevel}
    {why}
    {place}
  />
{/if}
