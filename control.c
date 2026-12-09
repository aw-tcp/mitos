#include "mitos.h"

/* Control filesystem inodes. The root and its files have fixed numbers; each
 * output and each window owns NODE_COUNT inodes starting at
 * CONTROL_OBJECT_BASE + (id * 2 + kind) * NODE_COUNT. */
enum {
  CONTROL_ROOT = FUSE_ROOT_ID,
  CONTROL_OUTPUTS,
  CONTROL_WINDOWS,
  CONTROL_EVENTS,
  CONTROL_CTL,
  CONTROL_WINDOW, /* link to the window the root ctl acts on */
  CONTROL_OUTPUT, /* link to the output the root ctl acts on */
  CONTROL_OBJECT_BASE = 16,
};

enum control_kind {
  KIND_OUTPUT,
  KIND_WINDOW,
};

enum control_node {
  NODE_DIR,
  NODE_CTL,
  NODE_GEOMETRY,
  NODE_TAGS,
  NODE_SCALE,
  NODE_WINDOW, /* link to the output's selected window */
  NODE_TITLE,
  NODE_APP_ID,
  NODE_PID,
  NODE_OUTPUT,
  NODE_STATE,
  NODE_COUNT,
};

/* A node of an output or window directory. */
struct control_target {
  enum control_kind kind;
  struct mitos_output *output;   /* KIND_OUTPUT */
  struct mitos_toplevel *window; /* KIND_WINDOW */
  enum control_node node;
};

/* Text from a client, kept on one line so it cannot forge lines. */
static void print_text(FILE *f, const char *text) {
  for (const char *p = text != NULL ? text : ""; *p != '\0'; p++)
    fputc((unsigned char)*p < ' ' ? ' ' : *p, f);
  fputc('\n', f);
}

/* Layout coordinates; a window's includes its borders. */
static void print_geometry(const struct control_target *t, FILE *f) {
  struct wlr_box box;
  if (t->kind == KIND_OUTPUT)
    wlr_output_layout_get_box(t->output->ctx->layout, t->output->wlr_output,
                              &box);
  else
    box = t->window->frame;
  fprintf(f, "%d %d %d %d\n", box.x, box.y, box.width, box.height);
}

static void print_tags(const struct control_target *t, FILE *f) {
  uint32_t tags =
      t->kind == KIND_WINDOW ? t->window->tags : t->output->visible_tags;
  const char *sep = "";
  for (int tag = 1; tag <= TAG_COUNT; tag++) {
    if (tags & (UINT32_C(1) << (tag - 1))) {
      fprintf(f, "%s%d", sep, tag);
      sep = " ";
    }
  }
  fputc('\n', f);
}

static void print_scale(const struct control_target *t, FILE *f) {
  fprintf(f, "%g\n", t->output->wlr_output->scale);
}

/* The id of the selected window, the target of the link; empty without
 * one. */
static void print_window(const struct control_target *t, FILE *f) {
  struct mitos_toplevel *window = t->output->selected;
  if (window != NULL)
    fprintf(f, "%u\n", (unsigned)window->id);
  else
    fputc('\n', f);
}

static void print_title(const struct control_target *t, FILE *f) {
  print_text(f, window_title(t->window));
}

static void print_app_id(const struct control_target *t, FILE *f) {
  print_text(f, window_app_id(t->window));
}

/* An X11 window's client is Xwayland: its pid is the one the window
 * announces (_NET_WM_PID). Empty if unknown. */
static void print_pid(const struct control_target *t, FILE *f) {
  struct mitos_toplevel *window = t->window;
  pid_t pid = 0;
#ifdef XWAYLAND
  if (window->xsurface != NULL)
    pid = window->xsurface->pid;
  else
#endif
    wl_client_get_credentials(
        wl_resource_get_client(window->xdg_toplevel->resource), &pid, NULL,
        NULL);
  if (pid > 0)
    fprintf(f, "%ld\n", (long)pid);
  else
    fputc('\n', f);
}

static void print_output(const struct control_target *t, FILE *f) {
  struct mitos_output *output = t->window->output;
  fprintf(f, "%s\n", output != NULL ? output->wlr_output->name : "");
}

