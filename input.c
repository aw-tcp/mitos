#include "mitos.h"

struct mitos_keyboard {
  struct mitos_server *ctx;
  struct wl_list link;
  struct wlr_keyboard *keyboard;
  /* Keys held since they triggered a binding; hidden from clients. */
  uint32_t consumed_keycodes[WLR_KEYBOARD_KEYS_CAP];
  size_t num_consumed;
  struct wl_listener key;
  struct wl_listener modifiers;
  struct wl_listener destroy;
};

struct mitos_pointer {
  struct mitos_server *ctx;
  struct wl_list link; /* mitos_server.pointers */
  struct wlr_input_device *device;
  struct wl_listener destroy;
};

/* wlroots input timestamps are CLOCK_MONOTONIC milliseconds. */
static uint32_t now_msec(void) {
  struct timespec now;
  clock_gettime(CLOCK_MONOTONIC, &now);
  return (uint32_t)(now.tv_sec * 1000 + now.tv_nsec / 1000000);
}

/* Modifiers for bindings: Caps Lock and Num Lock do not count. */
static uint32_t held_modifiers(struct wlr_keyboard *keyboard) {
  if (keyboard == NULL)
    return 0;
  return wlr_keyboard_get_modifiers(keyboard) &
         ~(WLR_MODIFIER_CAPS | WLR_MODIFIER_MOD2);
}

/* Held keys, minus those consumed by bindings. */
static size_t visible_keycodes(const struct mitos_keyboard *kb,
                               uint32_t *keys) {
  size_t count = 0;

  for (size_t i = 0; i < kb->keyboard->num_keycodes; i++) {
    uint32_t code = kb->keyboard->keycodes[i];
    size_t j = 0;
    while (j < kb->num_consumed && kb->consumed_keycodes[j] != code)
      j++;

    if (j == kb->num_consumed) {
      keys[count] = code;
      count++;
    }
  }

  return count;
}

void focus_keyboard_surface(struct mitos_server *ctx,
                            struct wlr_surface *surface) {
  if (ctx->locked &&
      wlr_session_lock_surface_v1_try_from_wlr_surface(surface) == NULL)
    return;
  struct wlr_seat *seat = ctx->seat;
  /* An open menu's grab ignores focus changes and keeps the keys on its
   * client: close the menu, so the keys follow the focus. */
  if (surface != seat->keyboard_state.focused_surface &&
      wlr_seat_keyboard_has_grab(seat)) {
    wlr_seat_pointer_end_grab(seat);
    wlr_seat_keyboard_end_grab(seat);
    refresh_pointer(ctx);
  }
  struct wlr_keyboard *keyboard = wlr_seat_get_keyboard(seat);
  struct mitos_keyboard *kb;
  wl_list_for_each(kb, &ctx->keyboards, link) {
    if (kb->keyboard != keyboard)
      continue;

    uint32_t keys[WLR_KEYBOARD_KEYS_CAP];
    size_t count = visible_keycodes(kb, keys);
    wlr_seat_keyboard_notify_enter(seat, surface, keys, count,
                                   &keyboard->modifiers);
    break;
  }
}

void clear_keyboard_focus(struct mitos_server *ctx) {
  if (!ctx->locked)
    wlr_seat_keyboard_notify_clear_focus(ctx->seat);
}

/* After a launcher, locker or menu let go of the keyboard. */
void restore_keyboard_focus(struct mitos_server *ctx) {
  struct mitos_toplevel *focused = focused_window(ctx);
  if (focused != NULL)
    focus_keyboard_surface(ctx, window_surface(focused));
  else
    clear_keyboard_focus(ctx);
}

/* Start moving or resizing window with the pointer. A tiled window is
 * floated first, keeping its place. */
void begin_grab(struct mitos_toplevel *window, enum cursor_mode mode) {
  struct mitos_server *ctx = window->ctx;
  if (window->fullscreen || window->output == NULL)
    return;
  if (!window->floating) {
    window->floating = true;
    arrange_toplevels(window->output);
  }
  focus_toplevel(window);
  ctx->cursor_mode = mode;
  ctx->grab = window;
  ctx->grab_x = ctx->cursor->x;
  ctx->grab_y = ctx->cursor->y;
  ctx->grab_frame = window->frame;
  wlr_seat_pointer_notify_clear_focus(ctx->seat);
  wlr_cursor_set_xcursor(ctx->cursor, ctx->cursor_mgr,
                         mode == CURSOR_MOVE ? "grabbing" : "se-resize");
}

