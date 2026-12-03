#include "mitos.h"

static bool window_visible(const struct mitos_toplevel *window,
                           const struct mitos_output *output) {
  return window->output == output && (window->tags & output->visible_tags) != 0;
}

struct mitos_toplevel *fullscreen_window(struct mitos_output *output) {
  struct mitos_toplevel *window;

  wl_list_for_each_reverse(window, &output->ctx->mapped_toplevels, link) {
    if (window_visible(window, output) && window->fullscreen)
      return window;
  }
  return NULL;
}

/* A fullscreen window hides its output, except for its own dialogs and
 * the scratchpads. */
bool above_fullscreen(struct mitos_toplevel *window,
                      struct mitos_toplevel *full) {
  return window != full && window->floating &&
         (window->scratchpad != NULL || window_is_child_of(window, full));
}

/* Visible on its output and not hidden by a fullscreen window. */
static bool window_shown(struct mitos_toplevel *window) {
  struct mitos_output *output = window->output;
  if (output == NULL || !window_visible(window, output))
    return false;
  struct mitos_toplevel *full = fullscreen_window(output);
  return full == NULL || window == full || above_fullscreen(window, full);
}

/* Only a window on screen can take the focus. */
bool focus_window(struct mitos_toplevel *window) {
  if (!window_shown(window))
    return false;
  focus_toplevel(window);
  return true;
}

/* Focus the window of output after (or before) the focused one in the
 * strip, stopping at its ends; without a focused window there, the first
 * (or the last). A fullscreen window keeps the focus. */
void focus_next(struct mitos_output *output, bool forward) {
  struct mitos_server *ctx = output->ctx;
  struct mitos_toplevel *full = fullscreen_window(output);
  if (full != NULL) {
    if (ctx->focused_toplevel != full)
      focus_toplevel(full);
    return;
  }

  /* The strip goes from the end of the list to its head. */
  struct wl_list *windows = &ctx->mapped_toplevels;
  struct mitos_toplevel *focused = ctx->focused_toplevel;
  struct wl_list *link = windows;
  if (focused != NULL && focused->output == output)
    link = &focused->link;
  for (link = forward ? link->prev : link->next; link != windows;
       link = forward ? link->prev : link->next) {
    struct mitos_toplevel *next = wl_container_of(link, next, link);
    if (window_visible(next, output)) {
      focus_toplevel(next);
      return;
    }
  }
}

static bool tiled(struct mitos_toplevel *window, struct mitos_output *output) {
  return window_visible(window, output) && !window->fullscreen &&
         !window->floating;
}

static int column_width(struct mitos_toplevel *window, int area_width) {
  if (window->maximized)
    return area_width;
  int width = (int)(area_width * window->column_width);
  return width > 0 ? width : 1;
}

/* The layout: each tiled window is a column of a horizontal strip,
 * column_width of the usable width, as in niri. The view scrolls as little
 * as possible to show the focused column whole. Columns at the edges are cut
 * at the output; those out of view are hidden. */
static void scroll(struct mitos_output *output) {
  struct mitos_server *ctx = output->ctx;
  struct wlr_box area = output->usable;
  int outer = ctx->outer_gap;
  if (outer <= (area.width - 1) / 2 && outer <= (area.height - 1) / 2) {
    area.x += outer;
    area.y += outer;
    area.width -= 2 * outer;
    area.height -= 2 * outer;
  }
  int gap = ctx->inner_gap < area.width / 2 ? ctx->inner_gap : 0;

  /* Strip coordinates start at the first column. */
  struct mitos_toplevel *window;
  int length = 0, left = -1, right = 0;
  wl_list_for_each_reverse(window, &ctx->mapped_toplevels, link) {
    if (!tiled(window, output))
      continue;
    int width = column_width(window, area.width);
    if (window == ctx->focused_toplevel) {
      left = length;
      right = length + width;
    }
    length += width + gap;
  }
  length -= gap;

  if (left >= 0 && left < output->scroll_x)
    output->scroll_x = left;
  if (left >= 0 && right > output->scroll_x + area.width)
    output->scroll_x = right - area.width;
  int last = length > area.width ? length - area.width : 0;
  if (output->scroll_x > last)
    output->scroll_x = last;
  if (output->scroll_x < 0)
    output->scroll_x = 0;

  int x = area.x - output->scroll_x;
  int64_t inset = border_inset(ctx);
  wl_list_for_each_reverse(window, &ctx->mapped_toplevels, link) {
    if (!tiled(window, output))
      continue;
    int width = column_width(window, area.width);
    window->frame = (struct wlr_box){x, area.y, width, area.height};
    x += width + gap;

    window->box = window->frame;
    if (2 * inset < window->box.width && 2 * inset < window->box.height) {
      window->box.x += inset;
      window->box.y += inset;
      window->box.width -= 2 * inset;
      window->box.height -= 2 * inset;
    }
    window->bounds = output->usable;
    window_resize(window, window->box.width, window->box.height);
    struct wlr_box seen;
    if (!wlr_box_intersection(&seen, &window->frame, &output->usable))
      wlr_scene_node_set_enabled(&window->tree->node, false);
    window_position(window);
  }
}

