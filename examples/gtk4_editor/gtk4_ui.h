/* Plain-C ABI wrapper for the GTK4 + GtkSourceView desktop backend.
 *
 * The C+ application includes only this header (through gtk_app.hp); gtk/gtk.h
 * and gtksourceview/gtksource.h stay inside the implementation translation
 * unit, so the C+ analyser never parses third-party UI headers. This is the
 * supported way to consume an existing C library from C+.
 *
 * Safety contract:
 *   - Every handle is opaque; the caller never dereferences or lays out
 *     GTK structures.
 *   - Every function tolerates a NULL handle and a NULL string argument.
 *   - A handle belongs to the thread that called gtk4_open (the GTK main
 *     thread). Calls from any other thread are refused (return 0, "" or are a
 *     no-op) instead of touching GTK off the main thread. The action handler
 *     and dialog results always run on that thread.
 *   - Input strings are copied; the caller keeps ownership of its buffers.
 *   - Strings returned by this library are owned by the desktop and remain
 *     valid until the next call that replaces that value (or gtk4_close).
 *   - No varargs, no callbacks across the boundary except the single
 *     gtk4_action_handler with a C calling convention and a user pointer.
 *   - Every function returns a status code (1 ok, 0 failed); the last failure
 *     message is available from gtk4_error().
 */
#ifndef GTK4_UI_H
#define GTK4_UI_H

#ifdef __cplusplus
extern "C" {
#endif

/* Action ids reported to the gtk4_action_handler registered by the app. */
#define GTK4_ACTION_NEW 1
#define GTK4_ACTION_OPEN 2
#define GTK4_ACTION_SAVE 3
#define GTK4_ACTION_SAVE_AS 4
#define GTK4_ACTION_RUN 5
#define GTK4_ACTION_QUIT 6
#define GTK4_ACTION_FILE_LOADED 7
#define GTK4_ACTION_FILE_SAVED 8
#define GTK4_ACTION_ABOUT 9

/* Capability bits returned by gtk4_parts(). */
#define GTK4_PART_WINDOW 1
#define GTK4_PART_MENUBAR 2
#define GTK4_PART_TOOLBAR 4
#define GTK4_PART_EXPLORER 8
#define GTK4_PART_EDITOR 16
#define GTK4_PART_OUTPUT 32
#define GTK4_PART_DIALOGS 64

#define GTK4_PARTS_ALL 127

typedef void (*gtk4_action_handler)(void *userdata, int action);

/* Lifecycle. gtk4_open returns NULL when the toolkit cannot start. */
void *gtk4_open(const char *title, int width, int height);
void gtk4_run(void *desktop, int argc, char **argv);
int gtk4_pump(void *desktop, int rounds);
/* Closes the window so gtk4_run returns; gtk4_close then frees everything. */
void gtk4_quit(void *desktop);
void gtk4_close(void *desktop);

/* Menus and toolbar. Entries are appended in call order; a menu is created by
 * its first entry. Both return 1 on success. */
int gtk4_add_menu(void *desktop, const char *menu, const char *label, int action);
int gtk4_add_toolbar_button(void *desktop, const char *label, int action);

/* GtkSourceView language definition. The directory holding cplus.lang is
 * appended to the language search path and the language "cplus" is applied to
 * the editor buffer. Returns 1 when the language was found and applied. */
int gtk4_set_language_path(void *desktop, const char *directory);
int gtk4_language_loaded(const void *desktop);
const char *gtk4_language_id(const void *desktop);

/* File explorer over one root directory, and the editor document. */
int gtk4_set_explorer_root(void *desktop, const char *path);
/* Directories the explorer has enumerated: the root plus the rows the view
 * has opened, never the whole tree. */
int gtk4_explorer_directories_scanned(const void *desktop);
int gtk4_open_file(void *desktop, const char *path);
int gtk4_save_file(void *desktop, const char *path);
void gtk4_new_file(void *desktop);
const char *gtk4_text(void *desktop);
int gtk4_text_length(const void *desktop);
const char *gtk4_current_path(const void *desktop);

/* Output panel. */
void gtk4_set_output(void *desktop, const char *text);
void gtk4_append_output(void *desktop, const char *text);

/* Dialogs run asynchronously; the result reaches the action handler as
 * GTK4_ACTION_FILE_LOADED / GTK4_ACTION_FILE_SAVED. */
void gtk4_show_open_dialog(void *desktop);
void gtk4_show_save_dialog(void *desktop);
void gtk4_show_about_dialog(void *desktop);

/* Action plumbing and introspection used by the app and its smoke test. */
void gtk4_set_action_handler(void *desktop, gtk4_action_handler handler,
                             void *userdata);
int gtk4_action_count(const void *desktop);
int gtk4_last_action(const void *desktop);
int gtk4_parts(const void *desktop);
int gtk4_save_screenshot(void *desktop, const char *path);

const char *gtk4_error(const void *desktop);

#ifdef __cplusplus
}
#endif
#endif /* GTK4_UI_H */