static void update_grab(struct mitos_server *ctx) {
  struct mitos_toplevel *window = ctx->grab;
  int dx = (int)(ctx->cursor->x - ctx->grab_x);
  int dy = (int)(ctx->cursor->y - ctx->grab_y);
  int inset = border_inset(ctx);

  if (ctx->cursor_mode == CURSOR_MOVE) {
    window->frame.x = ctx->grab_frame.x + dx;
    window->frame.y = ctx->grab_frame.y + dy;
  } else {
    int min = 2 * inset + 1;
    window->frame.width = ctx->grab_frame.width + dx;
    window->frame.height = ctx->grab_frame.height + dy;
    if (window->frame.width < min)
      window->frame.width = min;
    if (window->frame.height < min)
      window->frame.height = min;
  }
  window->box.x = window->frame.x + inset;
  window->box.y = window->frame.y + inset;
  window->box.width = window->frame.width - 2 * inset;
  window->box.height = window->frame.height - 2 * inset;
  bool configure = ctx->cursor_mode == CURSOR_RESIZE;
#ifdef XWAYLAND
  /* X11 clients learn their position through a configure too. */
  configure = configure || window->xsurface != NULL;
#endif
  if (configure)
    window_resize(window, window->box.width, window->box.height);
  window_position(window);
  state_changed(ctx);
}

/* Stop a move or resize, leaving the window where it is. The grab took the
 * pointer from the surfaces; the one under the cursor gets it back. */
void cancel_grab(struct mitos_server *ctx) {
  ctx->cursor_mode = CURSOR_PASSTHROUGH;
  ctx->grab = NULL;
  wlr_cursor_set_xcursor(ctx->cursor, ctx->cursor_mgr, "default");
  refresh_pointer(ctx);
}

/* The moved window now belongs to the output under its center. */
static void end_grab(struct mitos_server *ctx) {
  struct mitos_toplevel *window = ctx->grab;
  cancel_grab(ctx);

  struct wlr_output *wlr_output = wlr_output_layout_output_at(
      ctx->layout, window->frame.x + window->frame.width / 2.0,
      window->frame.y + window->frame.height / 2.0);
  struct mitos_output *old = window->output;
  if (wlr_output == NULL || wlr_output->data == NULL ||
      wlr_output->data == old)
    return;
  struct mitos_output *target = wlr_output->data;
  window->output = target;
  window->tags = target->visible_tags;
  /* The focus follows its window; old selects another in its place. */
  if (focused_window(ctx) == window)
    focus_toplevel(window);
  arrange_toplevels(old);
  arrange_toplevels(target);
}

static void update_seat_capabilities(struct mitos_server *ctx) {
  uint32_t caps = 0;
  if (!wl_list_empty(&ctx->keyboards)) {
    caps |= WL_SEAT_CAPABILITY_KEYBOARD;
  }
  if (!wl_list_empty(&ctx->pointers)) {
    caps |= WL_SEAT_CAPABILITY_POINTER;
  }
  wlr_seat_set_capabilities(ctx->seat, caps);
}

void handle_request_set_selection(struct wl_listener *listener, void *data) {
  struct mitos_server *ctx =
      wl_container_of(listener, ctx, request_set_selection);
  struct wlr_seat_request_set_selection_event *event = data;
  wlr_seat_set_selection(ctx->seat, event->source, event->serial);
}

void handle_request_set_primary_selection(struct wl_listener *listener,
                                          void *data) {
  struct mitos_server *ctx =
      wl_container_of(listener, ctx, request_set_primary_selection);
  struct wlr_seat_request_set_primary_selection_event *event = data;
  wlr_seat_set_primary_selection(ctx->seat, event->source, event->serial);
}

/* Only the client under the pointer may change the cursor image. */
void handle_request_set_cursor(struct wl_listener *listener, void *data) {
  struct mitos_server *ctx = wl_container_of(listener, ctx, request_set_cursor);
  struct wlr_seat_pointer_request_set_cursor_event *event = data;
  if (event->seat_client == ctx->seat->pointer_state.focused_client)
    wlr_cursor_set_surface(ctx->cursor, event->surface, event->hotspot_x,
                           event->hotspot_y);
}

void handle_request_set_shape(struct wl_listener *listener, void *data) {
  struct mitos_server *ctx = wl_container_of(listener, ctx, request_set_shape);
  struct wlr_cursor_shape_manager_v1_request_set_shape_event *event = data;
  if (event->seat_client == ctx->seat->pointer_state.focused_client)
    wlr_cursor_set_xcursor(ctx->cursor, ctx->cursor_mgr,
                           wlr_cursor_shape_v1_name(event->shape));
}

void handle_request_start_drag(struct wl_listener *listener, void *data) {
  struct mitos_server *ctx = wl_container_of(listener, ctx, request_start_drag);
  struct wlr_seat_request_start_drag_event *event = data;
  if (wlr_seat_validate_pointer_grab_serial(ctx->seat, event->origin,
                                            event->serial))
    wlr_seat_start_pointer_drag(ctx->seat, event->drag, event->serial);
  else if (event->drag->source != NULL)
    wlr_data_source_destroy(event->drag->source);
}

/* The icon follows the cursor, see process_cursor_motion. */
void handle_start_drag(struct wl_listener *listener, void *data) {
  struct mitos_server *ctx = wl_container_of(listener, ctx, start_drag);
  struct wlr_drag *drag = data;
  if (drag->icon != NULL)
    wlr_scene_drag_icon_create(ctx->trees[TREE_DRAG], drag->icon);
}