/* The words that apply, in this order. */
static void print_state(const struct control_target *t, FILE *f) {
  struct mitos_toplevel *window = t->window;
  const struct {
    bool on;
    const char *word;
  } words[] = {
      {window->floating, "floating"},
      {window->fullscreen, "fullscreen"},
      {window->maximized, "maximized"},
      {window->tags == 0, "hidden"},
  };
  const char *sep = "";
  for (size_t i = 0; i < sizeof words / sizeof *words; i++) {
    if (words[i].on) {
      fprintf(f, "%s%s", sep, words[i].word);
      sep = " ";
    }
  }
  fputc('\n', f);
}

enum {
  OF_OUTPUT = 1u << KIND_OUTPUT,
  OF_WINDOW = 1u << KIND_WINDOW,
};

/* The files of output and window directories. Each shows the one line its
 * print function writes; the ctl of the directory shows "name value" for
 * each of them. */
static const struct {
  const char *name;
  unsigned kinds;
  void (*print)(const struct control_target *t, FILE *f);
} nodes[NODE_COUNT] = {
    [NODE_DIR] = {NULL, OF_OUTPUT | OF_WINDOW, NULL},
    [NODE_CTL] = {"ctl", OF_OUTPUT | OF_WINDOW, NULL},
    [NODE_GEOMETRY] = {"geometry", OF_OUTPUT | OF_WINDOW, print_geometry},
    [NODE_TAGS] = {"tags", OF_OUTPUT | OF_WINDOW, print_tags},
    [NODE_SCALE] = {"scale", OF_OUTPUT, print_scale},
    [NODE_WINDOW] = {"window", OF_OUTPUT, print_window},
    [NODE_TITLE] = {"title", OF_WINDOW, print_title},
    [NODE_APP_ID] = {"app_id", OF_WINDOW, print_app_id},
    [NODE_PID] = {"pid", OF_WINDOW, print_pid},
    [NODE_OUTPUT] = {"output", OF_WINDOW, print_output},
    [NODE_STATE] = {"state", OF_WINDOW, print_state},
};

static bool has_node(enum control_kind kind, int node) {
  return (nodes[node].kinds & (1u << kind)) != 0;
}

static bool control_find(struct mitos_server *ctx, fuse_ino_t ino,
                         struct control_target *t);

/* The target of the link ino, or false if it points nowhere now. */
static bool link_target(struct mitos_server *ctx, fuse_ino_t ino, char *buf,
                        size_t size) {
  struct control_target t;
  int n = -1;
  if (ino == CONTROL_WINDOW) {
    struct mitos_toplevel *window = target_window(ctx);
    if (window != NULL)
      n = snprintf(buf, size, "windows/%u", (unsigned)window->id);
  } else if (ino == CONTROL_OUTPUT && ctx->selected_output != NULL) {
    n = snprintf(buf, size, "outputs/%s",
                 ctx->selected_output->wlr_output->name);
  } else if (control_find(ctx, ino, &t) && t.node == NODE_WINDOW &&
             t.output->selected != NULL) {
    n = snprintf(buf, size, "../../windows/%u",
                 (unsigned)t.output->selected->id);
  }
  return n >= 0 && (size_t)n < size;
}

/* What the file ino shows now: the root ctl the configuration, a link its
 * target, a directory's ctl its summary, a node its value. t describes ino
 * when it belongs to an object. */
static void render(struct mitos_server *ctx, fuse_ino_t ino,
                   const struct control_target *t, FILE *f) {
  char target[128];
  if (ino == CONTROL_CTL) {
    print_config(ctx, f);
  } else if (ino == CONTROL_WINDOW || ino == CONTROL_OUTPUT) {
    if (link_target(ctx, ino, target, sizeof target))
      fputs(target, f);
  } else if (t->node == NODE_CTL) {
    for (int n = 0; n < NODE_COUNT; n++) {
      if (nodes[n].print != NULL && has_node(t->kind, n)) {
        fprintf(f, "%s ", nodes[n].name);
        nodes[n].print(t, f);
      }
    }
  } else if (nodes[t->node].print != NULL) {
    nodes[t->node].print(t, f);
  }
}

/* What an open file shows: the file as it was when opened. */
struct snapshot {
  char *text;
  size_t len;
};

static struct snapshot *take_snapshot(struct mitos_server *ctx, fuse_ino_t ino,
                                      const struct control_target *t) {
  struct snapshot *s = calloc(1, sizeof *s);
  if (s == NULL)
    return NULL;
  FILE *f = open_memstream(&s->text, &s->len);
  if (f == NULL) {
    free(s);
    return NULL;
  }
  render(ctx, ino, t, f);
  if (fclose(f) != 0) {
    free(s->text);
    free(s);
    return NULL;
  }
  return s;
}

