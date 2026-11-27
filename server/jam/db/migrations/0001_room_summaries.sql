-- 0001: end-of-room summaries (11.3). Applied by src/persist/migrate.ts as jam_migrator, the owner
-- of schema jam (created by db/init/00-roles.sh). Ids, counts and public video ids only: no names,
-- keys, tokens or chat text ever reach Postgres (SECURITY.md, M11).
--
-- Three tables, each partitioned by month on its time column, each with a DEFAULT partition so a
-- late or early row is never lost. jam.ensure_partitions() creates the monthly partitions ahead of
-- time; jam.drop_partitions_before() is the retention job.

CREATE TABLE jam.room_summary (
  session_id            text        NOT NULL CHECK (session_id ~ '^[A-Za-z0-9_-]{22}$'),
  created_at            timestamptz NOT NULL,
  closed_at             timestamptz NOT NULL,
  close_reason          text        NOT NULL CHECK (close_reason IN ('expired', 'shutdown')),
  peak_participants     integer     NOT NULL CHECK (peak_participants BETWEEN 0 AND 100000),
  distinct_participants integer     NOT NULL CHECK (distinct_participants BETWEEN 0 AND 100000),
  queue_adds            integer     NOT NULL CHECK (queue_adds >= 0),
  chat_messages         integer     NOT NULL CHECK (chat_messages >= 0),
  host_changes          integer     NOT NULL CHECK (host_changes >= 0),
  failovers             integer     NOT NULL CHECK (failovers >= 0),
  tracks_played         integer     NOT NULL CHECK (tracks_played >= 0),
  reactions_total       integer     NOT NULL CHECK (reactions_total >= 0),
  written_at            timestamptz NOT NULL DEFAULT now(),
  CHECK (closed_at >= created_at),
  PRIMARY KEY (session_id, closed_at)
) PARTITION BY RANGE (closed_at);

-- One row per track that started in a room.
CREATE TABLE jam.track_play (
  session_id text        NOT NULL CHECK (session_id ~ '^[A-Za-z0-9_-]{22}$'),
  position   integer     NOT NULL CHECK (position >= 0),
  video_id   text        NOT NULL CHECK (video_id ~ '^[A-Za-z0-9_-]{11}$'),
  played_at  timestamptz NOT NULL,
  PRIMARY KEY (session_id, played_at, position)
) PARTITION BY RANGE (played_at);

-- The reaction rollup: one counter per room, minute and emoji (never per participant).
CREATE TABLE jam.reaction_rollup (
  session_id text        NOT NULL CHECK (session_id ~ '^[A-Za-z0-9_-]{22}$'),
  minute     timestamptz NOT NULL CHECK (date_trunc('minute', minute) = minute),
  emoji      text        NOT NULL CHECK (char_length(emoji) BETWEEN 1 AND 8),
  count      integer     NOT NULL CHECK (count > 0),
  PRIMARY KEY (session_id, minute, emoji)
) PARTITION BY RANGE (minute);

CREATE TABLE jam.room_summary_default    PARTITION OF jam.room_summary DEFAULT;
CREATE TABLE jam.track_play_default      PARTITION OF jam.track_play DEFAULT;
CREATE TABLE jam.reaction_rollup_default PARTITION OF jam.reaction_rollup DEFAULT;

CREATE INDEX room_summary_closed_at ON jam.room_summary (closed_at);
CREATE INDEX track_play_video ON jam.track_play (video_id, played_at);

-- Creates the monthly partitions from last month to months_ahead months ahead, for all three
-- tables. SECURITY DEFINER so the writer may call it without owning the tables; the search_path
-- is pinned (the classic SECURITY DEFINER hijack is an attacker-owned object earlier in the
-- path), and identifiers go through format('%I') only.
CREATE FUNCTION jam.ensure_partitions(months_ahead integer DEFAULT 3)
RETURNS integer
LANGUAGE plpgsql
SECURITY DEFINER
SET search_path = pg_catalog, pg_temp
AS $fn$
DECLARE
  base   date := date_trunc('month', now())::date - interval '1 month';
  m      date;
  t      text;
  part   text;
  made   integer := 0;
BEGIN
  IF months_ahead IS NULL OR months_ahead < 0 OR months_ahead > 24 THEN
    RAISE EXCEPTION 'months_ahead must be 0..24';
  END IF;
  FOREACH t IN ARRAY ARRAY['room_summary', 'track_play', 'reaction_rollup'] LOOP
    FOR i IN 0 .. months_ahead + 1 LOOP
      m := (base + make_interval(months => i))::date;
      part := t || '_' || to_char(m, 'YYYY_MM');
      IF to_regclass(format('jam.%I', part)) IS NULL THEN
        EXECUTE format('CREATE TABLE jam.%I PARTITION OF jam.%I FOR VALUES FROM (%L) TO (%L)',
                       part, t, m::timestamptz, (m + interval '1 month')::timestamptz);
        made := made + 1;
      END IF;
    END LOOP;
  END LOOP;
  RETURN made;
END
$fn$;

-- Retention: drops whole monthly partitions older than keep_months (the owner runs it).
CREATE FUNCTION jam.drop_partitions_before(keep_months integer)
RETURNS integer
LANGUAGE plpgsql
SET search_path = pg_catalog, pg_temp
AS $fn$
DECLARE
  cutoff text;
  r      record;
  n      integer := 0;
BEGIN
  IF keep_months IS NULL OR keep_months < 1 THEN
    RAISE EXCEPTION 'keep_months must be at least 1';
  END IF;
  cutoff := to_char(date_trunc('month', now()) - make_interval(months => keep_months), 'YYYY_MM');
  FOR r IN
    SELECT c.relname FROM pg_class c JOIN pg_namespace ns ON ns.oid = c.relnamespace
    WHERE ns.nspname = 'jam' AND c.relname ~ '^(room_summary|track_play|reaction_rollup)_[0-9]{4}_[0-9]{2}$'
      AND right(c.relname, 7) < cutoff
  LOOP
    EXECUTE format('DROP TABLE jam.%I', r.relname);
    n := n + 1;
  END LOOP;
  RETURN n;
END
$fn$;

SELECT jam.ensure_partitions(3);

-- Least privilege: the writer may insert summaries and create partitions through the function,
-- nothing else; the reader may only read. Roles are created by db/init/00-roles.sh.
REVOKE ALL ON SCHEMA jam FROM PUBLIC;
REVOKE ALL ON ALL TABLES IN SCHEMA jam FROM PUBLIC;
REVOKE ALL ON FUNCTION jam.ensure_partitions(integer) FROM PUBLIC;
REVOKE ALL ON FUNCTION jam.drop_partitions_before(integer) FROM PUBLIC;
GRANT USAGE ON SCHEMA jam TO jam_writer, jam_reader;
GRANT INSERT ON jam.room_summary, jam.track_play, jam.reaction_rollup TO jam_writer;
GRANT EXECUTE ON FUNCTION jam.ensure_partitions(integer) TO jam_writer;
GRANT SELECT ON jam.room_summary, jam.track_play, jam.reaction_rollup TO jam_reader;
ALTER DEFAULT PRIVILEGES IN SCHEMA jam GRANT SELECT ON TABLES TO jam_reader;