/* A pointer lock or confinement holds only while its surface is under the
 * pointer and belongs to the window with the keyboard focus. The surface may
 * be a subsurface (Firefox locks its content). */
static void update_constraint(struct mitos_server *ctx) {
  struct wlr_seat *seat = ctx->seat;
  struct wlr_surface *surface = seat->pointer_state.focused_surface;
  struct wlr_pointer_constraint_v1 *constraint = NULL;
  if (surface != NULL && wlr_surface_get_root_surface(surface) ==
                             seat->keyboard_state.focused_surface)
    constraint = wlr_pointer_constraints_v1_constraint_for_surface(
        ctx->constraints, surface, seat);
  /* It activates only with the pointer in its region; once active, the
   * pointer stays there. wlr_region_confine tells whether its first point
   * is in the region. */
  double x = seat->pointer_state.sx, y = seat->pointer_state.sy;
  if (constraint != NULL && constraint != ctx->constraint &&
      !wlr_region_confine(&constraint->region, x, y, x, y, &x, &y))
    constraint = NULL;
  if (constraint == ctx->constraint)
    return;

  if (ctx->constraint != NULL) {
    /* Unlisten first: deactivating destroys a oneshot constraint. */
    wl_list_remove(&ctx->constraint_destroy.link);
    wlr_pointer_constraint_v1_send_deactivated(ctx->constraint);
  }
  ctx->constraint = constraint;
  if (constraint != NULL) {
    wl_signal_add(&constraint->events.destroy, &ctx->constraint_destroy);
    wlr_pointer_constraint_v1_send_activated(constraint);
  }
}

void handle_new_constraint(struct wl_listener *listener, void *data) {
  (void)data;
  struct mitos_server *ctx = wl_container_of(listener, ctx, new_constraint);
  update_constraint(ctx);
}

void handle_constraint_destroy(struct wl_listener *listener, void *data) {
  (void)data;
  struct mitos_server *ctx = wl_container_of(listener, ctx, constraint_destroy);
  wl_list_remove(&ctx->constraint_destroy.link);
  ctx->constraint = NULL;
}

void handle_keyboard_focus_change(struct wl_listener *listener, void *data) {
  (void)data;
  struct mitos_server *ctx =
      wl_container_of(listener, ctx, keyboard_focus_change);
  update_constraint(ctx);
  /* A launcher taking the keyboard changes the window of the root ctl. */
  state_changed(ctx);
}

void handle_pointer_focus_change(struct wl_listener *listener, void *data) {
  struct mitos_server *ctx =
      wl_container_of(listener, ctx, pointer_focus_change);
  struct wlr_seat_pointer_focus_change_event *event = data;
  /* wlroots does not keep the enter serial, but takes it from the display
   * just before this event; pointer-warp checks it. */
  if (event->new_surface != NULL &&
      ctx->seat->pointer_state.focused_client != NULL)
    ctx->pointer_enter_serial = wl_display_get_serial(ctx->seat->display);
  update_constraint(ctx);
}

/* The window under (lx, ly), if any; *surface is the surface there. */
static struct mitos_toplevel *window_at(struct mitos_server *ctx, double lx,
                                        double ly, struct wlr_surface **surface,
                                        double *sx, double *sy) {
  *surface = NULL;
  struct wlr_scene_node *node =
      wlr_scene_node_at(&ctx->scene->tree.node, lx, ly, sx, sy);
  if (node == NULL)
    return NULL;
  if (node->type == WLR_SCENE_NODE_BUFFER) {
    struct wlr_scene_surface *scene_surface =
        wlr_scene_surface_try_from_buffer(wlr_scene_buffer_from_node(node));
    if (scene_surface != NULL)
      *surface = scene_surface->surface;
  }

  struct wlr_scene_tree *tree = node->parent;
  while (tree != NULL && tree->node.data == NULL)
    tree = tree->node.parent;
  return tree != NULL ? tree->node.data : NULL;
}

/* Give the pointer to the surface under the cursor. While a button is held,
 * the surface that got the press keeps it, so a drag can leave its window
 * (an implicit grab); menus and drag and drop have grabs of their own. The
 * seat forgets the held buttons whenever the pointer changes surface. */
static void update_pointer_focus(struct mitos_server *ctx, uint32_t time_msec) {
  struct wlr_seat *seat = ctx->seat;
  double sx, sy;
  struct wlr_surface *surface;
  window_at(ctx, ctx->cursor->x, ctx->cursor->y, &surface, &sx, &sy);

  struct wlr_surface *held = seat->pointer_state.focused_surface;
  if (held != NULL && surface != held && seat->pointer_state.button_count > 0 &&
      !wlr_seat_pointer_has_grab(seat)) {
    wlr_seat_pointer_notify_motion(seat, time_msec,
                                   ctx->cursor->x - ctx->surface_x,
                                   ctx->cursor->y - ctx->surface_y);
    return;
  }
  if (surface == NULL) {
    wlr_cursor_set_xcursor(ctx->cursor, ctx->cursor_mgr, "default");
    wlr_seat_pointer_notify_clear_focus(seat);
    return;
  }
  ctx->surface_x = ctx->cursor->x - sx;
  ctx->surface_y = ctx->cursor->y - sy;
  wlr_seat_pointer_notify_enter(seat, surface, sx, sy);
  wlr_seat_pointer_notify_motion(seat, time_msec, sx, sy);
  /* The pointer may have moved into a constraint's region. */
  update_constraint(ctx);
}

