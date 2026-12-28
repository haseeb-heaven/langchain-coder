int shared_counter;

void *cross_tu_worker(void *arg) {
    (void)arg;
    shared_counter++;
    return 0;
}
