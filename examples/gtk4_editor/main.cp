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
#include "cplus/cplus.h"
#include "stdlib/string.hp"
#include "gtk_app.hp"

/* argv is a pointer parameter with an unverifiable extent, so a direct
 * subscript is rejected by the C+ analyser. Copy the slot out instead. */
static string argument(int argc, char **argv, int index) {
    const char *value = "";
    if (index < 0 || index >= argc)
        return string("");
    __builtin_memcpy(&value, argv + index, sizeof(value));
    return string(value != (const char *)0 ? value : "");
}

/* Decimal text for the counters shown in the output panel. */
static string integer_text(int value) {
    char digits[24];
    string result = string("");
    int count = 0;
    int magnitude = value;
    if (magnitude < 0) {
        result.push_back('-');
        magnitude = -magnitude;
    }
    if (magnitude == 0) {
        result.push_back('0');
        return result;
    }
    while (magnitude > 0 && count < 24) {
        digits[count] = (char)('0' + magnitude % 10);
        count++;
        magnitude /= 10;
    }
    while (count > 0) {
        count--;
        result.push_back(digits[count]);
    }
    return result;
}

static void show_document_check(gtk4_desktop_app *app) {
    string text = app->text();
    string path = app->current_path();
    string language = app->language_id();
    int length = app->text_length();
    int lines = 1;
    int index = 0;
    if (length <= 0) {
        string empty_message = string("C+ check: empty buffer");
        app->set_output(empty_message);
        return;
    }
    while (index < length) {
        if (text.at((size_t)index) == '\n')
            lines++;
        index++;
    }
    string count_text = integer_text(length);
    string line_text = integer_text(lines);
    string report = string("C+ document check");
    report.append("\n  characters: ");
    report.append(count_text.c_str());
    report.append("\n  lines: ");
    report.append(line_text.c_str());
    report.append("\n  language: ");
    report.append(language.c_str());
    report.append("\n  path: ");
    if (path.is_empty())
        report.append("(unsaved)");
    else
        report.append(path.c_str());
    app->set_output(report);
}