static void free_snapshot(struct snapshot *s) {
  if (s != NULL)
    free(s->text);
  free(s);
}

/* FNV-1a of what ino shows now; 0 if it cannot be rendered. Two different
 * contents with the same hash would hide one change. */
static uint64_t hash_of(struct mitos_server *ctx, fuse_ino_t ino,
                        const struct control_target *t) {
  struct snapshot *s = take_snapshot(ctx, ino, t);
  if (s == NULL)
    return 0;
  uint64_t hash = UINT64_C(14695981039346656037);
  for (size_t i = 0; i < s->len; i++) {
    hash ^= (unsigned char)s->text[i];
    hash *= UINT64_C(1099511628211);
  }
  free_snapshot(s);
  return hash;
}

/* One open $MITOS_DIR/events. */
struct event_reader {
  struct wl_list link; /* mitos_server.event_readers */
  fuse_req_t pending;  /* a read waiting for events, or NULL */
  size_t pending_size;
  bool overflow; /* events were dropped since the last read */
  size_t len;
  char buf[8192];
};

/* Answer r's waiting read, if there is something to say. */
static void event_deliver(struct event_reader *r) {
  if (r->pending == NULL || (r->len == 0 && !r->overflow))
    return;

  fuse_req_t req = r->pending;
  r->pending = NULL;
  if (r->overflow) {
    /* The reader missed events; it must reread the tree. */
    r->overflow = false;
    r->len = 0;
    fuse_reply_err(req, EOVERFLOW);
    return;
  }
  size_t n = r->len < r->pending_size ? r->len : r->pending_size;
  fuse_reply_buf(req, r->buf, n);
  r->len -= n;
  memmove(r->buf, r->buf + n, r->len);
}

/* "add|mod|del PATH", PATH relative to the control directory. */
static void control_event(struct mitos_server *ctx, const char *op,
                          const char *path) {
  char line[160];
  int n = snprintf(line, sizeof line, "%s %s\n", op, path);
  if (n < 0 || (size_t)n >= sizeof line)
    return;

  struct event_reader *r;
  wl_list_for_each(r, &ctx->event_readers, link) {
    if (r->len + n > sizeof r->buf) {
      r->overflow = true;
    } else if (!r->overflow) {
      memcpy(r->buf + r->len, line, n);
      r->len += n;
    }
    event_deliver(r);
  }
}

/* What the event readers last learned of an output or a window. */
struct control_seen {
  struct wl_list link; /* mitos_server.control_seen */
  enum control_kind kind;
  uint32_t id;
  char path[96]; /* "outputs/NAME" or "windows/ID"; kept for del */
  uint64_t hash[NODE_COUNT];
  bool present;
};

static void sync_root(struct mitos_server *ctx, int i, fuse_ino_t ino,
                      const char *path) {
  struct control_target none = {0};
  uint64_t hash = hash_of(ctx, ino, &none);
  if (ctx->control_root[i] != hash) {
    ctx->control_root[i] = hash;
    control_event(ctx, "mod", path);
  }
}

static void sync_object(struct mitos_server *ctx, struct control_target *t,
                        uint32_t id) {
  struct control_seen *s;
  bool known = false;
  wl_list_for_each(s, &ctx->control_seen, link) {
    if (s->kind == t->kind && s->id == id) {
      known = true;
      break;
    }
  }
  if (!known) {
    s = calloc(1, sizeof *s);
    if (s == NULL)
      return;
    s->kind = t->kind;
    s->id = id;
    if (t->kind == KIND_OUTPUT)
      snprintf(s->path, sizeof s->path, "outputs/%s",
               t->output->wlr_output->name);
    else
      snprintf(s->path, sizeof s->path, "windows/%u", (unsigned)id);
    wl_list_insert(ctx->control_seen.prev, &s->link);
    control_event(ctx, "add", s->path);
  }
  s->present = true;

  for (int n = 0; n < NODE_COUNT; n++) {
    if (nodes[n].print == NULL || !has_node(t->kind, n))
      continue;
    t->node = n;
    uint64_t hash = hash_of(ctx, 0, t);
    if (known && s->hash[n] != hash) {
      char path[160];
      snprintf(path, sizeof path, "%s/%s", s->path, nodes[n].name);
      control_event(ctx, "mod", path);
    }
    s->hash[n] = hash;
  }
}

