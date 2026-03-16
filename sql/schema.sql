PRAGMA foreign_keys = ON;

-- Core entities
CREATE TABLE IF NOT EXISTS creators (
  id INTEGER PRIMARY KEY,
  handle TEXT NOT NULL UNIQUE COLLATE NOCASE,
  display_name TEXT NOT NULL,
  bio TEXT NOT NULL DEFAULT '',
  created_at TEXT NOT NULL DEFAULT CURRENT_TIMESTAMP,
  updated_at TEXT NOT NULL DEFAULT CURRENT_TIMESTAMP,
  CHECK (length(handle) BETWEEN 2 AND 64)
);

CREATE TABLE IF NOT EXISTS genres (
  id INTEGER PRIMARY KEY,
  name TEXT NOT NULL UNIQUE COLLATE NOCASE,
  created_at TEXT NOT NULL DEFAULT CURRENT_TIMESTAMP,
  CHECK (length(name) BETWEEN 2 AND 48)
);

-- Video metadata (compression-first, track source vs encoded)
CREATE TABLE IF NOT EXISTS videos (
  id INTEGER PRIMARY KEY,

  creator_id INTEGER NOT NULL,
  title TEXT NOT NULL,
  description TEXT NOT NULL DEFAULT '',

  -- dedupe/integrity
  source_sha256 TEXT NOT NULL,

  -- filesystem paths
  source_path TEXT NOT NULL,
  compressed_path TEXT NOT NULL,
  thumbnail_path TEXT NOT NULL DEFAULT '',

  -- source media stats
  src_codec TEXT NOT NULL DEFAULT '',
  src_width INTEGER NOT NULL,
  src_height INTEGER NOT NULL,
  src_duration_seconds REAL NOT NULL,
  src_size_bytes INTEGER NOT NULL,
  src_bitrate_kbps INTEGER NOT NULL,

  -- compressed media stats
  out_codec TEXT NOT NULL DEFAULT 'h264',
  out_width INTEGER NOT NULL,
  out_height INTEGER NOT NULL,
  out_duration_seconds REAL NOT NULL,
  out_size_bytes INTEGER NOT NULL,
  out_bitrate_kbps INTEGER NOT NULL,
  out_crf INTEGER NOT NULL DEFAULT 32,
  out_preset TEXT NOT NULL DEFAULT 'veryfast',

  -- lifecycle
  visibility TEXT NOT NULL DEFAULT 'public', -- public|unlisted|private
  ingest_status TEXT NOT NULL DEFAULT 'ready', -- queued|processing|ready|failed
  error_message TEXT NOT NULL DEFAULT '',

  created_at TEXT NOT NULL DEFAULT CURRENT_TIMESTAMP,
  updated_at TEXT NOT NULL DEFAULT CURRENT_TIMESTAMP,

  FOREIGN KEY (creator_id) REFERENCES creators(id) ON DELETE CASCADE,

  CHECK (length(title) BETWEEN 1 AND 180),
  CHECK (src_width > 0 AND src_height > 0),
  CHECK (out_width > 0 AND out_height > 0),
  CHECK (src_duration_seconds > 0),
  CHECK (out_duration_seconds > 0),
  CHECK (src_size_bytes > 0),
  CHECK (out_size_bytes > 0),
  CHECK (src_bitrate_kbps > 0),
  CHECK (out_bitrate_kbps > 0),
  CHECK (out_crf BETWEEN 0 AND 51),
  CHECK (visibility IN ('public','unlisted','private')),
  CHECK (ingest_status IN ('queued','processing','ready','failed')),
  CHECK (length(source_sha256) = 64)
);

CREATE TABLE IF NOT EXISTS video_genres (
  video_id INTEGER NOT NULL,
  genre_id INTEGER NOT NULL,
  PRIMARY KEY (video_id, genre_id),
  FOREIGN KEY (video_id) REFERENCES videos(id) ON DELETE CASCADE,
  FOREIGN KEY (genre_id) REFERENCES genres(id) ON DELETE CASCADE
);

-- Performance indexes
CREATE UNIQUE INDEX IF NOT EXISTS idx_videos_source_sha256 ON videos(source_sha256);
CREATE INDEX IF NOT EXISTS idx_videos_creator_created ON videos(creator_id, created_at DESC);
CREATE INDEX IF NOT EXISTS idx_videos_visibility_created ON videos(visibility, created_at DESC);
CREATE INDEX IF NOT EXISTS idx_videos_status_created ON videos(ingest_status, created_at DESC);
CREATE INDEX IF NOT EXISTS idx_video_genres_genre_video ON video_genres(genre_id, video_id);

-- Optional trigger helpers for updated_at
CREATE TRIGGER IF NOT EXISTS trg_creators_updated_at
AFTER UPDATE ON creators
FOR EACH ROW
BEGIN
  UPDATE creators SET updated_at = CURRENT_TIMESTAMP WHERE id = OLD.id;
END;

CREATE TRIGGER IF NOT EXISTS trg_videos_updated_at
AFTER UPDATE ON videos
FOR EACH ROW
BEGIN
  UPDATE videos SET updated_at = CURRENT_TIMESTAMP WHERE id = OLD.id;
END;
