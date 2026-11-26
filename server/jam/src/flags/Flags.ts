/**
 * Kill switches (11.7.1): `jam_enabled` (everywhere) and `jam_region_enabled` (this deployment's
 * region). Checked at CreateRoom and at the handshake only; rooms already running are never cut off
 * by a flag flip. Defaults come from the environment; a FlagSource (the `jam:flags` Redis hash in
 * the split deployment) overrides them at runtime, cached for a short time. If the source is
 * unreachable the last known values stay in force (ADR-0095).
 */

/** Runtime overrides: field → "1" or "0". */
export interface FlagSource {
  Read(): Promise<Record<string, string>>;
}

/** Why a check failed. */
export type FlagVerdict = { ok: true } | { ok: false; flag: 'jam_enabled' | 'jam_region_enabled' };

/** The two flags for one region. */
export class Flags {
  readonly Region: string;
  private readonly Defaults: { jamEnabled: boolean; regionEnabled: boolean };
  private readonly Source: FlagSource | null;
  private readonly CacheMs: number;
  private Cached: Record<string, string> = {};
  private CachedAt = -Infinity;
  private Local: Record<string, string> = {};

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

  private async Values(): Promise<Record<string, string>> {
    if (this.Source && performance.now() - this.CachedAt > this.CacheMs) {
      try {
        this.Cached = await this.Source.Read();
        this.CachedAt = performance.now();
      } catch {
        // keep the last known values
      }
    }
    return { ...this.Cached, ...this.Local };
  }

  /** True unless a flag is switched off. */
  async Check(): Promise<FlagVerdict> {
    const v = await this.Values();
    const on = (field: string, fallback: boolean): boolean => (v[field] === undefined ? fallback : v[field] === '1');
    if (!on('jam_enabled', this.Defaults.jamEnabled)) return { ok: false, flag: 'jam_enabled' };
    if (!on(this.RegionField(), this.Defaults.regionEnabled)) return { ok: false, flag: 'jam_region_enabled' };
    return { ok: true };
  }
}
