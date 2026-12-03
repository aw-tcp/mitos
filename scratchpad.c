#include "mitos.h"

/* Named windows that come and go with one command, like the scratchpads of
 * xmonad. toggle-scratchpad hides the window if the selected output shows
 * it, brings it there otherwise, and runs its command if it has no window.
 * The window is recognized by its app_id when it maps after that run, so
 * other windows of the same program stay ordinary. */
struct mitos_scratchpad {
  struct wl_list link; /* mitos_server.scratchpads */
  char name[64];
  char app_id[128];
  char *command;                /* run with sh -c */
  struct mitos_toplevel *window; /* NULL until its window maps */
  bool started;                 /* waiting for the window of command */
};

static struct mitos_scratchpad *find_scratchpad(struct mitos_server *ctx,
                                                const char *name) {
  struct mitos_scratchpad *sp;
  wl_list_for_each(sp, &ctx->scratchpads, link) {
    if (strcmp(sp->name, name) == 0)
      return sp;
  }
  return NULL;
}

/* A definition for the same name is replaced; its window stays. */
bool define_scratchpad(struct mitos_server *ctx, const char *name,
                       const char *app_id, const char *command) {
  struct mitos_scratchpad *sp = find_scratchpad(ctx, name);
  if (strlen(name) >= sizeof sp->name || strlen(app_id) >= sizeof sp->app_id)
    return false;
  if (sp == NULL && wl_list_length(&ctx->scratchpads) >= 64)
    return false;
  char *copy = strdup(command);
  if (copy == NULL)
    return false;
  if (sp == NULL) {
    sp = calloc(1, sizeof *sp);
    if (sp == NULL) {
      free(copy);
      return false;
    }
    snprintf(sp->name, sizeof sp->name, "%s", name);
    wl_list_insert(ctx->scratchpads.prev, &sp->link);
  }
  snprintf(sp->app_id, sizeof sp->app_id, "%s", app_id);
  free(sp->command);
  sp->command = copy;
  return true;
}

/* False if no scratchpad has this name. */
bool toggle_scratchpad(struct mitos_server *ctx, struct mitos_output *output,
                       const char *name) {
  struct mitos_scratchpad *sp = find_scratchpad(ctx, name);
  if (sp == NULL)
    return false;

  struct mitos_toplevel *window = sp->window;
  if (window == NULL) {
    char *argv[] = {"sh", "-c", sp->command, NULL};
    if (spawn_command(argv) == -1)
      return false;
    sp->started = true;
  } else if (window->output == output &&
             (window->tags & output->visible_tags) != 0) {
    hide_window(window);
  } else {
    show_window(window, output);
  }
  return true;
}

/* The window of a started scratchpad floats, centered when it maps. */
void claim_scratchpad(struct mitos_toplevel *window) {
  const char *app_id = window_app_id(window);
  if (app_id == NULL)
    return;

  struct mitos_scratchpad *sp;
  wl_list_for_each(sp, &window->ctx->scratchpads, link) {
    if (sp->started && sp->window == NULL && strcmp(sp->app_id, app_id) == 0) {
      sp->started = false;
      sp->window = window;
      window->scratchpad = sp;
      window->floating = true;
      return;
    }
  }
}

/* The window unmapped; the next toggle runs the command again. */
void release_scratchpad(struct mitos_toplevel *window) {
  if (window->scratchpad == NULL)
    return;
  window->scratchpad->window = NULL;
  window->scratchpad = NULL;
}

/* The scratchpad commands of the configuration, see print_config. */
void print_scratchpads(struct mitos_server *ctx, FILE *f) {
  struct mitos_scratchpad *sp;
  wl_list_for_each(sp, &ctx->scratchpads, link)
    fprintf(f, "scratchpad %s %s %s\n", sp->name, sp->app_id, sp->command);
}

/* Windows outlive this at exit; they forget their scratchpad first. */
void free_scratchpads(struct mitos_server *ctx) {
  struct mitos_scratchpad *sp, *next;
  wl_list_for_each_safe(sp, next, &ctx->scratchpads, link) {
    if (sp->window != NULL)
      sp->window->scratchpad = NULL;
    wl_list_remove(&sp->link);
    free(sp->command);
    free(sp);
  }
}
