/**
 * Server time for the protocol: monotonic, anchored once to the wall clock at startup.
 *
 * Scheduling (start_at, playhead extrapolation) must not jump when NTP steps the wall clock, so
 * every protocol timestamp comes from performance.now() plus a fixed epoch anchor. pong also
 * reports the raw wall and monotonic clocks for diagnostics (10.5).
 */
import { performance } from 'node:perf_hooks';

const anchorWall = Date.now();
const anchorMono = performance.now();

/** Protocol server time in integer ms (ServerTimeMs). */
export function serverNow(): number {
  return Math.floor(anchorWall + (performance.now() - anchorMono));
}

/** Raw monotonic clock in ms since process start (fractional). */
export function monoNow(): number {
  return performance.now();
}

/** Raw wall clock in ms. */
export function wallNow(): number {
  return Date.now();
}