/* The output under the cursor becomes the selected one, and the window it
 * selected takes the focus; not while locked, behind the lock. */
static void select_output_at_cursor(struct mitos_server *ctx) {
  struct wlr_output *output =
      wlr_output_layout_output_at(ctx->layout, ctx->cursor->x, ctx->cursor->y);
  if (!ctx->locked && output != NULL && output->data != NULL &&
      ctx->selected_output != output->data)
    focus_output(output->data);
}

static void process_cursor_motion(struct mitos_server *ctx,
                                  uint32_t time_msec) {
  wlr_scene_node_set_position(&ctx->trees[TREE_DRAG]->node,
                              (int)ctx->cursor->x, (int)ctx->cursor->y);
  if (ctx->cursor_mode != CURSOR_PASSTHROUGH) {
    update_grab(ctx);
    return;
  }

  if (ctx->focus_follows_mouse && ctx->seat->pointer_state.button_count == 0 &&
      !wlr_seat_pointer_has_grab(ctx->seat) &&
      !exclusive_layer_has_focus(ctx)) {
    double sx, sy;
    struct wlr_surface *surface;
    struct mitos_toplevel *window =
        window_at(ctx, ctx->cursor->x, ctx->cursor->y, &surface, &sx, &sy);
    if (window == NULL)
      select_output_at_cursor(ctx);
    else if (window != focused_window(ctx))
      focus_toplevel(window);
  }
  /* Looked up again: a layout that follows the focus may have moved it. */
  update_pointer_focus(ctx, time_msec);
}

static void handle_pointer_refresh(void *data) {
  struct mitos_server *ctx = data;
  struct wlr_seat_pointer_state *state = &ctx->seat->pointer_state;
  ctx->pointer_refresh = NULL;
  if (ctx->cursor_mode != CURSOR_PASSTHROUGH)
    return;
  struct wlr_surface *surface = state->focused_surface;
  double sx = state->sx, sy = state->sy;
  update_pointer_focus(ctx, now_msec());
  if (state->focused_surface != surface || state->sx != sx || state->sy != sy)
    wlr_seat_pointer_notify_frame(ctx->seat);
}

/* The scene changed under the cursor. The surface there is told once, at the
 * end of this turn of the event loop: a window that maps shows its first
 * buffer only after its map handler, at the end of the commit, and an output
 * being destroyed is gone by then. It is not user activity. */
void refresh_pointer(struct mitos_server *ctx) {
  if (ctx->pointer_refresh != NULL)
    return;
  struct wl_event_loop *loop = wl_display_get_event_loop(ctx->seat->display);
  ctx->pointer_refresh = wl_event_loop_add_idle(loop, handle_pointer_refresh,
                                                ctx);
}

/* A shown window that the cursor is over without the pointer: its client
 * has just committed, maybe the size it was given when it mapped or was
 * arranged, and its surface may now reach the cursor. */
void window_check_pointer(struct mitos_toplevel *window) {
  struct mitos_server *ctx = window->ctx;
  struct wlr_surface *focused = ctx->seat->pointer_state.focused_surface;
  if (window->tree->node.enabled &&
      (focused == NULL ||
       wlr_surface_get_root_surface(focused) != window_surface(window)) &&
      wlr_box_contains_point(&window->frame, ctx->cursor->x, ctx->cursor->y))
    refresh_pointer(ctx);
}

#ifdef XWAYLAND
/* X11 windows without a cursor of their own show this one. Xwayland keeps it
 * until it starts. */
void set_xwayland_cursor(struct mitos_server *ctx) {
  if (ctx->xwayland == NULL || !wlr_xcursor_manager_load(ctx->cursor_mgr, 1))
    return;
  struct wlr_xcursor *xcursor =
      wlr_xcursor_manager_get_xcursor(ctx->cursor_mgr, "default", 1);
  if (xcursor == NULL)
    return;
  struct wlr_xcursor_image *image = xcursor->images[0];
  wlr_xwayland_set_cursor(ctx->xwayland, wlr_xcursor_image_get_buffer(image),
                          image->hotspot_x, image->hotspot_y);
}
#endif

/* Programs started afterwards get the theme through XCURSOR_THEME and
 * XCURSOR_SIZE; running ones keep theirs, unless they use cursor-shape. A
 * missing theme falls back to the cursors built into wlroots. */