/* Tell the event readers what changed since the last sync, by comparing
 * what each file shows now with what it showed then. A new object only
 * reports add, a gone one del. Windows come before outputs and the root,
 * and gone objects last, so a link is never announced before what it
 * points to. */
static void sync_tree(struct mitos_server *ctx) {
  struct control_seen *s, *next;
  wl_list_for_each(s, &ctx->control_seen, link)
    s->present = false;

  struct mitos_toplevel *window;
  wl_list_for_each_reverse(window, &ctx->mapped_toplevels, link) {
    struct control_target t = {.kind = KIND_WINDOW, .window = window};
    sync_object(ctx, &t, window->id);
  }
  struct mitos_output *output;
  wl_list_for_each(output, &ctx->outputs, link) {
    struct control_target t = {.kind = KIND_OUTPUT, .output = output};
    sync_object(ctx, &t, output->id);
  }

  sync_root(ctx, 0, CONTROL_CTL, "ctl");
  sync_root(ctx, 1, CONTROL_WINDOW, "window");
  sync_root(ctx, 2, CONTROL_OUTPUT, "output");

  wl_list_for_each_safe(s, next, &ctx->control_seen, link) {
    if (s->present)
      continue;
    control_event(ctx, "del", s->path);
    wl_list_remove(&s->link);
    free(s);
  }
}

/* Called after a change of state, see state_changed. Without readers
 * nothing is compared: the next one to open syncs first. */
void control_sync(struct mitos_server *ctx) {
  if (ctx->control != NULL && !wl_list_empty(&ctx->event_readers))
    sync_tree(ctx);
}

static fuse_ino_t object_ino(enum control_kind kind, uint32_t id,
                             enum control_node node) {
  return CONTROL_OBJECT_BASE + ((fuse_ino_t)id * 2 + kind) * NODE_COUNT + node;
}

static fuse_ino_t target_ino(const struct control_target *t,
                             enum control_node node) {
  uint32_t id = t->kind == KIND_WINDOW ? t->window->id : t->output->id;
  return object_ino(t->kind, id, node);
}

/* Returns false if ino names no existing object node. */
static bool control_find(struct mitos_server *ctx, fuse_ino_t ino,
                         struct control_target *t) {
  *t = (struct control_target){0};
  if (ino < CONTROL_OBJECT_BASE)
    return false;

  fuse_ino_t object = (ino - CONTROL_OBJECT_BASE) / NODE_COUNT;
  fuse_ino_t id = object / 2;
  t->kind = object % 2;
  t->node = (ino - CONTROL_OBJECT_BASE) % NODE_COUNT;
  if (!has_node(t->kind, t->node))
    return false;

  if (t->kind == KIND_OUTPUT) {
    struct mitos_output *output;
    wl_list_for_each(output, &ctx->outputs, link) {
      if (output->id == id) {
        t->output = output;
        return true;
      }
    }
    return false;
  }

  struct mitos_toplevel *window;
  wl_list_for_each(window, &ctx->mapped_toplevels, link) {
    if (window->id == id) {
      t->window = window;
      return true;
    }
  }
  return false;
}

/* Returns false if ino no longer exists. Sizes are 0, as in /proc: the
 * content is made when the file is opened. */
static bool control_stat(struct mitos_server *ctx, fuse_ino_t ino,
                         struct stat *st) {
  memset(st, 0, sizeof *st);
  st->st_ino = ino;
  st->st_mode = S_IFDIR | 0555;
  st->st_nlink = 2;
  st->st_uid = getuid();
  st->st_gid = getgid();
  if (ino == CONTROL_ROOT || ino == CONTROL_OUTPUTS || ino == CONTROL_WINDOWS)
    return true;
  st->st_nlink = 1;
  if (ino == CONTROL_EVENTS) {
    st->st_mode = S_IFREG | 0444;
    return true;
  }
  if (ino == CONTROL_CTL) {
    st->st_mode = S_IFREG | 0600;
    return true;
  }
  char target[128];
  if (ino == CONTROL_WINDOW || ino == CONTROL_OUTPUT) {
    st->st_mode = S_IFLNK | 0777;
    return link_target(ctx, ino, target, sizeof target);
  }

  struct control_target t;
  if (!control_find(ctx, ino, &t))
    return false;
  if (t.node == NODE_WINDOW) {
    st->st_mode = S_IFLNK | 0777;
    return link_target(ctx, ino, target, sizeof target);
  }
  if (t.node == NODE_CTL)
    st->st_mode = S_IFREG | 0600;
  else if (t.node != NODE_DIR)
    st->st_mode = S_IFREG | 0444;
  else
    st->st_nlink = 2;
  return true;
}

