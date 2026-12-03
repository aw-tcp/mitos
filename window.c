#include "mitos.h"

struct mitos_decoration {
  struct wlr_xdg_toplevel_decoration_v1 *decoration;
  struct wl_listener request_mode;
  struct wl_listener destroy;
};

struct mitos_popup {
  struct mitos_server *ctx;
  struct wlr_xdg_popup *xdg_popup;
  struct wl_listener commit;
  struct wl_listener destroy;
};

struct wlr_surface *window_surface(struct mitos_toplevel *window) {
#ifdef XWAYLAND
  if (window->xsurface != NULL)
    return window->xsurface->surface;
#endif
  return window->xdg_toplevel->base->surface;
}

void window_activate(struct mitos_toplevel *window, bool activated) {
#ifdef XWAYLAND
  if (window->xsurface != NULL) {
    wlr_xwayland_surface_activate(window->xsurface, activated);
    if (activated)
      wlr_xwayland_surface_restack(window->xsurface, NULL,
                                   XCB_STACK_MODE_ABOVE);
    return;
  }
#endif
  wlr_xdg_toplevel_set_activated(window->xdg_toplevel, activated);
}

/* X11 clients also learn their position, in layout coordinates, and are
 * answered every time, as ICCCM wants. wlroots sends an xdg configure on
 * every call, so an unchanged size is not sent again. */
void window_resize(struct mitos_toplevel *window, int width, int height) {
#ifdef XWAYLAND
  if (window->xsurface != NULL) {
    wlr_xwayland_surface_configure(window->xsurface, window->box.x,
                                   window->box.y, width, height);
    return;
  }
#endif
  struct wlr_xdg_toplevel *toplevel = window->xdg_toplevel;
  if (toplevel->scheduled.width != width ||
      toplevel->scheduled.height != height)
    wlr_xdg_toplevel_set_size(toplevel, width, height);
}

void window_close(struct mitos_toplevel *window) {
#ifdef XWAYLAND
  if (window->xsurface != NULL) {
    wlr_xwayland_surface_close(window->xsurface);
    return;
  }
#endif
  wlr_xdg_toplevel_send_close(window->xdg_toplevel);
}

const char *window_title(struct mitos_toplevel *window) {
#ifdef XWAYLAND
  if (window->xsurface != NULL)
    return window->xsurface->title;
#endif
  return window->xdg_toplevel->title;
}

const char *window_app_id(struct mitos_toplevel *window) {
#ifdef XWAYLAND
  if (window->xsurface != NULL)
    return window->xsurface->class;
#endif
  return window->xdg_toplevel->app_id;
}

/* The window's content inside its surface: xdg clients may draw shadows
 * around it; X11 surfaces are all content. */
static struct wlr_box window_geometry(struct mitos_toplevel *window) {
#ifdef XWAYLAND
  if (window->xsurface != NULL)
    return (struct wlr_box){0, 0, window->xsurface->width,
                            window->xsurface->height};
#endif
  return window->xdg_toplevel->base->geometry;
}

/* Four rectangles forming a ring of the given width just inside box, cut
 * to clip if there is one. */
static void set_ring(struct wlr_scene_rect **edge, struct wlr_box box,
                     int width, struct wlr_render_color c,
                     const struct wlr_box *clip) {
  const float color[4] = {c.r, c.g, c.b, c.a};
  if (width <= 0 || 2 * width > box.width || 2 * width > box.height)
    width = 0;

  struct wlr_box sides[4] = {
      {box.x, box.y, box.width, width},
      {box.x, box.y + box.height - width, box.width, width},
      {box.x, box.y + width, width, box.height - 2 * width},
      {box.x + box.width - width, box.y + width, width, box.height - 2 * width},
  };
  for (int i = 0; i < 4; i++) {
    struct wlr_box side = sides[i];
    if (width == 0 ||
        (clip != NULL && !wlr_box_intersection(&side, &sides[i], clip)))
      side.width = side.height = 0;
    wlr_scene_node_set_position(&edge[i]->node, side.x, side.y);
    wlr_scene_rect_set_size(edge[i], side.width, side.height);
    wlr_scene_rect_set_color(edge[i], color);
  }
}

