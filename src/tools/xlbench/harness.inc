
// ---- host benchmark harness (appended to xlate_host.c by build.sh) ----
double xlb_bench(gba_t *g, const u32 *keys, int n, int reps)
{
    jita_init(g);
    struct timespec t0, t1;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    long ok = 0, recs = 0;
    for (int r = 0; r < reps; r++)
        for (int i = 0; i < n; i++) {
            ablock_t *b = &atab[hslot(keys[i])];
            memset(b, 0, sizeof(*b));
            b->key = keys[i];
            ensure_room();
            if (xtranslate(g, keys[i], b, false) && b->code) ok++;
        }
    clock_gettime(CLOCK_MONOTONIC, &t1);
    double us = (t1.tv_sec - t0.tv_sec) * 1e6 + (t1.tv_nsec - t0.tv_nsec) / 1e3;
    printf("translated %ld of %d x %d blocks, %.2f us per block, words used %u, recs %lu\n",
           ok, n, reps, us / (n * reps), aused, (unsigned long)jita_stats.recs);
    return us;
}
