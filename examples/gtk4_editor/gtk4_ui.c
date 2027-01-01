/* GTK4 + GtkSourceView implementation of the plain-C desktop shim.
 * Every GTK/GtkSourceView header lives here and nowhere else. */
#include <gtk/gtk.h>
#include <gtksourceview/gtksource.h>
#include <glib/gstdio.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "gtk4_ui.h"

#define GTK4_MAX_FILE_BYTES (8 * 1024 * 1024)
#define GTK4_MAX_MENUS 8

typedef struct {
    char *name;
    GMenu *menu;
} gtk4_menu;

typedef struct {
    struct gtk4_desktop *desktop;
    int action;
} gtk4_binding;

/* One pending file dialog. The request outlives the desktop: gtk4_close
 * cancels it and clears its desktop pointer, so a completion that arrives
 * after teardown finds NULL instead of freed memory. */
typedef struct {
    struct gtk4_desktop *desktop;
    GCancellable *cancellable;
} gtk4_dialog_request;

/* Shared between the desktop and the main-loop pump, which may keep running
 * after a handler closes the desktop. Only that flag lives here, so an
 * operation can tell teardown happened without dereferencing the handle. */
typedef struct {
    gint refs;
    gint alive;
} gtk4_life;

typedef struct gtk4_desktop {
    GtkApplication *application;
    GtkWindow *window;
    GtkWidget *menubar;
    GtkWidget *toolbar;
    GtkWidget *explorer_slot;
    GtkWidget *editor_view;
    GtkWidget *output_view;
    GtkTextBuffer *output_buffer;
    GtkSourceBuffer *buffer;
    GtkSourceLanguage *language;
    GMenu *menubar_model;
    GtkFileFilter *file_filter;
    GPtrArray *menus;
    GPtrArray *dialog_requests;
    int part_flags;
    int action_count;
    int last_action;
    int explorer_scanned;
    char *current_path;
    char *text_cache;
    char *explorer_root;
    char *error;
    gtk4_action_handler handler;
    void *handler_data;
    GThread *ui_thread;
    gtk4_life *life;
    gulong activate_handler;
} gtk4_desktop;

static gtk4_life *life_new(void) {
    gtk4_life *life = g_new0(gtk4_life, 1);
    life->refs = 1;
    life->alive = 1;
    return life;
}

static gtk4_life *life_ref(gtk4_life *life) {
    g_atomic_int_inc(&life->refs);
    return life;
}

static void life_unref(gtk4_life *life) {
    if (!life)
        return;
    if (g_atomic_int_dec_and_test(&life->refs))
        g_free(life);
}

static int life_alive(const gtk4_life *life) {
    return life && g_atomic_int_get(&life->alive);
}

/* --- helpers ---------------------------------------------------------------- */

static void set_error(gtk4_desktop *desktop, const char *format, ...) {
    va_list args;
    if (!desktop)
        return;
    g_free(desktop->error);
    va_start(args, format);
    desktop->error = g_strdup_vprintf(format, args);
    va_end(args);
}

static void notify(gtk4_desktop *desktop, int action) {
    if (!desktop)
        return;
    desktop->last_action = action;
    desktop->action_count++;
    if (desktop->handler)
        desktop->handler(desktop->handler_data, action);
}

/* Every exported entry point runs on the thread that opened the desktop. GTK
 * is single-threaded; a call from another thread is refused instead of
 * corrupting the widget tree or the main context. */
static int on_ui_thread(const gtk4_desktop *desktop) {
    return desktop && desktop->ui_thread == g_thread_self();
}

/* Drop a weak pointer whose object may still be alive when the desktop is
 * freed, so it can never write through a dangling slot later. */
static void weak_clear(gpointer *slot) {
    if (!*slot)
        return;
    g_object_remove_weak_pointer(G_OBJECT(*slot), slot);
    *slot = NULL;
}

static void on_action_activate(GSimpleAction *action, GVariant *parameter,
                               gpointer data) {
    gtk4_binding *binding = (gtk4_binding *)data;
    (void)action;
    (void)parameter;
    if (binding && binding->desktop)
        notify(binding->desktop, binding->action);
}

static void binding_free(gpointer data, GClosure *closure) {
    (void)closure;
    g_free(data);
}

/* Registers one window action per distinct action id so the menu item and the
 * toolbar button with the same id share it. Returns the detailed action name
 * in out_name (for example "win.act-2"). */
static int register_action(gtk4_desktop *desktop, int action, char *out_name,
                           size_t out_size) {
    char name[32];
    if (!desktop || !desktop->window)
        return 0;
    g_snprintf(name, sizeof name, "act-%d", action);
    g_snprintf(out_name, out_size, "win.%s", name);
    if (g_action_map_lookup_action(G_ACTION_MAP(desktop->window), name))
        return 1;
    GSimpleAction *simple = g_simple_action_new(name, NULL);
    if (!simple)
        return 0;
    gtk4_binding *binding = g_new0(gtk4_binding, 1);
    binding->desktop = desktop;
    binding->action = action;
    g_signal_connect_data(simple, "activate", G_CALLBACK(on_action_activate),
                          binding, binding_free, (GConnectFlags)0);
    g_action_map_add_action(G_ACTION_MAP(desktop->window), G_ACTION(simple));
    g_object_unref(simple);
    return 1;
}

/* --- menus and toolbar ------------------------------------------------------ */

static gtk4_menu *find_menu(gtk4_desktop *desktop, const char *name) {
    for (guint i = 0; i < desktop->menus->len; i++) {
        gtk4_menu *menu = (gtk4_menu *)g_ptr_array_index(desktop->menus, i);
        if (strcmp(menu->name, name) == 0)
            return menu;
    }
    return NULL;
}

