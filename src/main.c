#include <arpa/inet.h>
#include <ctype.h>
#include <errno.h>
#include <netinet/in.h>
#include <sqlite3.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

#define REQ_MAX (8 * 1024 * 1024)

static unsigned char req_buf[REQ_MAX];

static void respond(int client_fd, const char *status, const char *content_type, const char *body) {
  char header[512];
  int body_len = (int)strlen(body);
  int n = snprintf(header, sizeof(header),
                   "HTTP/1.1 %s\r\n"
                   "Content-Type: %s\r\n"
                   "Content-Length: %d\r\n"
                   "Connection: close\r\n\r\n",
                   status, content_type, body_len);
  send(client_fd, header, (size_t)n, 0);
  send(client_fd, body, (size_t)body_len, 0);
}

static int urldecode(char *dst, size_t dsz, const char *src) {
  size_t di = 0;
  for (size_t i = 0; src[i] && di + 1 < dsz; i++) {
    if (src[i] == '+') dst[di++] = ' ';
    else if (src[i] == '%' && src[i + 1] && src[i + 2]) {
      char h[3] = {src[i + 1], src[i + 2], 0};
      dst[di++] = (char)strtol(h, NULL, 16);
      i += 2;
    } else dst[di++] = src[i];
  }
  dst[di] = '\0';
  return 0;
}

static void get_param(const char *body, const char *key, char *out, size_t out_sz) {
  out[0] = '\0';
  size_t klen = strlen(key);
  const char *p = body;
  while (*p) {
    const char *amp = strchr(p, '&');
    size_t seglen = amp ? (size_t)(amp - p) : strlen(p);
    if (seglen > klen + 1 && strncmp(p, key, klen) == 0 && p[klen] == '=') {
      char enc[2048];
      size_t vlen = seglen - klen - 1;
      if (vlen >= sizeof(enc)) vlen = sizeof(enc) - 1;
      memcpy(enc, p + klen + 1, vlen);
      enc[vlen] = '\0';
      urldecode(out, out_sz, enc);
      return;
    }
    if (!amp) break;
    p = amp + 1;
  }
}

static int run_capture(const char *cmd, char *out, size_t out_sz) {
  FILE *fp = popen(cmd, "r");
  if (!fp) return -1;
  if (!fgets(out, (int)out_sz, fp)) out[0] = '\0';
  pclose(fp);
  size_t n = strlen(out);
  while (n > 0 && (out[n - 1] == '\n' || out[n - 1] == '\r')) out[--n] = '\0';
  return 0;
}

static int file_size(const char *path, long long *sz) {
  struct stat st;
  if (stat(path, &st) != 0) return -1;
  *sz = (long long)st.st_size;
  return 0;
}

static int db_exec(sqlite3 *db, const char *sql) {
  char *err = NULL;
  int rc = sqlite3_exec(db, sql, NULL, NULL, &err);
  if (rc != SQLITE_OK) {
    if (err) sqlite3_free(err);
    return -1;
  }
  return 0;
}

static int appendf(char *buf, size_t buf_sz, size_t *used, const char *fmt, ...) {
  if (*used >= buf_sz) return -1;
  va_list ap;
  va_start(ap, fmt);
  int n = vsnprintf(buf + *used, buf_sz - *used, fmt, ap);
  va_end(ap);
  if (n < 0) return -1;
  if ((size_t)n >= buf_sz - *used) {
    *used = buf_sz;
    return -1;
  }
  *used += (size_t)n;
  return 0;
}

static void html_escape(const char *src, char *dst, size_t dst_sz) {
  size_t di = 0;
  for (size_t i = 0; src[i] && di + 1 < dst_sz; i++) {
    const char *rep = NULL;
    switch (src[i]) {
      case '&': rep = "&amp;"; break;
      case '<': rep = "&lt;"; break;
      case '>': rep = "&gt;"; break;
      case '"': rep = "&quot;"; break;
      case '\'': rep = "&#39;"; break;
      default:
        dst[di++] = src[i];
        continue;
    }
    size_t rl = strlen(rep);
    if (di + rl >= dst_sz) break;
    memcpy(dst + di, rep, rl);
    di += rl;
  }
  dst[di] = '\0';
}

