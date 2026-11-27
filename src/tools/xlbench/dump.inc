// ---- dump harness (appended after harness.inc) ----
void xld_dump(gba_t *g, u32 key, const char *path)
{
    jita_init(g);
    ablock_t *b = get_block(g, key, true);
    if (!b) { printf("NOT TRANSLATED\n"); return; }
    FILE *f = fopen(path, "wb");
    u32 hdr[4] = { (u32)(b->code - arena), (u32)b->nwords, (u32)(ring_lo), (u32)b->maxc };
    fwrite(hdr, 4, 4, f);
    fwrite(arena, 4, (u32)(b->code - arena) + b->nwords, f);
    fclose(f);
    printf("block key=%08x code_at_word=%u nwords=%u stubs_words=%u maxc=%u nsrc=%u fixed=%d\n",
           key, hdr[0], hdr[1], hdr[2], hdr[3], b->nsrc, b->fixed);
}
