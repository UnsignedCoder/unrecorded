# Unrecorded Jam server, single node (Phase 10.9). Build from the repository root:
#
#   docker build -f server/jam/Dockerfile -t unrecorded-jam:0.4.0 .
#
# The version is server/jam/package.json's; JAM_VERSION below, the tag in deploy/compose.yaml and
# serverVersion in src/config.ts must match it (test/unit/deploy-config.test.ts checks all of them).
#   docker build -f server/jam/Dockerfile --target test .     # typecheck + full test suite on this Node
#
# Base: the official Node 26 Active LTS image on Alpine, pinned by digest (ADR-0067: Node 25 is end of
# life since 2026-06-01, so the image runs 26 LTS; the code and tests run on both). Update the
# digest with the tag, never the tag alone. No secrets are baked in: the server has none to begin
# with (room tokens live in memory), and configuration is JAM_* environment variables.
ARG NODE_IMAGE=node:26.13.1-alpine3.23@sha256:39d8c143e60e99ae98f014bebea1e72fc96d3c9bdf9504bc3a27af5c05bfa39f
ARG JAM_VERSION=0.4.0

# ---- production dependencies (ws, prom-client, postgres), from the lockfile, no install scripts ----
FROM ${NODE_IMAGE} AS deps
WORKDIR /app/server/jam
COPY server/jam/package.json server/jam/package-lock.json server/jam/.npmrc ./
RUN npm ci --omit=dev --ignore-scripts --no-audit --no-fund && npm cache clean --force

# ---- test stage: dev dependencies, typecheck, every unit, FR and security test ----
FROM ${NODE_IMAGE} AS test
WORKDIR /app/server/jam
COPY server/jam/package.json server/jam/package-lock.json server/jam/.npmrc ./
RUN npm ci --ignore-scripts --no-audit --no-fund
COPY protocol/jam /app/protocol/jam
COPY server/jam/tsconfig.json ./
COPY server/jam/src ./src
COPY server/jam/web ./web
COPY server/jam/test ./test
COPY server/jam/db ./db
# The dev PKI generator: the TLS unit tests use it (it never reaches the runtime stage).
COPY server/jam/deploy/make-tls.ts ./deploy/make-tls.ts
RUN npm run typecheck && npm test

# ---- runtime ----
FROM ${NODE_IMAGE} AS runtime
ARG JAM_VERSION
LABEL org.opencontainers.image.title="unrecorded-jam" org.opencontainers.image.version="${JAM_VERSION}"
# npm, npx, yarn and corepack are not needed to run the server: remove them from the attack surface.
RUN rm -rf /usr/local/lib/node_modules/npm /usr/local/lib/node_modules/corepack \
      /usr/local/bin/npm /usr/local/bin/npx /usr/local/bin/corepack /usr/local/bin/yarn /usr/local/bin/yarnpkg /opt/yarn-*
ENV NODE_ENV=production \
    WS_NO_BUFFER_UTIL=1 \
    WS_NO_UTF_8_VALIDATE=1 \
    JAM_HOST=0.0.0.0 \
    JAM_PORT=8787
WORKDIR /app/server/jam
# Same layout as the repository, so the server finds ../../protocol/jam/schemas. Root owns every
# file; the node user (uid 1000) can only read them.
COPY --from=deps /app/server/jam/node_modules ./node_modules
COPY server/jam/package.json ./
COPY server/jam/src ./src
# The Unrecorded Connect phone remote (ADR-0203): static files served at /connect/.
COPY server/jam/web/connect ./web/connect
COPY server/jam/db/migrations ./db/migrations
COPY protocol/jam/package.json /app/protocol/jam/package.json
COPY protocol/jam/schemas /app/protocol/jam/schemas
USER node
EXPOSE 8787
HEALTHCHECK --interval=30s --timeout=3s --start-period=5s --retries=3 \
  CMD ["node", "-e", "fetch('http://127.0.0.1:'+(process.env.JAM_PORT||8787)+'/healthz').then(r => process.exit(r.ok ? 0 : 1), () => process.exit(1))"]
STOPSIGNAL SIGTERM
# One image, four roles (11.1): src/main.ts (single process), src/gateway-main.ts,
# src/orchestrator-main.ts, src/persist-main.ts; compose and the manifests pick one with command.
CMD ["node", "src/main.ts"]
