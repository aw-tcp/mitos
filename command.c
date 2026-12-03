#include "mitos.h"

/* Every command can be written to any ctl file or bound to keys. A window's
 * ctl gives the command that window and its output, an output's ctl that
 * output, and the root ctl and key bindings the focused window and the
 * selected output. A command missing its window or output does nothing. */
struct target {
  struct mitos_server *ctx;
  struct mitos_output *output;
  struct mitos_toplevel *window;
};

union arg {
  char *text;
  uint32_t mask; /* one tag */
};

struct command {
  const char *name;
  enum { NEED_NOTHING, NEED_OUTPUT, NEED_WINDOW } need;
  enum { ARG_NONE, ARG_TAG, ARG_TEXT } arg;
  bool (*run)(struct target *t, union arg arg);
};

static bool parse_command(char *line, const struct command **cmd,
                          union arg *arg);

/* Cut text after its first word; returns the rest, or NULL. */
static char *split(char *text) {
  char *rest = strchr(text, ' ');
  if (rest != NULL)
    *rest++ = '\0';
  return rest;
}

/* A non-negative decimal number. */
static bool parse_number(const char *text, int *number) {
  if (text == NULL || text[0] < '0' || text[0] > '9')
    return false;

  char *end;
  errno = 0;
  long value = strtol(text, &end, 10);
  if (*end != '\0' || errno == ERANGE || value > INT_MAX)
    return false;

  *number = (int)value;
  return true;
}

static bool parse_switch(const char *text, int *value) {
  if (text == NULL || (strcmp(text, "0") != 0 && strcmp(text, "1") != 0))
    return false;
  *value = text[0] == '1';
  return true;
}

static bool parse_tag(const char *text, uint32_t *mask) {
  int tag;
  if (!parse_number(text, &tag) || tag < 1 || tag > TAG_COUNT)
    return false;
  *mask = UINT32_C(1) << (tag - 1);
  return true;
}

static bool parse_color(const char *text, struct wlr_render_color *color) {
  if (text[0] != '#')
    return false;

  const char *hex = text + 1;
  if (strspn(hex, "0123456789abcdefABCDEF") != 6 || hex[6] != '\0')
    return false;

  unsigned long rgb = strtoul(hex, NULL, 16);
  color->r = ((rgb >> 16) & 0xff) / 255.0f;
  color->g = ((rgb >> 8) & 0xff) / 255.0f;
  color->b = (rgb & 0xff) / 255.0f;
  color->a = 1.0f;
  return true;
}

/* "WIDTH #FOCUSED #UNFOCUSED" */
static bool parse_border(char *text, struct mitos_border *border) {
  char *focused = split(text);
  char *unfocused = focused != NULL ? split(focused) : NULL;
  struct mitos_border parsed;

  if (unfocused == NULL || !parse_number(text, &parsed.width) ||
      parsed.width > 100 || !parse_color(focused, &parsed.focused) ||
      !parse_color(unfocused, &parsed.unfocused))
    return false;

  *border = parsed;
  return true;
}

/* In the order they are printed. */
static const struct {
  const char *name;
  uint32_t bit;
} modifiers[] = {
    {"Super", WLR_MODIFIER_LOGO},
    {"Ctrl", WLR_MODIFIER_CTRL},
    {"Alt", WLR_MODIFIER_ALT},
    {"Shift", WLR_MODIFIER_SHIFT},
};

static uint32_t modifier_bit(const char *name) {
  for (size_t i = 0; i < sizeof modifiers / sizeof *modifiers; i++) {
    if (strcmp(modifiers[i].name, name) == 0)
      return modifiers[i].bit;
  }
  return 0;
}

/* "Super+Shift"; nothing for no modifier. */
static void print_modifiers(FILE *f, uint32_t mods) {
  const char *sep = "";
  for (size_t i = 0; i < sizeof modifiers / sizeof *modifiers; i++) {
    if (mods & modifiers[i].bit) {
      fprintf(f, "%s%s", sep, modifiers[i].name);
      sep = "+";
    }
  }
}

static bool parse_modifiers(char *name, uint32_t *mods) {
  *mods = 0;
  if (*name == '\0')
    return true;

  for (;;) {
    char *plus = strchr(name, '+');
    if (plus != NULL)
      *plus = '\0';

    uint32_t bit = modifier_bit(name);
    if (bit == 0) {
      fprintf(stderr, "mitos: unknown modifier '%s'\n", name);
      return false;
    }

    *mods |= bit;

    if (plus == NULL)
      return true;
    name = plus + 1;
  }
}

