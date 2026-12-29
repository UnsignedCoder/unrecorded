/**
 * Kill switches (11.7.1): `jam_enabled` (everywhere) and `jam_region_enabled` (this deployment's
 * region). Checked at CreateRoom and at the handshake only; rooms already running are never cut off
 * by a flag flip. Defaults come from the environment; a FlagSource (the `jam:flags` Redis hash in
 * the split deployment) overrides them at runtime, cached for a short time. If the source is
 * unreachable the last known values stay in force (ADR-0095), and the source is asked again only
 * after the cache time: one read at a time, however many checks are waiting for it.
 *
 * Values are strict everywhere: "1" is on, "0" is off. An unknown value in the environment fails
 * startup (configFromEnv); one in the runtime source can't, so it counts as off and is logged:
 * a value nobody meant never turns the Jam on.
 */
import { log } from '../util/log.ts';

/** Runtime overrides: field → "1" or "0". */
export interface FlagSource {
  Read(): Promise<Record<string, string>>;
}

/** Why a check failed. */
export type FlagVerdict = { ok: true } | { ok: false; flag: 'jam_enabled' | 'jam_region_enabled' };

/** A flag's raw value read strictly: "1", "0", unset (undefined or empty), or anything else. */
export type FlagValue = 'on' | 'off' | 'unset' | 'invalid';

/** The one parser for flag values, shared by the environment and the runtime source. */
export function parseFlag(raw: string | undefined): FlagValue {
  if (raw === undefined || raw === '') return 'unset';
  if (raw === '1') return 'on';
  if (raw === '0') return 'off';
  return 'invalid';
}

/** The two flags for one region. */
export class Flags {
  readonly Region: string;
  private readonly Defaults: { jamEnabled: boolean; regionEnabled: boolean };
  private readonly Source: FlagSource | null;
  private readonly CacheMs: number;
  private Cached: Record<string, string> = {};
  /** When the source was last asked, successfully or not: a failure is cached like a success. */
  private CachedAt = -Infinity;
  private Local: Record<string, string> = {};
  /** The read in flight, shared by every check that arrives while it runs. */
  private Pending: Promise<void> | null = null;
  /** Invalid values already logged, so a bad field logs once, not on every check. */
  private readonly Warned = new Set<string>();

  constructor(region: string, defaults: { jamEnabled: boolean; regionEnabled: boolean }, source: FlagSource | null = null, cacheMs = 2000) {
    this.Region = region;
    this.Defaults = defaults;
    this.Source = source;
    this.CacheMs = cacheMs;
  }

  /** Field name of the region flag in the source. */
  RegionField(): string {
    return `jam_region_enabled:${this.Region}`;
  }

  /** Sets a process-local override (tests, or an operator endpoint later). */
  SetLocal(flag: 'jam_enabled' | 'jam_region_enabled', bOn: boolean): void {
    this.Local[flag === 'jam_enabled' ? 'jam_enabled' : this.RegionField()] = bOn ? '1' : '0';
  }

  private async Refresh(source: FlagSource): Promise<void> {
    try {
      this.Cached = await source.Read();
    } catch {
      // Keep the last known values. CachedAt still moves (finally), so while the source is down
      // it is asked once per cache time, not once per handshake.
    } finally {
      this.CachedAt = performance.now();
    }
  }

  private async Values(): Promise<Record<string, string>> {
    if (this.Source && performance.now() - this.CachedAt > this.CacheMs) {
      // Cleared in a .finally callback (always asynchronous), never inside Refresh: a source that
      // throws synchronously would otherwise clear it before it is assigned and pin it forever.
      this.Pending ??= this.Refresh(this.Source).finally(() => {
        this.Pending = null;
      });
      await this.Pending;
    }
    return { ...this.Cached, ...this.Local };
  }

  /** True unless a flag is switched off (or holds a value that isn't "1" or "0"). */
  async Check(): Promise<FlagVerdict> {
    const v = await this.Values();
    const on = (field: string, fallback: boolean): boolean => {
      const parsed = parseFlag(v[field]);
      if (parsed === 'unset') return fallback;
      if (parsed === 'invalid' && !this.Warned.has(`${field}=${v[field]}`)) {
        if (this.Warned.size < 64) this.Warned.add(`${field}=${v[field]}`);
        log('warn', 'flags.invalid_value', { field, value: String(v[field]).slice(0, 32) });
      }
      return parsed === 'on';
    };
    if (!on('jam_enabled', this.Defaults.jamEnabled)) return { ok: false, flag: 'jam_enabled' };
    if (!on(this.RegionField(), this.Defaults.regionEnabled)) return { ok: false, flag: 'jam_region_enabled' };
    return { ok: true };
  }
}