bool set_cursor_theme(struct mitos_server *ctx, const char *theme, int size) {
  char text[16];
  snprintf(text, sizeof text, "%d", size);
  struct wlr_xcursor_manager *manager = wlr_xcursor_manager_create(theme, size);
  if (manager == NULL)
    return false;
  if (setenv("XCURSOR_THEME", theme, 1) == -1 ||
      setenv("XCURSOR_SIZE", text, 1) == -1) {
    wlr_xcursor_manager_destroy(manager);
    return false;
  }

  /* The cursor may show an image of the old manager: replace it before the
   * old one goes, then let the client under the cursor set its own again. */
  wlr_cursor_set_xcursor(ctx->cursor, manager, "default");
  wlr_xcursor_manager_destroy(ctx->cursor_mgr);
  ctx->cursor_mgr = manager;
#ifdef XWAYLAND
  set_xwayland_cursor(ctx);
#endif
  wlr_seat_pointer_notify_clear_focus(ctx->seat);
  refresh_pointer(ctx);
  return true;
}

static void handle_warp_destroy(struct wl_client *client,
                                struct wl_resource *resource) {
  (void)client;
  wl_resource_destroy(resource);
}

/* A client moves the pointer within the surface that has it, with the serial
 * of the last enter. The point must be where that surface is under the
 * cursor (not outside, clipped or covered) and in the region of an active
 * confinement; a locked pointer stays put. Like a refresh, the warp is not
 * user activity and does not move the keyboard focus. Rejected requests are
 * ignored, as the protocol allows. */
static void handle_warp_pointer(struct wl_client *client,
                                struct wl_resource *resource,
                                struct wl_resource *surface_resource,
                                struct wl_resource *pointer_resource,
                                wl_fixed_t x, wl_fixed_t y, uint32_t serial) {
  (void)client;
  struct mitos_server *ctx = wl_resource_get_user_data(resource);
  struct wlr_seat *seat = ctx->seat;
  struct wlr_surface *surface = wlr_surface_from_resource(surface_resource);
  if (wlr_seat_client_from_pointer_resource(pointer_resource) == NULL ||
      surface != seat->pointer_state.focused_surface ||
      serial != ctx->pointer_enter_serial ||
      ctx->cursor_mode != CURSOR_PASSTHROUGH)
    return;

  double sx = wl_fixed_to_double(x), sy = wl_fixed_to_double(y);
  struct wlr_pointer_constraint_v1 *constraint = ctx->constraint;
  double cx, cy;
  if (constraint != NULL &&
      (constraint->type == WLR_POINTER_CONSTRAINT_V1_LOCKED ||
       !wlr_region_confine(&constraint->region, sx, sy, sx, sy, &cx, &cy)))
    return;

  double lx = ctx->surface_x + sx, ly = ctx->surface_y + sy;
  struct wlr_surface *under;
  double ux, uy;
  window_at(ctx, lx, ly, &under, &ux, &uy);
  if (under != surface || !wlr_cursor_warp(ctx->cursor, NULL, lx, ly))
    return;
  wlr_scene_node_set_position(&ctx->trees[TREE_DRAG]->node,
                              (int)ctx->cursor->x, (int)ctx->cursor->y);
  update_pointer_focus(ctx, now_msec());
  wlr_seat_pointer_notify_frame(seat);
}

static const struct wp_pointer_warp_v1_interface pointer_warp_impl = {
    .destroy = handle_warp_destroy,
    .warp_pointer = handle_warp_pointer,
};

/* The global has no state of its own: each binding gets the server. */
void bind_pointer_warp(struct wl_client *client, void *data, uint32_t version,
                       uint32_t id) {
  struct wl_resource *resource =
      wl_resource_create(client, &wp_pointer_warp_v1_interface, version, id);
  if (resource == NULL) {
    wl_client_post_no_memory(client);
    return;
  }
  wl_resource_set_implementation(resource, &pointer_warp_impl, data, NULL);
}

/* Clients with a relative pointer (games) get every motion. A locked pointer
 * stays put; a confined one stays in its region. */
static void move_cursor(struct mitos_server *ctx,
                        struct wlr_input_device *device, uint32_t time_msec,
                        double dx, double dy, double dx_unaccel,
                        double dy_unaccel) {
  wlr_idle_notifier_v1_notify_activity(ctx->idle, ctx->seat);
  wlr_relative_pointer_manager_v1_send_relative_motion(
      ctx->relative_pointer, ctx->seat, (uint64_t)time_msec * 1000, dx, dy,
      dx_unaccel, dy_unaccel);

  struct wlr_pointer_constraint_v1 *constraint = ctx->constraint;
  if (constraint != NULL && ctx->cursor_mode == CURSOR_PASSTHROUGH) {
    if (constraint->type == WLR_POINTER_CONSTRAINT_V1_LOCKED)
      return;
    double sx = ctx->seat->pointer_state.sx;
    double sy = ctx->seat->pointer_state.sy;
    double x, y;
    if (wlr_region_confine(&constraint->region, sx, sy, sx + dx, sy + dy, &x,
                           &y)) {
      dx = x - sx;
      dy = y - sy;
    }
  }
  wlr_cursor_move(ctx->cursor, device, dx, dy);
  process_cursor_motion(ctx, time_msec);
}