static void parse_request_target(const char *req, char *method, size_t method_sz, char *target, size_t target_sz) {
  method[0] = '\0';
  target[0] = '\0';
  if (sscanf(req, "%15s %2047s", method, target) != 2) {
    method[0] = '\0';
    target[0] = '\0';
    return;
  }
  method[method_sz - 1] = '\0';
  target[target_sz - 1] = '\0';
}

static const unsigned char *mem_find_bytes(const unsigned char *haystack, size_t haystack_len,
                                           const unsigned char *needle, size_t needle_len) {
  if (needle_len == 0) return haystack;
  if (haystack_len < needle_len) return NULL;
  for (size_t i = 0; i + needle_len <= haystack_len; i++) {
    if (memcmp(haystack + i, needle, needle_len) == 0) return haystack + i;
  }
  return NULL;
}

static int get_header_value(const char *headers, const char *name, char *out, size_t out_sz) {
  out[0] = '\0';
  size_t nlen = strlen(name);
  const char *line = strstr(headers, "\r\n");
  if (!line) return -1;
  line += 2;
  while (*line) {
    const char *eol = strstr(line, "\r\n");
    if (!eol) eol = line + strlen(line);
    if (eol == line) break;
    size_t llen = (size_t)(eol - line);
    if (llen > nlen + 1 && strncasecmp(line, name, nlen) == 0 && line[nlen] == ':') {
      const char *v = line + nlen + 1;
      while (*v == ' ' || *v == '\t') v++;
      size_t vlen = (size_t)(eol - v);
      if (vlen >= out_sz) vlen = out_sz - 1;
      memcpy(out, v, vlen);
      out[vlen] = '\0';
      return 0;
    }
    if (!*eol) break;
    line = eol + 2;
  }
  return -1;
}

static int parse_content_length(const char *headers, size_t *out_len) {
  char v[64];
  if (get_header_value(headers, "Content-Length", v, sizeof(v)) != 0) {
    *out_len = 0;
    return 0;
  }
  char *end = NULL;
  errno = 0;
  unsigned long long n = strtoull(v, &end, 10);
  if (errno != 0 || !end || *end != '\0') return -1;
  if (n > REQ_MAX) return -1;
  *out_len = (size_t)n;
  return 0;
}

static int extract_boundary(const char *content_type, char *out, size_t out_sz) {
  out[0] = '\0';
  for (size_t i = 0; content_type[i]; i++) {
    if (strncasecmp(content_type + i, "boundary=", 9) == 0) {
      const char *p = content_type + i + 9;
      if (*p == '"') {
        p++;
        const char *q = strchr(p, '"');
        if (!q) return -1;
        size_t len = (size_t)(q - p);
        if (len == 0 || len >= out_sz) return -1;
        memcpy(out, p, len);
        out[len] = '\0';
        return 0;
      }
      const char *q = p;
      while (*q && *q != ';' && *q != ' ' && *q != '\t') q++;
      size_t len = (size_t)(q - p);
      if (len == 0 || len >= out_sz) return -1;
      memcpy(out, p, len);
      out[len] = '\0';
      return 0;
    }
  }
  return -1;
}

static int extract_disposition_attr(const char *line, const char *key, char *out, size_t out_sz) {
  out[0] = '\0';
  size_t klen = strlen(key);
  const char *p = line;
  while (*p) {
    if (strncasecmp(p, key, klen) == 0 && p[klen] == '=') {
      p += klen + 1;
      if (*p == '"') {
        p++;
        const char *q = strchr(p, '"');
        if (!q) return -1;
        size_t len = (size_t)(q - p);
        if (len >= out_sz) len = out_sz - 1;
        memcpy(out, p, len);
        out[len] = '\0';
        return 0;
      }
      const char *q = p;
      while (*q && *q != ';' && *q != ' ' && *q != '\t') q++;
      size_t len = (size_t)(q - p);
      if (len >= out_sz) len = out_sz - 1;
      memcpy(out, p, len);
      out[len] = '\0';
      return 0;
    }
    p++;
  }
  return -1;
}

