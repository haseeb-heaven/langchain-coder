/* Real microui GUI backend: vendored microui + SDL3 renderer, plain C ABI.
 * Renders mu_Command lists with SDL3 primitives and a built-in 6x6 font. */
#include <SDL3/SDL.h>
#include "microui.h"
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

struct MU {
    SDL_Window *win;
    SDL_Renderer *renderer;
    mu_Context ctx;
    int events;
    int frames;
};

/* Match the renderer's logical coordinate space to the window's drawable
 * size so the UI fills the window on HiDPI displays. */
static void mi_update_scale(struct MU *m) {
    int ww = 0, wh = 0, pw = 0, ph = 0;
    if (!m || !m->win || !m->renderer)
        return;
    SDL_GetWindowSize(m->win, &ww, &wh);
    SDL_GetWindowSizeInPixels(m->win, &pw, &ph);
    if (ww > 0 && wh > 0 && pw > 0 && ph > 0)
        SDL_SetRenderScale(m->renderer, (float)pw / (float)ww,
                           (float)ph / (float)wh);
}

#include "mu_font.h"

static int mu_text_width(mu_Font f, const char *s, int len) {
    (void)f; int n = len < 0 ? (int)strlen(s) : len; return n * 7;
}
static int mu_text_height(mu_Font f) { (void)f; return 8; }

static void draw_glyph(SDL_Renderer *r, int x, int y,
                       const unsigned char bits[6][6], mu_Color c) {
    SDL_SetRenderDrawColor(r, c.r, c.g, c.b, c.a);
    for (int row = 0; row < 6; ++row)
        for (int col = 0; col < 6; ++col)
            if (bits[row][col])
                SDL_RenderFillRect(r, &(SDL_FRect){(float)(x + col), (float)(y + row), 1.0f, 1.0f});
}

static void draw_text(SDL_Renderer *r, int x, int y, const char *s,
                      mu_Color c) {
    for (; *s; ++s, x += 7) {
        unsigned char ch = (unsigned char)*s;
        draw_glyph(r, x, y, MU_FONT[ch < 128 ? ch : 0], c);
    }
}

static void render(mu_Context *ctx, SDL_Renderer *r) {
    mu_Command *cmd = NULL;
    SDL_SetRenderClipRect(r, NULL);
    while (mu_next_command(ctx, &cmd)) {
        switch (cmd->type) {
        case MU_COMMAND_CLIP: {
            SDL_Rect c = { cmd->clip.rect.x, cmd->clip.rect.y,
                           cmd->clip.rect.w, cmd->clip.rect.h };
            SDL_SetRenderClipRect(r, &c);
            break;
        }
        case MU_COMMAND_RECT: {
            mu_Rect b = cmd->rect.rect; mu_Color c = cmd->rect.color;
            SDL_SetRenderDrawColor(r, c.r, c.g, c.b, c.a);
            SDL_FRect s = {(float)b.x, (float)b.y, (float)b.w, (float)b.h};
            SDL_RenderFillRect(r, &s);
            break;
        }
        case MU_COMMAND_TEXT: {
            draw_text(r, cmd->text.pos.x, cmd->text.pos.y, cmd->text.str,
                      cmd->text.color);
            break;
        }
        default: break;
        }
    }
}

/* ---------- Calculator state and panel ---------- */
typedef struct {
    char display[64];
    double acc;
    int op;           /* 0 none, 1 +, 2 -, 3 *, 4 / */
    int waiting;
} Calc;
static Calc calc = {{0}, 0, 0, 1};

static void calc_init(void) {
    strcpy(calc.display, "0"); calc.acc = 0; calc.op = 0; calc.waiting = 1;
}
static void calc_digit(int d) {
    if (calc.waiting) { snprintf(calc.display, sizeof(calc.display), "%d", d); calc.waiting = 0; }
    else { size_t n = strlen(calc.display); if (n < 60) { calc.display[n] = (char)('0' + d); calc.display[n+1] = 0; } }
}
static void calc_op(int op) {
    double v = atof(calc.display);
    if (calc.op && !calc.waiting) {
        if (calc.op == 1) calc.acc += v; else if (calc.op == 2) calc.acc -= v;
        else if (calc.op == 3) calc.acc *= v; else if (calc.op == 4 && v != 0) calc.acc /= v;
    } else calc.acc = v;
    calc.op = op; calc.waiting = 1;
    snprintf(calc.display, sizeof(calc.display), "%.6g", calc.acc);
}
static void calc_equals(void) {
    if (calc.op) calc_op(0);
    calc.op = 0; calc.waiting = 1;
}
static void calc_dot(void) {
    if (calc.waiting) { strcpy(calc.display, "0."); calc.waiting = 0; }
    else if (!strchr(calc.display, '.') && strlen(calc.display) < 60)
        strcat(calc.display, ".");
}
static void calc_back(void) {
    size_t n = strlen(calc.display);
    if (n <= 1) strcpy(calc.display, "0");
    else calc.display[n - 1] = 0;
}
static void calc_neg(void) {
    char buf[64];
    if (calc.display[0] == '-')
        memmove(calc.display, calc.display + 1, strlen(calc.display));
    else {
        snprintf(buf, sizeof(buf), "-%s", calc.display);
        strcpy(calc.display, buf);
    }
}
static void calc_pct(void) {
    snprintf(calc.display, sizeof(calc.display), "%.6g",
             atof(calc.display) / 100.0);
}

