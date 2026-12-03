#include "mitos.h"

struct mitos_inhibitor {
  struct mitos_server *ctx;
  struct wl_listener destroy;
};

static void place_lock_surface(struct mitos_server *ctx,
                               struct wlr_session_lock_surface_v1 *surface) {
  struct wlr_scene_tree *tree = surface->data;
  struct wlr_box box;
  wlr_output_layout_get_box(ctx->layout, surface->output, &box);
  wlr_scene_node_set_position(&tree->node, box.x, box.y);
  wlr_session_lock_surface_v1_configure(surface, box.width, box.height);
}

void place_lock(struct mitos_server *ctx) {
  struct wlr_box all;
  wlr_output_layout_get_box(ctx->layout, NULL, &all);
  wlr_scene_node_set_position(&ctx->lock_blank->node, all.x, all.y);
  wlr_scene_rect_set_size(ctx->lock_blank, all.width, all.height);
  if (ctx->lock != NULL) {
    struct wlr_session_lock_surface_v1 *surface;
    wl_list_for_each(surface, &ctx->lock->surfaces, link)
      place_lock_surface(ctx, surface);
  }
}

static void handle_lock_new_surface(struct wl_listener *listener, void *data) {
  struct mitos_server *ctx = wl_container_of(listener, ctx, lock_new_surface);
  struct wlr_session_lock_surface_v1 *surface = data;
  surface->data =
      wlr_scene_subsurface_tree_create(ctx->trees[TREE_LOCK], surface->surface);
  place_lock_surface(ctx, surface);

  struct wlr_surface *focused = ctx->seat->keyboard_state.focused_surface;
  if (focused == NULL ||
      wlr_session_lock_surface_v1_try_from_wlr_surface(focused) == NULL ||
      surface->output->data == ctx->selected_output)
    focus_keyboard_surface(ctx, surface->surface);
}

void release_lock(struct mitos_server *ctx) {
  wl_list_remove(&ctx->lock_new_surface.link);
  wl_list_remove(&ctx->lock_unlock.link);
  wl_list_remove(&ctx->lock_destroy.link);
  ctx->lock = NULL;
}

static void handle_lock_unlock(struct wl_listener *listener, void *data) {
  (void)data;
  struct mitos_server *ctx = wl_container_of(listener, ctx, lock_unlock);
  release_lock(ctx);
  ctx->locked = false;
  wlr_scene_node_destroy(&ctx->lock_blank->node);
  ctx->lock_blank = NULL;

  restore_keyboard_focus(ctx);
  refresh_pointer(ctx);
}

/* A locker that dies without unlocking leaves the session locked. */
static void handle_lock_destroy(struct wl_listener *listener, void *data) {
  (void)data;
  struct mitos_server *ctx = wl_container_of(listener, ctx, lock_destroy);
  release_lock(ctx);
}

void handle_new_lock(struct wl_listener *listener, void *data) {
  struct mitos_server *ctx = wl_container_of(listener, ctx, new_lock);
  struct wlr_session_lock_v1 *lock = data;
  if (ctx->lock != NULL) {
    wlr_session_lock_v1_destroy(lock);
    return;
  }

  ctx->lock = lock;
  ctx->lock_new_surface.notify = handle_lock_new_surface;
  wl_signal_add(&lock->events.new_surface, &ctx->lock_new_surface);
  ctx->lock_unlock.notify = handle_lock_unlock;
  wl_signal_add(&lock->events.unlock, &ctx->lock_unlock);
  ctx->lock_destroy.notify = handle_lock_destroy;
  wl_signal_add(&lock->events.destroy, &ctx->lock_destroy);

  if (!ctx->locked) {
    const float black[4] = {0, 0, 0, 1};
    ctx->lock_blank =
        wlr_scene_rect_create(ctx->trees[TREE_LOCK], 0, 0, black);
    wlr_scene_node_lower_to_bottom(&ctx->lock_blank->node);
    /* An open menu's grab would keep the keyboard on its client, and
     * ignore the lock surfaces; ending the grabs closes menus and drags. */
    wlr_seat_pointer_end_grab(ctx->seat);
    wlr_seat_keyboard_end_grab(ctx->seat);
    wlr_seat_keyboard_notify_clear_focus(ctx->seat);
    /* Now, not at the next motion: a click must not reach the window under
     * the cursor. */
    wlr_seat_pointer_notify_clear_focus(ctx->seat);
    ctx->locked = true;
  }
  place_lock(ctx);
  refresh_pointer(ctx);
  wlr_session_lock_v1_send_locked(lock);
}

static void handle_inhibitor_destroy(struct wl_listener *listener, void *data) {
  (void)data;
  struct mitos_inhibitor *entry = wl_container_of(listener, entry, destroy);
  struct mitos_server *ctx = entry->ctx;
  ctx->inhibitors--;
  wlr_idle_notifier_v1_set_inhibited(ctx->idle, ctx->inhibitors > 0);
  wl_list_remove(&entry->destroy.link);
  free(entry);
}

/* A video player keeps the screen awake while it plays. */
void handle_new_inhibitor(struct wl_listener *listener, void *data) {
  struct mitos_server *ctx = wl_container_of(listener, ctx, new_inhibitor);
  struct wlr_idle_inhibitor_v1 *inhibitor = data;
  struct mitos_inhibitor *entry = calloc(1, sizeof *entry);
  if (entry == NULL) {
    wl_resource_post_no_memory(inhibitor->resource);
    return;
  }
  entry->ctx = ctx;
  entry->destroy.notify = handle_inhibitor_destroy;
  wl_signal_add(&inhibitor->events.destroy, &entry->destroy);
  ctx->inhibitors++;
  wlr_idle_notifier_v1_set_inhibited(ctx->idle, true);
}