/* "Super+Shift+Return". Modifies keys. */
static bool parse_keys(char *keys, uint32_t *mods, xkb_keysym_t *keysym) {
  char *key = strrchr(keys, '+');
  *mods = 0;
  if (key == NULL) {
    key = keys;
  } else {
    *key++ = '\0';
    if (!parse_modifiers(keys, mods))
      return false;
  }
  *keysym = xkb_keysym_from_name(key, XKB_KEYSYM_NO_FLAGS);
  return *keysym != XKB_KEY_NoSymbol;
}

/* Copy value into a fixed field; false if it does not fit. */
static bool set_field(char *field, size_t size, const char *value) {
  int n = snprintf(field, size, "%s", value);
  return n >= 0 && (size_t)n < size;
}

/* "1920x1080" or "1920x1080@60": the closest listed mode, or a custom mode
 * on outputs without a list (nested and headless ones). */
static bool parse_mode(struct wlr_output *output,
                       struct wlr_output_state *state, const char *text) {
  char *end;
  long width = strtol(text, &end, 10);
  if (end == text || *end != 'x')
    return false;
  const char *rest = end + 1;
  long height = strtol(rest, &end, 10);
  if (end == rest)
    return false;
  double hz = 0;
  if (*end == '@') {
    rest = end + 1;
    hz = strtod(rest, &end);
    if (end == rest || !isfinite(hz) || hz <= 0 || hz > 1000)
      return false;
  }
  if (*end != '\0' || width <= 0 || height <= 0 || width > 16384 ||
      height > 16384)
    return false;

  int refresh = (int)(hz * 1000 + 0.5); /* mHz; 0 means any */
  if (wl_list_empty(&output->modes)) {
    wlr_output_state_set_custom_mode(state, width, height, refresh);
    return true;
  }
  struct wlr_output_mode *mode, *best = NULL;
  wl_list_for_each(mode, &output->modes, link) {
    if (mode->width != width || mode->height != height)
      continue;
    if (best == NULL)
      best = mode;
    else if (refresh > 0 &&
             abs(mode->refresh - refresh) < abs(best->refresh - refresh))
      best = mode;
    else if (refresh == 0 && mode->refresh > best->refresh)
      best = mode;
  }
  if (best == NULL)
    return false;
  wlr_output_state_set_mode(state, best);
  return true;
}

void free_bindings(struct wl_list *bindings) {
  struct mitos_binding *binding, *next;

  wl_list_for_each_safe(binding, next, bindings, link) {
    wl_list_remove(&binding->link);
    free(binding->command);
    free(binding);
  }
}

struct mitos_binding *find_binding(struct mitos_server *ctx, uint32_t mods,
                                   xkb_keysym_t keysym) {
  struct mitos_binding *binding;
  wl_list_for_each(binding, &ctx->bindings, link) {
    if (binding->mods == mods && binding->keysym == keysym)
      return binding;
  }
  return NULL;
}

/* "KEYS COMMAND". The command is checked now and run on each press. A
 * binding for the same keys is replaced, so running the init program again
 * gives the same result. */
static bool bind_keys(struct mitos_server *ctx, char *text) {
  char *line = split(text);
  uint32_t mods;
  xkb_keysym_t keysym;
  if (line == NULL || !parse_keys(text, &mods, &keysym))
    return false;

  char check[COMMAND_MAX];
  const struct command *cmd;
  union arg arg;
  int n = snprintf(check, sizeof check, "%s", line);
  if (n < 0 || (size_t)n >= sizeof check || !parse_command(check, &cmd, &arg))
    return false;

  struct mitos_binding *binding = find_binding(ctx, mods, keysym);
  if (binding == NULL && wl_list_length(&ctx->bindings) >= 256)
    return false;
  char *command = strdup(line);
  if (command == NULL)
    return false;
  if (binding == NULL) {
    binding = calloc(1, sizeof *binding);
    if (binding == NULL) {
      free(command);
      return false;
    }
    binding->mods = mods;
    binding->keysym = keysym;
    wl_list_insert(ctx->bindings.prev, &binding->link);
  }
  free(binding->command);
  binding->command = command;
  return true;
}

