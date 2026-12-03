#include "mitos.h"

/* A launcher or lock-like layer surface holds the keyboard exclusively. */
static bool layer_is_exclusive(struct wlr_layer_surface_v1 *layer) {
  return layer->current.layer >= ZWLR_LAYER_SHELL_V1_LAYER_TOP &&
         layer->current.keyboard_interactive ==
             ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_EXCLUSIVE;
}

bool exclusive_layer_has_focus(struct mitos_server *ctx) {
  struct wlr_surface *surface = ctx->seat->keyboard_state.focused_surface;
  if (surface == NULL)
    return false;

  struct wlr_layer_surface_v1 *layer =
      wlr_layer_surface_v1_try_from_wlr_surface(surface);
  return layer != NULL && layer_is_exclusive(layer);
}

static enum zwlr_layer_shell_v1_layer layer_of(struct mitos_layer *entry) {
  return entry->layer->current.layer;
}

static int layer_tree(enum zwlr_layer_shell_v1_layer layer) {
  switch (layer) {
  case ZWLR_LAYER_SHELL_V1_LAYER_BACKGROUND:
    return TREE_BACKGROUND;
  case ZWLR_LAYER_SHELL_V1_LAYER_BOTTOM:
    return TREE_BOTTOM;
  case ZWLR_LAYER_SHELL_V1_LAYER_TOP:
    return TREE_TOP;
  default:
    return TREE_OVERLAY;
  }
}

/* Place the layer surfaces of output and shrink its usable area by their
 * exclusive zones, top layer first; then retile if the area changed. A
 * surface may have appeared or gone under the cursor. */
void arrange_layers(struct mitos_output *output) {
  struct mitos_server *ctx = output->ctx;
  struct wlr_box full, usable;
  wlr_output_layout_get_box(ctx->layout, output->wlr_output, &full);
  usable = full;

  wlr_scene_node_set_position(&output->background->node, full.x, full.y);
  wlr_scene_rect_set_size(output->background, full.width, full.height);

  /* Surfaces with an exclusive zone first, so the others fit around them. */
  for (int exclusive = 1; exclusive >= 0; exclusive--) {
    for (int layer = ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY; layer >= 0; layer--) {
      struct mitos_layer *entry;
      wl_list_for_each(entry, &ctx->layers, link) {
        struct wlr_layer_surface_v1 *surface = entry->layer;
        if (surface->output != output->wlr_output || !surface->initialized ||
            (int)layer_of(entry) != layer ||
            (surface->current.exclusive_zone > 0) != exclusive)
          continue;
        wlr_scene_layer_surface_v1_configure(entry->scene, &full, &usable);
      }
    }
  }

  if (!wlr_box_equal(&usable, &output->usable)) {
    output->usable = usable;
    arrange_toplevels(output);
  }
  refresh_pointer(ctx);
}

static void handle_layer_commit(struct wl_listener *listener, void *data) {
  (void)data;
  struct mitos_layer *entry = wl_container_of(listener, entry, commit);
  struct wlr_layer_surface_v1 *layer = entry->layer;
  if (layer->output == NULL || layer->output->data == NULL)
    return;

  struct wlr_scene_tree *tree = entry->ctx->trees[layer_tree(layer_of(entry))];
  if (entry->scene->tree->node.parent != tree)
    wlr_scene_node_reparent(&entry->scene->tree->node, tree);
  if (layer->initial_commit || layer->current.committed != 0)
    arrange_layers(layer->output->data);
}

static void handle_layer_map(struct wl_listener *listener, void *data) {
  (void)data;
  struct mitos_layer *entry = wl_container_of(listener, entry, map);
  struct wlr_layer_surface_v1 *layer = entry->layer;

  if (layer->output != NULL && layer->output->data != NULL)
    arrange_layers(layer->output->data);
  if (layer_is_exclusive(layer))
    focus_keyboard_surface(entry->ctx, layer->surface);
}

static void handle_layer_unmap(struct wl_listener *listener, void *data) {
  (void)data;
  struct mitos_layer *entry = wl_container_of(listener, entry, unmap);
  struct mitos_server *ctx = entry->ctx;
  struct wlr_layer_surface_v1 *layer = entry->layer;

  if (layer->output != NULL && layer->output->data != NULL)
    arrange_layers(layer->output->data);

  struct wlr_surface *focused = ctx->seat->keyboard_state.focused_surface;
  if (focused != NULL && focused != layer->surface)
    return;

  struct mitos_layer *other;
  wl_list_for_each(other, &ctx->layers, link) {
    struct wlr_layer_surface_v1 *candidate = other->layer;
    if (other == entry || !candidate->surface->mapped)
      continue;

    if (layer_is_exclusive(candidate)) {
      focus_keyboard_surface(ctx, candidate->surface);
      return;
    }
  }
  restore_keyboard_focus(ctx);
}

static void handle_layer_new_popup(struct wl_listener *listener, void *data) {
  struct mitos_layer *entry = wl_container_of(listener, entry, new_popup);
  struct wlr_xdg_popup *popup = data;
  popup->base->data = wlr_scene_xdg_surface_create(entry->scene->tree,
                                                   popup->base);
}

static void handle_layer_destroy(struct wl_listener *listener, void *data) {
  (void)data;
  struct mitos_layer *entry = wl_container_of(listener, entry, destroy);
  wl_list_remove(&entry->commit.link);
  wl_list_remove(&entry->destroy.link);
  wl_list_remove(&entry->link);
  wl_list_remove(&entry->map.link);
  wl_list_remove(&entry->unmap.link);
  wl_list_remove(&entry->new_popup.link);
  free(entry);
}

void handle_new_layer_surface(struct wl_listener *listener, void *data) {
  struct mitos_server *ctx = wl_container_of(listener, ctx, new_layer_surface);
  struct wlr_layer_surface_v1 *surface = data;

  if (surface->output == NULL) {
    if (ctx->selected_output == NULL) {
      wlr_layer_surface_v1_destroy(surface);
      return;
    }
    surface->output = ctx->selected_output->wlr_output;
  }

  struct mitos_layer *entry = calloc(1, sizeof *entry);
  if (entry == NULL) {
    wl_resource_post_no_memory(surface->resource);
    return;
  }
  entry->layer = surface;
  entry->ctx = ctx;
  entry->scene = wlr_scene_layer_surface_v1_create(
      ctx->trees[layer_tree(surface->pending.layer)], surface);
  surface->data = entry->scene->tree;
  entry->new_popup.notify = handle_layer_new_popup;
  wl_signal_add(&surface->events.new_popup, &entry->new_popup);
  entry->map.notify = handle_layer_map;
  wl_signal_add(&surface->surface->events.map, &entry->map);
  entry->unmap.notify = handle_layer_unmap;
  wl_signal_add(&surface->surface->events.unmap, &entry->unmap);
  wl_list_insert(&ctx->layers, &entry->link);
  entry->commit.notify = handle_layer_commit;
  wl_signal_add(&surface->surface->events.commit, &entry->commit);
  entry->destroy.notify = handle_layer_destroy;
  wl_signal_add(&surface->events.destroy, &entry->destroy);
}