void window_update_borders(struct mitos_toplevel *window) {
  struct mitos_server *ctx = window->ctx;
  bool focused = window == ctx->focused_toplevel;
  /* No borders when the frame was too small to inset the client. */
  bool shown = window->box.y > window->frame.y;
  const struct mitos_border *outer = &ctx->outer_border;
  const struct mitos_border *inner = &ctx->inner_border;

  /* The borders live in frame coordinates. */
  struct wlr_box clip = window->bounds;
  clip.x -= window->frame.x;
  clip.y -= window->frame.y;
  const struct wlr_box *cut = wlr_box_empty(&clip) ? NULL : &clip;

  struct wlr_box ring = {0, 0, window->frame.width, window->frame.height};
  set_ring(window->border, ring, shown ? outer->width : 0,
           focused ? outer->focused : outer->unfocused, cut);
  ring.x += outer->width;
  ring.y += outer->width;
  ring.width -= 2 * outer->width;
  ring.height -= 2 * outer->width;
  set_ring(window->border + 4, ring, shown ? inner->width : 0,
           focused ? inner->focused : inner->unfocused, cut);
}

int border_inset(struct mitos_server *ctx) {
  return ctx->outer_border.width + ctx->inner_border.width;
}

/* Dialogs and fixed-size windows float. */
static bool window_wants_float(struct mitos_toplevel *window) {
#ifdef XWAYLAND
  struct wlr_xwayland_surface *xsurface = window->xsurface;
  if (xsurface != NULL) {
    xcb_size_hints_t *hints = xsurface->size_hints;
    return xsurface->parent != NULL || xsurface->modal ||
           (hints != NULL && hints->min_width > 0 && hints->min_height > 0 &&
            hints->min_width == hints->max_width &&
            hints->min_height == hints->max_height);
  }
#endif
  struct wlr_xdg_toplevel *toplevel = window->xdg_toplevel;
  struct wlr_xdg_toplevel_state *state = &toplevel->current;
  return toplevel->parent != NULL ||
         (state->min_width > 0 && state->min_height > 0 &&
          state->min_width == state->max_width &&
          state->min_height == state->max_height);
}

/* The client asked for fullscreen, before it mapped or since. */
static bool window_wants_fullscreen(struct mitos_toplevel *window) {
#ifdef XWAYLAND
  if (window->xsurface != NULL)
    return window->xsurface->fullscreen;
#endif
  return window->xdg_toplevel->requested.fullscreen;
}

/* A floating window's frame follows the size the client chose. */
void float_fit(struct mitos_toplevel *window) {
  struct wlr_box geometry = window_geometry(window);
  int inset = border_inset(window->ctx);
  window->box.width = geometry.width;
  window->box.height = geometry.height;
  window->frame.x = window->box.x - inset;
  window->frame.y = window->box.y - inset;
  window->frame.width = window->box.width + 2 * inset;
  window->frame.height = window->box.height + 2 * inset;
}

void float_center(struct mitos_toplevel *window) {
  struct wlr_box geometry = window_geometry(window);
  struct wlr_box area = window->output->usable;
  window->box.x = area.x + (area.width - geometry.width) / 2;
  window->box.y = area.y + (area.height - geometry.height) / 2;
  float_fit(window);
}

/* A floating window gets its place back when it leaves fullscreen. */
void window_set_fullscreen(struct mitos_toplevel *window, bool fullscreen) {
  bool entering = fullscreen && !window->fullscreen;
  bool leaving = !fullscreen && window->fullscreen;
  if (entering && window->floating)
    window->float_box = window->box;
  window->fullscreen = fullscreen;
#ifdef XWAYLAND
  if (window->xsurface != NULL)
    wlr_xwayland_surface_set_fullscreen(window->xsurface, fullscreen);
  else
#endif
    wlr_xdg_toplevel_set_fullscreen(window->xdg_toplevel, fullscreen);

  if (leaving && window->floating && !wlr_box_empty(&window->float_box)) {
    int inset = border_inset(window->ctx);
    window->box = window->float_box;
    window->frame.x = window->box.x - inset;
    window->frame.y = window->box.y - inset;
    window->frame.width = window->box.width + 2 * inset;
    window->frame.height = window->box.height + 2 * inset;
    window_resize(window, window->box.width, window->box.height);
  }
}