void handle_cursor_motion(struct wl_listener *listener, void *data) {
  struct mitos_server *ctx = wl_container_of(listener, ctx, cursor_motion);
  struct wlr_pointer_motion_event *event = data;
  move_cursor(ctx, &event->pointer->base, event->time_msec, event->delta_x,
              event->delta_y, event->unaccel_dx, event->unaccel_dy);
}

/* Tablets and virtual machines: the jump becomes a relative motion. */
void handle_cursor_motion_absolute(struct wl_listener *listener, void *data) {
  struct mitos_server *ctx =
      wl_container_of(listener, ctx, cursor_motion_absolute);
  struct wlr_pointer_motion_absolute_event *event = data;
  double lx, ly;
  wlr_cursor_absolute_to_layout_coords(ctx->cursor, &event->pointer->base,
                                       event->x, event->y, &lx, &ly);
  double dx = lx - ctx->cursor->x;
  double dy = ly - ctx->cursor->y;
  move_cursor(ctx, &event->pointer->base, event->time_msec, dx, dy, dx, dy);
}

void handle_cursor_button(struct wl_listener *listener, void *data) {
  struct wlr_pointer_button_event *event = data;
  struct mitos_server *ctx = wl_container_of(listener, ctx, cursor_button);
  wlr_idle_notifier_v1_notify_activity(ctx->idle, ctx->seat);
  if (ctx->cursor_mode != CURSOR_PASSTHROUGH) {
    if (event->state == WL_POINTER_BUTTON_STATE_RELEASED)
      end_grab(ctx);
    return;
  }
  if (event->state == WL_POINTER_BUTTON_STATE_PRESSED) {
    double sx, sy;
    struct wlr_surface *surface;
    struct mitos_toplevel *window =
        window_at(ctx, ctx->cursor->x, ctx->cursor->y, &surface, &sx, &sy);

    uint32_t mods = held_modifiers(wlr_seat_get_keyboard(ctx->seat));
    if (window != NULL && ctx->mouse_mods != 0 && mods == ctx->mouse_mods &&
        (event->button == BTN_LEFT || event->button == BTN_RIGHT)) {
      begin_grab(window, event->button == BTN_LEFT ? CURSOR_MOVE
                                                   : CURSOR_RESIZE);
      /* A fullscreen window cannot be grabbed: then the click goes on. */
      if (ctx->cursor_mode != CURSOR_PASSTHROUGH)
        return;
    }
    struct wlr_layer_surface_v1 *layer =
        surface != NULL ? wlr_layer_surface_v1_try_from_wlr_surface(
                              wlr_surface_get_root_surface(surface))
                        : NULL;

    if (window != NULL) {
      focus_toplevel(window);
    } else {
      /* A click elsewhere, on a bar or the background, picks its output. */
      select_output_at_cursor(ctx);
      if (layer != NULL &&
          layer->current.keyboard_interactive ==
              ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_ON_DEMAND)
        focus_keyboard_surface(ctx, layer->surface);
    }
  }
  wlr_seat_pointer_notify_button(ctx->seat, event->time_msec, event->button,
                                 event->state);
  /* A drag may have ended away from the surface that held the pointer. */
  if (event->state == WL_POINTER_BUTTON_STATE_RELEASED)
    update_pointer_focus(ctx, event->time_msec);
}

void handle_cursor_axis(struct wl_listener *listener, void *data) {
  struct mitos_server *ctx = wl_container_of(listener, ctx, cursor_axis);
  struct wlr_pointer_axis_event *event = data;
  wlr_idle_notifier_v1_notify_activity(ctx->idle, ctx->seat);
  wlr_seat_pointer_notify_axis(ctx->seat, event->time_msec, event->orientation,
                               event->delta, event->delta_discrete,
                               event->source, event->relative_direction);
}

void handle_cursor_frame(struct wl_listener *listener, void *data) {
  struct mitos_server *ctx = wl_container_of(listener, ctx, cursor_frame);
  (void)data;
  wlr_seat_pointer_notify_frame(ctx->seat);
}

static void handle_pointer_destroy(struct wl_listener *listener, void *data) {
  struct mitos_pointer *entry = wl_container_of(listener, entry, destroy);
  (void)data;
  wl_list_remove(&entry->destroy.link);
  wl_list_remove(&entry->link);
  update_seat_capabilities(entry->ctx);
  free(entry);
}