static void rebuild_menubar(gtk4_desktop *desktop) {
    if (!desktop->menubar)
        return;
    if (!desktop->menubar_model)
        desktop->menubar_model = g_menu_new();
    g_menu_remove_all(desktop->menubar_model);
    for (guint i = 0; i < desktop->menus->len; i++) {
        gtk4_menu *menu = (gtk4_menu *)g_ptr_array_index(desktop->menus, i);
        g_menu_append_submenu(desktop->menubar_model, menu->name,
                              G_MENU_MODEL(menu->menu));
    }
    gtk_popover_menu_bar_set_menu_model(GTK_POPOVER_MENU_BAR(desktop->menubar),
                                        G_MENU_MODEL(desktop->menubar_model));
#if defined(__APPLE__)
    /* macOS shows the same model in the native global menu bar. */
    if (desktop->application && desktop->menus->len > 0)
        gtk_application_set_menubar(desktop->application,
                                    G_MENU_MODEL(desktop->menubar_model));
#endif
}

int gtk4_add_menu(void *handle, const char *menu_name, const char *label,
                  int action) {
    gtk4_desktop *desktop = (gtk4_desktop *)handle;
    char detailed[64];
    if (!on_ui_thread(desktop) || !menu_name || !label || !*menu_name || !*label)
        return 0;
    if (!desktop->menubar || !desktop->menubar_model)
        return 0;
    gtk4_menu *menu = find_menu(desktop, menu_name);
    if (!menu) {
        if (desktop->menus->len >= GTK4_MAX_MENUS)
            return 0;
        menu = g_new0(gtk4_menu, 1);
        menu->name = g_strdup(menu_name);
        menu->menu = g_menu_new();
        g_ptr_array_add(desktop->menus, menu);
    }
    if (action != 0) {
        if (!register_action(desktop, action, detailed, sizeof detailed))
            return 0;
        g_menu_append(menu->menu, label, detailed);
    } else {
        g_menu_append(menu->menu, label, NULL);
    }
    rebuild_menubar(desktop);
    return 1;
}

static void on_toolbar_clicked(GtkButton *button, gpointer data) {
    gtk4_binding *binding = (gtk4_binding *)data;
    (void)button;
    if (binding && binding->desktop)
        notify(binding->desktop, binding->action);
}

int gtk4_add_toolbar_button(void *handle, const char *label, int action) {
    gtk4_desktop *desktop = (gtk4_desktop *)handle;
    if (!on_ui_thread(desktop) || !desktop->toolbar || !label || !*label)
        return 0;
    GtkWidget *button = gtk_button_new_with_label(label);
    if (!button)
        return 0;
    gtk_widget_add_css_class(button, "flat");
    gtk4_binding *binding = g_new0(gtk4_binding, 1);
    binding->desktop = desktop;
    binding->action = action;
    g_signal_connect_data(button, "clicked", G_CALLBACK(on_toolbar_clicked),
                          binding, binding_free, (GConnectFlags)0);
    gtk_box_append(GTK_BOX(desktop->toolbar), button);
    return 1;
}

/* --- editor, language and output -------------------------------------------- */

int gtk4_set_language_path(void *handle, const char *directory) {
    gtk4_desktop *desktop = (gtk4_desktop *)handle;
    GtkSourceLanguageManager *manager;
    if (!on_ui_thread(desktop) || !desktop->buffer || !directory || !*directory)
        return 0;
    manager = gtk_source_language_manager_get_default();
    gtk_source_language_manager_append_search_path(manager, directory);
    desktop->language = gtk_source_language_manager_get_language(manager, "cplus");
    if (!desktop->language) {
        set_error(desktop, "language definition 'cplus' not found in %s", directory);
        return 0;
    }
    gtk_source_buffer_set_language(desktop->buffer, desktop->language);
    gtk_source_buffer_set_highlight_syntax(desktop->buffer, TRUE);
    desktop->part_flags |= GTK4_PART_EDITOR;
    return 1;
}

int gtk4_language_loaded(const void *handle) {
    const gtk4_desktop *desktop = (const gtk4_desktop *)handle;
    if (!on_ui_thread(desktop) || !desktop->buffer)
        return 0;
    return gtk_source_buffer_get_language(desktop->buffer) != NULL;
}

const char *gtk4_language_id(const void *handle) {
    const gtk4_desktop *desktop = (const gtk4_desktop *)handle;
    GtkSourceLanguage *language;
    if (!on_ui_thread(desktop) || !desktop->buffer)
        return "";
    language = gtk_source_buffer_get_language(desktop->buffer);
    return language ? gtk_source_language_get_id(language) : "";
}

void gtk4_set_output(void *handle, const char *text) {
    gtk4_desktop *desktop = (gtk4_desktop *)handle;
    if (!on_ui_thread(desktop) || !desktop->output_buffer)
        return;
    gtk_text_buffer_set_text(desktop->output_buffer, text ? text : "", -1);
}

void gtk4_append_output(void *handle, const char *text) {
    gtk4_desktop *desktop = (gtk4_desktop *)handle;
    GtkTextIter end;
    if (!on_ui_thread(desktop) || !desktop->output_buffer || !text || !*text)
        return;
    gtk_text_buffer_get_end_iter(desktop->output_buffer, &end);
    if (gtk_text_buffer_get_char_count(desktop->output_buffer) > 0) {
        GtkTextIter last = end;
        gunichar ch = 0;
        if (gtk_text_iter_backward_char(&last))
            ch = gtk_text_iter_get_char(&last);
        if (ch != '\n')
            gtk_text_buffer_insert(desktop->output_buffer, &end, "\n", -1);
    }
    gtk_text_buffer_get_end_iter(desktop->output_buffer, &end);
    gtk_text_buffer_insert(desktop->output_buffer, &end, text, -1);
}

