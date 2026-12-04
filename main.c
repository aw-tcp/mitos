#include "mitos.h"

extern char **environ;

static int handle_terminate(int signal_number, void *data) {
  (void)signal_number;
  wl_display_terminate(data);
  return 0;
}

static int handle_sigchld(int signal_number, void *data) {
  (void)signal_number;
  struct mitos_server *ctx = data;

  pid_t pid;
  int status;
  do {
    pid = waitpid(-1, &status, WNOHANG);
    if (pid > 0 && pid == ctx->init_pid) {
      ctx->init_pid = 0;
      if (!WIFEXITED(status) || WEXITSTATUS(status) != 0)
        fprintf(stderr, "mitos: init failed\n");
    }
  } while (pid > 0 || (pid == -1 && errno == EINTR));

  return 0;
}

/* Returns the child's pid, or -1. */
pid_t spawn_command(char *const argv[]) {
  pid_t pid = -1;
  posix_spawnattr_t attr;
  int err = posix_spawnattr_init(&attr);
  if (err == 0) {
    /* Children inherit our blocked SIGCHLD; clear the mask. */
    sigset_t mask;
    sigemptyset(&mask);
    err = posix_spawnattr_setsigmask(&attr, &mask);
    if (err == 0)
      err = posix_spawnattr_setflags(&attr, POSIX_SPAWN_SETSIGMASK);

    posix_spawn_file_actions_t actions;
    if (err == 0)
      err = posix_spawn_file_actions_init(&actions);
    if (err == 0) {
      /* Only stdin, stdout and stderr: none of our descriptors, such as the
       * auto_unmount socket, may outlive us in a child. */
      err = posix_spawn_file_actions_addclosefrom_np(&actions, 3);
      if (err == 0)
        err = posix_spawnp(&pid, argv[0], &actions, &attr, argv, environ);
      posix_spawn_file_actions_destroy(&actions);
    }
    posix_spawnattr_destroy(&attr);
  }

  if (err != 0) {
    fprintf(stderr, "mitos: cannot start %s: %s\n", argv[0], strerror(err));
    return -1;
  }
  return pid;
}

static void handle_state_idle(void *data) {
  struct mitos_server *ctx = data;
  ctx->state_idle = NULL;
  control_sync(ctx);
  sync_workspaces(ctx);
}

/* Windows, outputs or settings changed. What is derived from them, the
 * events of the control files and the workspaces bars show, catches up
 * once, at the end of this turn of the event loop. */
void state_changed(struct mitos_server *ctx) {
  if (ctx->state_idle != NULL)
    return;
  struct wl_event_loop *loop = wl_display_get_event_loop(ctx->seat->display);
  ctx->state_idle = wl_event_loop_add_idle(loop, handle_state_idle, ctx);
}

/* Run the init program without waiting for it: it configures mitos through
 * $MITOS_DIR/ctl, so it needs the event loop running. It may be written in
 * any language; the kernel follows its #! line. The personal file wins over
 * /etc/mitos/init. */
static void start_init(struct mitos_server *ctx) {
  if (ctx->control == NULL) {
    fprintf(stderr, "mitos: no control files, init not run\n");
    return;
  }

  char path[PATH_MAX] = "/etc/mitos/init";
  const char *home = getenv("HOME");
  if (home != NULL && home[0] != '\0') {
    char personal[PATH_MAX];
    int n = snprintf(personal, sizeof personal, "%s/.config/mitos/init", home);
    if (n < 0 || (size_t)n >= sizeof personal) {
      fprintf(stderr, "mitos: init path is too long\n");
      return;
    }

    struct stat st;
    if (stat(personal, &st) == 0) {
      memcpy(path, personal, (size_t)n + 1);
    } else if (errno != ENOENT) {
      perror(personal);
      return;
    }
  }

  /* "start" tells it from a reload, which must not start programs again. */
  char *argv[] = {path, "start", NULL};
  ctx->init_pid = spawn_command(argv);
}

