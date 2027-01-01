/* Lifecycle checks for the GTK4 shim.
 *
 * Drives the teardown paths that the smoke test does not reach: the user
 * closes the window while the desktop handle is still in use, a file dialog
 * is still pending when the desktop is closed, and every entry point is
 * called with a NULL handle. Run by CTest next to the smoke test.
 */
#include <gtk/gtk.h>
#include <stdio.h>
#include "gtk4_ui.h"

static int failures = 0;

static void expect(int ok, const char *what) {
    printf("%s %s\n", ok ? "ok  " : "FAIL", what);
    if (!ok)
        failures++;
}

static void spin(int rounds) {
    int i;
    for (i = 0; i < rounds; i++) {
        while (g_main_context_iteration(NULL, FALSE)) {
        }
        g_usleep(10000);
    }
}

int main(int argc, char **argv) {
    const char *language_dir = argc > 1 ? argv[1] : "lang-specs";
    const char *explorer_root = argc > 2 ? argv[2] : ".";
    void *desktop;

    gtk_init();

    /* A closed window frees every widget the shim caches. Each call must
     * report failure instead of dereferencing freed memory. */
    desktop = gtk4_open("shim check", 900, 600);
    if (!desktop) {
        printf("SHIM_CHECK open=0\n");
        return 1;
    }
    expect(gtk4_set_language_path(desktop, language_dir) == 1, "language loaded");
    expect(gtk4_set_explorer_root(desktop, explorer_root) == 1, "explorer root set");
    expect(gtk4_add_menu(desktop, "File", "New", GTK4_ACTION_NEW) == 1, "menu entry");
    expect(gtk4_add_toolbar_button(desktop, "New", GTK4_ACTION_NEW) == 1,
           "toolbar button");
    gtk4_quit(desktop);
    spin(20);
    expect(gtk4_add_menu(desktop, "File", "Open", GTK4_ACTION_OPEN) == 0,
           "add_menu after the window is gone");
    expect(gtk4_add_toolbar_button(desktop, "Open", GTK4_ACTION_OPEN) == 0,
           "add_toolbar_button after the window is gone");
    expect(gtk4_set_explorer_root(desktop, explorer_root) == 0,
           "set_explorer_root after the window is gone");
    expect(gtk4_save_screenshot(desktop, "/tmp/gtk4_shim_check.png") == 0,
           "save_screenshot after the window is gone");
    gtk4_set_output(desktop, "output after close");
    gtk4_append_output(desktop, "more output after close");
    expect(gtk4_text_length(desktop) == 0, "closed window has no document");
    gtk4_close(desktop);
    expect(1, "desktop closed after the window was destroyed");

    /* A file dialog still pending when the desktop goes away must be
     * cancelled; its completion arrives after the desktop is freed. */
    desktop = gtk4_open("shim check dialog", 900, 600);
    if (!desktop) {
        printf("SHIM_CHECK open=0\n");
        return 1;
    }
    gtk4_show_open_dialog(desktop);
    spin(5);
    gtk4_quit(desktop);
    gtk4_close(desktop);
    spin(40);
    expect(1, "pending dialog survived desktop teardown");

    /* NULL handles: the header promises every function tolerates one. */
    gtk4_run(NULL, 0, NULL);
    gtk4_pump(NULL, 2);
    gtk4_quit(NULL);
    gtk4_close(NULL);
    expect(gtk4_add_menu(NULL, "File", "New", 1) == 0, "NULL handle add_menu");
    expect(gtk4_add_toolbar_button(NULL, "New", 1) == 0,
           "NULL handle add_toolbar_button");
    expect(gtk4_set_language_path(NULL, language_dir) == 0,
           "NULL handle set_language_path");
    expect(gtk4_language_loaded(NULL) == 0, "NULL handle language_loaded");
    expect(gtk4_language_id(NULL)[0] == 0, "NULL handle language_id");
    expect(gtk4_set_explorer_root(NULL, explorer_root) == 0,
           "NULL handle set_explorer_root");
    expect(gtk4_open_file(NULL, language_dir) == 0, "NULL handle open_file");
    expect(gtk4_save_file(NULL, "/tmp/gtk4_shim_check.cp") == 0,
           "NULL handle save_file");
    gtk4_new_file(NULL);
    gtk4_set_output(NULL, "x");
    gtk4_append_output(NULL, "x");
    gtk4_show_open_dialog(NULL);
    gtk4_show_save_dialog(NULL);
    gtk4_show_about_dialog(NULL);
    expect(gtk4_text_length(NULL) == 0, "NULL handle text_length");
    expect(gtk4_text(NULL)[0] == 0, "NULL handle text");
    expect(gtk4_current_path(NULL)[0] == 0, "NULL handle current_path");
    expect(gtk4_error(NULL)[0] == 0, "NULL handle error");
    expect(gtk4_action_count(NULL) == 0, "NULL handle action_count");
    expect(gtk4_last_action(NULL) == 0, "NULL handle last_action");
    expect(gtk4_parts(NULL) == 0, "NULL handle parts");
    expect(gtk4_explorer_directories_scanned(NULL) == 0,
           "NULL handle explorer_directories_scanned");
    expect(gtk4_save_screenshot(NULL, "/tmp/gtk4_shim_check.png") == 0,
           "NULL handle save_screenshot");

    printf("SHIM_CHECK %d\n", failures);
    return failures == 0 ? 0 : 1;
}
