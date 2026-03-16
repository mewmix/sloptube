#!/usr/bin/env bash
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$ROOT"

fail() { echo "[FAIL] $1" >&2; exit 1; }
pass() { echo "[PASS] $1"; }

mkdir -p tmp
PORT="${PORT:-18080}"
BASE_URL="http://127.0.0.1:${PORT}"

# checkpoint 1: schema applies cleanly
DB="tmp/checkpoint.db"
rm -f "$DB" "$DB-shm" "$DB-wal"
sqlite3 "$DB" < sql/schema.sql || fail "schema apply"
pass "schema apply"

# checkpoint 2: constraints + dedupe hold
sqlite3 "$DB" <<'SQL' || fail "constraint/unique checks"
INSERT INTO creators(handle,display_name) VALUES ('ze_rg','ze rg');
INSERT INTO genres(name) VALUES ('slop');
INSERT INTO videos(
  creator_id,title,description,source_sha256,source_path,compressed_path,thumbnail_path,
  src_codec,src_width,src_height,src_duration_seconds,src_size_bytes,src_bitrate_kbps,
  out_codec,out_width,out_height,out_duration_seconds,out_size_bytes,out_bitrate_kbps,out_crf,out_preset,
  visibility,ingest_status
) VALUES (
  1,'v1','d',
  'aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa',
  '/src/a.mp4','/out/a.mp4','/thumb/a.jpg',
  'h264',1920,1080,10.0,1000000,800,
  'h264',1280,720,10.0,400000,320,32,'veryfast',
  'public','ready'
);
SQL
# duplicate hash must fail
if sqlite3 "$DB" >/dev/null 2>&1 <<'SQL'
INSERT INTO videos(
  creator_id,title,description,source_sha256,source_path,compressed_path,thumbnail_path,
  src_codec,src_width,src_height,src_duration_seconds,src_size_bytes,src_bitrate_kbps,
  out_codec,out_width,out_height,out_duration_seconds,out_size_bytes,out_bitrate_kbps,out_crf,out_preset,
  visibility,ingest_status
) VALUES (
  1,'dup','d',
  'aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa',
  '/src/b.mp4','/out/b.mp4','/thumb/b.jpg',
  'h264',1920,1080,10.0,1000000,800,
  'h264',1280,720,10.0,400000,320,32,'veryfast',
  'public','ready'
);
SQL
then
  fail "unique hash enforcement"
fi
pass "unique hash enforcement"

# checkpoint 3: binary compiles
make all >/dev/null || fail "compile"
pass "compile"

# checkpoint 4: HTTP endpoints basic behavior
rm -f tmp/sloptube.db tmp/sloptube.db-shm tmp/sloptube.db-wal
sqlite3 tmp/sloptube.db < sql/schema.sql || fail "runtime db apply"
PORT="$PORT" ./bin/sloptube >tmp/server.log 2>&1 &
PID=$!
trap 'kill $PID >/dev/null 2>&1 || true' EXIT

for _ in {1..40}; do
  if curl -fsS "${BASE_URL}/" >/dev/null 2>&1; then break; fi
  if ! kill -0 "$PID" >/dev/null 2>&1; then
    cat tmp/server.log >&2 || true
    fail "server failed to start"
  fi
  sleep 0.1
done

HOME_HTML="$(curl -fsS "${BASE_URL}/")" || fail "GET /"
[[ "$HOME_HTML" == *"sloptube"* ]] || fail "GET / content"
pass "GET /"

# checkpoint 5: minimal upload+compress pipeline
TEST_IN="tmp/checkpoint-src.mp4"
ffmpeg -y -f lavfi -i testsrc=size=320x240:rate=24 -t 1 -pix_fmt yuv420p "$TEST_IN" >/dev/null 2>&1 || fail "generate source video"

UPLOAD_RESP="$(curl -fsS -X POST "${BASE_URL}/upload" \
  -F "creator=checkpoint" \
  -F "title=checkpoint upload" \
  -F "genre=test" \
  -F "video=@${TEST_IN};type=video/mp4")" || fail "POST /upload"
[[ "$UPLOAD_RESP" == *"ingested"* ]] || fail "upload response"
TEST_SHA="$(shasum -a 256 "$TEST_IN" | awk '{print $1}')"
[[ -f "tmp/videos/${TEST_SHA}.mp4" ]] || fail "compressed artifact write"
[[ "$(sqlite3 tmp/sloptube.db "SELECT COUNT(*) FROM creators WHERE handle='checkpoint';")" == "1" ]] || fail "creator upsert"
[[ "$(sqlite3 tmp/sloptube.db "SELECT COUNT(*) FROM genres WHERE name='test';")" == "1" ]] || fail "genre upsert"
[[ "$(sqlite3 tmp/sloptube.db "SELECT COUNT(*) FROM videos WHERE source_sha256='${TEST_SHA}';")" == "1" ]] || fail "video insert"
pass "upload persistence"
pass "POST /upload"

FEED_HTML="$(curl -fsS "${BASE_URL}/videos?creator=checkpoint&genre=test")" || fail "GET /videos"
[[ "$FEED_HTML" == *"checkpoint upload"* ]] || fail "GET /videos content"
EMPTY_FEED_HTML="$(curl -fsS "${BASE_URL}/videos?creator=does_not_exist")" || fail "GET /videos empty"
[[ "$EMPTY_FEED_HTML" == *"no videos yet"* ]] || fail "GET /videos empty content"
pass "GET /videos"

HTTP_CODE="$(curl -s -o /dev/null -w "%{http_code}" "${BASE_URL}/nope")"
[[ "$HTTP_CODE" == "404" ]] || fail "404 route"
pass "404 route"

echo "All checkpoints passed."