void gtk4_new_file(void *handle) {
    gtk4_desktop *desktop = (gtk4_desktop *)handle;
    if (!on_ui_thread(desktop) || !desktop->buffer)
        return;
    gtk_text_buffer_set_text(GTK_TEXT_BUFFER(desktop->buffer), "", -1);
    g_clear_pointer(&desktop->current_path, g_free);
    g_clear_pointer(&desktop->text_cache, g_free);
}

int gtk4_open_file(void *handle, const char *path) {
    gtk4_desktop *desktop = (gtk4_desktop *)handle;
    GStatBuf info;
    char *contents = NULL;
    gsize length = 0;
    GError *error = NULL;
    if (!on_ui_thread(desktop) || !desktop->buffer || !path || !*path)
        return 0;
    if (g_stat(path, &info) != 0) {
        set_error(desktop, "cannot stat %s", path);
        return 0;
    }
    if (!g_file_test(path, G_FILE_TEST_IS_REGULAR)) {
        set_error(desktop, "%s is not a regular file", path);
        return 0;
    }
    if (info.st_size > (gint64)GTK4_MAX_FILE_BYTES) {
        set_error(desktop, "%s is larger than the %d byte editor limit", path,
                  GTK4_MAX_FILE_BYTES);
        return 0;
    }
    if (!g_file_get_contents(path, &contents, &length, &error)) {
        set_error(desktop, "cannot read %s: %s", path,
                  error ? error->message : "unknown error");
        g_clear_error(&error);
        return 0;
    }
    gtk_text_buffer_set_text(GTK_TEXT_BUFFER(desktop->buffer), contents, (int)length);
    g_free(contents);
    g_free(desktop->current_path);
    desktop->current_path = g_strdup(path);
    g_clear_pointer(&desktop->text_cache, g_free);
    g_clear_pointer(&desktop->error, g_free);
    return 1;
}

int gtk4_save_file(void *handle, const char *path) {
    gtk4_desktop *desktop = (gtk4_desktop *)handle;
    GtkTextIter start, end;
    char *contents;
    GError *error = NULL;
    if (!on_ui_thread(desktop) || !desktop->buffer || !path || !*path)
        return 0;
    gtk_text_buffer_get_bounds(GTK_TEXT_BUFFER(desktop->buffer), &start, &end);
    contents = gtk_text_buffer_get_text(GTK_TEXT_BUFFER(desktop->buffer), &start,
                                        &end, TRUE);
    if (!g_file_set_contents(path, contents ? contents : "", -1, &error)) {
        set_error(desktop, "cannot write %s: %s", path,
                  error ? error->message : "unknown error");
        g_clear_error(&error);
        g_free(contents);
        return 0;
    }
    g_free(contents);
    g_free(desktop->current_path);
    desktop->current_path = g_strdup(path);
    g_clear_pointer(&desktop->text_cache, g_free);
    g_clear_pointer(&desktop->error, g_free);
    return 1;
}

const char *gtk4_text(void *handle) {
    gtk4_desktop *desktop = (gtk4_desktop *)handle;
    GtkTextIter start, end;
    if (!on_ui_thread(desktop) || !desktop->buffer)
        return "";
    g_clear_pointer(&desktop->text_cache, g_free);
    gtk_text_buffer_get_bounds(GTK_TEXT_BUFFER(desktop->buffer), &start, &end);
    desktop->text_cache = gtk_text_buffer_get_text(GTK_TEXT_BUFFER(desktop->buffer),
                                                   &start, &end, TRUE);
    return desktop->text_cache ? desktop->text_cache : "";
}

int gtk4_text_length(const void *handle) {
    const gtk4_desktop *desktop = (const gtk4_desktop *)handle;
    if (!on_ui_thread(desktop) || !desktop->buffer)
        return 0;
    return gtk_text_buffer_get_char_count(GTK_TEXT_BUFFER(desktop->buffer));
}

/* Directories the explorer model has enumerated so far: the root plus the
 * rows the view has opened. It stays at that first level until the user
 * expands another row, so a deep tree costs nothing up front. */
int gtk4_explorer_directories_scanned(const void *handle) {
    const gtk4_desktop *desktop = (const gtk4_desktop *)handle;
    return on_ui_thread(desktop) ? desktop->explorer_scanned : 0;
}

const char *gtk4_current_path(const void *handle) {
    const gtk4_desktop *desktop = (const gtk4_desktop *)handle;
    if (!on_ui_thread(desktop) || !desktop->current_path)
        return "";
    return desktop->current_path;
}

/* --- file explorer ---------------------------------------------------------- */

static gint compare_paths(gconstpointer left, gconstpointer right) {
    const char *const *a = (const char *const *)left;
    const char *const *b = (const char *const *)right;
    return g_utf8_collate(*a, *b);
}