static int parse_multipart_form(const unsigned char *body, size_t body_len, const char *boundary,
                                char *creator, size_t creator_sz,
                                char *title, size_t title_sz,
                                char *genre, size_t genre_sz,
                                char *source_path, size_t source_path_sz,
                                const unsigned char **video_data, size_t *video_len) {
  creator[0] = '\0';
  title[0] = '\0';
  genre[0] = '\0';
  source_path[0] = '\0';
  *video_data = NULL;
  *video_len = 0;

  char marker[256];
  int mlen = snprintf(marker, sizeof(marker), "--%s", boundary);
  if (mlen <= 0 || (size_t)mlen >= sizeof(marker)) return -1;

  char between_parts[260];
  int plen = snprintf(between_parts, sizeof(between_parts), "\r\n--%s", boundary);
  if (plen <= 0 || (size_t)plen >= sizeof(between_parts)) return -1;

  const unsigned char *end = body + body_len;
  const unsigned char *cur = body;
  if ((size_t)(end - cur) < (size_t)mlen || memcmp(cur, marker, (size_t)mlen) != 0) return -1;
  cur += (size_t)mlen;

  while (cur < end) {
    if ((size_t)(end - cur) >= 2 && cur[0] == '-' && cur[1] == '-') return 0;
    if ((size_t)(end - cur) < 2 || cur[0] != '\r' || cur[1] != '\n') return -1;
    cur += 2;

    const unsigned char *part_hdr_end = mem_find_bytes(cur, (size_t)(end - cur), (const unsigned char *)"\r\n\r\n", 4);
    if (!part_hdr_end) return -1;
    size_t part_hdr_len = (size_t)(part_hdr_end - cur);
    if (part_hdr_len >= 2048) return -1;

    char part_headers[2048];
    memcpy(part_headers, cur, part_hdr_len);
    part_headers[part_hdr_len] = '\0';

    const unsigned char *part_data = part_hdr_end + 4;
    const unsigned char *next_boundary = mem_find_bytes(part_data, (size_t)(end - part_data),
                                                        (const unsigned char *)between_parts, (size_t)plen);
    if (!next_boundary) return -1;
    size_t part_data_len = (size_t)(next_boundary - part_data);

    char disposition[1024] = {0};
    char *line = part_headers;
    while (line && *line) {
      char *eol = strstr(line, "\r\n");
      if (eol) *eol = '\0';
      if (strncasecmp(line, "Content-Disposition:", 20) == 0) {
        const char *v = line + 20;
        while (*v == ' ' || *v == '\t') v++;
        strncpy(disposition, v, sizeof(disposition) - 1);
      }
      if (!eol) break;
      line = eol + 2;
    }

    char field_name[128];
    field_name[0] = '\0';
    (void)extract_disposition_attr(disposition, "name", field_name, sizeof(field_name));

    if (strcmp(field_name, "creator") == 0) {
      size_t n = part_data_len < creator_sz - 1 ? part_data_len : creator_sz - 1;
      memcpy(creator, part_data, n);
      creator[n] = '\0';
    } else if (strcmp(field_name, "title") == 0) {
      size_t n = part_data_len < title_sz - 1 ? part_data_len : title_sz - 1;
      memcpy(title, part_data, n);
      title[n] = '\0';
    } else if (strcmp(field_name, "genre") == 0) {
      size_t n = part_data_len < genre_sz - 1 ? part_data_len : genre_sz - 1;
      memcpy(genre, part_data, n);
      genre[n] = '\0';
    } else if (strcmp(field_name, "source_path") == 0) {
      size_t n = part_data_len < source_path_sz - 1 ? part_data_len : source_path_sz - 1;
      memcpy(source_path, part_data, n);
      source_path[n] = '\0';
    } else if ((strcmp(field_name, "video") == 0 || strcmp(field_name, "file") == 0) && part_data_len > 0) {
      *video_data = part_data;
      *video_len = part_data_len;
    }

    cur = next_boundary + (size_t)plen;
  }

  return 0;
}

static int write_uploaded_video(const unsigned char *data, size_t len, char *out_path, size_t out_path_sz) {
  static unsigned long seq = 0;
  seq++;

  mkdir("tmp/uploads", 0755);
  int n = snprintf(out_path, out_path_sz, "tmp/uploads/upload-%ld-%lu.mp4", (long)getpid(), seq);
  if (n <= 0 || (size_t)n >= out_path_sz) return -1;

  FILE *fp = fopen(out_path, "wb");
  if (!fp) return -1;
  if (len > 0 && fwrite(data, 1, len, fp) != len) {
    fclose(fp);
    unlink(out_path);
    return -1;
  }
  fclose(fp);
  return 0;
}

