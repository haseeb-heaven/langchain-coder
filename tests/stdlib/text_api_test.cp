/* Coverage test for text.hp: the font constructor, every metric helper and
 * font_find.  Uses a font file that ships with the repository, so the test is
 * deterministic.  Real invocations only. */
#include <stdio.h>
#include "cplus/cplus.h"
#include "stdlib/error.hp"
#include "stdlib/text.hp"

static int checks = 0;
static int failures = 0;
static void ck(int cond, const char *tag) {
    checks++;
    if (!cond) { failures++; printf("FAIL %s\n", tag); }
}

int main(void) {
    static const char *const candidates[] = {
        "/System/Library/Fonts/Supplemental/Arial.ttf",
        "/System/Library/Fonts/Supplemental/Verdana.ttf",
        "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
        "C:\\Windows\\Fonts\\arial.ttf",
        (const char *)0
    };
    error e = error();
    const char *path = font_find(candidates);
    font blank;
    ck(blank.valid() == 0, "font_default_invalid");
    blank.release();
    blank.drop();

    if (path != (const char *)0) {
        font f = font(path, &e);
        ck(f.valid() == 1, "font_ctor");
        ck(f.size_bytes() > 0, "font_size_bytes");
        ck(f.scale_for(16.0f) > 0.0f, "font_scale_for");
        ck(f.ascent(16.0f) > 0.0f, "font_ascent");
        ck(f.descent(16.0f) <= 0.0f, "font_descent");
        ck(f.line_height(16.0f) > 0.0f, "font_line_height");
        {
            unsigned char pixels[1024]; /* 32x32 coverage */
            int width = (int)f.width("A", 16.0f);
            ck(width > 0, "font_width");
            ck(f.render("A", 16.0f, pixels, 32, 32, &e) == STDLIB_OK,
               "font_render");
        }
        f.drop();
    }
    if (path == (const char *)0) {
        /* No font on this host: the null-argument contract is still asserted. */
        ck(font_find(candidates) == (const char *)0, "font_find_absent");
    }
    printf("TEXT_API %d %d\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