/* A dialog of parent, directly or through other dialogs. */
bool window_is_child_of(struct mitos_toplevel *window,
                        struct mitos_toplevel *parent) {
#ifdef XWAYLAND
  if (window->xsurface != NULL) {
    for (struct wlr_xwayland_surface *x = window->xsurface->parent; x != NULL;
         x = x->parent) {
      if (x == parent->xsurface)
        return true;
    }
    return false;
  }
#endif
  for (struct wlr_xdg_toplevel *t = window->xdg_toplevel->parent; t != NULL;
       t = t->parent) {
    if (t == parent->xdg_toplevel)
      return true;
  }
  return false;
}

/* Move the scene nodes to frame and box, and crop the content to box, and
 * to bounds, so a client that is late or too big never paints over its
 * neighbours. The client's size is not touched. */
void window_position(struct mitos_toplevel *window) {
  wlr_scene_node_set_position(&window->tree->node, window->frame.x,
                              window->frame.y);
  /* The xdg scene tree already starts at the content (it shifts the surface
   * by -geometry), so only the border inset is applied here. */
  int x = window->box.x - window->frame.x;
  int y = window->box.y - window->frame.y;
  wlr_scene_node_set_position(&window->surface_tree->node, x, y);
  if (window->popup_tree != NULL)
    wlr_scene_node_set_position(&window->popup_tree->node, x, y);

  /* Runs on every commit; only touch the scene when the clip changes. */
  struct wlr_box shown = window->box;
  /* An empty clip would mean no clip; a window out of bounds is hidden by
   * its layout anyway. */
  if (!wlr_box_empty(&window->bounds) &&
      !wlr_box_intersection(&shown, &window->box, &window->bounds))
    shown = (struct wlr_box){window->box.x, window->box.y, 1, 1};
  struct wlr_box geometry = window_geometry(window);
  struct wlr_box clip = {geometry.x + shown.x - window->box.x,
                         geometry.y + shown.y - window->box.y, shown.width,
                         shown.height};
  if (!wlr_box_equal(&clip, &window->clip)) {
    window->clip = clip;
    wlr_scene_subsurface_tree_set_clip(&window->surface_tree->node,
                                       wlr_box_empty(&clip) ? NULL : &clip);
  }
  window_update_borders(window);
}

void focus_toplevel(struct mitos_toplevel *window) {
  struct mitos_toplevel *previous = window->ctx->focused_toplevel;
  window->ctx->focused_toplevel = window;
  if (previous != NULL && previous != window) {
    window_activate(previous, false);
    window_update_borders(previous);
  }
  if (window->floating) {
    wlr_scene_node_raise_to_top(&window->tree->node);
    refresh_pointer(window->ctx);
  }
  if (window->output != NULL)
    window->ctx->selected_output = window->output;
  window_activate(window, true);
  window_update_borders(window);
  if (!exclusive_layer_has_focus(window->ctx))
    focus_keyboard_surface(window->ctx, window_surface(window));
  /* The view scrolls to the focused column. */
  if (previous != window && window->output != NULL)
    arrange_toplevels(window->output);
  state_changed(window->ctx);
}

static void handle_toplevel_commit(struct wl_listener *listener, void *data) {
  (void)data;
  struct mitos_toplevel *window = wl_container_of(listener, window, commit);

  if (window->xdg_toplevel->base->initial_commit) {
    /* Only fullscreen: clients hide their maximize and minimize buttons.
     * The client's xdg-shell version decides what it understands:
     * configure_bounds came in 4, wm_capabilities in 5 (xdg-shell.xml). */
    int version = wl_resource_get_version(window->xdg_toplevel->resource);
    if (version >= 5)
      wlr_xdg_toplevel_set_wm_capabilities(
          window->xdg_toplevel, WLR_XDG_TOPLEVEL_WM_CAPABILITIES_FULLSCREEN);
    struct mitos_output *output = window->ctx->selected_output;
    if (version >= 4 && output != NULL)
      wlr_xdg_toplevel_set_bounds(window->xdg_toplevel, output->usable.width,
                                  output->usable.height);
    if (window->decoration != NULL)
      wlr_xdg_toplevel_decoration_v1_set_mode(
          window->decoration, WLR_XDG_TOPLEVEL_DECORATION_V1_MODE_SERVER_SIDE);
    if (!window_wants_float(window))
      wlr_xdg_toplevel_set_tiled(window->xdg_toplevel,
                                 WLR_EDGE_TOP | WLR_EDGE_BOTTOM |
                                     WLR_EDGE_LEFT | WLR_EDGE_RIGHT);
    wlr_xdg_toplevel_set_size(window->xdg_toplevel, 0, 0);
    return;
  }
  /* The client may move its content inside the surface (CSD shadows), and a
   * floating window may change its own size. */
  if (window->xdg_toplevel->base->surface->mapped) {
    if (window->floating && !window->fullscreen) {
      struct wlr_box frame = window->frame;
      float_fit(window);
      if (!wlr_box_equal(&frame, &window->frame))
        state_changed(window->ctx);
    }
    window_position(window);
    window_check_pointer(window);
  }
}

