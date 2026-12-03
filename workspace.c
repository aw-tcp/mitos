#include "mitos.h"

/* Bars see the tags of each output as workspaces (ext-workspace-v1, as in
 * waybar's ext/workspaces): one group per output, one workspace per tag. A
 * bar may show a tag, alone, or stop showing one of several. */

void add_workspaces(struct mitos_output *output) {
  struct mitos_server *ctx = output->ctx;
  output->workspace_group =
      wlr_ext_workspace_group_handle_v1_create(ctx->workspaces, 0);
  if (output->workspace_group == NULL)
    return;
  wlr_ext_workspace_group_handle_v1_output_enter(output->workspace_group,
                                                 output->wlr_output);

  const uint32_t caps =
      EXT_WORKSPACE_HANDLE_V1_WORKSPACE_CAPABILITIES_ACTIVATE |
      EXT_WORKSPACE_HANDLE_V1_WORKSPACE_CAPABILITIES_DEACTIVATE;
  for (uint32_t i = 0; i < TAG_COUNT; i++) {
    char id[96], name[4];
    snprintf(id, sizeof id, "%s/%u", output->wlr_output->name, i + 1);
    snprintf(name, sizeof name, "%u", i + 1);
    struct wlr_ext_workspace_handle_v1 *workspace =
        wlr_ext_workspace_handle_v1_create(ctx->workspaces, id, caps);
    if (workspace == NULL)
      continue;
    workspace->data = output;
    wlr_ext_workspace_handle_v1_set_name(workspace, name);
    wlr_ext_workspace_handle_v1_set_coordinates(workspace, &i, 1);
    wlr_ext_workspace_handle_v1_set_group(workspace, output->workspace_group);
    output->workspaces[i] = workspace;
  }
}

/* Before the output goes. Both destroy calls accept NULL. */
void remove_workspaces(struct mitos_output *output) {
  for (int i = 0; i < TAG_COUNT; i++) {
    wlr_ext_workspace_handle_v1_destroy(output->workspaces[i]);
    output->workspaces[i] = NULL;
  }
  wlr_ext_workspace_group_handle_v1_destroy(output->workspace_group);
  output->workspace_group = NULL;
}

/* wlroots tells the bars only what changed, so this may run often. */
void sync_workspaces(struct mitos_server *ctx) {
  struct mitos_output *output;
  wl_list_for_each(output, &ctx->outputs, link) {
    for (int i = 0; i < TAG_COUNT; i++) {
      if (output->workspaces[i] != NULL)
        wlr_ext_workspace_handle_v1_set_active(
            output->workspaces[i],
            (output->visible_tags & (UINT32_C(1) << i)) != 0);
    }
  }
}

static uint32_t workspace_tag(struct mitos_output *output,
                              struct wlr_ext_workspace_handle_v1 *workspace) {
  for (int i = 0; i < TAG_COUNT; i++) {
    if (output->workspaces[i] == workspace)
      return UINT32_C(1) << i;
  }
  return 0;
}

/* The requests of a bar arrive together, when it commits. A workspace
 * destroyed meanwhile is NULL. */
void handle_workspace_commit(struct wl_listener *listener, void *data) {
  (void)listener;
  struct wlr_ext_workspace_v1_commit_event *event = data;
  struct wlr_ext_workspace_v1_request *request;
  wl_list_for_each(request, event->requests, link) {
    struct wlr_ext_workspace_handle_v1 *workspace = NULL;
    if (request->type == WLR_EXT_WORKSPACE_V1_REQUEST_ACTIVATE)
      workspace = request->activate.workspace;
    else if (request->type == WLR_EXT_WORKSPACE_V1_REQUEST_DEACTIVATE)
      workspace = request->deactivate.workspace;
    if (workspace == NULL || workspace->data == NULL)
      continue;

    struct mitos_output *output = workspace->data;
    uint32_t tag = workspace_tag(output, workspace);
    if (tag == 0)
      continue;
    if (request->type == WLR_EXT_WORKSPACE_V1_REQUEST_ACTIVATE)
      view_tag(output, tag);
    else if ((output->visible_tags & ~tag) != 0)
      view_tag(output, output->visible_tags & ~tag);
  }
}
