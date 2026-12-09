#ifndef MITOS_H
#define MITOS_H

#define FUSE_USE_VERSION 312 /* must precede <fuse_lowlevel.h> */

#include <errno.h>
#include <fcntl.h>
#include <fuse_lowlevel.h>
#include <libinput.h>
#include <limits.h>
#include <math.h>
#include <linux/input-event-codes.h>
#include <signal.h>
#include <spawn.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include <wayland-server-core.h>
#include <wayland-util.h>
#include <wlr/backend.h>
#include <wlr/backend/libinput.h>
#include <wlr/backend/session.h>
#include <wlr/render/allocator.h>
#include <wlr/render/pass.h>
#include <wlr/render/wlr_renderer.h>
#include <wlr/types/wlr_compositor.h>
#include <wlr/types/wlr_cursor.h>
#include <wlr/types/wlr_cursor_shape_v1.h>
#include <wlr/types/wlr_data_control_v1.h>
#include <wlr/types/wlr_data_device.h>
#include <wlr/types/wlr_export_dmabuf_v1.h>
#include <wlr/types/wlr_ext_workspace_v1.h>
#include <wlr/types/wlr_ext_data_control_v1.h>
#include <wlr/types/wlr_fractional_scale_v1.h>
#include <wlr/types/wlr_gamma_control_v1.h>
#include <wlr/types/wlr_idle_inhibit_v1.h>
#include <wlr/types/wlr_idle_notify_v1.h>
#include <wlr/types/wlr_input_device.h>
#include <wlr/types/wlr_keyboard.h>
#include <wlr/types/wlr_layer_shell_v1.h>
#include <wlr/types/wlr_output_layout.h>
#include <wlr/types/wlr_pointer.h>
#include <wlr/types/wlr_pointer_constraints_v1.h>
#include <wlr/types/wlr_presentation_time.h>
#include <wlr/types/wlr_primary_selection.h>
#include <wlr/types/wlr_primary_selection_v1.h>
#include <wlr/types/wlr_relative_pointer_v1.h>
#include <wlr/types/wlr_scene.h>
#include <wlr/types/wlr_screencopy_v1.h>
#include <wlr/types/wlr_seat.h>
#include <wlr/types/wlr_session_lock_v1.h>
#include <wlr/types/wlr_single_pixel_buffer_v1.h>
#include <wlr/types/wlr_subcompositor.h>
#include <wlr/types/wlr_viewporter.h>
#include <wlr/types/wlr_virtual_keyboard_v1.h>
#include <wlr/types/wlr_virtual_pointer_v1.h>
#include <wlr/types/wlr_xcursor_manager.h>
#include <wlr/types/wlr_xdg_activation_v1.h>
#include <wlr/types/wlr_xdg_decoration_v1.h>
#include <wlr/types/wlr_xdg_foreign_registry.h>
#include <wlr/types/wlr_xdg_foreign_v1.h>
#include <wlr/types/wlr_xdg_foreign_v2.h>
#include <wlr/types/wlr_xdg_output_v1.h>
#include <wlr/types/wlr_xdg_shell.h>
#include <wlr/util/box.h>
#include <wlr/util/region.h>
#include <wlr/xcursor.h>
#ifdef XWAYLAND
#include <wlr/xwayland.h>
#endif
#include <xkbcommon/xkbcommon.h>

#include "pointer-warp-v1-protocol.h"

/* Tags 1 to 9, as in dwm: bit i of a mask is tag i + 1. */
enum { TAG_COUNT = 9 };

/* Scene trees, bottom to top. */
enum {
  TREE_BACKGROUND,
  TREE_BOTTOM,
  TREE_TILE,
  TREE_FLOAT,
  TREE_TOP,
  TREE_FULLSCREEN,
  TREE_UNMANAGED, /* X11 menus and tooltips */
  TREE_OVERLAY,
  TREE_DRAG,
  TREE_LOCK,
  TREE_COUNT,
};

enum cursor_mode {
  CURSOR_PASSTHROUGH,
  CURSOR_MOVE,
  CURSOR_RESIZE,
};