static void handle_toplevel_map(struct wl_listener *listener, void *data) {
  (void)data;
  struct mitos_toplevel *window = wl_container_of(listener, window, map);
  struct mitos_server *ctx = window->ctx;
  struct mitos_output *output = ctx->selected_output;
  struct mitos_toplevel *full = NULL;

#ifdef XWAYLAND
  if (window->xsurface != NULL) {
    window->surface_tree =
        wlr_scene_subsurface_tree_create(window->tree, window_surface(window));
    window->clip = (struct wlr_box){0}; /* the new tree has no clip yet */
    window->unmanaged = window->xsurface->override_redirect;
    if (window->unmanaged) {
      /* Menus place themselves; they are not windows to tile or list. */
      window->tree->node.data = NULL;
      wlr_scene_node_reparent(&window->tree->node, ctx->trees[TREE_UNMANAGED]);
      wlr_scene_node_set_position(&window->tree->node, window->xsurface->x,
                                  window->xsurface->y);
      wlr_scene_node_set_enabled(&window->tree->node, true);
      if (wlr_xwayland_surface_override_redirect_wants_focus(window->xsurface))
        focus_keyboard_surface(ctx, window_surface(window));
      refresh_pointer(ctx);
      return;
    }
    window->surface_tree->node.data = window;
  }
#endif

  window->output = output;
  window->tags = 1u;
  window->floating = window_wants_float(window);
  claim_scratchpad(window);
  if (window_wants_fullscreen(window))
    window_set_fullscreen(window, true);
  if (output != NULL) {
    window->tags = output->visible_tags;
    full = fullscreen_window(output);
    if (window->floating)
      float_center(window);
  }
  insert_window(window);
  state_changed(ctx);
  if (output != NULL)
    arrange_toplevels(output);
  else
    wlr_scene_node_set_enabled(&window->tree->node, false);
  /* Under a fullscreen window the focus stays on it or on its dialog. */
  struct mitos_toplevel *focused = ctx->focused_toplevel;
  if (full == NULL || above_fullscreen(window, full))
    focus_toplevel(window);
  else if (focused != full &&
           (focused == NULL || !above_fullscreen(focused, full)))
    focus_toplevel(full);
}

static void handle_toplevel_unmap(struct wl_listener *listener, void *data) {
  (void)data;
  struct mitos_toplevel *window = wl_container_of(listener, window, unmap);
  struct mitos_server *ctx = window->ctx;
  struct mitos_output *output = window->output;

#ifdef XWAYLAND
  if (window->unmanaged) {
    wlr_scene_node_set_enabled(&window->tree->node, false);
    if (ctx->seat->keyboard_state.focused_surface == window_surface(window))
      restore_keyboard_focus(ctx);
    wlr_scene_node_destroy(&window->surface_tree->node);
    window->surface_tree = NULL;
    window->unmanaged = false;
    window->tree->node.data = window;
    refresh_pointer(ctx);
    return;
  }
#endif

  bool was_focused = ctx->focused_toplevel == window;
  if (was_focused)
    ctx->focused_toplevel = NULL;
  if (ctx->grab == window)
    cancel_grab(ctx);

  wl_list_remove(&window->link);
  release_scratchpad(window);
  window->output = NULL;
  wlr_scene_node_set_enabled(&window->tree->node, false);
  state_changed(ctx);
  if (output != NULL)
    arrange_toplevels(output);

  if (was_focused) {
    if (output != NULL)
      focus_next(output, false);
    if (ctx->focused_toplevel == NULL && !exclusive_layer_has_focus(ctx))
      clear_keyboard_focus(ctx);
  }
#ifdef XWAYLAND
  if (window->xsurface != NULL) {
    wlr_scene_node_destroy(&window->surface_tree->node);
    window->surface_tree = NULL;
  }
#endif
}

static void handle_toplevel_set_title(struct wl_listener *listener,
                                      void *data) {
  (void)data;
  struct mitos_toplevel *window = wl_container_of(listener, window, set_title);
  state_changed(window->ctx);
}