static GListModel *explorer_children(gpointer item, gpointer data) {
    gtk4_desktop *desktop = (gtk4_desktop *)data;
    GFileEnumerator *enumerator;
    GFile *directory;
    GPtrArray *directories;
    GPtrArray *files;
    GFileInfo *info;
    GtkStringList *children;
    const char *path;
    if (!item || !GTK_IS_STRING_OBJECT(item))
        return NULL;
    path = gtk_string_object_get_string(GTK_STRING_OBJECT(item));
    if (!path || !*path)
        return NULL;
    directory = g_file_new_for_path(path);
    enumerator = g_file_enumerate_children(
        directory, "standard::name,standard::type", G_FILE_QUERY_INFO_NONE, NULL,
        NULL);
    g_object_unref(directory);
    if (!enumerator)
        return NULL;
    if (desktop)
        desktop->explorer_scanned++;
    directories = g_ptr_array_new_with_free_func(g_free);
    files = g_ptr_array_new_with_free_func(g_free);
    while ((info = g_file_enumerator_next_file(enumerator, NULL, NULL)) != NULL) {
        const char *name = g_file_info_get_name(info);
        if (name && name[0] != '.') {
            char *child = g_build_filename(path, name, NULL);
            if (g_file_info_get_file_type(info) == G_FILE_TYPE_DIRECTORY)
                g_ptr_array_add(directories, child);
            else
                g_ptr_array_add(files, child);
        }
        g_object_unref(info);
    }
    g_file_enumerator_close(enumerator, NULL, NULL);
    g_object_unref(enumerator);
    if (directories->len == 0 && files->len == 0) {
        g_ptr_array_unref(directories);
        g_ptr_array_unref(files);
        return NULL;
    }
    g_ptr_array_sort(directories, compare_paths);
    g_ptr_array_sort(files, compare_paths);
    children = gtk_string_list_new(NULL);
    for (guint i = 0; i < directories->len; i++)
        gtk_string_list_append(children,
                               (const char *)g_ptr_array_index(directories, i));
    for (guint i = 0; i < files->len; i++)
        gtk_string_list_append(children,
                               (const char *)g_ptr_array_index(files, i));
    g_ptr_array_unref(directories);
    g_ptr_array_unref(files);
    return G_LIST_MODEL(children);
}

static void explorer_setup(GtkSignalListItemFactory *factory, GtkListItem *item,
                           gpointer data) {
    GtkWidget *label;
    GtkWidget *expander;
    (void)factory;
    (void)data;
    label = gtk_label_new("");
    gtk_label_set_xalign(GTK_LABEL(label), 0.0f);
    gtk_label_set_ellipsize(GTK_LABEL(label), PANGO_ELLIPSIZE_MIDDLE);
    expander = gtk_tree_expander_new();
    gtk_tree_expander_set_child(GTK_TREE_EXPANDER(expander), label);
    gtk_list_item_set_child(item, expander);
}

static void explorer_bind(GtkSignalListItemFactory *factory, GtkListItem *item,
                          gpointer data) {
    GtkTreeListRow *row;
    GtkWidget *expander;
    GObject *object;
    const char *path;
    const char *base;
    (void)factory;
    (void)data;
    row = (GtkTreeListRow *)gtk_list_item_get_item(item);
    expander = gtk_list_item_get_child(item);
    if (!row || !expander)
        return;
    gtk_tree_expander_set_list_row(GTK_TREE_EXPANDER(expander), row);
    object = gtk_tree_list_row_get_item(row);
    if (!object || !GTK_IS_STRING_OBJECT(object))
        return;
    path = gtk_string_object_get_string(GTK_STRING_OBJECT(object));
    base = strrchr(path, '/');
    gtk_label_set_text(
        GTK_LABEL(gtk_tree_expander_get_child(GTK_TREE_EXPANDER(expander))),
        base ? base + 1 : path);
    g_object_unref(object);
}

static void on_explorer_activate(GtkListView *view, guint position,
                                 gpointer data) {
    gtk4_desktop *desktop = (gtk4_desktop *)data;
    GtkSelectionModel *selection = gtk_list_view_get_model(view);
    GtkTreeListRow *row;
    GObject *object;
    const char *path;
    (void)position;
    if (!on_ui_thread(desktop) || !GTK_IS_SINGLE_SELECTION(selection))
        return;
    row = (GtkTreeListRow *)gtk_single_selection_get_selected_item(
        GTK_SINGLE_SELECTION(selection));
    if (!row)
        return;
    object = gtk_tree_list_row_get_item(row);
    if (!object || !GTK_IS_STRING_OBJECT(object))
        return;
    path = gtk_string_object_get_string(GTK_STRING_OBJECT(object));
    if (path && g_file_test(path, G_FILE_TEST_IS_REGULAR) &&
        gtk4_open_file(desktop, path))
        notify(desktop, GTK4_ACTION_FILE_LOADED);
    g_object_unref(object);
}

int gtk4_set_explorer_root(void *handle, const char *path) {
    gtk4_desktop *desktop = (gtk4_desktop *)handle;
    GtkStringList *root;
    GtkTreeListModel *tree;
    GtkTreeListRow *root_row;
    GtkSingleSelection *selection;
    GtkListItemFactory *factory;
    GtkWidget *view;
    char *absolute;
    if (!on_ui_thread(desktop) || !desktop->explorer_slot || !path || !*path)
        return 0;
    if (!g_file_test(path, G_FILE_TEST_IS_DIR)) {
        set_error(desktop, "%s is not a directory", path);
        return 0;
    }
    absolute = g_canonicalize_filename(path, NULL);
    root = gtk_string_list_new(NULL);
    gtk_string_list_append(root, absolute);
    g_free(absolute);
    /* autoexpand would expand every directory the model ever loads, which
     * walks the whole tree synchronously and freezes the window on a large
     * directory. Expand the root row only; the rest opens on click. */
    tree = gtk_tree_list_model_new(G_LIST_MODEL(root), FALSE, FALSE,
                                   explorer_children, desktop, NULL);
    root_row = gtk_tree_list_model_get_row(GTK_TREE_LIST_MODEL(tree), 0);
    if (root_row) {
        gtk_tree_list_row_set_expanded(root_row, TRUE);
        g_object_unref(root_row);
    }
    selection = gtk_single_selection_new(G_LIST_MODEL(tree));
    factory = gtk_signal_list_item_factory_new();
    g_signal_connect(factory, "setup", G_CALLBACK(explorer_setup), desktop);
    g_signal_connect(factory, "bind", G_CALLBACK(explorer_bind), desktop);
    view = gtk_list_view_new(GTK_SELECTION_MODEL(selection), factory);
    gtk_list_view_set_single_click_activate(GTK_LIST_VIEW(view), TRUE);
    g_signal_connect(view, "activate", G_CALLBACK(on_explorer_activate), desktop);
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(desktop->explorer_slot),
                                  view);
    g_free(desktop->explorer_root);
    desktop->explorer_root = g_strdup(path);
    desktop->part_flags |= GTK4_PART_EXPLORER;
    return 1;
}