static mu_Color calc_color(int r, int g, int b) {
    mu_Color c;
    c.r = (unsigned char)r; c.g = (unsigned char)g;
    c.b = (unsigned char)b; c.a = 255;
    return c;
}

/* Higher-contrast palette so windows and text are clearly readable. */
static void apply_theme(mu_Context *ctx) {
    mu_Style *s = ctx->style;
    s->colors[MU_COLOR_TEXT]         = calc_color(241, 245, 249);
    s->colors[MU_COLOR_BORDER]       = calc_color(15, 23, 42);
    s->colors[MU_COLOR_WINDOWBG]     = calc_color(55, 65, 81);
    s->colors[MU_COLOR_TITLEBG]      = calc_color(37, 99, 235);
    s->colors[MU_COLOR_TITLETEXT]    = calc_color(255, 255, 255);
    s->colors[MU_COLOR_PANELBG]      = calc_color(45, 55, 72);
    s->colors[MU_COLOR_BUTTON]       = calc_color(100, 116, 139);
    s->colors[MU_COLOR_BUTTONHOVER]  = calc_color(148, 163, 184);
    s->colors[MU_COLOR_BUTTONFOCUS]  = calc_color(203, 213, 225);
    s->colors[MU_COLOR_BASE]         = calc_color(30, 41, 59);
    s->colors[MU_COLOR_BASEHOVER]    = calc_color(51, 65, 85);
    s->colors[MU_COLOR_BASEFOCUS]    = calc_color(71, 85, 105);
    s->colors[MU_COLOR_SCROLLBASE]   = calc_color(30, 41, 59);
    s->colors[MU_COLOR_SCROLLTHUMB]  = calc_color(100, 116, 139);
}

static void calc_panel(mu_Context *ctx) {
    if (mu_begin_window(ctx, "Calculator", mu_rect(460, 40, 280, 340))) {
        mu_layout_row(ctx, 1, (int[]){-1}, 42);
        mu_Rect disp = mu_layout_next(ctx);
        mu_draw_rect(ctx, disp, calc_color(44, 44, 46));
        int tw = ctx->text_width(ctx->style->font, calc.display, -1);
        mu_draw_text(ctx, ctx->style->font, calc.display, -1,
                     mu_vec2(disp.x + disp.w - tw - 10, disp.y + 14),
                     calc_color(255, 255, 255));
        const char *labels[20] = {"C", "+/-", "%", "/", "7", "8", "9", "*",
                                 "4", "5", "6", "-", "1", "2", "3", "+",
                                 "<", "0", ".", "="};
        for (int i = 0; i < 20; i += 4) {
            int key_w = (280 - 2 * ctx->style->padding - 3 * ctx->style->spacing) / 4;
            mu_layout_row(ctx, 4, (int[]){key_w, key_w, key_w, key_w}, 38);
            for (int j = 0; j < 4; ++j) {
                const char *l = labels[i + j];
                mu_Color normal = calc_color(58, 58, 60);
                mu_Color hover = calc_color(78, 78, 80);
                if (j == 3) {
                    normal = calc_color(74, 90, 120);
                    hover = calc_color(94, 110, 140);
                    if (i == 16) {
                        normal = calc_color(10, 132, 255);
                        hover = calc_color(40, 152, 255);
                    }
                }
                ctx->style->colors[MU_COLOR_BUTTON] = normal;
                ctx->style->colors[MU_COLOR_BUTTONHOVER] = hover;
                ctx->style->colors[MU_COLOR_BUTTONFOCUS] = hover;
                if (!mu_button(ctx, l)) continue;
                if (l[0] >= '0' && l[0] <= '9' && l[1] == 0) calc_digit(l[0] - '0');
                else if (!strcmp(l, ".")) calc_dot();
                else if (!strcmp(l, "+")) calc_op(1);
                else if (!strcmp(l, "-")) calc_op(2);
                else if (!strcmp(l, "*")) calc_op(3);
                else if (!strcmp(l, "/")) calc_op(4);
                else if (!strcmp(l, "=")) calc_equals();
                else if (!strcmp(l, "C")) calc_init();
                else if (!strcmp(l, "+/-")) calc_neg();
                else if (!strcmp(l, "%")) calc_pct();
                else if (!strcmp(l, "<")) calc_back();
            }
        }
        mu_end_window(ctx);
    }
}

/* ---------- Notes state and panel ---------- */
static char notes_text[4096] = "Project IGI notes: real GUI demos";
static void notes_panel(mu_Context *ctx) {
    if (mu_begin_window(ctx, "Notes", mu_rect(40, 330, 390, 210))) {
        mu_layout_row(ctx, 1, (int[]){-1}, 120);
        mu_textbox(ctx, notes_text, (int)sizeof(notes_text));
        mu_layout_row(ctx, 1, (int[]){-1}, 0);
        mu_label(ctx, "microui + SDL3 - real immediate-mode UI");
        mu_end_window(ctx);
    }
}

