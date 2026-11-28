/**
 * Loads the Jam protocol schemas from protocol/jam/schemas and validates frames and REST bodies.
 */
import { readFileSync, existsSync } from 'node:fs';
import { join, dirname } from 'node:path';
import { fileURLToPath } from 'node:url';
import { SchemaSet, type ValidationResult } from './validator.ts';
import type { ClientMessage, ConnectClientMessage, ServerMessage } from '../../../../protocol/jam/generated/jam-types.ts';

/** The only protocol version this server speaks. */
export const PROTOCOL_VERSION = 1;

const FILES = [
  'common.schema.json', 'envelope.schema.json', 'events.schema.json', 'commands.schema.json', 'rest.schema.json',
  // Unrecorded Connect (ADR-0200).
  'connect_events.schema.json', 'connect_commands.schema.json', 'connect_e2e.schema.json',
];

/** Where the schema folder is: JAM_SCHEMA_DIR, the repo layout, or the Docker image layout. */
function schemaDir(): string {
  const fromEnv = process.env['JAM_SCHEMA_DIR'];
  if (fromEnv) return fromEnv;
  const here = dirname(fileURLToPath(import.meta.url));
  const repo = join(here, '..', '..', '..', '..', 'protocol', 'jam', 'schemas');
  if (existsSync(repo)) return repo;
  return join(here, '..', '..', 'protocol', 'jam', 'schemas');
}

/** A message type key is lower snake_case; PascalCase definitions are helpers, not messages. */
function isMessageKey(key: string): boolean {
  return /^[a-z][a-z_]*$/.test(key);
}

/** Result of parsing a client frame. */
export type ParsedClient = { ok: true; message: ClientMessage } | { ok: false; error: string; seq?: number };

/** Result of parsing a frame on an Unrecorded Connect socket. */
export type ParsedConnectClient = { ok: true; message: ConnectClientMessage } | { ok: false; error: string; seq?: number };

/** Schema-backed validation for the whole protocol. Load once per process. */
export class Protocol {
  /** The schema documents. */
  private readonly Schemas = new SchemaSet();

  constructor(dir: string = schemaDir()) {
    for (const f of FILES) this.Schemas.Add(f, JSON.parse(readFileSync(join(dir, f), 'utf8')));
    this.Schemas.Seal();
  }

  /** Parses and validates one client text frame (envelope, then payload by type). */
  ParseClientFrame(text: string): ParsedClient {
    let value: unknown;
    try {
      value = JSON.parse(text);
    } catch {
      return { ok: false, error: 'not JSON' };
    }
    const env = this.Schemas.Validate('envelope.schema.json', 'ClientEnvelope', value);
    if (!env.ok) return { ok: false, error: `envelope ${env.error}` };
    const msg = value as { type: string; seq: number; payload: unknown };
    if (!isMessageKey(msg.type) || !this.Schemas.Has('commands.schema.json', msg.type)) {
      return { ok: false, error: 'unknown command type', seq: msg.seq };
    }
    const body = this.Schemas.Validate('commands.schema.json', msg.type, msg.payload);
    if (!body.ok) return { ok: false, error: `payload ${body.error}`, seq: msg.seq };
    return { ok: true, message: value as ClientMessage };
  }

  /** Parses and validates one client text frame on a Connect socket (envelope, then payload by type). */
  ParseConnectClientFrame(text: string): ParsedConnectClient {
    let value: unknown;
    try {
      value = JSON.parse(text);
    } catch {
      return { ok: false, error: 'not JSON' };
    }
    const env = this.Schemas.Validate('envelope.schema.json', 'ClientEnvelope', value);
    if (!env.ok) return { ok: false, error: `envelope ${env.error}` };
    const msg = value as { type: string; seq: number; payload: unknown };
    if (!isMessageKey(msg.type) || !this.Schemas.Has('connect_commands.schema.json', msg.type)) {
      return { ok: false, error: 'unknown command type', seq: msg.seq };
    }
    const body = this.Schemas.Validate('connect_commands.schema.json', msg.type, msg.payload);
    if (!body.ok) return { ok: false, error: `payload ${body.error}`, seq: msg.seq };
    return { ok: true, message: value as ConnectClientMessage };
  }

  /** Validates a frame sent on a Connect socket (tests and debug). */
  ValidateConnectServerMessage(value: unknown): ValidationResult {
    const env = this.Schemas.Validate('envelope.schema.json', 'ServerEnvelope', value);
    if (!env.ok) return env;
    const msg = value as { type: string; payload: unknown };
    if (!isMessageKey(msg.type) || !this.Schemas.Has('connect_events.schema.json', msg.type)) {
      return { ok: false, error: 'unknown event type' };
    }
    return this.Schemas.Validate('connect_events.schema.json', msg.type, msg.payload);
  }

  /** Validates a server frame. The gateway checks every outgoing frame in tests and debug mode. */
  ValidateServerMessage(value: unknown): ValidationResult {
    const env = this.Schemas.Validate('envelope.schema.json', 'ServerEnvelope', value);
    if (!env.ok) return env;
    const msg = value as ServerMessage;
    if (!isMessageKey(msg.type) || !this.Schemas.Has('events.schema.json', msg.type)) {
      return { ok: false, error: 'unknown event type' };
    }
    return this.Schemas.Validate('events.schema.json', msg.type, msg.payload);
  }

  /** Validates a REST body against a rest.schema.json definition. */
  ValidateRest(definition: string, value: unknown): ValidationResult {
    return this.Schemas.Validate('rest.schema.json', definition, value);
  }

  /** Validates against any definition, for tests. */
  ValidateDefinition(file: string, definition: string, value: unknown): ValidationResult {
    return this.Schemas.Validate(file, definition, value);
  }
}
