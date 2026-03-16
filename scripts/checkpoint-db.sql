-- Optional manual DB checkpoint run:
-- sqlite3 tmp/checkpoint.db < scripts/checkpoint-db.sql

PRAGMA foreign_keys = ON;

INSERT INTO creators(handle, display_name) VALUES ('checkpoint_creator', 'Checkpoint Creator');
INSERT INTO genres(name) VALUES ('checkpoint_genre');

INSERT INTO videos(
  creator_id,title,description,source_sha256,source_path,compressed_path,thumbnail_path,
  src_codec,src_width,src_height,src_duration_seconds,src_size_bytes,src_bitrate_kbps,
  out_codec,out_width,out_height,out_duration_seconds,out_size_bytes,out_bitrate_kbps,out_crf,out_preset,
  visibility,ingest_status
)
VALUES(
  (SELECT id FROM creators WHERE handle='checkpoint_creator'),
  'checkpoint video','manual db checkpoint',
  'bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb',
  '/src/checkpoint.mp4','/out/checkpoint.mp4','/thumb/checkpoint.jpg',
  'h264',1920,1080,11.2,1234567,881,
  'h264',1280,720,11.2,456789,326,32,'veryfast',
  'public','ready'
);

INSERT OR IGNORE INTO video_genres(video_id, genre_id)
SELECT v.id, g.id
FROM videos v, genres g
WHERE v.source_sha256='bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb'
  AND g.name='checkpoint_genre';