static bool unbind_keys(struct mitos_server *ctx, char *text) {
  uint32_t mods;
  xkb_keysym_t keysym;
  if (!parse_keys(text, &mods, &keysym))
    return false;

  struct mitos_binding *binding = find_binding(ctx, mods, keysym);
  if (binding == NULL)
    return false;
  wl_list_remove(&binding->link);
  free(binding->command);
  free(binding);
  return true;
}

/* "layout=br variant=abnt2 options=caps:escape repeat-rate=25
 * repeat-delay=600". Unnamed settings keep their values. */
static bool configure_keyboards(struct mitos_server *ctx, char *text) {
  char layout[sizeof ctx->xkb_layout], variant[sizeof ctx->xkb_variant];
  char options[sizeof ctx->xkb_options];
  memcpy(layout, ctx->xkb_layout, sizeof layout);
  memcpy(variant, ctx->xkb_variant, sizeof variant);
  memcpy(options, ctx->xkb_options, sizeof options);
  int rate = ctx->repeat_rate, delay = ctx->repeat_delay;

  for (char *pair = strtok(text, " "); pair != NULL;
       pair = strtok(NULL, " ")) {
    char *value = strchr(pair, '=');
    if (value == NULL)
      return false;
    *value++ = '\0';
    bool ok = false;
    if (strcmp(pair, "layout") == 0)
      ok = set_field(layout, sizeof layout, value);
    else if (strcmp(pair, "variant") == 0)
      ok = set_field(variant, sizeof variant, value);
    else if (strcmp(pair, "options") == 0)
      ok = set_field(options, sizeof options, value);
    else if (strcmp(pair, "repeat-rate") == 0)
      ok = parse_number(value, &rate);
    else if (strcmp(pair, "repeat-delay") == 0)
      ok = parse_number(value, &delay);
    if (!ok)
      return false;
  }

  struct xkb_keymap *keymap = compile_keymap(layout, variant, options);
  if (keymap == NULL)
    return false;
  xkb_keymap_unref(ctx->keymap);
  ctx->keymap = keymap;
  memcpy(ctx->xkb_layout, layout, sizeof layout);
  memcpy(ctx->xkb_variant, variant, sizeof variant);
  memcpy(ctx->xkb_options, options, sizeof options);
  ctx->repeat_rate = rate;
  ctx->repeat_delay = delay;
  reconfigure_keyboards(ctx);
  return true;
}

/* "tap=1 natural-scroll=1 accel=-0.3 left-handed=0 middle-emulation=1
 * dwt=1". */
static bool configure_pointers(struct mitos_server *ctx, char *text) {
  int tap = ctx->tap, natural = ctx->natural_scroll;
  int left = ctx->left_handed, middle = ctx->middle_emulation, dwt = ctx->dwt;
  double accel = ctx->accel;
  bool accel_set = ctx->accel_set;

  for (char *pair = strtok(text, " "); pair != NULL;
       pair = strtok(NULL, " ")) {
    char *value = strchr(pair, '=');
    if (value == NULL)
      return false;
    *value++ = '\0';
    bool ok = false;
    if (strcmp(pair, "tap") == 0)
      ok = parse_switch(value, &tap);
    else if (strcmp(pair, "natural-scroll") == 0)
      ok = parse_switch(value, &natural);
    else if (strcmp(pair, "left-handed") == 0)
      ok = parse_switch(value, &left);
    else if (strcmp(pair, "middle-emulation") == 0)
      ok = parse_switch(value, &middle);
    else if (strcmp(pair, "dwt") == 0)
      ok = parse_switch(value, &dwt);
    else if (strcmp(pair, "accel") == 0) {
      char *end;
      accel = strtod(value, &end);
      ok = end != value && *end == '\0' && accel >= -1.0 && accel <= 1.0;
      accel_set = true;
    }
    if (!ok)
      return false;
  }

  ctx->tap = tap;
  ctx->natural_scroll = natural;
  ctx->left_handed = left;
  ctx->middle_emulation = middle;
  ctx->dwt = dwt;
  ctx->accel = accel;
  ctx->accel_set = accel_set;
  reconfigure_pointers(ctx);
  return true;
}

/* Gaps and borders change the box of every window. */
static void arrange_all(struct mitos_server *ctx) {
  struct mitos_output *output;
  wl_list_for_each(output, &ctx->outputs, link)
    arrange_toplevels(output);
}