/* --- dialogs ---------------------------------------------------------------- */

static gtk4_dialog_request *dialog_request_new(gtk4_desktop *desktop) {
    gtk4_dialog_request *request = g_new0(gtk4_dialog_request, 1);
    request->desktop = desktop;
    request->cancellable = g_cancellable_new();
    g_ptr_array_add(desktop->dialog_requests, request);
    return request;
}

static void dialog_request_free(gtk4_dialog_request *request) {
    if (request->desktop)
        g_ptr_array_remove(request->desktop->dialog_requests, request);
    g_clear_object(&request->cancellable);
    g_free(request);
}

static void on_open_ready(GObject *source, GAsyncResult *result, gpointer data) {
    gtk4_dialog_request *request = (gtk4_dialog_request *)data;
    gtk4_desktop *desktop = request->desktop;
    GError *error = NULL;
    GFile *file = gtk_file_dialog_open_finish(GTK_FILE_DIALOG(source), result, &error);
    char *path;
    if (!file) {
        if (desktop && error &&
            !g_error_matches(error, GTK_DIALOG_ERROR, GTK_DIALOG_ERROR_DISMISSED) &&
            !g_error_matches(error, G_IO_ERROR, G_IO_ERROR_CANCELLED))
            set_error(desktop, "open dialog: %s", error->message);
        g_clear_error(&error);
        dialog_request_free(request);
        return;
    }
    path = g_file_get_path(file);
    g_object_unref(file);
    if (desktop && path && gtk4_open_file(desktop, path))
        notify(desktop, GTK4_ACTION_FILE_LOADED);
    else if (desktop)
        set_error(desktop, "cannot open %s", path ? path : "(non-local file)");
    g_free(path);
    dialog_request_free(request);
}

static void on_save_ready(GObject *source, GAsyncResult *result, gpointer data) {
    gtk4_dialog_request *request = (gtk4_dialog_request *)data;
    gtk4_desktop *desktop = request->desktop;
    GError *error = NULL;
    GFile *file = gtk_file_dialog_save_finish(GTK_FILE_DIALOG(source), result, &error);
    char *path;
    if (!file) {
        if (desktop && error &&
            !g_error_matches(error, GTK_DIALOG_ERROR, GTK_DIALOG_ERROR_DISMISSED) &&
            !g_error_matches(error, G_IO_ERROR, G_IO_ERROR_CANCELLED))
            set_error(desktop, "save dialog: %s", error->message);
        g_clear_error(&error);
        dialog_request_free(request);
        return;
    }
    path = g_file_get_path(file);
    g_object_unref(file);
    if (desktop && path && gtk4_save_file(desktop, path))
        notify(desktop, GTK4_ACTION_FILE_SAVED);
    else if (desktop)
        set_error(desktop, "cannot save %s", path ? path : "(non-local file)");
    g_free(path);
    dialog_request_free(request);
}

static GtkFileDialog *make_file_dialog(gtk4_desktop *desktop, const char *title) {
    GtkFileDialog *dialog = gtk_file_dialog_new();
    if (!dialog)
        return NULL;
    gtk_file_dialog_set_title(dialog, title);
    if (!desktop->file_filter) {
        desktop->file_filter = gtk_file_filter_new();
        gtk_file_filter_set_name(desktop->file_filter, "C+ sources");
        gtk_file_filter_add_pattern(desktop->file_filter, "*.cp");
        gtk_file_filter_add_pattern(desktop->file_filter, "*.hp");
        gtk_file_filter_add_pattern(desktop->file_filter, "*.c");
        gtk_file_filter_add_pattern(desktop->file_filter, "*.h");
        gtk_file_filter_add_pattern(desktop->file_filter, "*");
    }
    gtk_file_dialog_set_default_filter(dialog, desktop->file_filter);
    if (desktop->current_path) {
        GFile *current = g_file_new_for_path(desktop->current_path);
        GFile *folder = g_file_get_parent(current);
        if (folder) {
            gtk_file_dialog_set_initial_folder(dialog, folder);
            g_object_unref(folder);
        }
        g_object_unref(current);
    }
    return dialog;
}

void gtk4_show_open_dialog(void *handle) {
    gtk4_desktop *desktop = (gtk4_desktop *)handle;
    GtkFileDialog *dialog;
    gtk4_dialog_request *request;
    if (!on_ui_thread(desktop) || !desktop->window)
        return;
    dialog = make_file_dialog(desktop, "Open C+ source");
    if (!dialog)
        return;
    request = dialog_request_new(desktop);
    gtk_file_dialog_open(dialog, desktop->window, request->cancellable,
                         on_open_ready, request);
    g_object_unref(dialog);
}

void gtk4_show_save_dialog(void *handle) {
    gtk4_desktop *desktop = (gtk4_desktop *)handle;
    GtkFileDialog *dialog;
    gtk4_dialog_request *request;
    if (!on_ui_thread(desktop) || !desktop->window)
        return;
    dialog = make_file_dialog(desktop, "Save C+ source");
    if (!dialog)
        return;
    request = dialog_request_new(desktop);
    gtk_file_dialog_save(dialog, desktop->window, request->cancellable,
                         on_save_ready, request);
    g_object_unref(dialog);
}