static void handle_toplevel_set_app_id(struct wl_listener *listener,
                                       void *data) {
  (void)data;
  struct mitos_toplevel *window =
      wl_container_of(listener, window, set_app_id);
  state_changed(window->ctx);
}

/* Client-side title bars ask to move or resize; only floating windows can.
 * Without a held button the grab would never end. */
static void handle_toplevel_request_move(struct wl_listener *listener,
                                         void *data) {
  (void)data;
  struct mitos_toplevel *window =
      wl_container_of(listener, window, request_move);
  if (window->floating && window->ctx->seat->pointer_state.button_count > 0)
    begin_grab(window, CURSOR_MOVE);
}

static void handle_toplevel_request_resize(struct wl_listener *listener,
                                           void *data) {
  (void)data;
  struct mitos_toplevel *window =
      wl_container_of(listener, window, request_resize);
  if (window->floating && window->ctx->seat->pointer_state.button_count > 0)
    begin_grab(window, CURSOR_RESIZE);
}

/* Video players and browsers ask for this themselves (F, F11). */
static void handle_toplevel_request_fullscreen(struct wl_listener *listener,
                                               void *data) {
  (void)data;
  struct mitos_toplevel *window =
      wl_container_of(listener, window, request_fullscreen);
  struct wlr_surface *surface = window_surface(window);
  if (surface == NULL || !surface->mapped)
    return; /* applied when mapped, see handle_toplevel_map */
#ifdef XWAYLAND
  if (window->unmanaged)
    return;
#endif
  set_fullscreen(window, window_wants_fullscreen(window));
}

/* Tiled windows cannot maximize, but the protocol wants an answer. */
static void handle_toplevel_request_maximize(struct wl_listener *listener,
                                             void *data) {
  (void)data;
  struct mitos_toplevel *window =
      wl_container_of(listener, window, request_maximize);
  if (window->xdg_toplevel->base->initialized)
    wlr_xdg_surface_schedule_configure(window->xdg_toplevel->base);
}

static void handle_toplevel_destroy(struct wl_listener *listener, void *data) {
  (void)data;
  struct mitos_toplevel *window = wl_container_of(listener, window, destroy);
  wl_list_remove(&window->destroy.link);
  wl_list_remove(&window->commit.link);
  wl_list_remove(&window->map.link);
  wl_list_remove(&window->unmap.link);
  wl_list_remove(&window->set_title.link);
  wl_list_remove(&window->set_app_id.link);
  wl_list_remove(&window->request_move.link);
  wl_list_remove(&window->request_resize.link);
  wl_list_remove(&window->request_fullscreen.link);
  wl_list_remove(&window->request_maximize.link);
  /* The decoration may outlive us and looks the window up through this. */
  window->xdg_toplevel->base->data = NULL;
  wlr_scene_node_destroy(&window->tree->node);
  free(window);
  return;
}

/* A hidden window with its borders; the surface goes on top of them. */
static struct mitos_toplevel *window_create(struct mitos_server *ctx) {
  struct mitos_toplevel *window = calloc(1, sizeof *window);
  if (window == NULL)
    return NULL;
  window->ctx = ctx;
  window->id = ++ctx->next_window_id;
  window->column_width = 0.5;
  window->tree = wlr_scene_tree_create(ctx->trees[TREE_TILE]);
  window->tree->node.data = window;
  wlr_scene_node_set_enabled(&window->tree->node, false);
  const float none[4] = {0};
  for (int i = 0; i < 8; i++)
    window->border[i] = wlr_scene_rect_create(window->tree, 0, 0, none);
  return window;
}