static bool commit_output(struct mitos_output *output,
                          struct wlr_output_state *state) {
  bool ok = wlr_output_commit_state(output->wlr_output, state);
  wlr_output_state_finish(state);
  return ok;
}

static bool cmd_bind(struct target *t, union arg arg) {
  return bind_keys(t->ctx, arg.text);
}

static bool cmd_unbind(struct target *t, union arg arg) {
  return unbind_keys(t->ctx, arg.text);
}

static bool cmd_gaps(struct target *t, union arg arg) {
  char *outer = split(arg.text);
  int inner_gap, outer_gap;
  if (!parse_number(arg.text, &inner_gap) ||
      !parse_number(outer, &outer_gap) || inner_gap > 1000 || outer_gap > 1000)
    return false;
  t->ctx->inner_gap = inner_gap;
  t->ctx->outer_gap = outer_gap;
  arrange_all(t->ctx);
  return true;
}

static bool cmd_border(struct target *t, union arg arg) {
  char *rest = split(arg.text);
  struct mitos_border *border = NULL;
  if (strcmp(arg.text, "inner") == 0)
    border = &t->ctx->inner_border;
  else if (strcmp(arg.text, "outer") == 0)
    border = &t->ctx->outer_border;
  if (border == NULL || rest == NULL || !parse_border(rest, border))
    return false;
  arrange_all(t->ctx);
  return true;
}

static bool cmd_keyboard(struct target *t, union arg arg) {
  return configure_keyboards(t->ctx, arg.text);
}

static bool cmd_pointer(struct target *t, union arg arg) {
  return configure_pointers(t->ctx, arg.text);
}

/* "THEME SIZE" */
static bool cmd_cursor(struct target *t, union arg arg) {
  char *size_text = split(arg.text);
  int size;
  if (!parse_number(size_text, &size) || size < 8 || size > 256 ||
      strchr(arg.text, '/') != NULL)
    return false;
  return set_cursor_theme(t->ctx, arg.text, size);
}

static bool cmd_mouse_modifier(struct target *t, union arg arg) {
  uint32_t mods = 0;
  if (strcmp(arg.text, "none") != 0 && !parse_modifiers(arg.text, &mods))
    return false;
  t->ctx->mouse_mods = mods;
  return true;
}

static bool cmd_focus_follows_mouse(struct target *t, union arg arg) {
  int on;
  if (!parse_switch(arg.text, &on))
    return false;
  t->ctx->focus_follows_mouse = on;
  return true;
}

/* "NAME APP_ID COMMAND" */
static bool cmd_scratchpad(struct target *t, union arg arg) {
  char *app_id = split(arg.text);
  char *command = app_id != NULL ? split(app_id) : NULL;
  return command != NULL &&
         define_scratchpad(t->ctx, arg.text, app_id, command);
}

static bool cmd_toggle_scratchpad(struct target *t, union arg arg) {
  return toggle_scratchpad(t->ctx, t->output, arg.text);
}

static bool cmd_spawn(struct target *t, union arg arg) {
  (void)t;
  char *argv[] = {"sh", "-c", arg.text, NULL};
  return spawn_command(argv) != -1;
}

static bool cmd_quit(struct target *t, union arg arg) {
  (void)arg;
  wl_display_terminate(t->ctx->seat->display);
  return true;
}

/* The window of the ctl, or else its output. */
static bool cmd_focus(struct target *t, union arg arg) {
  (void)arg;
  if (t->window != NULL)
    return focus_window(t->window);
  if (t->output != NULL)
    focus_output(t->output);
  return true;
}

static bool cmd_view_tag(struct target *t, union arg arg) {
  view_tag(t->output, arg.mask);
  return true;
}

/* Several tags at once; the last one cannot go. */
static bool cmd_toggle_view(struct target *t, union arg arg) {
  uint32_t mask = t->output->visible_tags ^ arg.mask;
  if (mask != 0)
    view_tag(t->output, mask);
  return true;
}

/* "0.6", or "+0.1" and "-0.1" to change current; changes stop at the
 * limits. */