void gtk4_show_about_dialog(void *handle) {
    gtk4_desktop *desktop = (gtk4_desktop *)handle;
    GtkWidget *dialog;
    if (!on_ui_thread(desktop) || !desktop->window)
        return;
    dialog = gtk_about_dialog_new();
    gtk_about_dialog_set_program_name(GTK_ABOUT_DIALOG(dialog), "C+ GTK4 editor");
    gtk_about_dialog_set_version(GTK_ABOUT_DIALOG(dialog), "0.1");
    gtk_about_dialog_set_comments(GTK_ABOUT_DIALOG(dialog),
                                  "GTK4 + GtkSourceView proof of concept for the C+ desktop UI backend");
    gtk_window_set_transient_for(GTK_WINDOW(dialog), desktop->window);
    gtk_window_set_modal(GTK_WINDOW(dialog), TRUE);
    gtk_window_present(GTK_WINDOW(dialog));
    /* The toplevel keeps the dialog alive while it is on screen. */
    g_object_unref(dialog);
}

/* --- window construction ---------------------------------------------------- */

static void on_activate(GtkApplication *application, gpointer data) {
    gtk4_desktop *desktop = (gtk4_desktop *)data;
    (void)application;
    if (desktop && desktop->window)
        gtk_window_present(desktop->window);
}

static GtkWidget *scrolled(GtkWidget *child, GtkPolicyType horizontal,
                           GtkPolicyType vertical) {
    GtkWidget *window = gtk_scrolled_window_new();
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(window), horizontal, vertical);
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(window), child);
    return window;
}

static gtk4_desktop *build_desktop(const char *title, int width, int height) {
    gtk4_desktop *desktop;
    GtkWidget *split;
    GtkWidget *columns;
    GtkWidget *editor_scroll;
    GtkWidget *output_scroll;
    GtkSourceStyleSchemeManager *schemes;
    GtkSourceStyleScheme *scheme;
    GError *error = NULL;

    desktop = g_new0(gtk4_desktop, 1);
    desktop->ui_thread = g_thread_self();
    desktop->life = life_new();
    desktop->menus = g_ptr_array_new();
    desktop->dialog_requests = g_ptr_array_new();
    desktop->application =
        gtk_application_new("ai.cplus.gtk4editor", G_APPLICATION_NON_UNIQUE);
    if (!desktop->application) {
        set_error(desktop, "cannot create GtkApplication");
        return desktop;
    }
    if (!g_application_register(G_APPLICATION(desktop->application), NULL, &error)) {
        set_error(desktop, "cannot register application: %s",
                  error ? error->message : "unknown error");
        g_clear_error(&error);
        return desktop;
    }
    desktop->activate_handler =
        g_signal_connect(desktop->application, "activate", G_CALLBACK(on_activate),
                         desktop);

    desktop->window = GTK_WINDOW(
        gtk_application_window_new(desktop->application));
    /* The window can be closed by the user at any time, which frees it; the
     * weak pointer clears the handle so teardown never touches freed memory. */
    g_object_add_weak_pointer(G_OBJECT(desktop->window),
                              (gpointer *)&desktop->window);
    gtk_window_set_title(desktop->window, title ? title : "C+ GTK4 editor");
    gtk_window_set_default_size(desktop->window, width > 0 ? width : 1000,
                                height > 0 ? height : 680);
    desktop->menubar = gtk_popover_menu_bar_new_from_model(NULL);
    desktop->menubar_model = g_menu_new();

    desktop->toolbar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
    gtk_widget_add_css_class(desktop->toolbar, "toolbar");
    gtk_widget_set_margin_start(desktop->toolbar, 6);
    gtk_widget_set_margin_end(desktop->toolbar, 6);
    gtk_widget_set_margin_top(desktop->toolbar, 4);
    gtk_widget_set_margin_bottom(desktop->toolbar, 4);

    desktop->explorer_slot = gtk_scrolled_window_new();
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(desktop->explorer_slot),
                                   GTK_POLICY_AUTOMATIC, GTK_POLICY_AUTOMATIC);
    gtk_widget_set_size_request(desktop->explorer_slot, 240, -1);

    desktop->buffer = gtk_source_buffer_new(NULL);
    desktop->editor_view = gtk_source_view_new_with_buffer(desktop->buffer);
    gtk_source_view_set_show_line_numbers(GTK_SOURCE_VIEW(desktop->editor_view), TRUE);
    gtk_source_view_set_highlight_current_line(
        GTK_SOURCE_VIEW(desktop->editor_view), TRUE);
    gtk_source_view_set_tab_width(GTK_SOURCE_VIEW(desktop->editor_view), 4);
    gtk_source_view_set_insert_spaces_instead_of_tabs(
        GTK_SOURCE_VIEW(desktop->editor_view), TRUE);
    gtk_source_view_set_auto_indent(GTK_SOURCE_VIEW(desktop->editor_view), TRUE);
    gtk_source_buffer_set_highlight_matching_brackets(desktop->buffer, TRUE);
    schemes = gtk_source_style_scheme_manager_get_default();
    scheme = gtk_source_style_scheme_manager_get_scheme(schemes, "classic");
    if (scheme)
        gtk_source_buffer_set_style_scheme(desktop->buffer, scheme);
    editor_scroll = scrolled(desktop->editor_view, GTK_POLICY_AUTOMATIC,
                             GTK_POLICY_AUTOMATIC);
    gtk_widget_set_hexpand(editor_scroll, TRUE);
    gtk_widget_set_vexpand(editor_scroll, TRUE);

    desktop->output_view = gtk_text_view_new();
    gtk_text_view_set_editable(GTK_TEXT_VIEW(desktop->output_view), FALSE);
    gtk_text_view_set_monospace(GTK_TEXT_VIEW(desktop->output_view), TRUE);
    gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(desktop->output_view), GTK_WRAP_WORD_CHAR);
    gtk_text_view_set_top_margin(GTK_TEXT_VIEW(desktop->output_view), 6);
    gtk_text_view_set_left_margin(GTK_TEXT_VIEW(desktop->output_view), 8);
    desktop->output_buffer =
        gtk_text_view_get_buffer(GTK_TEXT_VIEW(desktop->output_view));
    gtk_text_buffer_set_text(desktop->output_buffer,
                             "C+ GTK4 editor ready. Open a file to begin.", -1);
    output_scroll = scrolled(desktop->output_view, GTK_POLICY_AUTOMATIC,
                             GTK_POLICY_AUTOMATIC);
    gtk_widget_set_size_request(output_scroll, -1, 140);

    columns = gtk_paned_new(GTK_ORIENTATION_HORIZONTAL);
    gtk_paned_set_start_child(GTK_PANED(columns), desktop->explorer_slot);
    gtk_paned_set_end_child(GTK_PANED(columns), editor_scroll);
    gtk_paned_set_resize_start_child(GTK_PANED(columns), FALSE);
    gtk_paned_set_shrink_start_child(GTK_PANED(columns), FALSE);
    gtk_paned_set_position(GTK_PANED(columns), 240);

    split = gtk_paned_new(GTK_ORIENTATION_VERTICAL);
    gtk_paned_set_start_child(GTK_PANED(split), columns);
    gtk_paned_set_end_child(GTK_PANED(split), output_scroll);
    gtk_paned_set_resize_end_child(GTK_PANED(split), FALSE);
    gtk_paned_set_shrink_end_child(GTK_PANED(split), FALSE);
    gtk_paned_set_position(GTK_PANED(split), height > 200 ? height - 180 : 420);
    gtk_widget_set_vexpand(split, TRUE);

    GtkWidget *root = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_box_append(GTK_BOX(root), desktop->menubar);
    gtk_box_append(GTK_BOX(root), desktop->toolbar);
    gtk_box_append(GTK_BOX(root), split);
    gtk_window_set_child(desktop->window, root);

    /* These widgets belong to the window and are freed with it when the user
     * closes it; a weak pointer clears the cached handle so every later shim
     * call sees NULL instead of freed memory. */
    g_object_add_weak_pointer(G_OBJECT(desktop->menubar), (gpointer *)&desktop->menubar);
    g_object_add_weak_pointer(G_OBJECT(desktop->toolbar), (gpointer *)&desktop->toolbar);
    g_object_add_weak_pointer(G_OBJECT(desktop->explorer_slot),
                              (gpointer *)&desktop->explorer_slot);
    g_object_add_weak_pointer(G_OBJECT(desktop->editor_view),
                              (gpointer *)&desktop->editor_view);
    g_object_add_weak_pointer(G_OBJECT(desktop->output_view),
                              (gpointer *)&desktop->output_view);
    g_object_add_weak_pointer(G_OBJECT(desktop->output_buffer),
                              (gpointer *)&desktop->output_buffer);

    desktop->part_flags = GTK4_PART_WINDOW | GTK4_PART_MENUBAR |
                          GTK4_PART_TOOLBAR | GTK4_PART_EDITOR |
                          GTK4_PART_OUTPUT | GTK4_PART_DIALOGS;
    return desktop;
}