static void handle_keyboard_key(struct wl_listener *listener, void *data) {
  struct mitos_keyboard *entry = wl_container_of(listener, entry, key);
  struct wlr_keyboard_key_event *event = data;
  wlr_idle_notifier_v1_notify_activity(entry->ctx->idle, entry->ctx->seat);

  /* Swallow the release of a key that triggered a binding. */
  for (size_t i = 0; i < entry->num_consumed; i++) {
    if (entry->consumed_keycodes[i] != event->keycode)
      continue;

    if (event->state == WL_KEYBOARD_KEY_STATE_RELEASED) {
      entry->num_consumed--;
      entry->consumed_keycodes[i] =
          entry->consumed_keycodes[entry->num_consumed];
    }
    return;
  }

  if (event->state == WL_KEYBOARD_KEY_STATE_PRESSED) {
    xkb_keycode_t code = event->keycode + 8; /* evdev to xkb */
    xkb_keysym_t sym =
        xkb_state_key_get_one_sym(entry->keyboard->xkb_state, code);

    /* Ctrl+Alt+Fn. Handled first, so no binding can lock the user in. */
    if (sym >= XKB_KEY_XF86Switch_VT_1 && sym <= XKB_KEY_XF86Switch_VT_12) {
      if (entry->ctx->session != NULL &&
          entry->num_consumed < WLR_KEYBOARD_KEYS_CAP) {
        entry->consumed_keycodes[entry->num_consumed++] = event->keycode;
        wlr_session_change_vt(entry->ctx->session,
                              sym - XKB_KEY_XF86Switch_VT_1 + 1);
        return;
      }
    }

    /* Shift+1 gives "exclam" and Shift+period "greater": a binding may
     * also name the unshifted symbol, as in Super+Shift+1. */
    uint32_t mods = held_modifiers(entry->keyboard);
    struct xkb_state *state = entry->keyboard->xkb_state;
    xkb_layout_index_t layout = xkb_state_key_get_layout(state, code);
    const xkb_keysym_t *base;
    struct mitos_binding *binding = find_binding(entry->ctx, mods, sym);
    if (binding == NULL && layout != XKB_LAYOUT_INVALID &&
        xkb_keymap_key_get_syms_by_level(xkb_state_get_keymap(state), code,
                                         layout, 0, &base) == 1)
      binding = find_binding(entry->ctx, mods, base[0]);

    if (binding != NULL && !entry->ctx->locked &&
        entry->num_consumed < WLR_KEYBOARD_KEYS_CAP) {
      entry->consumed_keycodes[entry->num_consumed++] = event->keycode;
      run_binding(entry->ctx, binding);
      return;
    }
  }

  wlr_seat_set_keyboard(entry->ctx->seat, entry->keyboard);
  wlr_seat_keyboard_notify_key(entry->ctx->seat, event->time_msec,
                               event->keycode, event->state);
}

static void handle_keyboard_modifiers(struct wl_listener *listener,
                                      void *data) {
  struct mitos_keyboard *entry = wl_container_of(listener, entry, modifiers);
  (void)data;
  wlr_seat_set_keyboard(entry->ctx->seat, entry->keyboard);
  wlr_seat_keyboard_notify_modifiers(entry->ctx->seat,
                                     &entry->keyboard->modifiers);
}

static void handle_keyboard_destroy(struct wl_listener *listener, void *data) {
  (void)data;
  struct mitos_keyboard *entry = wl_container_of(listener, entry, destroy);
  wl_list_remove(&entry->key.link);
  wl_list_remove(&entry->modifiers.link);
  wl_list_remove(&entry->destroy.link);
  wl_list_remove(&entry->link);
  if (wl_list_empty(&entry->ctx->keyboards)) {
    update_seat_capabilities(entry->ctx);
  } else {
    struct wlr_seat *seat = entry->ctx->seat;
    struct wlr_keyboard *active = wlr_seat_get_keyboard(seat);

    if (active == NULL || active == entry->keyboard) {
      struct mitos_keyboard *next =
          wl_container_of(entry->ctx->keyboards.next, next, link);
      wlr_seat_set_keyboard(seat, next->keyboard);
    }
  }
  free(entry);
  return;
}

/* A virtual keyboard keeps the keymap its client sent. */
static void configure_keyboard(struct mitos_server *ctx,
                               struct wlr_keyboard *keyboard) {
  if (wlr_input_device_get_virtual_keyboard(&keyboard->base) != NULL)
    return;
  wlr_keyboard_set_keymap(keyboard, ctx->keymap);
  wlr_keyboard_set_repeat_info(keyboard, ctx->repeat_rate, ctx->repeat_delay);
}

static void configure_pointer(struct mitos_server *ctx,
                              struct wlr_input_device *device) {
  if (!wlr_input_device_is_libinput(device))
    return;
  struct libinput_device *dev = wlr_libinput_get_device_handle(device);

  if (ctx->tap >= 0 && libinput_device_config_tap_get_finger_count(dev) > 0)
    libinput_device_config_tap_set_enabled(
        dev, ctx->tap ? LIBINPUT_CONFIG_TAP_ENABLED
                      : LIBINPUT_CONFIG_TAP_DISABLED);
  if (ctx->natural_scroll >= 0 &&
      libinput_device_config_scroll_has_natural_scroll(dev))
    libinput_device_config_scroll_set_natural_scroll_enabled(
        dev, ctx->natural_scroll);
  if (ctx->left_handed >= 0 &&
      libinput_device_config_left_handed_is_available(dev))
    libinput_device_config_left_handed_set(dev, ctx->left_handed);
  if (ctx->middle_emulation >= 0 &&
      libinput_device_config_middle_emulation_is_available(dev))
    libinput_device_config_middle_emulation_set_enabled(
        dev, ctx->middle_emulation ? LIBINPUT_CONFIG_MIDDLE_EMULATION_ENABLED
                                   : LIBINPUT_CONFIG_MIDDLE_EMULATION_DISABLED);
  if (ctx->dwt >= 0 && libinput_device_config_dwt_is_available(dev))
    libinput_device_config_dwt_set_enabled(
        dev, ctx->dwt ? LIBINPUT_CONFIG_DWT_ENABLED
                      : LIBINPUT_CONFIG_DWT_DISABLED);
  if (ctx->accel_set && libinput_device_config_accel_is_available(dev))
    libinput_device_config_accel_set_speed(dev, ctx->accel);
}