static bool parse_ratio(const char *text, double current, double min,
                        double max, double *ratio) {
  char *end;
  double value = strtod(text, &end);
  if (end == text || *end != '\0' || !isfinite(value))
    return false;
  if (text[0] == '+' || text[0] == '-') {
    value += current;
    value = value < min ? min : value > max ? max : value;
  } else if (value < min || value > max) {
    return false;
  }
  *ratio = value;
  return true;
}

static bool cmd_focus_next(struct target *t, union arg arg) {
  (void)arg;
  focus_next(t->output, true);
  return true;
}

static bool cmd_focus_prev(struct target *t, union arg arg) {
  (void)arg;
  focus_next(t->output, false);
  return true;
}

static bool cmd_focus_output_next(struct target *t, union arg arg) {
  (void)arg;
  focus_output(next_output(t->output, true));
  return true;
}

static bool cmd_focus_output_prev(struct target *t, union arg arg) {
  (void)arg;
  focus_output(next_output(t->output, false));
  return true;
}

static bool cmd_scale(struct target *t, union arg arg) {
  char *end;
  double scale = strtod(arg.text, &end);
  if (end == arg.text || *end != '\0' || !isfinite(scale) || scale < 0.25 ||
      scale > 8)
    return false;
  struct wlr_output_state state;
  wlr_output_state_init(&state);
  wlr_output_state_set_scale(&state, scale);
  return commit_output(t->output, &state);
}

static bool cmd_mode(struct target *t, union arg arg) {
  struct wlr_output_state state;
  wlr_output_state_init(&state);
  if (!parse_mode(t->output->wlr_output, &state, arg.text)) {
    wlr_output_state_finish(&state);
    return false;
  }
  return commit_output(t->output, &state);
}

/* "X Y" in layout coordinates. */
static bool cmd_position(struct target *t, union arg arg) {
  char *end;
  long x = strtol(arg.text, &end, 10);
  if (end == arg.text || *end != ' ')
    return false;
  const char *rest = end + 1;
  long y = strtol(rest, &end, 10);
  if (end == rest || *end != '\0' || x < -32768 || x > 32767 || y < -32768 ||
      y > 32767)
    return false;
  return wlr_output_layout_add(t->ctx->layout, t->output->wlr_output, x, y) !=
         NULL;
}

/* The screen goes dark; its windows and place in the layout stay. */
static bool cmd_power(struct target *t, union arg arg) {
  int on;
  if (!parse_switch(arg.text, &on))
    return false;
  struct wlr_output_state state;
  wlr_output_state_init(&state);
  wlr_output_state_set_enabled(&state, on);
  return commit_output(t->output, &state);
}

static bool cmd_close(struct target *t, union arg arg) {
  (void)arg;
  window_close(t->window);
  return true;
}

static bool cmd_toggle_fullscreen(struct target *t, union arg arg) {
  (void)arg;
  toggle_fullscreen(t->window);
  return true;
}

static bool cmd_toggle_maximized(struct target *t, union arg arg) {
  (void)arg;
  toggle_maximized(t->window);
  return true;
}

static bool cmd_toggle_floating(struct target *t, union arg arg) {
  (void)arg;
  toggle_floating(t->window);
  return true;
}

static bool cmd_move_to_tag(struct target *t, union arg arg) {
  move_to_tag(t->window, arg.mask);
  return true;
}

static bool cmd_toggle_tag(struct target *t, union arg arg) {
  uint32_t mask = t->window->tags ^ arg.mask;
  if (mask != 0)
    move_to_tag(t->window, mask);
  return true;
}

static bool cmd_column_width(struct target *t, union arg arg) {
  double width;
  if (!parse_ratio(arg.text, t->window->column_width, 0.1, 1, &width))
    return false;
  set_column_width(t->window, width);
  return true;
}

static bool cmd_move_next(struct target *t, union arg arg) {
  (void)arg;
  move_window(t->window, true);
  return true;
}

static bool cmd_move_prev(struct target *t, union arg arg) {
  (void)arg;
  move_window(t->window, false);
  return true;
}

static bool cmd_move_to_output(struct target *t, union arg arg) {
  struct mitos_output *output;
  wl_list_for_each(output, &t->ctx->outputs, link) {
    if (strcmp(output->wlr_output->name, arg.text) == 0) {
      move_to_output(t->window, output);
      return true;
    }
  }
  return false;
}

static bool cmd_move_to_output_next(struct target *t, union arg arg) {
  (void)arg;
  if (t->window->output != NULL)
    move_to_output(t->window, next_output(t->window->output, true));
  return true;
}

