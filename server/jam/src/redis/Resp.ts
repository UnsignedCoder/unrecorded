/**
 * RESP2 (the Redis serialisation protocol): command encoding and an incremental reply parser.
 * Our own, about 150 lines, instead of a client package (ADR-0092): the Jam needs ~25 commands,
 * and 11.4 needs exact control of queueing, timeouts and reconnects that a general client hides.
 *
 * The parser treats the server as semi-trusted: bulk strings and arrays have hard size caps, and
 * nesting is bounded, so a hostile or broken endpoint can't make it allocate without limit.
 */

/** A decoded reply. Errors are values here; the client turns them into rejections. */
export type RespValue = string | number | null | RespError | RespValue[];

/** An error reply (`-ERR ...`). */
export class RespError {
  readonly Message: string;
  constructor(message: string) {
    this.Message = message;
  }
}

/** One command argument. */
export type RespArg = string | number | Buffer;

/** Largest bulk string accepted (a room record is far smaller). */
export const MAX_BULK_BYTES = 8 * 1024 * 1024;
/** Largest array accepted. */
export const MAX_ARRAY_LENGTH = 1_000_000;
/** Deepest nesting accepted. */
export const MAX_DEPTH = 8;
/** Longest line (type byte plus text, without the CRLF) accepted: simple strings, errors, lengths. */
export const MAX_LINE_BYTES = 65536;

const CRLF = Buffer.from('\r\n');

/** Encodes one command as a RESP array of bulk strings. */
export function encodeCommand(args: readonly RespArg[]): Buffer {
  const parts: Buffer[] = [Buffer.from(`*${args.length}\r\n`)];
  for (const a of args) {
    const b = Buffer.isBuffer(a) ? a : Buffer.from(typeof a === 'number' ? String(a) : a, 'utf8');
    parts.push(Buffer.from(`$${b.length}\r\n`), b, CRLF);
  }
  return Buffer.concat(parts);
}

/** Thrown on a protocol violation; the connection must be dropped. */
export class RespProtocolError extends Error {}

/** Incremental parser: Feed() bytes, get complete replies in order. */
export class RespParser {
  private Buf: Buffer = Buffer.alloc(0);
  private Pos = 0;

  /** Appends bytes and returns every reply that is now complete. */
  Feed(chunk: Buffer): RespValue[] {
    this.Buf = this.Pos < this.Buf.length ? Buffer.concat([this.Buf.subarray(this.Pos), chunk]) : chunk;
    this.Pos = 0;
    const out: RespValue[] = [];
    for (;;) {
      const start = this.Pos;
      const v = this.Read(0);
      if (v === undefined) {
        this.Pos = start;
        break;
      }
      out.push(v);
    }
    return out;
  }

  /** Reads one value at Pos, or undefined if the buffer ends first. */
  private Read(depth: number): RespValue | undefined {
    if (depth > MAX_DEPTH) throw new RespProtocolError('reply nested too deeply');
    const line = this.Line();
    if (line === undefined) return undefined;
    const type = line[0];
    const rest = line.slice(1);
    switch (type) {
      case '+':
        return rest;
      case '-':
        return new RespError(rest);
      case ':': {
        // A signed decimal: the RESP spec allows an explicit '+' (`:[<+|->]<value>\r\n`), though
        // Redis itself never sends one. Lengths ('$', '*') stay unsigned apart from -1.
        const n = Number(rest);
        if (!/^[+-]?\d+$/.test(rest) || !Number.isSafeInteger(n)) throw new RespProtocolError('bad integer');
        return n;
      }
      case '$': {
        const len = this.Length(rest, MAX_BULK_BYTES);
        if (len < 0) return null;
        if (this.Buf.length - this.Pos < len + 2) return undefined;
        const s = this.Buf.toString('utf8', this.Pos, this.Pos + len);
        if (this.Buf[this.Pos + len] !== 13 || this.Buf[this.Pos + len + 1] !== 10) throw new RespProtocolError('bulk not terminated');
        this.Pos += len + 2;
        return s;
      }
      case '*': {
        const len = this.Length(rest, MAX_ARRAY_LENGTH);
        if (len < 0) return null;
        const arr: RespValue[] = [];
        for (let i = 0; i < len; i++) {
          const v = this.Read(depth + 1);
          if (v === undefined) return undefined;
          arr.push(v);
        }
        return arr;
      }
      default:
        throw new RespProtocolError('unknown reply type');
    }
  }

  private Length(text: string, max: number): number {
    if (!/^-?\d{1,10}$/.test(text)) throw new RespProtocolError('bad length');
    const n = Number(text);
    if (n < -1 || n > max) throw new RespProtocolError('length out of range');
    return n;
  }

  /**
   * One CRLF-terminated line (without the CRLF), or undefined. Lines are capped at MAX_LINE_BYTES
   * whether or not their CRLF has arrived: checking only the unterminated case let a long line
   * through when it came in one chunk with its CRLF (ADR-0236).
   */
  private Line(): string | undefined {
    const end = this.Buf.indexOf(CRLF, this.Pos);
    if (end < 0) {
      // A lone CR at the end may be the first half of the CRLF: it isn't part of the line.
      const pending = this.Buf.length - this.Pos - (this.Buf[this.Buf.length - 1] === 13 ? 1 : 0);
      if (pending > MAX_LINE_BYTES) throw new RespProtocolError('line too long');
      return undefined;
    }
    if (end - this.Pos > MAX_LINE_BYTES) throw new RespProtocolError('line too long');
    const s = this.Buf.toString('utf8', this.Pos, end);
    this.Pos = end + 2;
    return s;
  }
}
