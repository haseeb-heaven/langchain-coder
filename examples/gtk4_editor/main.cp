/* C+ GTK4 + GtkSourceView proof-of-concept editor.
 *
 * Every GTK4 call goes through the C+ API in gtk_app.hp: main window, menu
 * bar, toolbar, file explorer, GtkSourceView editor with the C+ language
 * definition, output panel, and the native open/save dialogs.
 *
 * Interactive:  ./gtk4_editor [language-dir] [explorer-root]
 * Smoke mode:   ./gtk4_editor --smoke <language-dir> <sample.cp> <saved.cp>
 *                           <screenshot.png> [explorer-root]
 *               drives every part programmatically, prints a checklist and
 *               exits 0 only when all checks pass.
 */
#include <stdio.h>
#include <string.h>
#include "cplus/cplus.h"
#include "gtk_app.hp"

/* argv is a pointer parameter with an unverifiable extent, so a direct
 * subscript is rejected by the C+ analyser. Copy the slot out instead. */
static const char *argument(int argc, char **argv, int index) {
    const char *value = "";
    if (index < 0 || index >= argc)
        return "";
    __builtin_memcpy(&value, argv + index, sizeof(value));
    return value != (const char *)0 ? value : "";
}

static void show_document_check(gtk4_desktop_app *app) {
    string text = app->text();
    const char *chars = text.c_str();
    int length = app->text_length();
    int lines = 1;
    int index = 0;
    char report[512];
    string language = app->language_id();
    string path = app->current_path();
    if (length <= 0) {
        app->set_output("C+ check: empty buffer");
        return;
    }
    while (chars[index] != 0) {
        if (chars[index] == '\n') lines++;
        index++;
    }
    snprintf(report, sizeof report,
             "C+ document check\n  characters: %d\n  lines: %d\n  language: %s\n  path: %s",
             length, lines, language.c_str(),
             path.is_empty() ? "(unsaved)" : path.c_str());
    app->set_output(report);
}

static void on_action(void *userdata, int action) {
    gtk4_desktop_app *app = (gtk4_desktop_app *)userdata;
    char message[1024];
    if (app == (gtk4_desktop_app *)0)
        return;
    switch (action) {
    case GTK4_ACTION_NEW:
        app->new_file();
        app->set_output("New buffer.");
        break;
    case GTK4_ACTION_OPEN:
        app->show_open_dialog();
        break;
    case GTK4_ACTION_SAVE: {
        string path = app->current_path();
        if (path.is_empty() == 0) {
            if (app->save_file(path.c_str())) {
                app->set_output("Saved.");
            } else {
                string message = app->error();
                app->set_output(message.c_str());
            }
        } else {
            app->show_save_dialog();
        }
        break;
    }
    case GTK4_ACTION_SAVE_AS:
        app->show_save_dialog();
        break;
    case GTK4_ACTION_RUN:
        show_document_check(app);
        break;
    case GTK4_ACTION_ABOUT:
        app->show_about_dialog();
        break;
    case GTK4_ACTION_QUIT:
        app->quit();
        break;
    case GTK4_ACTION_FILE_LOADED: {
        string path = app->current_path();
        snprintf(message, sizeof message, "Loaded %s (%d characters).",
                 path.c_str(), app->text_length());
        app->append_output(message);
        break;
    }
    case GTK4_ACTION_FILE_SAVED: {
        string path = app->current_path();
        snprintf(message, sizeof message, "Saved %s.", path.c_str());
        app->append_output(message);
        break;
    }
    default:
        break;
    }
}

static int build_interface(gtk4_desktop_app *app, const char *language_dir,
                           const char *explorer_root) {
    int checks = 0;
    checks += app->set_language_path(language_dir) ? 0 : 1;
    checks += app->set_explorer_root(explorer_root) ? 0 : 1;

    checks += app->add_menu("File", "New", GTK4_ACTION_NEW) ? 0 : 1;
    checks += app->add_menu("File", "Open...", GTK4_ACTION_OPEN) ? 0 : 1;
    checks += app->add_menu("File", "Save", GTK4_ACTION_SAVE) ? 0 : 1;
    checks += app->add_menu("File", "Save As...", GTK4_ACTION_SAVE_AS) ? 0 : 1;
    checks += app->add_menu("File", "Quit", GTK4_ACTION_QUIT) ? 0 : 1;
    checks += app->add_menu("Edit", "Check Document", GTK4_ACTION_RUN) ? 0 : 1;
    checks += app->add_menu("Help", "About", GTK4_ACTION_ABOUT) ? 0 : 1;

    checks += app->add_toolbar_button("New", GTK4_ACTION_NEW) ? 0 : 1;
    checks += app->add_toolbar_button("Open", GTK4_ACTION_OPEN) ? 0 : 1;
    checks += app->add_toolbar_button("Save", GTK4_ACTION_SAVE) ? 0 : 1;
    checks += app->add_toolbar_button("Check", GTK4_ACTION_RUN) ? 0 : 1;
    return checks;
}