void *gtk4_open(const char *title, int width, int height) {
    gtk4_desktop *desktop;
    if (!gtk_init_check())
        return NULL;
    desktop = build_desktop(title, width, height);
    if (!desktop->window) {
        gtk4_close(desktop);
        return NULL;
    }
    gtk_window_present(desktop->window);
    return desktop;
}

void gtk4_run(void *handle, int argc, char **argv) {
    gtk4_desktop *desktop = (gtk4_desktop *)handle;
    GtkApplication *application;
    (void)argc;
    (void)argv;
    if (!on_ui_thread(desktop) || !desktop->application)
        return;
    application = g_object_ref(desktop->application);
    /* The app parses its own arguments; GApplication gets none, so on macOS an
     * argument is not mistaken for a file-open request. */
    g_application_run(G_APPLICATION(application), 0, NULL);
    g_object_unref(application);
}

int gtk4_pump(void *handle, int rounds) {
    gtk4_desktop *desktop = (gtk4_desktop *)handle;
    gtk4_life *life;
    int i;
    int count;
    if (!on_ui_thread(desktop))
        return 0;
    if (rounds <= 0)
        rounds = 1;
    life = life_ref(desktop->life);
    count = desktop->action_count;
    for (i = 0; i < rounds; i++) {
        while (g_main_context_iteration(NULL, FALSE)) {
            if (!life_alive(life))
                break;
            count = desktop->action_count;
        }
        if (!life_alive(life))
            break;
        g_usleep(5000);
    }
    if (life_alive(life))
        count = desktop->action_count;
    life_unref(life);
    return count;
}

