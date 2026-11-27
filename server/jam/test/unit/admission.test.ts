/**
 * M10-46 (ADR-0175): which join tokens admit which keys, and how the admitted set stays bounded.
 * The end-to-end behaviour (rotate, drop, reconnect) is in test/fr/fr14-15-kick-meta.test.ts.
 */
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { admitsJoinToken, forgetAdmitted, rememberAdmitted } from '../../src/orchestrator/admission.ts';
import type { AdmittedKey, ParticipantRecord } from '../../src/store/StateStore.ts';
import { ADMITTED_MAX } from '../../src/store/StateStore.ts';
import { hashSecret } from '../../src/util/crypto.ts';

function room(joinToken: string, admitted: AdmittedKey[] = [], present: string[] = []): { joinToken: string; admitted: AdmittedKey[]; participants: ParticipantRecord[] } {
  return { joinToken, admitted, participants: present.map((id) => ({ id }) as ParticipantRecord) };
}

test('M10-46 admission: the current link admits any key; an old link only the key admitted with it', () => {
  const r = room('linkC', [{ id: 'alice', joinTokenHash: hashSecret('linkA') }, { id: 'bob', joinTokenHash: hashSecret('linkB') }]);
  assert.ok(admitsJoinToken(r, 'stranger', hashSecret('linkC')));
  assert.ok(admitsJoinToken(r, 'alice', hashSecret('linkA')));
  assert.ok(admitsJoinToken(r, 'bob', hashSecret('linkB')));
  assert.ok(!admitsJoinToken(r, 'stranger', hashSecret('linkA')), 'a new key needs the current link');
  assert.ok(!admitsJoinToken(r, 'alice', hashSecret('linkB')), 'another key\'s old link');
  assert.ok(!admitsJoinToken(r, 'bob', hashSecret('linkA')));
  assert.ok(!admitsJoinToken(r, 'alice', 'not-a-hash'), 'malformed input never matches');
  forgetAdmitted(r, 'alice');
  assert.ok(!admitsJoinToken(r, 'alice', hashSecret('linkA')), 'kick forgets the key');
  assert.ok(admitsJoinToken(r, 'bob', hashSecret('linkB')));
});

test('M10-46 admission: rejoining refreshes the entry and moves it to the end; the newest token wins', () => {
  const r = room('linkB', [{ id: 'alice', joinTokenHash: hashSecret('linkA') }, { id: 'bob', joinTokenHash: hashSecret('linkA') }]);
  rememberAdmitted(r, 'alice', hashSecret('linkB'));
  assert.deepEqual(r.admitted.map((a) => a.id), ['bob', 'alice']);
  assert.equal(r.admitted.length, 2, 'one entry per key');
  assert.ok(admitsJoinToken({ ...r, joinToken: 'linkC' }, 'alice', hashSecret('linkB')));
  const before = JSON.stringify(r.admitted);
  rememberAdmitted(r, 'alice', hashSecret('linkB'));
  assert.equal(JSON.stringify(r.admitted), before, 'the same admission again changes nothing (no Redis write)');
});

test('M10-46 admission: the set is capped, and keys in the room right now are never the ones evicted', () => {
  const r = room('link', [], ['k0', 'k1']);
  for (let i = 0; i < 12; i++) rememberAdmitted(r, `k${i}`, hashSecret('link'), 5);
  assert.equal(r.admitted.length, 5);
  assert.deepEqual(r.admitted.map((a) => a.id), ['k0', 'k1', 'k9', 'k10', 'k11'], 'oldest absent keys go first');
  assert.ok(ADMITTED_MAX >= 50 * 2, 'the default cap is well above the default participant cap');
  // More present keys than the cap (a misconfiguration): still bounded.
  const crowded = room('link', [], ['a', 'b', 'c']);
  for (const id of ['a', 'b', 'c']) rememberAdmitted(crowded, id, hashSecret('link'), 2);
  assert.equal(crowded.admitted.length, 2);
});