/* Apply the input settings of ctx to the present devices. */
void reconfigure_keyboards(struct mitos_server *ctx) {
  struct mitos_keyboard *kb;
  wl_list_for_each(kb, &ctx->keyboards, link)
    configure_keyboard(ctx, kb->keyboard);
}

void reconfigure_pointers(struct mitos_server *ctx) {
  struct mitos_pointer *pointer;
  wl_list_for_each(pointer, &ctx->pointers, link)
    configure_pointer(ctx, pointer->device);
}

static void add_input(struct mitos_server *ctx,
                      struct wlr_input_device *device) {
  if (device->type == WLR_INPUT_DEVICE_KEYBOARD) {
    struct wlr_keyboard *keyboard = wlr_keyboard_from_input_device(device);
    configure_keyboard(ctx, keyboard);
    struct mitos_keyboard *entry = calloc(1, sizeof *entry);
    if (entry == NULL) {
      fprintf(stderr, "mitos: failed to allocate keyboard\n");
      return;
    }
    entry->keyboard = keyboard;
    entry->ctx = ctx;

    wl_list_insert(&ctx->keyboards, &entry->link);

    entry->key.notify = handle_keyboard_key;
    wl_signal_add(&keyboard->events.key, &entry->key);

    entry->modifiers.notify = handle_keyboard_modifiers;
    wl_signal_add(&keyboard->events.modifiers, &entry->modifiers);

    entry->destroy.notify = handle_keyboard_destroy;
    wl_signal_add(&device->events.destroy, &entry->destroy);

    /* The others become the seat's keyboard when they send a key. */
    bool first_keyboard = wlr_seat_get_keyboard(ctx->seat) == NULL;
    if (first_keyboard)
      wlr_seat_set_keyboard(ctx->seat, keyboard);
    update_seat_capabilities(ctx);
    /* Until now the focused window had no keyboard to receive. */
    if (first_keyboard)
      restore_keyboard_focus(ctx);
    fprintf(stderr, "mitos: keyboard detected\n");
  } else if (device->type == WLR_INPUT_DEVICE_POINTER) {
    struct mitos_pointer *entry = calloc(1, sizeof *entry);
    if (entry == NULL) {
      fprintf(stderr, "mitos: failed to allocate pointer\n");
      return;
    }
    entry->ctx = ctx;
    entry->device = device;
    entry->destroy.notify = handle_pointer_destroy;
    wl_signal_add(&device->events.destroy, &entry->destroy);
    wl_list_insert(&ctx->pointers, &entry->link);
    configure_pointer(ctx, device);
    wlr_cursor_attach_input_device(ctx->cursor, device);
    update_seat_capabilities(ctx);
    fprintf(stderr, "mitos: pointer detected\n");
  }
}

void handle_new_input(struct wl_listener *listener, void *data) {
  struct mitos_server *ctx = wl_container_of(listener, ctx, new_input);
  add_input(ctx, data);
}

/* Input from clients: wtype, wlrctl, wayvnc, on-screen keyboards. */
void handle_new_virtual_keyboard(struct wl_listener *listener, void *data) {
  struct mitos_server *ctx =
      wl_container_of(listener, ctx, new_virtual_keyboard);
  struct wlr_virtual_keyboard_v1 *keyboard = data;
  add_input(ctx, &keyboard->keyboard.base);
}

/* The suggested output is ignored: wlr_cursor would keep pointing to it after
 * it is gone. Absolute motion spans the whole layout. */
void handle_new_virtual_pointer(struct wl_listener *listener, void *data) {
  struct mitos_server *ctx =
      wl_container_of(listener, ctx, new_virtual_pointer);
  struct wlr_virtual_pointer_v1_new_pointer_event *event = data;
  add_input(ctx, &event->new_pointer->pointer.base);
}

/* Empty fields fall back to the XKB_DEFAULT_* variables. */
struct xkb_keymap *compile_keymap(const char *layout,
                                  const char *variant,
                                  const char *options) {
  struct xkb_context *xkb = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
  if (xkb == NULL)
    return NULL;
  struct xkb_rule_names names = {
      .layout = layout, .variant = variant, .options = options};
  struct xkb_keymap *keymap =
      xkb_keymap_new_from_names(xkb, &names, XKB_KEYMAP_COMPILE_NO_FLAGS);
  xkb_context_unref(xkb);
  return keymap;
}