struct mitos_border {
  int width;
  struct wlr_render_color focused;
  struct wlr_render_color unfocused;
};

struct mitos_server {
  struct wlr_session *session; /* NULL when nested */
  struct wlr_allocator *allocator;
  struct wlr_renderer *renderer;
  struct wlr_seat *seat;
  struct wlr_cursor *cursor;
  struct wlr_xcursor_manager *cursor_mgr;
  struct wlr_output_layout *layout;
  struct wlr_scene *scene;
  struct wlr_scene_output_layout *scene_layout;
  struct wlr_scene_tree *trees[TREE_COUNT];
  struct wlr_idle_notifier_v1 *idle;
  size_t inhibitors;
#ifdef XWAYLAND
  struct wlr_xwayland *xwayland;
#endif
  struct wlr_relative_pointer_manager_v1 *relative_pointer;
  struct wlr_pointer_constraints_v1 *constraints;
  struct wlr_pointer_constraint_v1 *constraint; /* the active one, or NULL */
  uint32_t pointer_enter_serial; /* of the last wl_pointer.enter */
  /* Layout position of the surface with the pointer when it was last under
   * the cursor; a drag that leaves it keeps getting coordinates from here. */
  double surface_x, surface_y;
  struct wl_event_source *pointer_refresh; /* pending, see refresh_pointer */

  /* Session lock. locked stays true if the locker dies without unlocking,
   * until another locker unlocks. */
  bool locked;
  struct wlr_session_lock_v1 *lock; /* the current locker, or NULL */
  struct wlr_scene_rect *lock_blank; /* covers every output while locked */

  struct wl_list outputs;
  struct wl_list mapped_toplevels; /* newest first */
  struct wl_list layers;
  struct wl_list keyboards; /* struct mitos_keyboard, input.c */
  struct wl_list pointers;  /* struct mitos_pointer, input.c */

  /* An interactive move or resize, and where it started. */
  enum cursor_mode cursor_mode;
  struct mitos_toplevel *grab;
  double grab_x, grab_y;
  struct wlr_box grab_frame;
  /* NULL only while outputs is empty; never a destroyed output. Its
   * selected window is the focused one, see layout.c. */
  struct mitos_output *selected_output;
  uint64_t selections; /* select_window calls so far, see selected_at */

  struct wl_list bindings;
  struct wl_list scratchpads; /* struct mitos_scratchpad, scratchpad.c */
  bool focus_follows_mouse;
  uint32_t mouse_mods; /* held with a button to move or resize; 0: off */
  int inner_gap;
  int outer_gap;
  struct mitos_border inner_border;
  struct mitos_border outer_border;

  /* Input settings, applied to present and future devices. A pointer
   * setting of -1 keeps the libinput default. */
  struct xkb_keymap *keymap;
  char xkb_layout[64], xkb_variant[64], xkb_options[256];
  int repeat_rate, repeat_delay;
  int tap, natural_scroll, left_handed, middle_emulation, dwt;
  double accel;
  bool accel_set;

  struct fuse_session *control; /* NULL when not mounted */
  struct wl_event_source *control_source;
  struct fuse_buf control_buf;
  char control_dir[PATH_MAX];
  uint32_t next_output_id;
  uint32_t next_window_id;
  pid_t init_pid; /* the init program while it runs, else 0 */
  struct wl_list event_readers; /* struct event_reader */
  /* What the event readers last learned, see control_sync. */
  struct wl_list control_seen; /* struct control_seen */
  uint64_t control_root[3];    /* ctl, window, output */
  struct wl_event_source *state_idle; /* pending, see state_changed */
  struct wlr_ext_workspace_manager_v1 *workspaces; /* workspace.c */