/* ---------- C ABI ---------- */
void *mi_init(void) {
    struct MU *m = (struct MU *)calloc(1, sizeof(*m));
    if (!m) return 0;
    if (!SDL_Init(SDL_INIT_VIDEO)) { free(m); return 0; }
    m->win = SDL_CreateWindow("C+ microui", 800, 600, 0);
    m->renderer = m->win ? SDL_CreateRenderer(m->win, 0) : 0;
    if (!m->renderer) {
        if (m->win) SDL_DestroyWindow(m->win);
        free(m);
        SDL_Quit();
        return 0;
    }
    mi_update_scale(m);
    mu_init(&m->ctx);
    apply_theme(&m->ctx);
    m->ctx.text_width = mu_text_width;
    m->ctx.text_height = mu_text_height;
    calc_init();
    return m;
}

int mi_poll(void *p, int *quit) {
    struct MU *m = (struct MU *)p;
    SDL_Event ev; int n = 0;
    if (!m)
        return 0;
    while (SDL_PollEvent(&ev)) {
        if (ev.type == SDL_EVENT_QUIT && quit) *quit = 1;
        if (ev.type == SDL_EVENT_KEY_DOWN && ev.key.key == SDLK_ESCAPE && quit) *quit = 1;
        if (ev.type == SDL_EVENT_MOUSE_MOTION)
            mu_input_mousemove(&m->ctx, (int)ev.motion.x, (int)ev.motion.y);
        if (ev.type == SDL_EVENT_MOUSE_BUTTON_DOWN)
            mu_input_mousedown(&m->ctx, (int)ev.button.x, (int)ev.button.y, MU_MOUSE_LEFT);
        if (ev.type == SDL_EVENT_MOUSE_BUTTON_UP)
            mu_input_mouseup(&m->ctx, (int)ev.button.x, (int)ev.button.y, MU_MOUSE_LEFT);
        if (ev.type == SDL_EVENT_TEXT_INPUT)
            mu_input_text(&m->ctx, ev.text.text);
        if (ev.type == SDL_EVENT_KEY_DOWN) {
            if (ev.key.key == SDLK_BACKSPACE) mu_input_keydown(&m->ctx, MU_KEY_BACKSPACE); mu_input_keyup(&m->ctx, MU_KEY_BACKSPACE);
            if (ev.key.key == SDLK_RETURN) mu_input_keydown(&m->ctx, MU_KEY_RETURN); mu_input_keyup(&m->ctx, MU_KEY_RETURN);
        }
        m->events++; n++;
    }
    return n;
}

void *mi_context(void *p) {
    return p ? &((struct MU *)p)->ctx : 0;
}

void mi_window_size(void *p, int w, int h) {
    struct MU *m = (struct MU *)p;
    if (m && m->win && w > 0 && h > 0) {
        SDL_SetWindowSize(m->win, w, h);
        mi_update_scale(m);
    }
}

void mi_present(void *p) {
    struct MU *m = (struct MU *)p;
    if (!m || !m->renderer)
        return;
    SDL_SetRenderDrawColor(m->renderer, 30, 41, 59, 255);
    SDL_RenderClear(m->renderer);
    render(&m->ctx, m->renderer);
    SDL_RenderPresent(m->renderer);
    m->frames++;
}

void mi_frame(void *p, int proof) {
    struct MU *m = (struct MU *)p;
    if (!m)
        return;
    mu_begin(&m->ctx);
    if (mu_begin_window(&m->ctx, "microui demo", mu_rect(20, 20, 400, 280))) {
        mu_layout_row(&m->ctx, 1, (int[]){-1}, 0);
        mu_label(&m->ctx, "Real microui library (calculator + notes)");
        if (mu_button(&m->ctx, "Click me")) mu_label(&m->ctx, "clicked!");
        mu_end_window(&m->ctx);
    }
    calc_panel(&m->ctx);
    notes_panel(&m->ctx);
    mu_end(&m->ctx);
    mi_present(p);
    (void)proof;
}

void mi_shot(void *p, const char *path) {
    struct MU *m = (struct MU *)p;
    SDL_Surface *s;
    if (!m || !m->renderer || !path)
        return;
    s = SDL_RenderReadPixels(m->renderer, 0);
    if (s) {
        SDL_IOStream *io = SDL_IOFromFile(path, "wb");
        /* SDL_SaveBMP_IO takes ownership of the stream when closeio is true. */
        if (io) SDL_SaveBMP_IO(s, io, 1);
        SDL_DestroySurface(s);
    }
}
int mi_frames(const void *p) { return p ? ((const struct MU *)p)->frames : 0; }
int mi_events(const void *p) { return p ? ((const struct MU *)p)->events : 0; }
const char *mi_calc_display(void) { return calc.display; }

void mi_drop(void *p) {
    struct MU *m = (struct MU *)p;
    if (!m) return;
    if (m->renderer) SDL_DestroyRenderer(m->renderer);
    if (m->win) SDL_DestroyWindow(m->win);
    free(m);
    SDL_Quit();
}