int main(void) {
  int status = EXIT_FAILURE;

  /* Destroyed at out if not NULL. */
  struct wl_display *display = NULL;
  struct wlr_backend *backend = NULL;
  struct wlr_session *session = NULL;
  struct wlr_renderer *renderer = NULL;
  struct wlr_allocator *allocator = NULL;
  struct wlr_cursor *cursor = NULL;
  struct wlr_output_layout *layout = NULL;
  struct wlr_scene *scene = NULL;
#ifdef XWAYLAND
  struct wlr_xwayland *xwayland = NULL;
#endif
  struct wlr_xcursor_manager *cursor_mgr = NULL;
  struct wl_event_source *sigint_source = NULL;
  /* Its handlers run until the backend is destroyed at out. */
  struct mitos_server ctx = {0};

  /* Block SIGCHLD before any child exists; the event loop reads it later. */
  sigset_t mask;
  sigemptyset(&mask);
  sigaddset(&mask, SIGCHLD);
  if (sigprocmask(SIG_BLOCK, &mask, NULL) == -1) {
    perror("mitos: failed to block SIGCHLD");
    return EXIT_FAILURE;
  }

  display = wl_display_create();
  if (display == NULL) {
    fprintf(stderr, "mitos: failed to create Wayland display\n");
    goto out;
  }
  struct wl_event_loop *loop = wl_display_get_event_loop(display);

  backend = wlr_backend_autocreate(loop, &session);
  if (backend == NULL) {
    fprintf(stderr, "mitos: failed to create backend\n");
    goto out;
  }

  renderer = wlr_renderer_autocreate(backend);
  if (renderer == NULL) {
    fprintf(stderr, "mitos: failed to create renderer\n");
    goto out;
  }
  if (!wlr_renderer_init_wl_display(renderer, display)) {
    fprintf(stderr, "mitos: failed to initialize buffer protocols\n");
    goto out;
  }

  allocator = wlr_allocator_autocreate(backend, renderer);
  if (allocator == NULL) {
    fprintf(stderr, "mitos: failed to allocate\n");
    goto out;
  }

  struct wlr_xdg_shell *xdg_shell = wlr_xdg_shell_create(display, 6);
  if (xdg_shell == NULL) {
    fprintf(stderr, "mitos: failed to create xdg shell\n");
    goto out;
  }

  struct wlr_layer_shell_v1 *layer_shell =
      wlr_layer_shell_v1_create(display, 3);
  if (layer_shell == NULL) {
    fprintf(stderr, "mitos: failed to create layer shell\n");
    goto out;
  }

  struct wlr_compositor *compositor =
      wlr_compositor_create(display, 6, renderer);
  if (compositor == NULL) {
    fprintf(stderr, "mitos: failed to create compositor\n");
    goto out;
  }

  if (wlr_subcompositor_create(display) == NULL) {
    fprintf(stderr, "mitos: failed to create subcompositor\n");
    goto out;
  }

  struct wlr_xdg_activation_v1 *activation =
      wlr_xdg_activation_v1_create(display);
  if (activation == NULL) {
    fprintf(stderr, "mitos: failed to create xdg activation manager\n");
    goto out;
  }

  /* A portal's file chooser becomes a dialog of the window that opened it,
   * although another client draws it. */
  struct wlr_xdg_foreign_registry *foreign =
      wlr_xdg_foreign_registry_create(display);
  if (foreign == NULL || wlr_xdg_foreign_v1_create(display, foreign) == NULL ||
      wlr_xdg_foreign_v2_create(display, foreign) == NULL) {
    fprintf(stderr, "mitos: failed to create xdg foreign managers\n");
    goto out;
  }

  if (wlr_primary_selection_v1_device_manager_create(display) == NULL) {
    fprintf(stderr, "mitos: failed to create primary selection manager\n");
    goto out;
  }

  struct wlr_cursor_shape_manager_v1 *cursor_shape =
      wlr_cursor_shape_manager_v1_create(display, 1);
  if (cursor_shape == NULL) {
    fprintf(stderr, "mitos: failed to create cursor shape manager\n");
    goto out;
  }

  struct wlr_xdg_decoration_manager_v1 *decorations =
      wlr_xdg_decoration_manager_v1_create(display);
  if (decorations == NULL) {
    fprintf(stderr, "mitos: failed to create decoration manager\n");
    goto out;
  }

  struct wlr_session_lock_manager_v1 *locks =
      wlr_session_lock_manager_v1_create(display);
  struct wlr_idle_notifier_v1 *idle = wlr_idle_notifier_v1_create(display);
  struct wlr_idle_inhibit_manager_v1 *inhibits =
      wlr_idle_inhibit_v1_create(display);
  if (locks == NULL || idle == NULL || inhibits == NULL) {
    fprintf(stderr, "mitos: failed to create lock and idle managers\n");
    goto out;
  }

  if (wlr_data_device_manager_create(display) == NULL) {
    fprintf(stderr, "mitos: failed to create data device manager\n");
    goto out;
  }

  struct wlr_seat *seat = wlr_seat_create(display, "seat0");
  if (seat == NULL) {
    fprintf(stderr, "mitos: failed to create seat\n");
    goto out;
  }

  struct wlr_relative_pointer_manager_v1 *relative_pointer =
      wlr_relative_pointer_manager_v1_create(display);
  struct wlr_pointer_constraints_v1 *constraints =
      wlr_pointer_constraints_v1_create(display);
  if (relative_pointer == NULL || constraints == NULL) {
    fprintf(stderr, "mitos: failed to create pointer constraint managers\n");
    goto out;
  }
  /* Destroyed with the display. */
  if (wl_global_create(display, &wp_pointer_warp_v1_interface, 1, &ctx,
                       bind_pointer_warp) == NULL) {
    fprintf(stderr, "mitos: failed to create pointer warp manager\n");
    goto out;
  }

  struct wlr_virtual_keyboard_manager_v1 *virtual_keyboards =
      wlr_virtual_keyboard_manager_v1_create(display);
  struct wlr_virtual_pointer_manager_v1 *virtual_pointers =
      wlr_virtual_pointer_manager_v1_create(display);
  if (virtual_keyboards == NULL || virtual_pointers == NULL) {
    fprintf(stderr, "mitos: failed to create virtual input managers\n");
    goto out;
  }

  const char *socket_name = wl_display_add_socket_auto(display);
  if (socket_name == NULL) {
    fprintf(stderr, "mitos: failed to create Wayland socket\n");
    goto out;
  }
  printf("%s\n", socket_name);

  cursor = wlr_cursor_create();
  if (cursor == NULL) {
    fprintf(stderr, "mitos: failed to create cursor\n");
    goto out;
  }

  layout = wlr_output_layout_create(display);
  if (layout == NULL) {
    fprintf(stderr, "mitos: failed to create output layout\n");
    goto out;
  }
  wlr_cursor_attach_output_layout(cursor, layout);

  /* Protocols that only need to exist: the scene and wlroots do the work. */
  if (wlr_viewporter_create(display) == NULL ||
      wlr_presentation_create(display, backend, 2) == NULL ||
      wlr_single_pixel_buffer_manager_v1_create(display) == NULL ||
      wlr_fractional_scale_manager_v1_create(display, 1) == NULL ||
      wlr_screencopy_manager_v1_create(display) == NULL ||
      wlr_export_dmabuf_manager_v1_create(display) == NULL ||
      wlr_data_control_manager_v1_create(display) == NULL ||
      wlr_ext_data_control_manager_v1_create(display, 1) == NULL ||
      wlr_xdg_output_manager_v1_create(display, layout) == NULL) {
    fprintf(stderr, "mitos: failed to create protocol globals\n");
    goto out;
  }

  scene = wlr_scene_create();
  if (scene == NULL) {
    fprintf(stderr, "mitos: failed to create scene\n");
    goto out;
  }
  struct wlr_scene_output_layout *scene_layout =
      wlr_scene_attach_output_layout(scene, layout);

  /* Night-light tools (wlsunset, gammastep); the scene applies the ramps. */
  struct wlr_gamma_control_manager_v1 *gamma =
      wlr_gamma_control_manager_v1_create(display);
  if (gamma == NULL) {
    fprintf(stderr, "mitos: failed to create gamma control manager\n");
    goto out;
  }
  wlr_scene_set_gamma_control_manager_v1(scene, gamma);

  /* Bars show the tags as workspaces, see workspace.c. */
  struct wlr_ext_workspace_manager_v1 *workspaces =
      wlr_ext_workspace_manager_v1_create(display, 1);
  if (workspaces == NULL) {
    fprintf(stderr, "mitos: failed to create workspace manager\n");
    goto out;
  }

  const char *cursor_size = getenv("XCURSOR_SIZE");
  int cursor_px = 24;
  if (cursor_size != NULL && atoi(cursor_size) > 0)
    cursor_px = atoi(cursor_size);
  cursor_mgr = wlr_xcursor_manager_create(getenv("XCURSOR_THEME"), cursor_px);
  if (cursor_mgr == NULL) {
    fprintf(stderr, "mitos: failed to create cursor manager\n");
    goto out;
  }
  wlr_cursor_set_xcursor(cursor, cursor_mgr, "default");

  sigint_source =
      wl_event_loop_add_signal(loop, SIGINT, handle_terminate, display);
  if (sigint_source == NULL) {
    fprintf(stderr, "mitos: failed to register SIGINT\n");
    goto out;
  }

  ctx.session = session;
  ctx.allocator = allocator;
  ctx.renderer = renderer;
  ctx.seat = seat;
  ctx.cursor = cursor;
  ctx.cursor_mgr = cursor_mgr;
  ctx.relative_pointer = relative_pointer;
  ctx.constraints = constraints;
  ctx.repeat_rate = 25;
  ctx.repeat_delay = 600;
  ctx.tap = ctx.natural_scroll = ctx.left_handed = -1;
  ctx.middle_emulation = ctx.dwt = -1;
  ctx.keymap = compile_keymap(NULL, NULL, NULL);
  if (ctx.keymap == NULL) {
    fprintf(stderr, "mitos: failed to compile the keymap\n");
    goto out;
  }
  ctx.idle = idle;
  ctx.workspaces = workspaces;
  ctx.layout = layout;
  ctx.scene = scene;
  ctx.scene_layout = scene_layout;
  for (int i = 0; i < TREE_COUNT; i++)
    ctx.trees[i] = wlr_scene_tree_create(&scene->tree);

  wl_list_init(&ctx.outputs);
  wl_list_init(&ctx.mapped_toplevels);
  wl_list_init(&ctx.layers);
  wl_list_init(&ctx.keyboards);
  wl_list_init(&ctx.pointers);
  wl_list_init(&ctx.bindings);
  wl_list_init(&ctx.scratchpads);
  wl_list_init(&ctx.event_readers);
  wl_list_init(&ctx.control_seen);

  ctx.new_output.notify = handle_new_output;
  wl_signal_add(&backend->events.new_output, &ctx.new_output);

  ctx.new_input.notify = handle_new_input;
  wl_signal_add(&backend->events.new_input, &ctx.new_input);

  ctx.new_virtual_keyboard.notify = handle_new_virtual_keyboard;
  wl_signal_add(&virtual_keyboards->events.new_virtual_keyboard,
                &ctx.new_virtual_keyboard);

  ctx.new_virtual_pointer.notify = handle_new_virtual_pointer;
  wl_signal_add(&virtual_pointers->events.new_virtual_pointer,
                &ctx.new_virtual_pointer);

  ctx.new_toplevel.notify = handle_new_toplevel;
  wl_signal_add(&xdg_shell->events.new_toplevel, &ctx.new_toplevel);

  ctx.new_popup.notify = handle_new_popup;
  wl_signal_add(&xdg_shell->events.new_popup, &ctx.new_popup);

  ctx.new_layer_surface.notify = handle_new_layer_surface;
  wl_signal_add(&layer_shell->events.new_surface, &ctx.new_layer_surface);

  ctx.request_set_selection.notify = handle_request_set_selection;
  wl_signal_add(&seat->events.request_set_selection,
                &ctx.request_set_selection);

  ctx.request_set_primary_selection.notify =
      handle_request_set_primary_selection;
  wl_signal_add(&seat->events.request_set_primary_selection,
                &ctx.request_set_primary_selection);

  ctx.request_set_cursor.notify = handle_request_set_cursor;
  wl_signal_add(&seat->events.request_set_cursor, &ctx.request_set_cursor);

  ctx.request_set_shape.notify = handle_request_set_shape;
  wl_signal_add(&cursor_shape->events.request_set_shape,
                &ctx.request_set_shape);

  ctx.request_start_drag.notify = handle_request_start_drag;
  wl_signal_add(&seat->events.request_start_drag, &ctx.request_start_drag);

  ctx.start_drag.notify = handle_start_drag;
  wl_signal_add(&seat->events.start_drag, &ctx.start_drag);

  ctx.new_decoration.notify = handle_new_decoration;
  wl_signal_add(&decorations->events.new_toplevel_decoration,
                &ctx.new_decoration);

  ctx.new_lock.notify = handle_new_lock;
  wl_signal_add(&locks->events.new_lock, &ctx.new_lock);

  ctx.new_inhibitor.notify = handle_new_inhibitor;
  wl_signal_add(&inhibits->events.new_inhibitor, &ctx.new_inhibitor);

  ctx.request_activate.notify = handle_request_activate;
  wl_signal_add(&activation->events.request_activate, &ctx.request_activate);

  ctx.new_constraint.notify = handle_new_constraint;
  wl_signal_add(&constraints->events.new_constraint, &ctx.new_constraint);
  /* Added to the active constraint only, see update_constraint. */
  ctx.constraint_destroy.notify = handle_constraint_destroy;

  ctx.keyboard_focus_change.notify = handle_keyboard_focus_change;
  wl_signal_add(&seat->keyboard_state.events.focus_change,
                &ctx.keyboard_focus_change);

  ctx.pointer_focus_change.notify = handle_pointer_focus_change;
  wl_signal_add(&seat->pointer_state.events.focus_change,
                &ctx.pointer_focus_change);

#ifdef XWAYLAND
  /* Lazy: Xwayland only starts when an X11 client connects. Without it,
   * mitos runs Wayland clients only. */
  xwayland = wlr_xwayland_create(display, compositor, true);
  ctx.xwayland = xwayland;
  if (xwayland != NULL) {
    /* Both are applied when Xwayland starts. */
    wlr_xwayland_set_seat(xwayland, seat);
    set_xwayland_cursor(&ctx);
    ctx.new_x11_surface.notify = handle_new_x11_surface;
    wl_signal_add(&xwayland->events.new_surface, &ctx.new_x11_surface);
    setenv("DISPLAY", xwayland->display_name, 1);
  } else {
    fprintf(stderr, "mitos: Xwayland unavailable, X11 clients will not run\n");
  }
#endif

  ctx.cursor_motion.notify = handle_cursor_motion;
  wl_signal_add(&cursor->events.motion, &ctx.cursor_motion);

  ctx.cursor_motion_absolute.notify = handle_cursor_motion_absolute;
  wl_signal_add(&cursor->events.motion_absolute, &ctx.cursor_motion_absolute);

  ctx.cursor_button.notify = handle_cursor_button;
  wl_signal_add(&cursor->events.button, &ctx.cursor_button);

  ctx.cursor_axis.notify = handle_cursor_axis;
  wl_signal_add(&cursor->events.axis, &ctx.cursor_axis);

  ctx.cursor_frame.notify = handle_cursor_frame;
  wl_signal_add(&cursor->events.frame, &ctx.cursor_frame);

  ctx.layout_change.notify = handle_layout_change;
  wl_signal_add(&layout->events.change, &ctx.layout_change);

  ctx.workspace_commit.notify = handle_workspace_commit;
  wl_signal_add(&workspaces->events.commit, &ctx.workspace_commit);

  if (!wlr_backend_start(backend)) {
    fprintf(stderr, "mitos: failed to start the backend\n");
  } else if (setenv("WAYLAND_DISPLAY", socket_name, 1) == -1) {
    perror("mitos: setenv WAYLAND_DISPLAY");
  } else {
    /* Before the loop: libfuse waits for fusermount3, which handle_sigchld
     * must not reap first. */
    if (control_start(&ctx, loop, socket_name) &&
        setenv("MITOS_DIR", ctx.control_dir, 1) == -1)
      perror("mitos: setenv MITOS_DIR");

    struct wl_event_source *sigchld_source =
        wl_event_loop_add_signal(loop, SIGCHLD, handle_sigchld, &ctx);
    struct wl_event_source *sigterm_source =
        wl_event_loop_add_signal(loop, SIGTERM, handle_terminate, display);
    struct wl_event_source *sighup_source =
        wl_event_loop_add_signal(loop, SIGHUP, handle_terminate, display);
    if (sigchld_source == NULL || sigterm_source == NULL ||
        sighup_source == NULL) {
      perror("mitos: failed to register signal handlers");
    } else {
      status = EXIT_SUCCESS;
      start_init(&ctx);
      wl_display_run(display);
    }
    if (sigchld_source != NULL)
      wl_event_source_remove(sigchld_source);
    if (sigterm_source != NULL)
      wl_event_source_remove(sigterm_source);
    if (sighup_source != NULL)
      wl_event_source_remove(sighup_source);
  }

  control_stop(&ctx);
  cursor_mgr = ctx.cursor_mgr; /* the cursor command may have replaced it */
  free_bindings(&ctx.bindings);
  free_scratchpads(&ctx);
  xkb_keymap_unref(ctx.keymap);

  wl_list_remove(&ctx.new_output.link);
  wl_list_remove(&ctx.new_input.link);
  wl_list_remove(&ctx.new_virtual_keyboard.link);
  wl_list_remove(&ctx.new_virtual_pointer.link);
  wl_list_remove(&ctx.new_toplevel.link);
  wl_list_remove(&ctx.new_popup.link);
  wl_list_remove(&ctx.new_layer_surface.link);
  wl_list_remove(&ctx.request_set_selection.link);
  wl_list_remove(&ctx.request_set_primary_selection.link);
  wl_list_remove(&ctx.request_set_cursor.link);
  wl_list_remove(&ctx.request_set_shape.link);
  wl_list_remove(&ctx.request_start_drag.link);
  wl_list_remove(&ctx.start_drag.link);
  wl_list_remove(&ctx.new_decoration.link);
  wl_list_remove(&ctx.new_lock.link);
  wl_list_remove(&ctx.new_inhibitor.link);
  wl_list_remove(&ctx.request_activate.link);
  wl_list_remove(&ctx.new_constraint.link);
  if (ctx.constraint != NULL)
    wl_list_remove(&ctx.constraint_destroy.link);
  wl_list_remove(&ctx.keyboard_focus_change.link);
  wl_list_remove(&ctx.pointer_focus_change.link);
#ifdef XWAYLAND
  if (xwayland != NULL)
    wl_list_remove(&ctx.new_x11_surface.link);
#endif
  if (ctx.lock != NULL)
    release_lock(&ctx);
  wl_list_remove(&ctx.cursor_motion.link);
  wl_list_remove(&ctx.cursor_motion_absolute.link);
  wl_list_remove(&ctx.cursor_button.link);
  wl_list_remove(&ctx.cursor_axis.link);
  wl_list_remove(&ctx.cursor_frame.link);
  wl_list_remove(&ctx.layout_change.link);
  /* The manager, destroyed with the display, wants no listener left. */
  wl_list_remove(&ctx.workspace_commit.link);

out:
  if (sigint_source != NULL)
    wl_event_source_remove(sigint_source);
  /* Outputs die with the backend, and their handlers still use the scene
   * and the layout, so those go after it. */
  if (display != NULL)
    wl_display_destroy_clients(display);
#ifdef XWAYLAND
  if (xwayland != NULL)
    wlr_xwayland_destroy(xwayland);
#endif
  if (backend != NULL)
    wlr_backend_destroy(backend);
  if (scene != NULL)
    wlr_scene_node_destroy(&scene->tree.node);
  if (cursor != NULL)
    wlr_cursor_destroy(cursor);
  if (cursor_mgr != NULL)
    wlr_xcursor_manager_destroy(cursor_mgr);
  if (layout != NULL)
    wlr_output_layout_destroy(layout);
  if (allocator != NULL)
    wlr_allocator_destroy(allocator);
  if (renderer != NULL)
    wlr_renderer_destroy(renderer);
  /* Closing clients and outputs above may have scheduled these; they will
   * never run, and the event loop does not free them. */
  if (ctx.pointer_refresh != NULL)
    wl_event_source_remove(ctx.pointer_refresh);
  if (ctx.state_idle != NULL)
    wl_event_source_remove(ctx.state_idle);
  if (display != NULL)
    wl_display_destroy(display);
  return status;
}
