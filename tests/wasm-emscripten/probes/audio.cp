/* audio.hp: miniaudio context/engine on the silent null backend. */
#include <stdio.h>
#include "cplus/cplus.h"
#include "stdlib/error.hp"
#include "stdlib/audio.hp"

int main(void) {
    error err = error();
    audio_context ctx = audio_context(1, &err);
    if (!ctx.valid()) {
        printf("audio context=0\n");
        return 0;
    }
    audio_engine engine = audio_engine(ctx.native(), &err);
    if (!engine.valid()) {
        printf("audio context=1 engine=0\n");
        ctx.drop();
        return 0;
    }
    engine.set_volume(0.5f, &err);
    printf("audio context=1 engine=1\n");
    engine.drop();
    ctx.drop();
    return 0;
}