static void on_action(void *userdata, int action) {
    gtk4_desktop_app *app = (gtk4_desktop_app *)userdata;
    if (app == (gtk4_desktop_app *)0)
        return;
    switch (action) {
    case GTK4_ACTION_NEW: {
        string message = string("New buffer.");
        app->new_file();
        app->set_output(message);
        break;
    }
    case GTK4_ACTION_OPEN:
        app->show_open_dialog();
        break;
    case GTK4_ACTION_SAVE: {
        /* Own the path before saving: the shim replaces the path it stores,
         * so passing its own buffer back would read freed memory. */
        string path = app->current_path();
        if (!path.is_empty()) {
            string saved = string("Saved.");
            if (app->save_file(path)) {
                app->set_output(saved);
            } else {
                string failure = app->error();
                app->set_output(failure);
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
        string count_text = integer_text(app->text_length());
        string message = string("Loaded ");
        message.append(path.c_str());
        message.append(" (");
        message.append(count_text.c_str());
        message.append(" characters).");
        app->append_output(message);
        break;
    }
    case GTK4_ACTION_FILE_SAVED: {
        string path = app->current_path();
        string message = string("Saved ");
        message.append(path.c_str());
        message.append(".");
        app->append_output(message);
        break;
    }
    default:
        break;
    }
}

static int build_interface(gtk4_desktop_app *app) {
    string file_menu = string("File");
    string edit_menu = string("Edit");
    string help_menu = string("Help");
    string new_label = string("New");
    string open_label = string("Open...");
    string open_button_label = string("Open");
    string save_label = string("Save");
    string save_as_label = string("Save As...");
    string quit_label = string("Quit");
    string check_label = string("Check Document");
    string check_button_label = string("Check");
    string about_label = string("About");
    int checks = 0;

    checks += app->add_menu(file_menu, new_label, GTK4_ACTION_NEW) ? 0 : 1;
    checks += app->add_menu(file_menu, open_label, GTK4_ACTION_OPEN) ? 0 : 1;
    checks += app->add_menu(file_menu, save_label, GTK4_ACTION_SAVE) ? 0 : 1;
    checks += app->add_menu(file_menu, save_as_label, GTK4_ACTION_SAVE_AS) ? 0 : 1;
    checks += app->add_menu(file_menu, quit_label, GTK4_ACTION_QUIT) ? 0 : 1;
    checks += app->add_menu(edit_menu, check_label, GTK4_ACTION_RUN) ? 0 : 1;
    checks += app->add_menu(help_menu, about_label, GTK4_ACTION_ABOUT) ? 0 : 1;

    checks += app->add_toolbar_button(new_label, GTK4_ACTION_NEW) ? 0 : 1;
    checks += app->add_toolbar_button(open_button_label, GTK4_ACTION_OPEN) ? 0 : 1;
    checks += app->add_toolbar_button(save_label, GTK4_ACTION_SAVE) ? 0 : 1;
    checks += app->add_toolbar_button(check_button_label, GTK4_ACTION_RUN) ? 0 : 1;
    return checks;
}

static int run_smoke(int argc, char **argv) {
    gtk4_desktop_app app = gtk4_desktop_app();
    string language_dir = argument(argc, argv, 2);
    string sample = argument(argc, argv, 3);
    string saved = argument(argc, argv, 4);
    string shot = argument(argc, argv, 5);
    string explorer_root = argument(argc, argv, 6);
    string title = string("C+ GTK4 editor");
    string output_note = string("Output panel text.");
    int fail = 0;
    int parts;

    if (argc < 6) {
        println("usage: gtk4_editor --smoke <language-dir> <sample> <saved> <screenshot> [explorer-root]");
        return 2;
    }
    if (explorer_root.is_empty())
        explorer_root.append(".");

    if (!app.open(title, 1100, 720)) {
        println("GTK4_POC open=0");
        return 1;
    }
    fail += app.set_language_path(language_dir) ? 0 : 1;
    fail += app.set_explorer_root(explorer_root) ? 0 : 1;
    fail += build_interface(&app);
    app.set_action_handler(&on_action, &app);

    parts = app.parts();
    println("part window={} menubar={} toolbar={} explorer={} editor={} output={} dialogs={}",
            (parts & GTK4_PART_WINDOW) != 0, (parts & GTK4_PART_MENUBAR) != 0,
            (parts & GTK4_PART_TOOLBAR) != 0, (parts & GTK4_PART_EXPLORER) != 0,
            (parts & GTK4_PART_EDITOR) != 0, (parts & GTK4_PART_OUTPUT) != 0,
            (parts & GTK4_PART_DIALOGS) != 0);
    if (parts != GTK4_PARTS_ALL) fail++;

    string language_id = app.language_id();
    println("language loaded={} id={}", app.language_loaded(), language_id);
    if (!app.language_loaded()) fail++;
    if (!language_id.equals("cplus")) fail++;

    if (!app.open_file(sample)) {
        string open_failure = app.error();
        println("open_file failed: {}", open_failure);
        fail++;
    }
    if (app.text_length() <= 0) fail++;
    string document = app.text();
    if (document.find("class") < 0) fail++;
    string opened_path = app.current_path();
    println("opened {} characters={}", opened_path, app.text_length());

    show_document_check(&app);
    app.append_output(output_note);

    if (!app.save_file(saved)) {
        string save_failure = app.error();
        println("save_file failed: {}", save_failure);
        fail++;
    }
    if (!app.open_file(saved)) fail++;
    string current = app.current_path();
    if (!app.save_file(current)) {
        string current_failure = app.error();
        println("save current failed: {}", current_failure);
        fail++;
    }

    app.pump(80);
    /* Root plus its first level only: an explorer that expands every loaded
     * directory would stall the window on a large tree. */
    println("explorer scanned={}", app.explorer_directories_scanned());
    if (app.explorer_directories_scanned() != 2) fail++;
    if (!app.save_screenshot(shot)) {
        string screenshot_failure = app.error();
        println("screenshot failed: {}", screenshot_failure);
        fail++;
    }
    println("screenshot={} actions={} last_action={}", shot, app.action_count(),
            app.last_action());

    println("actions={}", app.action_count());
    println("GTK4_POC {}", fail);
    app.close();
    return fail == 0 ? 0 : 1;
}

int main(int argc, char **argv) {
    gtk4_desktop_app app = gtk4_desktop_app();
    string language_dir = argument(argc, argv, 1);
    string explorer_root = argument(argc, argv, 2);
    string title = string("C+ GTK4 editor");
    string ready = string("C+ GTK4 editor ready. File > Open or pick a file in the explorer.");
    string first = argument(argc, argv, 1);
    int fail = 0;

    if (first.equals("--smoke"))
        return run_smoke(argc, argv);

    if (language_dir.is_empty())
        language_dir.append("lang-specs");
    if (explorer_root.is_empty())
        explorer_root.append(".");
    if (!app.open(title, 1100, 720)) {
        println("cannot start GTK4 (no display?)");
        return 1;
    }
    fail += app.set_language_path(language_dir) ? 0 : 1;
    fail += app.set_explorer_root(explorer_root) ? 0 : 1;
    fail += build_interface(&app);
    app.set_action_handler(&on_action, &app);
    app.set_output(ready);
    app.run(argc, argv);
    app.close();
    return fail == 0 ? 0 : 1;
}
