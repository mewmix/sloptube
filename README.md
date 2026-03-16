# sloptube

Compression-first, self-hosted AI video dump with HTMX + C + SQLite.

## Principles
- No framework bloat.
- Fast page loads, tiny payloads.
- Storage + bandwidth efficiency first.
- Plain HTML + HTMX for interactivity.

## Stack
- C (HTTP server)
- SQLite (metadata)
- HTMX (UI interactions)
- ffmpeg (transcode/compression)

## Quick start
```bash
cd sloptube
cp .env.example .env
make dev
```

Open: http://localhost:8080

## Checkpoints (anti-regression)
```bash
make checkpoint
```

This runs schema, constraint, compile, and HTTP route checks.

## Endpoints (current)
- `GET /` upload form + filters page
- `POST /upload` ingest browser-picked file (multipart) or optional server `source_path`, compress via ffmpeg, index in SQLite
- `GET /videos?genre=&creator=` SQL-backed feed partial with filters

## Minimal upload flow
1. Open `/` and fill creator/title/genre
2. Pick a local video file in the browser and click `Upload`
3. Server writes upload to `tmp/uploads/` and compresses to `tmp/videos/<sha>.mp4`
4. Metadata + relations are inserted into SQLite

## Directory layout
- `src/` C sources
- `web/` HTML templates/assets
- `sql/` schema/migrations
- `scripts/` helper scripts (compression, bootstrap)
- `tmp/` local runtime scratch