static bool cmd_move_to_output_prev(struct target *t, union arg arg) {
  (void)arg;
  if (t->window->output != NULL)
    move_to_output(t->window, next_output(t->window->output, false));
  return true;
}

static const struct command commands[] = {
    {"bind", NEED_NOTHING, ARG_TEXT, cmd_bind},
    {"unbind", NEED_NOTHING, ARG_TEXT, cmd_unbind},
    {"gaps", NEED_NOTHING, ARG_TEXT, cmd_gaps},
    {"border", NEED_NOTHING, ARG_TEXT, cmd_border},
    {"keyboard", NEED_NOTHING, ARG_TEXT, cmd_keyboard},
    {"pointer", NEED_NOTHING, ARG_TEXT, cmd_pointer},
    {"cursor", NEED_NOTHING, ARG_TEXT, cmd_cursor},
    {"mouse-modifier", NEED_NOTHING, ARG_TEXT, cmd_mouse_modifier},
    {"focus-follows-mouse", NEED_NOTHING, ARG_TEXT, cmd_focus_follows_mouse},
    {"scratchpad", NEED_NOTHING, ARG_TEXT, cmd_scratchpad},
    {"spawn", NEED_NOTHING, ARG_TEXT, cmd_spawn},
    {"quit", NEED_NOTHING, ARG_NONE, cmd_quit},
    {"focus", NEED_NOTHING, ARG_NONE, cmd_focus},
    {"view-tag", NEED_OUTPUT, ARG_TAG, cmd_view_tag},
    {"toggle-view", NEED_OUTPUT, ARG_TAG, cmd_toggle_view},
    {"focus-next", NEED_OUTPUT, ARG_NONE, cmd_focus_next},
    {"focus-prev", NEED_OUTPUT, ARG_NONE, cmd_focus_prev},
    {"focus-output-next", NEED_OUTPUT, ARG_NONE, cmd_focus_output_next},
    {"focus-output-prev", NEED_OUTPUT, ARG_NONE, cmd_focus_output_prev},
    {"toggle-scratchpad", NEED_OUTPUT, ARG_TEXT, cmd_toggle_scratchpad},
    {"scale", NEED_OUTPUT, ARG_TEXT, cmd_scale},
    {"mode", NEED_OUTPUT, ARG_TEXT, cmd_mode},
    {"position", NEED_OUTPUT, ARG_TEXT, cmd_position},
    {"power", NEED_OUTPUT, ARG_TEXT, cmd_power},
    {"close", NEED_WINDOW, ARG_NONE, cmd_close},
    {"toggle-fullscreen", NEED_WINDOW, ARG_NONE, cmd_toggle_fullscreen},
    {"toggle-floating", NEED_WINDOW, ARG_NONE, cmd_toggle_floating},
    {"toggle-maximized", NEED_WINDOW, ARG_NONE, cmd_toggle_maximized},
    {"move-to-tag", NEED_WINDOW, ARG_TAG, cmd_move_to_tag},
    {"toggle-tag", NEED_WINDOW, ARG_TAG, cmd_toggle_tag},
    {"move-next", NEED_WINDOW, ARG_NONE, cmd_move_next},
    {"move-prev", NEED_WINDOW, ARG_NONE, cmd_move_prev},
    {"column-width", NEED_WINDOW, ARG_TEXT, cmd_column_width},
    {"move-to-output", NEED_WINDOW, ARG_TEXT, cmd_move_to_output},
    {"move-to-output-next", NEED_WINDOW, ARG_NONE, cmd_move_to_output_next},
    {"move-to-output-prev", NEED_WINDOW, ARG_NONE, cmd_move_to_output_prev},
};

/* Find the command of line and parse its argument. Modifies line. */
static bool parse_command(char *line, const struct command **cmd,
                          union arg *arg) {
  char *text = split(line);
  size_t count = sizeof commands / sizeof *commands;
  size_t i = 0;
  while (i < count && strcmp(commands[i].name, line) != 0)
    i++;
  if (i == count)
    return false;

  *cmd = &commands[i];
  switch (commands[i].arg) {
  case ARG_NONE:
    return text == NULL;
  case ARG_TAG:
    return parse_tag(text, &arg->mask);
  case ARG_TEXT:
    arg->text = text;
    return text != NULL;
  }
  return false;
}