static void control_lookup(fuse_req_t req, fuse_ino_t parent,
                           const char *name) {
  struct mitos_server *ctx = fuse_req_userdata(req);
  struct fuse_entry_param entry = {0};
  struct control_target t;

  if (parent == CONTROL_ROOT) {
    if (strcmp(name, "outputs") == 0)
      entry.ino = CONTROL_OUTPUTS;
    else if (strcmp(name, "windows") == 0)
      entry.ino = CONTROL_WINDOWS;
    else if (strcmp(name, "events") == 0)
      entry.ino = CONTROL_EVENTS;
    else if (strcmp(name, "ctl") == 0)
      entry.ino = CONTROL_CTL;
    else if (strcmp(name, "window") == 0)
      entry.ino = CONTROL_WINDOW;
    else if (strcmp(name, "output") == 0)
      entry.ino = CONTROL_OUTPUT;
  } else if (parent == CONTROL_OUTPUTS) {
    struct mitos_output *output;
    wl_list_for_each(output, &ctx->outputs, link) {
      if (strcmp(output->wlr_output->name, name) == 0)
        entry.ino = object_ino(KIND_OUTPUT, output->id, NODE_DIR);
    }
  } else if (parent == CONTROL_WINDOWS) {
    struct mitos_toplevel *window;
    wl_list_for_each(window, &ctx->mapped_toplevels, link) {
      char id[16];
      snprintf(id, sizeof id, "%u", (unsigned)window->id);
      if (strcmp(id, name) == 0)
        entry.ino = object_ino(KIND_WINDOW, window->id, NODE_DIR);
    }
  } else if (control_find(ctx, parent, &t) && t.node == NODE_DIR) {
    for (int n = NODE_DIR + 1; n < NODE_COUNT; n++) {
      if (has_node(t.kind, n) && strcmp(nodes[n].name, name) == 0)
        entry.ino = target_ino(&t, n);
    }
  }

  /* Zero timeouts: state changes without going through the kernel. */
  if (entry.ino == 0 || !control_stat(ctx, entry.ino, &entry.attr)) {
    fuse_reply_err(req, ENOENT);
    return;
  }
  fuse_reply_entry(req, &entry);
}

static void control_getattr(fuse_req_t req, fuse_ino_t ino,
                            struct fuse_file_info *fi) {
  (void)fi;
  struct stat st;

  if (!control_stat(fuse_req_userdata(req), ino, &st)) {
    fuse_reply_err(req, ENOENT);
    return;
  }
  fuse_reply_attr(req, &st, 0);
}

/* The kernel asks every time: symlinks are not cached by default. */
static void control_readlink(fuse_req_t req, fuse_ino_t ino) {
  char target[128];
  if (!link_target(fuse_req_userdata(req), ino, target, sizeof target)) {
    fuse_reply_err(req, ENOENT);
    return;
  }
  fuse_reply_readlink(req, target);
}

/* Each open gets its own queue, which starts empty: pending changes go to
 * the readers already there first. */
static void events_open(fuse_req_t req, struct fuse_file_info *fi) {
  struct mitos_server *ctx = fuse_req_userdata(req);

  if ((fi->flags & O_ACCMODE) != O_RDONLY) {
    fuse_reply_err(req, EACCES);
    return;
  }
  if (wl_list_length(&ctx->event_readers) >= 64) {
    fuse_reply_err(req, EMFILE);
    return;
  }
  struct event_reader *r = calloc(1, sizeof *r);
  if (r == NULL) {
    fuse_reply_err(req, ENOMEM);
    return;
  }
  sync_tree(ctx);
  wl_list_insert(&ctx->event_readers, &r->link);

  fi->fh = (uintptr_t)r;
  fi->direct_io = 1;
  /* Without this, the shell's read would seek back over unused lines. */
  fi->nonseekable = 1;
  if (fuse_reply_open(req, fi) != 0) {
    /* The open was interrupted; no release will follow. */
    wl_list_remove(&r->link);
    free(r);
  }
}

/* A ctl opens for writing, reading or both; the other files for reading.
 * Reading shows the file as it was when opened. */