int gtk4_save_screenshot(void *handle, const char *path) {
    gtk4_desktop *desktop = (gtk4_desktop *)handle;
    GdkPaintable *paintable;
    GtkSnapshot *snapshot;
    GskRenderNode *node;
    GskRenderer *renderer;
    GdkTexture *texture;
    GError *error = NULL;
    int width;
    int height;
    if (!on_ui_thread(desktop) || !desktop->window || !path || !*path)
        return 0;
    width = gtk_widget_get_width(GTK_WIDGET(desktop->window));
    height = gtk_widget_get_height(GTK_WIDGET(desktop->window));
    if (width <= 0 || height <= 0) {
        set_error(desktop, "window has no allocated size yet");
        return 0;
    }
    paintable = gtk_widget_paintable_new(GTK_WIDGET(desktop->window));
    snapshot = gtk_snapshot_new();
    gdk_paintable_snapshot(paintable, snapshot, (double)width, (double)height);
    node = gtk_snapshot_free_to_node(snapshot);
    g_object_unref(paintable);
    if (!node) {
        set_error(desktop, "cannot snapshot window");
        return 0;
    }
    renderer = gsk_cairo_renderer_new();
    if (!gsk_renderer_realize(renderer, NULL, &error)) {
        set_error(desktop, "cannot realize renderer: %s",
                  error ? error->message : "unknown error");
        g_clear_error(&error);
        gsk_render_node_unref(node);
        g_object_unref(renderer);
        return 0;
    }
    texture = gsk_renderer_render_texture(
        renderer, node, &GRAPHENE_RECT_INIT(0, 0, (float)width, (float)height));
    gsk_renderer_unrealize(renderer);
    g_object_unref(renderer);
    gsk_render_node_unref(node);
    if (!texture) {
        set_error(desktop, "cannot render window to a texture");
        return 0;
    }
    if (!gdk_texture_save_to_png(texture, path)) {
        set_error(desktop, "cannot write screenshot to %s", path);
        g_object_unref(texture);
        return 0;
    }
    g_object_unref(texture);
    return 1;
}

void gtk4_set_action_handler(void *handle, gtk4_action_handler handler,
                             void *userdata) {
    gtk4_desktop *desktop = (gtk4_desktop *)handle;
    if (!on_ui_thread(desktop))
        return;
    desktop->handler = handler;
    desktop->handler_data = userdata;
}

int gtk4_action_count(const void *handle) {
    const gtk4_desktop *desktop = (const gtk4_desktop *)handle;
    return on_ui_thread(desktop) ? desktop->action_count : 0;
}

int gtk4_last_action(const void *handle) {
    const gtk4_desktop *desktop = (const gtk4_desktop *)handle;
    return on_ui_thread(desktop) ? desktop->last_action : 0;
}

int gtk4_parts(const void *handle) {
    const gtk4_desktop *desktop = (const gtk4_desktop *)handle;
    return on_ui_thread(desktop) ? desktop->part_flags : 0;
}

const char *gtk4_error(const void *handle) {
    const gtk4_desktop *desktop = (const gtk4_desktop *)handle;
    if (!on_ui_thread(desktop) || !desktop->error)
        return "";
    return desktop->error;
}

void gtk4_quit(void *handle) {
    gtk4_desktop *desktop = (gtk4_desktop *)handle;
    if (!on_ui_thread(desktop) || !desktop->window)
        return;
    g_object_remove_weak_pointer(G_OBJECT(desktop->window),
                                 (gpointer *)&desktop->window);
    gtk_window_destroy(desktop->window);
    desktop->window = NULL;
}

void gtk4_close(void *handle) {
    gtk4_desktop *desktop = (gtk4_desktop *)handle;
    if (!on_ui_thread(desktop))
        return;
    if (desktop->life)
        g_atomic_int_set(&desktop->life->alive, 0);
    if (desktop->application && desktop->activate_handler) {
        g_signal_handler_disconnect(desktop->application, desktop->activate_handler);
        desktop->activate_handler = 0;
    }
    if (desktop->dialog_requests) {
        for (guint i = 0; i < desktop->dialog_requests->len; i++) {
            gtk4_dialog_request *request =
                (gtk4_dialog_request *)g_ptr_array_index(desktop->dialog_requests, i);
            request->desktop = NULL;
            g_cancellable_cancel(request->cancellable);
        }
        g_ptr_array_unref(desktop->dialog_requests);
        desktop->dialog_requests = NULL;
    }
    if (desktop->window) {
        g_object_remove_weak_pointer(G_OBJECT(desktop->window),
                                     (gpointer *)&desktop->window);
        gtk_window_destroy(desktop->window);
        desktop->window = NULL;
    }
    /* gtk_window_destroy finalizes the widget tree and the weak pointers clear
     * these slots; anything still kept alive elsewhere loses its weak pointer
     * now so it can never write into the freed desktop later. */
    weak_clear((gpointer *)&desktop->menubar);
    weak_clear((gpointer *)&desktop->toolbar);
    weak_clear((gpointer *)&desktop->explorer_slot);
    weak_clear((gpointer *)&desktop->editor_view);
    weak_clear((gpointer *)&desktop->output_view);
    weak_clear((gpointer *)&desktop->output_buffer);
    if (desktop->application) {
        g_object_unref(desktop->application);
        desktop->application = NULL;
    }
    if (desktop->menus) {
        for (guint i = 0; i < desktop->menus->len; i++) {
            gtk4_menu *menu = (gtk4_menu *)g_ptr_array_index(desktop->menus, i);
            g_free(menu->name);
            g_clear_object(&menu->menu);
            g_free(menu);
        }
        g_ptr_array_unref(desktop->menus);
    }
    g_clear_object(&desktop->menubar_model);
    g_clear_object(&desktop->file_filter);
    g_clear_object(&desktop->buffer);
    g_clear_pointer(&desktop->current_path, g_free);
    g_clear_pointer(&desktop->text_cache, g_free);
    g_clear_pointer(&desktop->explorer_root, g_free);
    g_clear_pointer(&desktop->error, g_free);
    life_unref(desktop->life);
    g_free(desktop);
}