/* Show, stack and place every window of output, then let the pointer find
 * the surface now under it and the event readers what changed. */
void arrange_toplevels(struct mitos_output *output) {
  struct mitos_server *ctx = output->ctx;
  struct mitos_toplevel *full = fullscreen_window(output);
  struct mitos_toplevel *window;

  wl_list_for_each_reverse(window, &ctx->mapped_toplevels, link) {
    if (window->output != output)
      continue;
    window->bounds = (struct wlr_box){0};
    bool above = full != NULL && above_fullscreen(window, full);
    bool shown = window_visible(window, output) &&
                 (full == NULL || window == full || above);
    wlr_scene_node_set_enabled(&window->tree->node, shown);
    int tree = window->fullscreen || above ? TREE_FULLSCREEN
               : window->floating          ? TREE_FLOAT
                                           : TREE_TILE;
    if (window->tree->node.parent != ctx->trees[tree])
      wlr_scene_node_reparent(&window->tree->node, ctx->trees[tree]);
    if (above)
      wlr_scene_node_raise_to_top(&window->tree->node);
    if (window->floating && !window->fullscreen) {
      /* The borders may have changed; a grab sets the size itself. */
      if (window != ctx->grab)
        float_fit(window);
      window_position(window);
    }
  }

  if (full != NULL) {
    wlr_output_layout_get_box(ctx->layout, output->wlr_output, &full->frame);
    full->box = full->frame;
    window_resize(full, full->box.width, full->box.height);
    window_position(full);
  }
  scroll(output);
  refresh_pointer(ctx);
  state_changed(ctx);
}

/* A new window opens right after the focused column, or at the end. */
void insert_window(struct mitos_toplevel *window) {
  struct mitos_server *ctx = window->ctx;
  struct mitos_toplevel *focused = ctx->focused_toplevel;
  struct mitos_output *output = window->output;
  if (output != NULL && focused != NULL && tiled(focused, output))
    wl_list_insert(focused->link.prev, &window->link);
  else
    wl_list_insert(&ctx->mapped_toplevels, &window->link);
}

/* Window trades places with the next (or previous) column of its output.
 * The strip goes from the end of the list to its head. */
void move_window(struct mitos_toplevel *window, bool forward) {
  struct mitos_output *output = window->output;
  if (output == NULL || !tiled(window, output))
    return;

  struct wl_list *head = &window->ctx->mapped_toplevels;
  struct wl_list *link = forward ? window->link.prev : window->link.next;
  for (; link != head; link = forward ? link->prev : link->next) {
    struct mitos_toplevel *other = wl_container_of(link, other, link);
    if (!tiled(other, output))
      continue;
    wl_list_remove(&window->link);
    if (forward)
      wl_list_insert(other->link.prev, &window->link);
    else
      wl_list_insert(&other->link, &window->link);
    arrange_toplevels(output);
    return;
  }
}

/* Choosing a width ends maximized, as in niri. */
void set_column_width(struct mitos_toplevel *window, double width) {
  window->column_width = width;
  window->maximized = false;
  if (window->output != NULL)
    arrange_toplevels(window->output);
}

/* No window has the focus, and no surface the keyboard unless a launcher
 * holds it. */
static void clear_focus(struct mitos_server *ctx) {
  struct mitos_toplevel *focused = ctx->focused_toplevel;
  ctx->focused_toplevel = NULL;
  if (focused != NULL) {
    window_activate(focused, false);
    window_update_borders(focused);
  }
  if (!exclusive_layer_has_focus(ctx))
    clear_keyboard_focus(ctx);
  state_changed(ctx);
}

/* Arrange output after its tags changed, then repair the focus. A window
 * the change hid gives it to another of its output. The selected output
 * takes the focus if it shows a window; a script changing another output
 * leaves the focus where it is. */
static void retag_done(struct mitos_output *output) {
  struct mitos_server *ctx = output->ctx;
  arrange_toplevels(output);

  struct mitos_toplevel *focused = ctx->focused_toplevel;
  bool hidden = focused != NULL && focused->output == output &&
                !window_visible(focused, output);
  if (hidden)
    clear_focus(ctx);
  if (hidden || (output == ctx->selected_output &&
                 (focused == NULL || focused->output != output)))
    focus_next(output, true);
  wlr_output_schedule_frame(output->wlr_output);
}

/* After a window changed output: if the focused one went out of sight,
 * under a fullscreen window, what is shown there takes the focus. */