static void control_open(fuse_req_t req, fuse_ino_t ino,
                         struct fuse_file_info *fi) {
  struct mitos_server *ctx = fuse_req_userdata(req);
  if (ino == CONTROL_EVENTS) {
    events_open(req, fi);
    return;
  }
  /* The root ctl belongs to no object. */
  struct control_target t = {.node = NODE_CTL};
  if (ino != CONTROL_CTL && !control_find(ctx, ino, &t)) {
    fuse_reply_err(req, ENOENT);
    return;
  }
  if (t.node == NODE_DIR) {
    fuse_reply_err(req, EISDIR);
    return;
  }
  int mode = fi->flags & O_ACCMODE;
  if (t.node != NODE_CTL && mode != O_RDONLY) {
    fuse_reply_err(req, EACCES);
    return;
  }

  struct snapshot *s = NULL;
  if (mode != O_WRONLY) {
    s = take_snapshot(ctx, ino, &t);
    if (s == NULL) {
      fuse_reply_err(req, ENOMEM);
      return;
    }
  }
  fi->fh = (uintptr_t)s;
  /* Bypass the page cache and the zero st_size. */
  fi->direct_io = 1;
  if (fuse_reply_open(req, fi) != 0)
    free_snapshot(s);
}

/* The reader was signalled (e.g. Ctrl+C): end its blocked read. */
static void event_interrupt(fuse_req_t req, void *data) {
  struct event_reader *r = data;
  if (r->pending == req) {
    r->pending = NULL;
    fuse_reply_err(req, EINTR);
  }
}

static void control_read(fuse_req_t req, fuse_ino_t ino, size_t size,
                         off_t off, struct fuse_file_info *fi) {
  if (ino == CONTROL_EVENTS) {
    struct event_reader *r = (struct event_reader *)(uintptr_t)fi->fh;
    if (r->pending != NULL) {
      fuse_reply_err(req, EBUSY);
      return;
    }
    /* Reply now if events are queued, else when the next one happens. */
    r->pending = req;
    r->pending_size = size;
    event_deliver(r);
    if (r->pending != NULL)
      fuse_req_interrupt_func(req, event_interrupt, r);
    return;
  }

  struct snapshot *s = (struct snapshot *)(uintptr_t)fi->fh;
  if (s == NULL) {
    fuse_reply_err(req, EBADF);
    return;
  }
  if ((size_t)off >= s->len) {
    fuse_reply_buf(req, NULL, 0);
    return;
  }
  if (size > s->len - off)
    size = s->len - off;
  fuse_reply_buf(req, s->text + off, size);
}

/* The shell's ">" truncates before writing; accept it as a no-op on ctl. */
static void control_setattr(fuse_req_t req, fuse_ino_t ino, struct stat *attr,
                            int to_set, struct fuse_file_info *fi) {
  (void)attr;
  (void)to_set;
  (void)fi;
  struct mitos_server *ctx = fuse_req_userdata(req);
  struct control_target t;
  struct stat st;

  if (!control_stat(ctx, ino, &st)) {
    fuse_reply_err(req, ENOENT);
    return;
  }
  if (ino != CONTROL_CTL &&
      (!control_find(ctx, ino, &t) || t.node != NODE_CTL)) {
    fuse_reply_err(req, EACCES);
    return;
  }
  fuse_reply_attr(req, &st, 0);
}

static void control_write(fuse_req_t req, fuse_ino_t ino, const char *buf,
                          size_t size, off_t off, struct fuse_file_info *fi) {
  (void)off;
  (void)fi;
  struct mitos_server *ctx = fuse_req_userdata(req);
  struct control_target t = {0};
  if (ino != CONTROL_CTL &&
      (!control_find(ctx, ino, &t) || t.node != NODE_CTL)) {
    fuse_reply_err(req, ENOENT);
    return;
  }

  const char *end = buf + size;
  const char *p = buf;
  while (p < end) {
    const char *nl = memchr(p, '\n', end - p);
    size_t len = (nl != NULL ? nl : end) - p;
    char line[COMMAND_MAX];
    if (len >= sizeof line) {
      fuse_reply_err(req, EINVAL);
      return;
    }
    memcpy(line, p, len);
    line[len] = '\0';
    p = nl != NULL ? nl + 1 : end;
    if (len == 0)
      continue;

    bool ok;
    if (ino == CONTROL_CTL)
      ok = run_global_command(ctx, line);
    else if (t.kind == KIND_OUTPUT)
      ok = run_command(ctx, t.output, NULL, line);
    else
      ok = run_command(ctx, t.window->output, t.window, line);
    if (!ok) {
      fuse_reply_err(req, EINVAL);
      return;
    }
  }
  fuse_reply_write(req, size);
}