void handle_new_toplevel(struct wl_listener *listener, void *data) {
  struct mitos_server *ctx = wl_container_of(listener, ctx, new_toplevel);
  struct wlr_xdg_toplevel *xdg_toplevel = data;
  struct mitos_toplevel *window = window_create(ctx);
  if (window == NULL) {
    wl_resource_post_no_memory(xdg_toplevel->resource);
    return;
  }
  window->xdg_toplevel = xdg_toplevel;
  window->surface_tree =
      wlr_scene_xdg_surface_create(window->tree, xdg_toplevel->base);
  window->surface_tree->node.data = window;
  window->popup_tree = wlr_scene_tree_create(window->tree);
  window->popup_tree->node.data = window;
  xdg_toplevel->base->data = window->popup_tree;

  window->commit.notify = handle_toplevel_commit;
  wl_signal_add(&xdg_toplevel->base->surface->events.commit, &window->commit);
  window->destroy.notify = handle_toplevel_destroy;
  wl_signal_add(&xdg_toplevel->events.destroy, &window->destroy);

  window->map.notify = handle_toplevel_map;
  wl_signal_add(&xdg_toplevel->base->surface->events.map, &window->map);

  window->unmap.notify = handle_toplevel_unmap;
  wl_signal_add(&xdg_toplevel->base->surface->events.unmap, &window->unmap);

  window->set_title.notify = handle_toplevel_set_title;
  wl_signal_add(&xdg_toplevel->events.set_title, &window->set_title);
  window->set_app_id.notify = handle_toplevel_set_app_id;
  wl_signal_add(&xdg_toplevel->events.set_app_id, &window->set_app_id);

  window->request_move.notify = handle_toplevel_request_move;
  wl_signal_add(&xdg_toplevel->events.request_move, &window->request_move);

  window->request_resize.notify = handle_toplevel_request_resize;
  wl_signal_add(&xdg_toplevel->events.request_resize, &window->request_resize);

  window->request_fullscreen.notify = handle_toplevel_request_fullscreen;
  wl_signal_add(&xdg_toplevel->events.request_fullscreen,
                &window->request_fullscreen);

  window->request_maximize.notify = handle_toplevel_request_maximize;
  wl_signal_add(&xdg_toplevel->events.request_maximize,
                &window->request_maximize);

}

/* We draw the borders; clients should not draw title bars. The mode can only
 * be sent after the initial commit, see handle_toplevel_commit. */
static void handle_decoration_request_mode(struct wl_listener *listener,
                                           void *data) {
  (void)data;
  struct mitos_decoration *entry =
      wl_container_of(listener, entry, request_mode);
  if (entry->decoration->toplevel->base->initialized)
    wlr_xdg_toplevel_decoration_v1_set_mode(
        entry->decoration, WLR_XDG_TOPLEVEL_DECORATION_V1_MODE_SERVER_SIDE);
}

static void handle_decoration_destroy(struct wl_listener *listener,
                                      void *data) {
  (void)data;
  struct mitos_decoration *entry = wl_container_of(listener, entry, destroy);
  struct wlr_scene_tree *tree = entry->decoration->toplevel->base->data;
  struct mitos_toplevel *window = tree != NULL ? tree->node.data : NULL;
  if (window != NULL && window->decoration == entry->decoration)
    window->decoration = NULL;
  wl_list_remove(&entry->request_mode.link);
  wl_list_remove(&entry->destroy.link);
  free(entry);
}

void handle_new_decoration(struct wl_listener *listener, void *data) {
  (void)listener;
  struct wlr_xdg_toplevel_decoration_v1 *decoration = data;
  struct mitos_decoration *entry = calloc(1, sizeof *entry);
  if (entry == NULL) {
    wl_resource_post_no_memory(decoration->resource);
    return;
  }
  entry->decoration = decoration;
  entry->request_mode.notify = handle_decoration_request_mode;
  wl_signal_add(&decoration->events.request_mode, &entry->request_mode);
  entry->destroy.notify = handle_decoration_destroy;
  wl_signal_add(&decoration->events.destroy, &entry->destroy);

  struct wlr_scene_tree *tree = decoration->toplevel->base->data;
  struct mitos_toplevel *window = tree != NULL ? tree->node.data : NULL;
  if (window != NULL)
    window->decoration = decoration;
  handle_decoration_request_mode(&entry->request_mode, NULL);
}

#ifdef XWAYLAND
static void handle_x11_commit(struct wl_listener *listener, void *data) {
  (void)data;
  struct mitos_toplevel *window = wl_container_of(listener, window, commit);
  if (window->xsurface->surface->mapped && !window->unmanaged)
    window_check_pointer(window);
}

static void handle_x11_associate(struct wl_listener *listener, void *data) {
  (void)data;
  struct mitos_toplevel *window = wl_container_of(listener, window, associate);
  struct wlr_surface *surface = window->xsurface->surface;
  window->map.notify = handle_toplevel_map;
  wl_signal_add(&surface->events.map, &window->map);
  window->unmap.notify = handle_toplevel_unmap;
  wl_signal_add(&surface->events.unmap, &window->unmap);
  window->commit.notify = handle_x11_commit;
  wl_signal_add(&surface->events.commit, &window->commit);
}