  struct wl_listener new_output;
  struct wl_listener new_input;
  struct wl_listener new_virtual_keyboard;
  struct wl_listener new_virtual_pointer;
  struct wl_listener new_toplevel;
  struct wl_listener new_popup;
  struct wl_listener new_layer_surface;
  struct wl_listener request_set_selection;
  struct wl_listener request_set_primary_selection;
  struct wl_listener request_set_cursor;
  struct wl_listener request_set_shape;
  struct wl_listener request_start_drag;
  struct wl_listener start_drag;
  struct wl_listener new_decoration;
  struct wl_listener new_lock;
  struct wl_listener lock_new_surface;
  struct wl_listener lock_unlock;
  struct wl_listener lock_destroy;
  struct wl_listener new_inhibitor;
#ifdef XWAYLAND
  struct wl_listener new_x11_surface;
#endif
  struct wl_listener request_activate;
  struct wl_listener new_constraint;
  struct wl_listener constraint_destroy;
  struct wl_listener keyboard_focus_change;
  struct wl_listener pointer_focus_change;
  struct wl_listener cursor_motion;
  struct wl_listener cursor_motion_absolute;
  struct wl_listener cursor_button;
  struct wl_listener cursor_axis;
  struct wl_listener cursor_frame;
  struct wl_listener layout_change;
  struct wl_listener workspace_commit;
};

/* Longest command line, with its newline. */
enum { COMMAND_MAX = 512 };

struct mitos_binding {
  struct wl_list link;
  uint32_t mods;
  xkb_keysym_t keysym;
  char *command; /* any ctl command, see command.c */
};

struct mitos_output {
  struct mitos_server *ctx;
  struct wl_list link;
  struct wlr_output *wlr_output;
  uint32_t id;
  uint32_t visible_tags; /* never 0 */
  int scroll_x; /* left edge of the view in the strip, see layout.c */
  /* Shown on this output; NULL only while it shows no window. */
  struct mitos_toplevel *selected;
  struct wlr_scene_output *scene_output;
  struct wlr_scene_rect *background;
  struct wlr_box usable; /* layout coordinates, minus exclusive zones */
  /* Its tags as bars see them, see workspace.c; NULL if not made. */
  struct wlr_ext_workspace_group_handle_v1 *workspace_group;
  struct wlr_ext_workspace_handle_v1 *workspaces[TAG_COUNT];
  struct wl_listener frame;
  struct wl_listener request_state;
  struct wl_listener destroy;
};

struct mitos_toplevel {
  struct mitos_server *ctx;
  struct wlr_xdg_toplevel *xdg_toplevel; /* NULL for an X11 window */
#ifdef XWAYLAND
  struct wlr_xwayland_surface *xsurface; /* NULL for an xdg-shell window */
  bool unmanaged; /* X11 override-redirect: never tiled or focused */
#endif
  uint32_t id;
  struct wl_list link;
  /* Output the window belongs to; NULL while unmapped or without outputs. */
  struct mitos_output *output;
  uint32_t tags; /* 0: hidden, a scratchpad out of sight */
  /* selections when it was last selected; 0: never. Its output selects it
   * again when it comes back into view, see arrange_toplevels. */
  uint64_t selected_at;
  bool fullscreen;
  bool floating; /* keeps its own frame instead of being tiled */
  bool maximized; /* its column is as wide as the output */
  struct mitos_scratchpad *scratchpad; /* NULL for other windows */
  double column_width; /* scroll: share of the output width, 0.1 to 1 */
  struct wlr_box float_box; /* a floating window's box before fullscreen */
  /* Layout coordinates. frame includes the borders, box is inside them. */
  struct wlr_box frame;
  struct wlr_box box;
  struct wlr_scene_tree *tree; /* at frame; node.data is this window */
  struct wlr_scene_tree *surface_tree; /* clipped to box */
  struct wlr_box clip;                 /* last clip set on surface_tree */
  struct wlr_box bounds; /* the window is cut to this; empty: not cut */
  struct wlr_scene_tree *popup_tree;   /* xdg popups; not clipped */
  struct wlr_scene_rect *border[8];    /* outer ring, then inner ring */
  struct wl_listener map;
  struct wl_listener unmap;
  struct wl_listener commit;
  struct wl_listener set_title;
  struct wl_listener set_app_id; /* set_class for X11 */
  struct wl_listener request_move;
  struct wl_listener request_resize;
  struct wl_listener request_fullscreen;
  struct wl_listener request_maximize;
  struct wl_listener destroy;
#ifdef XWAYLAND
  struct wl_listener associate;
  struct wl_listener dissociate;
  struct wl_listener request_configure;
  struct wl_listener request_activate;
  struct wl_listener set_geometry;
#endif
  struct wlr_xdg_toplevel_decoration_v1 *decoration; /* may be NULL */
};

