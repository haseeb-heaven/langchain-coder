typedef void (*release_cb)(void *);
void run_callback(void *p, release_cb cb) { cb(p); }