static void handle_x11_dissociate(struct wl_listener *listener, void *data) {
  (void)data;
  struct mitos_toplevel *window =
      wl_container_of(listener, window, dissociate);
  wl_list_remove(&window->map.link);
  wl_list_remove(&window->unmap.link);
  wl_list_remove(&window->commit.link);
}

/* Floating and unmapped windows get what they ask; tiled ones are told
 * their place in the layout again. */
static void handle_x11_request_configure(struct wl_listener *listener,
                                         void *data) {
  struct mitos_toplevel *window =
      wl_container_of(listener, window, request_configure);
  struct wlr_xwayland_surface_configure_event *event = data;
  struct wlr_surface *surface = window->xsurface->surface;
  bool mapped = surface != NULL && surface->mapped;

  if (mapped && !window->unmanaged && !window->floating) {
    window_resize(window, window->box.width, window->box.height);
    return;
  }
  wlr_xwayland_surface_configure(window->xsurface, event->x, event->y,
                                 event->width, event->height);
  if (mapped && window->unmanaged) {
    wlr_scene_node_set_position(&window->tree->node, event->x, event->y);
  } else if (mapped && !window->fullscreen) {
    window->box.x = event->x;
    window->box.y = event->y;
    float_fit(window);
    window_position(window);
    state_changed(window->ctx);
  }
}

/* As for xdg-activation: a window on screen gets the focus. Activating it
 * alone would move the X11 input focus, and the keys, to a window that mitos
 * does not show as focused. */
static void handle_x11_request_activate(struct wl_listener *listener,
                                        void *data) {
  (void)data;
  struct mitos_toplevel *window =
      wl_container_of(listener, window, request_activate);
  if (!window->unmanaged)
    focus_window(window);
}

/* Menus move themselves. */
static void handle_x11_set_geometry(struct wl_listener *listener, void *data) {
  (void)data;
  struct mitos_toplevel *window =
      wl_container_of(listener, window, set_geometry);
  if (window->unmanaged)
    wlr_scene_node_set_position(&window->tree->node, window->xsurface->x,
                                window->xsurface->y);
}

static void handle_x11_destroy(struct wl_listener *listener, void *data) {
  (void)data;
  struct mitos_toplevel *window = wl_container_of(listener, window, destroy);
  wl_list_remove(&window->associate.link);
  wl_list_remove(&window->dissociate.link);
  wl_list_remove(&window->destroy.link);
  wl_list_remove(&window->request_configure.link);
  wl_list_remove(&window->request_activate.link);
  wl_list_remove(&window->request_fullscreen.link);
  wl_list_remove(&window->request_move.link);
  wl_list_remove(&window->request_resize.link);
  wl_list_remove(&window->set_title.link);
  wl_list_remove(&window->set_app_id.link);
  wl_list_remove(&window->set_geometry.link);
  wlr_scene_node_destroy(&window->tree->node);
  free(window);
}

void handle_new_x11_surface(struct wl_listener *listener, void *data) {
  struct mitos_server *ctx = wl_container_of(listener, ctx, new_x11_surface);
  struct wlr_xwayland_surface *xsurface = data;
  struct mitos_toplevel *window = window_create(ctx);
  if (window == NULL) {
    fprintf(stderr, "mitos: failed to allocate X11 window\n");
    return;
  }
  window->xsurface = xsurface;

  window->associate.notify = handle_x11_associate;
  wl_signal_add(&xsurface->events.associate, &window->associate);
  window->dissociate.notify = handle_x11_dissociate;
  wl_signal_add(&xsurface->events.dissociate, &window->dissociate);
  window->destroy.notify = handle_x11_destroy;
  wl_signal_add(&xsurface->events.destroy, &window->destroy);
  window->request_configure.notify = handle_x11_request_configure;
  wl_signal_add(&xsurface->events.request_configure,
                &window->request_configure);
  window->request_activate.notify = handle_x11_request_activate;
  wl_signal_add(&xsurface->events.request_activate, &window->request_activate);
  window->request_fullscreen.notify = handle_toplevel_request_fullscreen;
  wl_signal_add(&xsurface->events.request_fullscreen,
                &window->request_fullscreen);
  window->request_move.notify = handle_toplevel_request_move;
  wl_signal_add(&xsurface->events.request_move, &window->request_move);
  window->request_resize.notify = handle_toplevel_request_resize;
  wl_signal_add(&xsurface->events.request_resize, &window->request_resize);
  window->set_title.notify = handle_toplevel_set_title;
  wl_signal_add(&xsurface->events.set_title, &window->set_title);
  window->set_app_id.notify = handle_toplevel_set_app_id;
  wl_signal_add(&xsurface->events.set_class, &window->set_app_id);
  window->set_geometry.notify = handle_x11_set_geometry;
  wl_signal_add(&xsurface->events.set_geometry, &window->set_geometry);
}
#endif

