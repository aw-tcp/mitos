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

/* The focused window: the selected one of the selected output. */
struct mitos_toplevel *focused_window(struct mitos_server *ctx) {
  struct mitos_output *output = ctx->selected_output;
  return output != NULL ? output->selected : NULL;
}

/* Window, shown on output or NULL, becomes the selected window of output,
 * and output the selected output if focus is true. If the focused window
 * changes, the one before is deactivated and the new one activated, with
 * the keyboard. Asked to focus, the window gets the keyboard back even if
 * it had the focus (a launcher may have taken it). */
void select_window(struct mitos_output *output, struct mitos_toplevel *window,
                   bool focus) {
  struct mitos_server *ctx = output->ctx;
  struct mitos_toplevel *before = focused_window(ctx);
  struct mitos_toplevel *old = output->selected;
  output->selected = window;
  if (window != NULL)
    window->selected_at = ++ctx->selections;
  if (focus)
    ctx->selected_output = output;
  struct mitos_toplevel *after = focused_window(ctx);

  if (before != NULL && before != after) {
    window_activate(before, false);
    window_update_borders(before);
  }
  if (window != NULL && window->floating) {
    wlr_scene_node_raise_to_top(&window->tree->node);
    refresh_pointer(ctx);
  }
  if (after != NULL && (after != before || focus)) {
    window_activate(after, true);
    window_update_borders(after);
    if (!exclusive_layer_has_focus(ctx))
      focus_keyboard_surface(ctx, window_surface(after));
  } else if (after == NULL && before != NULL &&
             !exclusive_layer_has_focus(ctx)) {
    clear_keyboard_focus(ctx);
  }
  /* The view scrolls to the selected column. */
  if (window != old)
    arrange_toplevels(output);
  state_changed(ctx);
}

/* The window shown on output that was selected last, so going back to a
 * tag finds its column again; among windows never selected, the first in
 * the strip. NULL if output shows no window. */
static struct mitos_toplevel *last_selected(struct mitos_output *output) {
  struct mitos_toplevel *window, *last = NULL;
  wl_list_for_each_reverse(window, &output->ctx->mapped_toplevels, link) {
    if (window->output == output && window_shown(window) &&
        (last == NULL || window->selected_at > last->selected_at))
      last = window;
  }
  return last;
}

/* Only a window on screen can take the focus. */
bool focus_window(struct mitos_toplevel *window) {
  if (!window_shown(window))
    return false;
  focus_toplevel(window);
  return true;
}

/* Focus the window of output after (or before) its selected one in the
 * strip, stopping at its ends; without one, the first (or the last). A
 * fullscreen window keeps the focus. */
void focus_next(struct mitos_output *output, bool forward) {
  struct mitos_toplevel *full = fullscreen_window(output);
  if (full != NULL) {
    focus_toplevel(full);
    return;
  }

  /* The strip goes from the end of the list to its head. */
  struct wl_list *windows = &output->ctx->mapped_toplevels;
  struct mitos_toplevel *selected = output->selected;
  struct wl_list *link = selected != NULL ? &selected->link : windows;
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
    if (window == output->selected) {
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
 * the surface now under it and the event readers what changed. First, the
 * selected window must be shown there: when it went out of sight (another
 * tag, hidden, closed, moved away) the shown window selected last takes its
 * place, and select_window arranges again. */
void arrange_toplevels(struct mitos_output *output) {
  struct mitos_server *ctx = output->ctx;
  struct mitos_toplevel *selected = output->selected;
  if (selected == NULL || selected->output != output ||
      !window_shown(selected)) {
    struct mitos_toplevel *next = last_selected(output);
    if (next != selected) {
      select_window(output, next, false);
      return;
    }
  }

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

/* A new window opens right after the selected column, or at the end. */
void insert_window(struct mitos_toplevel *window) {
  struct mitos_server *ctx = window->ctx;
  struct mitos_output *output = window->output;
  struct mitos_toplevel *selected = output != NULL ? output->selected : NULL;
  if (selected != NULL && tiled(selected, output))
    wl_list_insert(selected->link.prev, &window->link);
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

/* Arrange output after its tags changed. A selected window they hid
 * gives its place to the one selected last (see arrange_toplevels); the
 * focus moves only if output is the selected output. */
static void retag_done(struct mitos_output *output) {
  arrange_toplevels(output);
  wlr_output_schedule_frame(output->wlr_output);
}

void view_tag(struct mitos_output *output, uint32_t mask) {
  if (output->visible_tags == mask)
    return;
  output->visible_tags = mask;
  retag_done(output);
}

void move_to_tag(struct mitos_toplevel *window, uint32_t mask) {
  struct mitos_output *output = window->output;
  if (output == NULL || window->tags == mask)
    return;
  window->tags = mask;
  retag_done(output);
}

/* Asked by a command or by the client. A fullscreen window hides the others
 * of its output; if it hid the selected one, it is selected instead (see
 * arrange_toplevels). */
void set_fullscreen(struct mitos_toplevel *window, bool fullscreen) {
  window_set_fullscreen(window, fullscreen);
  if (window->output != NULL)
    arrange_toplevels(window->output);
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

/* Select output: the window it selected takes the focus, or none if it
 * shows no window. */
void focus_output(struct mitos_output *output) {
  select_window(output, output->selected, true);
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