struct mitos_layer {
  struct mitos_server *ctx;
  struct wlr_layer_surface_v1 *layer;
  struct wlr_scene_layer_surface_v1 *scene;
  struct wl_list link;
  struct wl_listener map;
  struct wl_listener unmap;
  struct wl_listener commit;
  struct wl_listener new_popup;
  struct wl_listener destroy;
};

/* main.c */
pid_t spawn_command(char *const argv[]);
void state_changed(struct mitos_server *ctx);

/* output.c */
void handle_new_output(struct wl_listener *listener, void *data);
void handle_layout_change(struct wl_listener *listener, void *data);

/* window.c */
struct wlr_surface *window_surface(struct mitos_toplevel *window);
void window_activate(struct mitos_toplevel *window, bool activated);
void window_resize(struct mitos_toplevel *window, int width, int height);
void window_close(struct mitos_toplevel *window);
const char *window_title(struct mitos_toplevel *window);
const char *window_app_id(struct mitos_toplevel *window);
void window_update_borders(struct mitos_toplevel *window);
int border_inset(struct mitos_server *ctx);
void float_fit(struct mitos_toplevel *window);
void float_center(struct mitos_toplevel *window);
void window_set_fullscreen(struct mitos_toplevel *window, bool fullscreen);
bool window_is_child_of(struct mitos_toplevel *window,
                        struct mitos_toplevel *parent);
void window_position(struct mitos_toplevel *window);
void focus_toplevel(struct mitos_toplevel *window);
void handle_new_toplevel(struct wl_listener *listener, void *data);
void handle_new_decoration(struct wl_listener *listener, void *data);
#ifdef XWAYLAND
void handle_new_x11_surface(struct wl_listener *listener, void *data);
#endif
void handle_new_popup(struct wl_listener *listener, void *data);
void handle_request_activate(struct wl_listener *listener, void *data);

/* layout.c */
struct mitos_toplevel *fullscreen_window(struct mitos_output *output);
bool above_fullscreen(struct mitos_toplevel *window,
                      struct mitos_toplevel *full);
struct mitos_toplevel *focused_window(struct mitos_server *ctx);
void select_window(struct mitos_output *output, struct mitos_toplevel *window,
                   bool focus);
bool focus_window(struct mitos_toplevel *window);
void focus_next(struct mitos_output *output, bool forward);
void arrange_toplevels(struct mitos_output *output);
void insert_window(struct mitos_toplevel *window);
void move_window(struct mitos_toplevel *window, bool forward);
void set_column_width(struct mitos_toplevel *window, double width);
void view_tag(struct mitos_output *output, uint32_t mask);
void move_to_tag(struct mitos_toplevel *window, uint32_t mask);
void set_fullscreen(struct mitos_toplevel *window, bool fullscreen);
void toggle_fullscreen(struct mitos_toplevel *window);
void toggle_floating(struct mitos_toplevel *window);
void toggle_maximized(struct mitos_toplevel *window);
struct mitos_output *next_output(struct mitos_output *output, bool forward);
void focus_output(struct mitos_output *output);
void window_set_output(struct mitos_toplevel *window,
                       struct mitos_output *output);
void move_to_output(struct mitos_toplevel *window, struct mitos_output *target);
void hide_window(struct mitos_toplevel *window);
void show_window(struct mitos_toplevel *window, struct mitos_output *output);

/* scratchpad.c */
bool define_scratchpad(struct mitos_server *ctx, const char *name,
                       const char *app_id, const char *command);
bool toggle_scratchpad(struct mitos_server *ctx, struct mitos_output *output,
                       const char *name);