static void control_release(fuse_req_t req, fuse_ino_t ino,
                            struct fuse_file_info *fi) {
  if (ino == CONTROL_EVENTS) {
    struct event_reader *r = (struct event_reader *)(uintptr_t)fi->fh;
    wl_list_remove(&r->link);
    free(r);
  } else {
    free_snapshot((struct snapshot *)(uintptr_t)fi->fh);
  }
  fuse_reply_err(req, 0);
}

struct control_dir {
  fuse_req_t req;
  off_t off;
  off_t index;
  size_t size;
  size_t len;
  bool full;
  char buf[4096];
};

/* Entry n carries offset n; off is the last offset the kernel has. */
static void control_add(struct control_dir *dir, const char *name,
                        fuse_ino_t ino, mode_t type) {
  dir->index++;
  if (dir->full || dir->index <= dir->off)
    return;

  struct stat st = {.st_ino = ino, .st_mode = type};
  size_t room = dir->size - dir->len;
  size_t need = fuse_add_direntry(dir->req, dir->buf + dir->len, room, name,
                                  &st, dir->index);
  if (need > room) {
    dir->full = true;
    return;
  }
  dir->len += need;
}

static void control_readdir(fuse_req_t req, fuse_ino_t ino, size_t size,
                            off_t off, struct fuse_file_info *fi) {
  (void)fi;
  struct mitos_server *ctx = fuse_req_userdata(req);
  struct control_dir dir = {.req = req, .off = off};
  dir.size = size < sizeof dir.buf ? size : sizeof dir.buf;
  struct control_target t;
  char target[128];

  if (ino == CONTROL_ROOT) {
    control_add(&dir, ".", CONTROL_ROOT, S_IFDIR);
    control_add(&dir, "..", CONTROL_ROOT, S_IFDIR);
    control_add(&dir, "outputs", CONTROL_OUTPUTS, S_IFDIR);
    control_add(&dir, "windows", CONTROL_WINDOWS, S_IFDIR);
    control_add(&dir, "events", CONTROL_EVENTS, S_IFREG);
    control_add(&dir, "ctl", CONTROL_CTL, S_IFREG);
    if (link_target(ctx, CONTROL_WINDOW, target, sizeof target))
      control_add(&dir, "window", CONTROL_WINDOW, S_IFLNK);
    if (link_target(ctx, CONTROL_OUTPUT, target, sizeof target))
      control_add(&dir, "output", CONTROL_OUTPUT, S_IFLNK);
  } else if (ino == CONTROL_OUTPUTS) {
    control_add(&dir, ".", CONTROL_OUTPUTS, S_IFDIR);
    control_add(&dir, "..", CONTROL_ROOT, S_IFDIR);
    struct mitos_output *output;
    wl_list_for_each(output, &ctx->outputs, link) {
      control_add(&dir, output->wlr_output->name,
                  object_ino(KIND_OUTPUT, output->id, NODE_DIR), S_IFDIR);
    }
  } else if (ino == CONTROL_WINDOWS) {
    control_add(&dir, ".", CONTROL_WINDOWS, S_IFDIR);
    control_add(&dir, "..", CONTROL_ROOT, S_IFDIR);
    struct mitos_toplevel *window;
    wl_list_for_each_reverse(window, &ctx->mapped_toplevels, link) {
      char id[16];
      snprintf(id, sizeof id, "%u", (unsigned)window->id);
      control_add(&dir, id, object_ino(KIND_WINDOW, window->id, NODE_DIR),
                  S_IFDIR);
    }
  } else if (control_find(ctx, ino, &t) && t.node == NODE_DIR) {
    control_add(&dir, ".", ino, S_IFDIR);
    control_add(&dir, "..",
                t.kind == KIND_OUTPUT ? CONTROL_OUTPUTS : CONTROL_WINDOWS,
                S_IFDIR);
    for (int n = NODE_DIR + 1; n < NODE_COUNT; n++) {
      if (!has_node(t.kind, n))
        continue;
      fuse_ino_t node = target_ino(&t, n);
      if (n != NODE_WINDOW)
        control_add(&dir, nodes[n].name, node, S_IFREG);
      else if (link_target(ctx, node, target, sizeof target))
        control_add(&dir, nodes[n].name, node, S_IFLNK);
    }
  } else {
    fuse_reply_err(req, ENOENT);
    return;
  }
  fuse_reply_buf(req, dir.buf, dir.len);
}