static void handle_popup_commit(struct wl_listener *listener, void *data) {
  (void)data;
  struct mitos_popup *entry = wl_container_of(listener, entry, commit);
  struct wlr_xdg_popup *popup = entry->xdg_popup;
  if (!popup->base->initial_commit)
    return;

  /* A popup may open from another popup; climb to the window or layer. */
  struct wlr_surface *parent = popup->parent;
  while (parent != NULL) {
    struct wlr_xdg_popup *ancestor = wlr_xdg_popup_try_from_wlr_surface(parent);
    if (ancestor == NULL)
      break;
    parent = ancestor->parent;
  }

  /* Keep the popup inside the output, in the parent surface's coordinates. */
  struct mitos_server *ctx = entry->ctx;
  struct wlr_scene_tree *tree = NULL;
  struct wlr_output *output = NULL;
  struct mitos_toplevel *window;
  wl_list_for_each(window, &ctx->mapped_toplevels, link) {
    if (window_surface(window) == parent && window->output != NULL) {
      tree = window->surface_tree;
      output = window->output->wlr_output;
    }
  }
  struct mitos_layer *layer;
  wl_list_for_each(layer, &ctx->layers, link) {
    if (layer->layer->surface == parent) {
      tree = layer->scene->tree;
      output = layer->layer->output;
    }
  }

  int x, y;
  if (tree != NULL && output != NULL &&
      wlr_scene_node_coords(&tree->node, &x, &y)) {
    struct wlr_box bounds;
    wlr_output_layout_get_box(ctx->layout, output, &bounds);
    bounds.x -= x;
    bounds.y -= y;
    wlr_xdg_popup_unconstrain_from_box(popup, &bounds);
    return;
  }
  wlr_xdg_surface_schedule_configure(popup->base);
}

static void handle_popup_destroy(struct wl_listener *listener, void *data) {
  (void)data;
  struct mitos_popup *entry = wl_container_of(listener, entry, destroy);
  wl_list_remove(&entry->commit.link);
  wl_list_remove(&entry->destroy.link);
  free(entry);
}

void handle_new_popup(struct wl_listener *listener, void *data) {
  struct mitos_server *ctx = wl_container_of(listener, ctx, new_popup);
  struct wlr_xdg_popup *popup = data;
  struct mitos_popup *entry = calloc(1, sizeof *entry);
  if (entry == NULL) {
    wl_resource_post_no_memory(popup->resource);
    return;
  }
  entry->ctx = ctx;
  entry->xdg_popup = popup;

  /* Layer surfaces adopt their popups later, see handle_layer_new_popup. */
  struct wlr_xdg_surface *parent = NULL;
  if (popup->parent != NULL)
    parent = wlr_xdg_surface_try_from_wlr_surface(popup->parent);
  if (parent != NULL && parent->data != NULL)
    popup->base->data = wlr_scene_xdg_surface_create(parent->data, popup->base);

  entry->commit.notify = handle_popup_commit;
  wl_signal_add(&popup->base->surface->events.commit, &entry->commit);
  entry->destroy.notify = handle_popup_destroy;
  wl_signal_add(&popup->events.destroy, &entry->destroy);
}

void handle_request_activate(struct wl_listener *listener, void *data) {
  struct mitos_server *ctx = wl_container_of(listener, ctx, request_activate);
  struct wlr_xdg_activation_v1_request_activate_event *event = data;
  struct wlr_xdg_surface *xdg =
      event->surface != NULL
          ? wlr_xdg_surface_try_from_wlr_surface(event->surface)
          : NULL;
  struct wlr_scene_tree *tree = xdg != NULL ? xdg->data : NULL;
  struct mitos_toplevel *window = tree != NULL ? tree->node.data : NULL;
  if (window != NULL)
    focus_window(window);
}