void claim_scratchpad(struct mitos_toplevel *window);
void release_scratchpad(struct mitos_toplevel *window);
void free_scratchpads(struct mitos_server *ctx);
void print_scratchpads(struct mitos_server *ctx, FILE *f);

/* layer.c */
bool exclusive_layer_has_focus(struct mitos_server *ctx);
void arrange_layers(struct mitos_output *output);
void handle_new_layer_surface(struct wl_listener *listener, void *data);

/* lock.c */
void place_lock(struct mitos_server *ctx);
void release_lock(struct mitos_server *ctx);
void handle_new_lock(struct wl_listener *listener, void *data);
void handle_new_inhibitor(struct wl_listener *listener, void *data);

/* input.c */
void focus_keyboard_surface(struct mitos_server *ctx,
                            struct wlr_surface *surface);
void clear_keyboard_focus(struct mitos_server *ctx);
void restore_keyboard_focus(struct mitos_server *ctx);
void begin_grab(struct mitos_toplevel *window, enum cursor_mode mode);
void cancel_grab(struct mitos_server *ctx);
void handle_request_set_selection(struct wl_listener *listener, void *data);
void handle_request_set_primary_selection(struct wl_listener *listener,
                                          void *data);
void handle_request_set_cursor(struct wl_listener *listener, void *data);
void handle_request_set_shape(struct wl_listener *listener, void *data);
void handle_request_start_drag(struct wl_listener *listener, void *data);
void handle_start_drag(struct wl_listener *listener, void *data);
void handle_new_constraint(struct wl_listener *listener, void *data);
void handle_constraint_destroy(struct wl_listener *listener, void *data);
void handle_keyboard_focus_change(struct wl_listener *listener, void *data);
void handle_pointer_focus_change(struct wl_listener *listener, void *data);
void bind_pointer_warp(struct wl_client *client, void *data, uint32_t version,
                       uint32_t id);
void refresh_pointer(struct mitos_server *ctx);
void window_check_pointer(struct mitos_toplevel *window);
#ifdef XWAYLAND
void set_xwayland_cursor(struct mitos_server *ctx);
#endif
bool set_cursor_theme(struct mitos_server *ctx, const char *theme, int size);
void handle_cursor_motion(struct wl_listener *listener, void *data);
void handle_cursor_motion_absolute(struct wl_listener *listener, void *data);
void handle_cursor_button(struct wl_listener *listener, void *data);
void handle_cursor_axis(struct wl_listener *listener, void *data);
void handle_cursor_frame(struct wl_listener *listener, void *data);
void reconfigure_keyboards(struct mitos_server *ctx);
void reconfigure_pointers(struct mitos_server *ctx);
void handle_new_input(struct wl_listener *listener, void *data);
void handle_new_virtual_keyboard(struct wl_listener *listener, void *data);
void handle_new_virtual_pointer(struct wl_listener *listener, void *data);
struct xkb_keymap *compile_keymap(const char *layout,
                                  const char *variant,
                                  const char *options);

/* command.c */
void free_bindings(struct wl_list *bindings);
struct mitos_binding *find_binding(struct mitos_server *ctx, uint32_t mods,
                                   xkb_keysym_t keysym);
bool run_command(struct mitos_server *ctx, struct mitos_output *output,
                 struct mitos_toplevel *window, char *line);
struct mitos_toplevel *target_window(struct mitos_server *ctx);
bool run_global_command(struct mitos_server *ctx, char *line);
void run_binding(struct mitos_server *ctx, const struct mitos_binding *binding);
void print_config(struct mitos_server *ctx, FILE *f);

/* workspace.c */
void add_workspaces(struct mitos_output *output);
void remove_workspaces(struct mitos_output *output);
void sync_workspaces(struct mitos_server *ctx);
void handle_workspace_commit(struct wl_listener *listener, void *data);

/* control.c */
void control_sync(struct mitos_server *ctx);
void control_stop(struct mitos_server *ctx);
bool control_start(struct mitos_server *ctx, struct wl_event_loop *loop,
                   const char *socket_name);

#endif