static const struct fuse_lowlevel_ops control_ops = {
    .lookup = control_lookup,
    .getattr = control_getattr,
    .readlink = control_readlink,
    .setattr = control_setattr,
    .open = control_open,
    .read = control_read,
    .write = control_write,
    .release = control_release,
    .readdir = control_readdir,
};

static int handle_control(int fd, uint32_t mask, void *data) {
  (void)fd;
  struct mitos_server *ctx = data;
  int res = 0;

  if (!(mask & (WL_EVENT_HANGUP | WL_EVENT_ERROR)))
    res = fuse_session_receive_buf(ctx->control, &ctx->control_buf);
  if (res == -EINTR || res == -EAGAIN)
    return 0;
  if (res <= 0) {
    /* Unmounted from outside (e.g. fusermount3 -u); keep running. */
    fprintf(stderr, "mitos: control filesystem detached from %s\n",
            ctx->control_dir);
    wl_event_source_remove(ctx->control_source);
    ctx->control_source = NULL;
    return 0;
  }
  fuse_session_process_buf(ctx->control, &ctx->control_buf);
  return 0;
}

void control_stop(struct mitos_server *ctx) {
  if (ctx->control == NULL)
    return;
  if (ctx->control_source != NULL) {
    wl_event_source_remove(ctx->control_source);
    ctx->control_source = NULL;
  }

  /* Waiting readers get end of file. */
  struct event_reader *r, *next;
  wl_list_for_each_safe(r, next, &ctx->event_readers, link) {
    if (r->pending != NULL)
      fuse_reply_buf(r->pending, NULL, 0);
    wl_list_remove(&r->link);
    free(r);
  }
  struct control_seen *s, *next_seen;
  wl_list_for_each_safe(s, next_seen, &ctx->control_seen, link) {
    wl_list_remove(&s->link);
    free(s);
  }

  fuse_session_unmount(ctx->control);
  fuse_session_destroy(ctx->control);
  ctx->control = NULL;
  free(ctx->control_buf.mem);
  ctx->control_buf.mem = NULL;
  if (rmdir(ctx->control_dir) == -1)
    fprintf(stderr, "mitos: cannot remove %s: %s\n", ctx->control_dir,
            strerror(errno));
}

/* mitos must never access control_dir: it would wait for its own reply. */
bool control_start(struct mitos_server *ctx, struct wl_event_loop *loop,
                   const char *socket_name) {
  const char *runtime = getenv("XDG_RUNTIME_DIR");
  if (runtime == NULL || runtime[0] != '/') {
    fprintf(stderr,
            "mitos: XDG_RUNTIME_DIR is not set: no control directory\n");
    return false;
  }

  int n = snprintf(ctx->control_dir, sizeof ctx->control_dir, "%s/mitos-%s",
                   runtime, socket_name);
  if (n < 0 || (size_t)n >= sizeof ctx->control_dir) {
    fprintf(stderr, "mitos: control directory path is too long\n");
    return false;
  }
  if (mkdir(ctx->control_dir, 0700) == -1 && errno != EEXIST) {
    fprintf(stderr, "mitos: cannot create %s: %s\n", ctx->control_dir,
            strerror(errno));
    return false;
  }

  /* auto_unmount leaves a fusermount3 behind that unmounts when we die,
   * even by SIGKILL or a crash. */
  char *argv[] = {"mitos", "-o", "auto_unmount", NULL};
  struct fuse_args args = FUSE_ARGS_INIT(3, argv);
  ctx->control = fuse_session_new(&args, &control_ops, sizeof control_ops, ctx);
  fuse_opt_free_args(&args);
  if (ctx->control == NULL) {
    fprintf(stderr, "mitos: cannot create FUSE session\n");
    return false;
  }

  if (fuse_session_mount(ctx->control, ctx->control_dir) == -1) {
    fprintf(stderr,
            "mitos: cannot mount %s; after a crash, run: fusermount3 -u %s\n",
            ctx->control_dir, ctx->control_dir);

    fuse_session_destroy(ctx->control);
    ctx->control = NULL;
    return false;
  }

  ctx->control_source =
      wl_event_loop_add_fd(loop, fuse_session_fd(ctx->control),
                           WL_EVENT_READABLE, handle_control, ctx);
  if (ctx->control_source == NULL) {
    fprintf(stderr, "mitos: cannot watch the control filesystem\n");
    control_stop(ctx);
    return false;
  }
  return true;
}