/* False if line is unknown, malformed or fails. Modifies line. */
bool run_command(struct mitos_server *ctx, struct mitos_output *output,
                 struct mitos_toplevel *window, char *line) {
  const struct command *cmd;
  union arg arg;
  if (!parse_command(line, &cmd, &arg))
    return false;
  if ((cmd->need == NEED_OUTPUT && output == NULL) ||
      (cmd->need == NEED_WINDOW && window == NULL))
    return true;

  struct target t = {ctx, output, window};
  bool ok = cmd->run(&t, arg);
  state_changed(ctx);
  return ok;
}

/* The window of the root ctl and the bindings: the focused one, but none
 * while a launcher holds the keyboard. */
struct mitos_toplevel *target_window(struct mitos_server *ctx) {
  if (exclusive_layer_has_focus(ctx))
    return NULL;
  return ctx->focused_toplevel;
}

bool run_global_command(struct mitos_server *ctx, char *line) {
  return run_command(ctx, ctx->selected_output, target_window(ctx), line);
}

static void print_border(FILE *f, const char *which,
                         const struct mitos_border *b) {
  const struct wlr_render_color *c[] = {&b->focused, &b->unfocused};
  fprintf(f, "border %s %d", which, b->width);
  for (int i = 0; i < 2; i++)
    fprintf(f, " #%02x%02x%02x", (int)(c[i]->r * 255 + 0.5f),
            (int)(c[i]->g * 255 + 0.5f), (int)(c[i]->b * 255 + 0.5f));
  fputc('\n', f);
}

/* The commands that recreate the configuration, as the root ctl shows it.
 * Pointer settings left at the libinput default are not listed. */
void print_config(struct mitos_server *ctx, FILE *f) {
  fprintf(f, "gaps %d %d\n", ctx->inner_gap, ctx->outer_gap);
  print_border(f, "inner", &ctx->inner_border);
  print_border(f, "outer", &ctx->outer_border);
  fprintf(f, "focus-follows-mouse %d\n", ctx->focus_follows_mouse);
  fprintf(f, "mouse-modifier ");
  if (ctx->mouse_mods == 0)
    fprintf(f, "none");
  print_modifiers(f, ctx->mouse_mods);
  fputc('\n', f);
  fprintf(f,
          "keyboard layout=%s variant=%s options=%s repeat-rate=%d "
          "repeat-delay=%d\n",
          ctx->xkb_layout, ctx->xkb_variant, ctx->xkb_options,
          ctx->repeat_rate, ctx->repeat_delay);

  const struct {
    const char *name;
    int value;
  } pointer[] = {
      {"tap", ctx->tap},
      {"natural-scroll", ctx->natural_scroll},
      {"left-handed", ctx->left_handed},
      {"middle-emulation", ctx->middle_emulation},
      {"dwt", ctx->dwt},
  };
  const char *sep = "pointer ";
  for (size_t i = 0; i < sizeof pointer / sizeof *pointer; i++) {
    if (pointer[i].value >= 0) {
      fprintf(f, "%s%s=%d", sep, pointer[i].name, pointer[i].value);
      sep = " ";
    }
  }
  if (ctx->accel_set) {
    fprintf(f, "%saccel=%g", sep, ctx->accel);
    sep = " ";
  }
  if (sep[0] == ' ')
    fputc('\n', f);

  const char *theme = ctx->cursor_mgr->name;
  fprintf(f, "cursor %s %u\n", theme != NULL ? theme : "default",
          (unsigned)ctx->cursor_mgr->size);
  print_scratchpads(ctx, f);

  struct mitos_binding *binding;
  wl_list_for_each(binding, &ctx->bindings, link) {
    char key[64];
    if (xkb_keysym_get_name(binding->keysym, key, sizeof key) < 0)
      continue;
    fprintf(f, "bind ");
    print_modifiers(f, binding->mods);
    fprintf(f, "%s%s %s\n", binding->mods != 0 ? "+" : "", key,
            binding->command);
  }
}

void run_binding(struct mitos_server *ctx,
                 const struct mitos_binding *binding) {
  char line[COMMAND_MAX];
  snprintf(line, sizeof line, "%s", binding->command);
  if (!run_global_command(ctx, line))
    fprintf(stderr, "mitos: binding failed: %s\n", binding->command);
}
