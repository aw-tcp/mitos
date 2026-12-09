#include "mitos.h"

static void handle_output_frame(struct wl_listener *listener, void *data) {
  (void)data;
  struct mitos_output *entry = wl_container_of(listener, entry, frame);
  /* The scene only renders and commits when something changed. */
  wlr_scene_output_commit(entry->scene_output, NULL);

  struct timespec now;
  clock_gettime(CLOCK_MONOTONIC, &now);
  wlr_scene_output_send_frame_done(entry->scene_output, &now);
}

/* The nested backend asks for this when its window is resized. */
static void handle_output_request_state(struct wl_listener *listener,
                                        void *data) {
  struct mitos_output *entry = wl_container_of(listener, entry, request_state);
  const struct wlr_output_event_request_state *event = data;
  wlr_output_commit_state(entry->wlr_output, event->state);
}

static void handle_output_destroy(struct wl_listener *listener, void *data) {
  (void)data;
  struct mitos_output *entry = wl_container_of(listener, entry, destroy);
  struct mitos_server *ctx = entry->ctx;

  wl_list_remove(&entry->destroy.link);
  wl_list_remove(&entry->link);
  wl_list_remove(&entry->frame.link);
  wl_list_remove(&entry->request_state.link);
  remove_workspaces(entry);
  wlr_scene_node_destroy(&entry->background->node);
  entry->wlr_output->data = NULL;

  /* Layer surfaces are bound to one output and cannot outlive it. */
  struct mitos_layer *layer, *next_layer;
  wl_list_for_each_safe(layer, next_layer, &ctx->layers, link) {
    if (layer->layer->output == entry->wlr_output)
      wlr_layer_surface_v1_destroy(layer->layer);
  }

  struct mitos_output *other = NULL;
  if (!wl_list_empty(&ctx->outputs))
    other = wl_container_of(ctx->outputs.next, other, link);
  bool was_selected = ctx->selected_output == entry;
  struct mitos_toplevel *focused = NULL;
  if (was_selected) {
    focused = entry->selected;
    ctx->selected_output = other;
  }

  struct mitos_toplevel *window;
  wl_list_for_each(window, &ctx->mapped_toplevels, link) {
    if (window->output == entry)
      window_set_output(window, other);
  }
  if (other != NULL) {
    /* The focused window keeps the focus on its new output, unless a
     * fullscreen window there hides it (see arrange_toplevels). */
    if (focused != NULL)
      other->selected = focused;
    arrange_toplevels(other);
    /* Its selected window was not focused until now: it gets activated and
     * takes the keyboard. */
    if (was_selected)
      focus_output(other);
  } else if (focused != NULL) {
    /* Without outputs no window has the focus. */
    window_activate(focused, false);
    window_update_borders(focused);
    if (!exclusive_layer_has_focus(ctx))
      clear_keyboard_focus(ctx);
  }
  state_changed(ctx);

  free(entry);
}

void handle_new_output(struct wl_listener *listener, void *data) {
  struct wlr_output *output = data;
  struct mitos_server *ctx = wl_container_of(listener, ctx, new_output);
  if (!wlr_output_init_render(output, ctx->allocator, ctx->renderer)) {
    fprintf(stderr, "mitos: failed to initialize rendering for output %s\n",
            output->name);
    return;
  }

  struct mitos_output *entry = calloc(1, sizeof *entry);
  if (entry == NULL) {
    fprintf(stderr, "mitos: failed to allocate output\n");
    return;
  }

  struct wlr_output_state state;
  wlr_output_state_init(&state);
  wlr_output_state_set_enabled(&state, true);

  struct wlr_output_mode *mode = wlr_output_preferred_mode(output);
  if (mode != NULL) {
    wlr_output_state_set_mode(&state, mode);
  }

  bool committed = wlr_output_commit_state(output, &state);
  wlr_output_state_finish(&state);
  if (!committed) {
    fprintf(stderr, "mitos: failed to configure output %s\n", output->name);
    free(entry);
    return;
  }

  entry->visible_tags = 1u;
  entry->id = ctx->next_output_id++;
  entry->wlr_output = output;
  output->data = entry;
  entry->ctx = ctx;
  entry->frame.notify = handle_output_frame;
  wl_signal_add(&output->events.frame, &entry->frame);
  entry->request_state.notify = handle_output_request_state;
  wl_signal_add(&output->events.request_state, &entry->request_state);
  entry->destroy.notify = handle_output_destroy;
  wl_signal_add(&output->events.destroy, &entry->destroy);
  wl_list_insert(&ctx->outputs, &entry->link);
  add_workspaces(entry);

  const float graphite[4] = {0.12f, 0.12f, 0.12f, 1.0f};
  entry->background =
      wlr_scene_rect_create(ctx->trees[TREE_BACKGROUND], 0, 0, graphite);
  wlr_scene_node_lower_to_bottom(&entry->background->node);
  entry->scene_output = wlr_scene_output_create(ctx->scene, output);
  struct wlr_output_layout_output *placed =
      wlr_output_layout_add_auto(ctx->layout, output);
  if (placed == NULL)
    fprintf(stderr, "mitos: failed to add output %s to layout\n", output->name);
  else
    wlr_scene_output_layout_add_output(ctx->scene_layout, placed,
                                       entry->scene_output);

  if (ctx->selected_output == NULL)
    ctx->selected_output = entry;

  /* Adopt windows left without an output when the last one went away. */
  arrange_layers(entry);
  struct mitos_toplevel *window;
  wl_list_for_each(window, &ctx->mapped_toplevels, link) {
    if (window->output == NULL)
      window_set_output(window, entry);
  }
  arrange_toplevels(entry);

  fprintf(stderr, "mitos: new output: %s\n", output->name);
  return;
}

/* Outputs moved or changed size: everything on them is placed again. */
void handle_layout_change(struct wl_listener *listener, void *data) {
  (void)data;
  struct mitos_server *ctx = wl_container_of(listener, ctx, layout_change);
  struct mitos_output *output;
  wl_list_for_each(output, &ctx->outputs, link)
    arrange_layers(output);
  if (ctx->locked)
    place_lock(ctx);
  state_changed(ctx);
}