static int run_smoke(int argc, char **argv) {
    gtk4_desktop_app app = gtk4_desktop_app();
    const char *language_dir;
    const char *sample;
    const char *saved;
    const char *shot;
    const char *explorer_root = ".";
    int fail = 0;
    int parts;
    char message[256];

    if (argc < 6) {
        printf("usage: gtk4_editor --smoke <language-dir> <sample> <saved> <screenshot> [explorer-root]\n");
        return 2;
    }
    language_dir = argument(argc, argv, 2);
    sample = argument(argc, argv, 3);
    saved = argument(argc, argv, 4);
    shot = argument(argc, argv, 5);
    if (argc > 6) explorer_root = argument(argc, argv, 6);

    if (!app.open("C+ GTK4 editor", 1100, 720)) {
        printf("GTK4_POC open=0\n");
        return 1;
    }
    fail += build_interface(&app, language_dir, explorer_root);
    app.set_action_handler(&on_action, &app);

    parts = app.parts();
    printf("part window=%d menubar=%d toolbar=%d explorer=%d editor=%d output=%d dialogs=%d\n",
           (parts & GTK4_PART_WINDOW) != 0, (parts & GTK4_PART_MENUBAR) != 0,
           (parts & GTK4_PART_TOOLBAR) != 0, (parts & GTK4_PART_EXPLORER) != 0,
           (parts & GTK4_PART_EDITOR) != 0, (parts & GTK4_PART_OUTPUT) != 0,
           (parts & GTK4_PART_DIALOGS) != 0);
    if (parts != GTK4_PARTS_ALL) fail++;

    string language = app.language_id();
    printf("language loaded=%d id=%s\n", app.language_loaded(), language.c_str());
    if (!app.language_loaded()) fail++;
    if (language.equals("cplus") == 0) fail++;

    if (!app.open_file(sample)) {
        string failure = app.error();
        printf("open_file failed: %s\n", failure.c_str());
        fail++;
    }
    if (app.text_length() <= 0) fail++;
    {
        string document = app.text();
        if (document.find("class") < 0) fail++;
    }
    {
        string opened = app.current_path();
        printf("opened %s characters=%d\n", opened.c_str(), app.text_length());
    }

    show_document_check(&app);
    app.append_output("Output panel text.");

    if (!app.save_file(saved)) {
        string failure = app.error();
        printf("save_file failed: %s\n", failure.c_str());
        fail++;
    }
    if (!app.open_file(saved)) fail++;

    app.pump(80);
    /* The root and its first level only: an explorer that expands every
     * directory it loads would stall the window on a large tree. */
    printf("explorer scanned=%d\n", app.explorer_directories_scanned());
    if (app.explorer_directories_scanned() != 2) fail++;
    if (!app.save_screenshot(shot)) {
        string failure = app.error();
        printf("screenshot failed: %s\n", failure.c_str());
        fail++;
    }
    printf("screenshot=%s actions=%d last_action=%d\n", shot, app.action_count(),
           app.last_action());

    snprintf(message, sizeof message, "actions=%d", app.action_count());
    printf("%s\n", message);
    printf("GTK4_POC %d\n", fail);
    app.close();
    return fail == 0 ? 0 : 1;
}

int main(int argc, char **argv) {
    gtk4_desktop_app app = gtk4_desktop_app();
    const char *language_dir = "lang-specs";
    const char *explorer_root = ".";
    int fail = 0;

    if (strcmp(argument(argc, argv, 1), "--smoke") == 0)
        return run_smoke(argc, argv);

    if (argc > 1) language_dir = argument(argc, argv, 1);
    if (argc > 2) explorer_root = argument(argc, argv, 2);
    if (!app.open("C+ GTK4 editor", 1100, 720)) {
        printf("cannot start GTK4 (no display?)\n");
        return 1;
    }
    fail += build_interface(&app, language_dir, explorer_root);
    app.set_action_handler(&on_action, &app);
    app.set_output("C+ GTK4 editor ready. File > Open or pick a file in the explorer.");
    app.run(argc, argv);
    app.close();
    return fail == 0 ? 0 : 1;
}