void repair_focus(struct mitos_server *ctx) {
  struct mitos_toplevel *focused = ctx->focused_toplevel;
  if (focused == NULL || focused->output == NULL || window_shown(focused))
    return;
  struct mitos_output *output = focused->output;
  clear_focus(ctx);
  focus_next(output, true);
}

void view_tag(struct mitos_output *output, uint32_t mask) {
  if (output->visible_tags == mask)
    return;
  output->visible_tags = mask;
  retag_done(output);
}

/* If window has the focus, a neighbour on its output gets it first. */
void move_to_tag(struct mitos_toplevel *window, uint32_t mask) {
  struct mitos_server *ctx = window->ctx;
  struct mitos_output *output = window->output;
  if (output == NULL || window->tags == mask)
    return;
  window->tags = mask;

  if (window == ctx->focused_toplevel && (mask & output->visible_tags) == 0) {
    struct mitos_toplevel *other;
    struct mitos_toplevel *neighbor = NULL;
    bool passed = false;

    wl_list_for_each_reverse(other, &ctx->mapped_toplevels, link) {
      if (other == window) {
        passed = true;
        continue;
      }
      if (!window_visible(other, output))
        continue;

      neighbor = other;
      if (passed)
        break;
    }

    if (neighbor != NULL)
      focus_toplevel(neighbor);
  }
  retag_done(output);
}

/* Asked by a command or by the client. A fullscreen window hides the others
 * of its output; if it hid the focused one, or none has the focus, it takes
 * the focus. */
void set_fullscreen(struct mitos_toplevel *window, bool fullscreen) {
  window_set_fullscreen(window, fullscreen);
  if (window->output == NULL)
    return;
  arrange_toplevels(window->output);

  struct mitos_toplevel *focused = window->ctx->focused_toplevel;
  if (fullscreen && focused != window &&
      (focused == NULL || !window_shown(focused)))
    focus_window(window);
}

void toggle_fullscreen(struct mitos_toplevel *window) {
  set_fullscreen(window, !window->fullscreen);
}

/* The column becomes as wide as the output, keeping the outer gap, its
 * borders and the bars, and stays in the strip: niri's maximize-column,
 * not fullscreen. Its width comes back when it ends. */
void toggle_maximized(struct mitos_toplevel *window) {
  struct mitos_output *output = window->output;
  if (output == NULL || !tiled(window, output))
    return;
  window->maximized = !window->maximized;
  arrange_toplevels(output);
}

void toggle_floating(struct mitos_toplevel *window) {
  if (window->output == NULL || window->fullscreen)
    return;
  window->floating = !window->floating;
  if (window->floating)
    wlr_scene_node_raise_to_top(&window->tree->node);
  arrange_toplevels(window->output);
}

/* The output after (or before) output, wrapping around. */
struct mitos_output *next_output(struct mitos_output *output, bool forward) {
  struct wl_list *head = &output->ctx->outputs;
  struct wl_list *link = forward ? output->link.next : output->link.prev;
  if (link == head)
    link = forward ? head->next : head->prev;
  return wl_container_of(link, output, link);
}

/* Select output and focus a window on it. Without one, no window keeps the
 * focus: the root ctl must not act on a window of another output. */
void focus_output(struct mitos_output *output) {
  struct mitos_server *ctx = output->ctx;
  ctx->selected_output = output;
  state_changed(ctx);
  struct mitos_toplevel *focused = ctx->focused_toplevel;
  if (focused != NULL && focused->output == output)
    return;
  focus_next(output, true);
  focused = ctx->focused_toplevel;
  if (focused != NULL && focused->output != output)
    clear_focus(ctx);
}

/* The window joins the visible tags of output, unless it is hidden; a
 * floating one is centered there. Nothing is arranged. */
void window_set_output(struct mitos_toplevel *window,
                       struct mitos_output *output) {
  if (window->output == output)
    return;
  window->output = output;
  if (output == NULL)
    return;
  if (window->tags != 0)
    window->tags = output->visible_tags;
  if (window->floating)
    float_center(window);
}

/* The focus stays behind. */
void move_to_output(struct mitos_toplevel *window,
                    struct mitos_output *target) {
  struct mitos_output *old = window->output;
  if (old == NULL || target == old)
    return;
  window_set_output(window, target);
  arrange_toplevels(target);
  retag_done(old);
  repair_focus(window->ctx);
}

/* Out of sight on every tag until shown again. */
void hide_window(struct mitos_toplevel *window) {
  struct mitos_output *output = window->output;
  if (output == NULL || window->tags == 0)
    return;
  window->tags = 0;
  retag_done(output);
}

/* Bring window to the visible tags of output, on top and focused. */
void show_window(struct mitos_toplevel *window, struct mitos_output *output) {
  struct mitos_output *old = window->output;
  window_set_output(window, output);
  window->tags = output->visible_tags;
  if (old != NULL && old != output)
    arrange_toplevels(old);
  arrange_toplevels(output);
  focus_window(window);
}