static int shell_quote(const char *src, char *dst, size_t dst_sz) {
  if (dst_sz < 3) return -1;
  size_t di = 0;
  dst[di++] = '\'';
  for (size_t i = 0; src[i]; i++) {
    if (src[i] == '\'') {
      if (di + 4 >= dst_sz) return -1;
      dst[di++] = '\'';
      dst[di++] = '\\';
      dst[di++] = '\'';
      dst[di++] = '\'';
    } else {
      if (di + 1 >= dst_sz) return -1;
      dst[di++] = src[i];
    }
  }
  if (di + 2 > dst_sz) return -1;
  dst[di++] = '\'';
  dst[di] = '\0';
  return 0;
}

static int render_videos_html(const char *creator_filter, const char *genre_filter, char *out, size_t out_sz) {
  out[0] = '\0';
  size_t used = 0;

  sqlite3 *db = NULL;
  if (sqlite3_open("tmp/sloptube.db", &db) != SQLITE_OK) {
    (void)appendf(out, out_sz, &used, "<div class='card'><b>error:</b> db open failed</div>");
    if (db) sqlite3_close(db);
    return -1;
  }

  const char *sql =
    "SELECT v.title, c.handle, v.compressed_path, COALESCE(GROUP_CONCAT(g.name, ', '), '') AS genres "
    "FROM videos v "
    "JOIN creators c ON c.id = v.creator_id "
    "LEFT JOIN video_genres vg ON vg.video_id = v.id "
    "LEFT JOIN genres g ON g.id = vg.genre_id "
    "WHERE v.visibility='public' AND v.ingest_status='ready' "
    "  AND (?1 = '' OR lower(c.handle) = lower(?1)) "
    "  AND (?2 = '' OR EXISTS ("
    "    SELECT 1 FROM video_genres vg2 "
    "    JOIN genres g2 ON g2.id = vg2.genre_id "
    "    WHERE vg2.video_id = v.id AND lower(g2.name) = lower(?2)"
    "  )) "
    "GROUP BY v.id "
    "ORDER BY v.created_at DESC, v.id DESC "
    "LIMIT 50;";

  sqlite3_stmt *st = NULL;
  int rc = sqlite3_prepare_v2(db, sql, -1, &st, NULL);
  if (rc != SQLITE_OK) {
    sqlite3_close(db);
    (void)appendf(out, out_sz, &used, "<div class='card'><b>error:</b> feed query prepare failed</div>");
    return -1;
  }
  sqlite3_bind_text(st, 1, creator_filter, -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(st, 2, genre_filter, -1, SQLITE_TRANSIENT);

  int rows = 0;
  while ((rc = sqlite3_step(st)) == SQLITE_ROW) {
    const char *title = (const char *)sqlite3_column_text(st, 0);
    const char *creator = (const char *)sqlite3_column_text(st, 1);
    const char *path = (const char *)sqlite3_column_text(st, 2);
    const char *genres = (const char *)sqlite3_column_text(st, 3);
    if (!title) title = "";
    if (!creator) creator = "";
    if (!path) path = "";
    if (!genres) genres = "";

    char etitle[512], ecreator[256], epath[1024], egenres[512];
    html_escape(title, etitle, sizeof(etitle));
    html_escape(creator, ecreator, sizeof(ecreator));
    html_escape(path, epath, sizeof(epath));
    html_escape(genres, egenres, sizeof(egenres));

    if (appendf(out, out_sz, &used,
                "<div class='card'><b>%s</b><br>creator: %s<br>genres: %s<br><small>%s</small></div>",
                etitle, ecreator, egenres[0] ? egenres : "-", epath) != 0) {
      break;
    }
    rows++;
  }

  sqlite3_finalize(st);
  sqlite3_close(db);

  if (rows == 0) {
    (void)appendf(out, out_sz, &used, "<div class='card'>no videos yet</div>");
  }
  return 0;
}

static int ingest_to_db(const char *creator_handle, const char *title, const char *genre, const char *src, const char *out, const char *sha,
                        const char *src_codec, int src_w, int src_h, double src_dur, long long src_size, int src_br,
                        const char *out_codec, int out_w, int out_h, double out_dur, long long out_size, int out_br) {
  sqlite3 *db = NULL;
  if (sqlite3_open("tmp/sloptube.db", &db) != SQLITE_OK) return -1;

  if (db_exec(db, "PRAGMA foreign_keys=ON;") != 0) { sqlite3_close(db); return -1; }

  sqlite3_stmt *st = NULL;
  int rc = sqlite3_prepare_v2(db, "INSERT INTO creators(handle, display_name) VALUES(?1, ?1) ON CONFLICT(handle) DO NOTHING;", -1, &st, NULL);
  if (rc != SQLITE_OK) { sqlite3_close(db); return -1; }
  sqlite3_bind_text(st, 1, creator_handle, -1, SQLITE_TRANSIENT);
  sqlite3_step(st); sqlite3_finalize(st);

  rc = sqlite3_prepare_v2(db, "INSERT INTO genres(name) VALUES(?1) ON CONFLICT(name) DO NOTHING;", -1, &st, NULL);
  if (rc != SQLITE_OK) { sqlite3_close(db); return -1; }
  sqlite3_bind_text(st, 1, genre, -1, SQLITE_TRANSIENT);
  sqlite3_step(st); sqlite3_finalize(st);

  rc = sqlite3_prepare_v2(db,
    "INSERT INTO videos(creator_id,title,description,source_sha256,source_path,compressed_path,thumbnail_path,"
    "src_codec,src_width,src_height,src_duration_seconds,src_size_bytes,src_bitrate_kbps,"
    "out_codec,out_width,out_height,out_duration_seconds,out_size_bytes,out_bitrate_kbps,out_crf,out_preset,visibility,ingest_status)"
    "VALUES((SELECT id FROM creators WHERE handle=?1),?2,'',?3,?4,?5,'',?6,?7,?8,?9,?10,?11,?12,?13,?14,?15,?16,?17,32,'veryfast','public','ready')"
    "ON CONFLICT(source_sha256) DO NOTHING;",
    -1, &st, NULL);
  if (rc != SQLITE_OK) { sqlite3_close(db); return -1; }
  sqlite3_bind_text(st,1,creator_handle,-1,SQLITE_TRANSIENT);
  sqlite3_bind_text(st,2,title,-1,SQLITE_TRANSIENT);
  sqlite3_bind_text(st,3,sha,-1,SQLITE_TRANSIENT);
  sqlite3_bind_text(st,4,src,-1,SQLITE_TRANSIENT);
  sqlite3_bind_text(st,5,out,-1,SQLITE_TRANSIENT);
  sqlite3_bind_text(st,6,src_codec,-1,SQLITE_TRANSIENT);
  sqlite3_bind_int(st,7,src_w); sqlite3_bind_int(st,8,src_h);
  sqlite3_bind_double(st,9,src_dur); sqlite3_bind_int64(st,10,src_size); sqlite3_bind_int(st,11,src_br);
  sqlite3_bind_text(st,12,out_codec,-1,SQLITE_TRANSIENT);
  sqlite3_bind_int(st,13,out_w); sqlite3_bind_int(st,14,out_h);
  sqlite3_bind_double(st,15,out_dur); sqlite3_bind_int64(st,16,out_size); sqlite3_bind_int(st,17,out_br);
  sqlite3_step(st); sqlite3_finalize(st);

  rc = sqlite3_prepare_v2(db,
    "INSERT OR IGNORE INTO video_genres(video_id, genre_id) "
    "SELECT v.id, g.id FROM videos v, genres g WHERE v.source_sha256=?1 AND g.name=?2;",
    -1, &st, NULL);
  if (rc != SQLITE_OK) { sqlite3_close(db); return -1; }
  sqlite3_bind_text(st,1,sha,-1,SQLITE_TRANSIENT);
  sqlite3_bind_text(st,2,genre,-1,SQLITE_TRANSIENT);
  sqlite3_step(st); sqlite3_finalize(st);

  sqlite3_close(db);
  return 0;
}

static int server_port(void) {
  const char *p = getenv("PORT");
  if (!p || !*p) return 8080;

  char *end = NULL;
  long v = strtol(p, &end, 10);
  if (*end != '\0' || v < 1 || v > 65535) {
    fprintf(stderr, "invalid PORT: %s\n", p);
    return -1;
  }
  return (int)v;
}

int main(void) {
  mkdir("tmp", 0755);
  mkdir("tmp/videos", 0755);

  int port = server_port();
  if (port < 0) return 1;

  int server_fd = socket(AF_INET, SOCK_STREAM, 0);
  if (server_fd < 0) {
    perror("socket");
    return 1;
  }
  int opt = 1;
  setsockopt(server_fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

  struct sockaddr_in addr = {0};
  addr.sin_family = AF_INET;
  addr.sin_addr.s_addr = INADDR_ANY;
  addr.sin_port = htons((uint16_t)port);

  if (bind(server_fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
    perror("bind");
    close(server_fd);
    return 1;
  }
  if (listen(server_fd, 16) < 0) {
    perror("listen");
    close(server_fd);
    return 1;
  }

  printf("sloptube listening on http://localhost:%d\n", port);
  fflush(stdout);

  for (;;) {
    int client_fd = accept(server_fd, NULL, NULL);
    if (client_fd < 0) continue;

    size_t total = 0;
    size_t header_len = 0;
    size_t content_len = 0;
    size_t need_total = 0;
    int have_headers = 0;
    int bad_request = 0;
    char headers[16384];
    headers[0] = '\0';

    while (total < sizeof(req_buf)) {
      ssize_t r = recv(client_fd, req_buf + total, sizeof(req_buf) - total, 0);
      if (r <= 0) { bad_request = 1; break; }
      total += (size_t)r;

      if (!have_headers) {
        const unsigned char *hdr = mem_find_bytes(req_buf, total, (const unsigned char *)"\r\n\r\n", 4);
        if (hdr) {
          header_len = (size_t)(hdr - req_buf);
          if (header_len >= sizeof(headers)) {
            respond(client_fd, "431 Request Header Fields Too Large", "text/plain; charset=utf-8", "headers too large\n");
            bad_request = 1;
            break;
          }
          memcpy(headers, req_buf, header_len);
          headers[header_len] = '\0';
          if (parse_content_length(headers, &content_len) != 0) {
            respond(client_fd, "400 Bad Request", "text/plain; charset=utf-8", "invalid content-length\n");
            bad_request = 1;
            break;
          }
          need_total = header_len + 4 + content_len;
          if (need_total > sizeof(req_buf)) {
            respond(client_fd, "413 Payload Too Large", "text/plain; charset=utf-8", "payload too large\n");
            bad_request = 1;
            break;
          }
          have_headers = 1;
        }
      }

      if (have_headers && total >= need_total) break;
    }

    if (bad_request) { close(client_fd); continue; }
    if (!have_headers || total < header_len + 4 || total < need_total) {
      respond(client_fd, "400 Bad Request", "text/plain; charset=utf-8", "incomplete request\n");
      close(client_fd);
      continue;
    }

    const unsigned char *body = req_buf + header_len + 4;
    size_t body_len = content_len;

    char method[16], target[2048], path[2048], query[2048];
    parse_request_target(headers, method, sizeof(method), target, sizeof(target));
    strncpy(path, target, sizeof(path) - 1);
    path[sizeof(path) - 1] = '\0';
    query[0] = '\0';
    char *qm = strchr(path, '?');
    if (qm) {
      strncpy(query, qm + 1, sizeof(query) - 1);
      query[sizeof(query) - 1] = '\0';
      *qm = '\0';
    }

    if (strcmp(method, "GET") == 0 && strcmp(path, "/") == 0) {
      const char *html =
        "<!doctype html><html><head><meta charset='utf-8'><title>sloptube</title>"
        "<script src='https://unpkg.com/htmx.org@1.9.12'></script>"
        "<style>body{font-family:system-ui;margin:2rem;max-width:900px}input{padding:.4rem;margin:.2rem}.card{border:1px solid #ddd;padding:.8rem;margin:.5rem 0;border-radius:8px}</style>"
        "</head><body><h1>sloptube</h1><p>compression-first AI video feed</p>"
        "<form hx-post='/upload' hx-target='#upload-result' hx-swap='innerHTML' "
        "enctype='multipart/form-data' hx-encoding='multipart/form-data'>"
        "<input name='creator' placeholder='creator handle' required>"
        "<input name='title' placeholder='title' required>"
        "<input name='genre' placeholder='genre' required>"
        "<input type='file' name='video' accept='video/*' required>"
        "<input name='source_path' placeholder='or /absolute/path/on-server (optional)' size='40'>"
        "<button type='submit'>Upload</button></form>"
        "<div id='upload-result' class='card'>waiting for upload</div>"
        "<form hx-get='/videos' hx-target='#feed' hx-swap='innerHTML'>"
        "<input name='creator' placeholder='creator filter'>"
        "<input name='genre' placeholder='genre filter'>"
        "<button type='submit'>filter</button></form>"
        "<div id='feed' hx-get='/videos' hx-trigger='load'></div></body></html>";
      respond(client_fd, "200 OK", "text/html; charset=utf-8", html);

    } else if (strcmp(method, "GET") == 0 && strcmp(path, "/videos") == 0) {
      char creator[128], genre[128];
      char html[16384];
      get_param(query, "creator", creator, sizeof(creator));
      get_param(query, "genre", genre, sizeof(genre));
      render_videos_html(creator, genre, html, sizeof(html));
      respond(client_fd, "200 OK", "text/html; charset=utf-8", html);

    } else if (strcmp(method, "POST") == 0 && strcmp(path, "/upload") == 0) {
      char creator[128], title[256], genre[128], source_path[1024];
      const unsigned char *video_data = NULL;
      size_t video_len = 0;
      char content_type[512];
      content_type[0] = '\0';
      (void)get_header_value(headers, "Content-Type", content_type, sizeof(content_type));

      if (strncasecmp(content_type, "multipart/form-data", 19) == 0) {
        char boundary[256];
        if (extract_boundary(content_type, boundary, sizeof(boundary)) != 0) {
          respond(client_fd, "400 Bad Request", "text/plain; charset=utf-8", "missing multipart boundary\n");
          close(client_fd);
          continue;
        }
        if (parse_multipart_form(body, body_len, boundary,
                                 creator, sizeof(creator),
                                 title, sizeof(title),
                                 genre, sizeof(genre),
                                 source_path, sizeof(source_path),
                                 &video_data, &video_len) != 0) {
          respond(client_fd, "400 Bad Request", "text/plain; charset=utf-8", "invalid multipart body\n");
          close(client_fd);
          continue;
        }
        if (video_data && video_len > 0) {
          if (write_uploaded_video(video_data, video_len, source_path, sizeof(source_path)) != 0) {
            respond(client_fd, "500 Internal Server Error", "text/plain; charset=utf-8", "failed to write upload\n");
            close(client_fd);
            continue;
          }
        }
      } else {
        char *body_text = (char *)malloc(body_len + 1);
        if (!body_text) {
          respond(client_fd, "500 Internal Server Error", "text/plain; charset=utf-8", "memory error\n");
          close(client_fd);
          continue;
        }
        memcpy(body_text, body, body_len);
        body_text[body_len] = '\0';

        get_param(body_text, "creator", creator, sizeof(creator));
        get_param(body_text, "title", title, sizeof(title));
        get_param(body_text, "genre", genre, sizeof(genre));
        get_param(body_text, "source_path", source_path, sizeof(source_path));
        free(body_text);
      }

      if (!creator[0] || !title[0] || !genre[0] || !source_path[0]) {
        respond(client_fd, "400 Bad Request", "text/plain", "missing fields\n");
        close(client_fd); continue;
      }

      char qsrc[4096], qout[4096];
      if (shell_quote(source_path, qsrc, sizeof(qsrc)) != 0) {
        respond(client_fd, "400 Bad Request", "text/plain; charset=utf-8", "invalid source path\n");
        close(client_fd); continue;
      }

      char cmd[16384], sha[128], out_path[1024];
      snprintf(cmd, sizeof(cmd), "shasum -a 256 %s | awk '{print $1}'", qsrc);
      if (run_capture(cmd, sha, sizeof(sha)) != 0 || strlen(sha) != 64) {
        respond(client_fd, "500 Internal Server Error", "text/plain", "hash failed\n");
        close(client_fd); continue;
      }
      snprintf(out_path, sizeof(out_path), "tmp/videos/%s.mp4", sha);
      if (shell_quote(out_path, qout, sizeof(qout)) != 0) {
        respond(client_fd, "500 Internal Server Error", "text/plain; charset=utf-8", "invalid output path\n");
        close(client_fd); continue;
      }

      snprintf(cmd, sizeof(cmd), "./scripts/compress.sh %s %s 32 veryfast >/dev/null 2>&1", qsrc, qout);
      if (system(cmd) != 0) {
        respond(client_fd, "500 Internal Server Error", "text/plain", "compression failed\n");
        close(client_fd); continue;
      }

      char s_codec[64] = "h264", o_codec[64] = "h264", b[128];
      int s_w = 640, s_h = 360, o_w = 640, o_h = 360;
      double s_d = 1.0, o_d = 1.0;
      int s_br = 300, o_br = 200;
      long long s_sz = 1, o_sz = 1;

      snprintf(cmd, sizeof(cmd), "ffprobe -v error -select_streams v:0 -show_entries stream=codec_name -of default=noprint_wrappers=1:nokey=1 %s", qsrc);
      run_capture(cmd, s_codec, sizeof(s_codec));
      snprintf(cmd, sizeof(cmd), "ffprobe -v error -select_streams v:0 -show_entries stream=width -of csv=p=0 %s", qsrc); run_capture(cmd, b, sizeof(b)); s_w = atoi(b);
      snprintf(cmd, sizeof(cmd), "ffprobe -v error -select_streams v:0 -show_entries stream=height -of csv=p=0 %s", qsrc); run_capture(cmd, b, sizeof(b)); s_h = atoi(b);
      snprintf(cmd, sizeof(cmd), "ffprobe -v error -show_entries format=duration -of csv=p=0 %s", qsrc); run_capture(cmd, b, sizeof(b)); s_d = atof(b);

      snprintf(cmd, sizeof(cmd), "ffprobe -v error -select_streams v:0 -show_entries stream=codec_name -of default=noprint_wrappers=1:nokey=1 %s", qout);
      run_capture(cmd, o_codec, sizeof(o_codec));
      snprintf(cmd, sizeof(cmd), "ffprobe -v error -select_streams v:0 -show_entries stream=width -of csv=p=0 %s", qout); run_capture(cmd, b, sizeof(b)); o_w = atoi(b);
      snprintf(cmd, sizeof(cmd), "ffprobe -v error -select_streams v:0 -show_entries stream=height -of csv=p=0 %s", qout); run_capture(cmd, b, sizeof(b)); o_h = atoi(b);
      snprintf(cmd, sizeof(cmd), "ffprobe -v error -show_entries format=duration -of csv=p=0 %s", qout); run_capture(cmd, b, sizeof(b)); o_d = atof(b);

      file_size(source_path, &s_sz);
      file_size(out_path, &o_sz);
      if (s_d > 0) s_br = (int)((s_sz * 8.0) / s_d / 1000.0);
      if (o_d > 0) o_br = (int)((o_sz * 8.0) / o_d / 1000.0);

      if (ingest_to_db(creator, title, genre, source_path, out_path, sha, s_codec, s_w, s_h, s_d, s_sz, s_br,
                       o_codec, o_w, o_h, o_d, o_sz, o_br) != 0) {
        respond(client_fd, "500 Internal Server Error", "text/plain", "db ingest failed\n");
        close(client_fd); continue;
      }

      char ok[1024];
      snprintf(ok, sizeof(ok),
               "<div class='card'><b>ingested</b><br>title: %s<br>creator: %s<br>genre: %s<br>sha: %.16s...<br>out: %s</div>",
               title, creator, genre, sha, out_path);
      respond(client_fd, "200 OK", "text/html; charset=utf-8", ok);

    } else {
      respond(client_fd, "404 Not Found", "text/plain; charset=utf-8", "not found\n");
    }

    close(client_fd);
  }
}
