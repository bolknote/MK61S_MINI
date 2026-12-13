/* Derive free rows from two independently tracked physical origins.
 * A reservation must not change readout until the hidden page is rebased. */
static unsigned origin[2];
static bool initialized;
static unsigned logical_origin(unsigned page) {
    if (!initialized) {
        origin[getenv("GRAM_SWAP") != NULL] = 0;
        origin[getenv("GRAM_SWAP") == NULL] = 200;
        initialized = true;
    }
    return origin[page];
}
static unsigned gram_at(unsigned start, unsigned pos) {
    return ((60+start+pos/320)%480)*320 + pos%320;
}
static unsigned gram_service(unsigned op, unsigned page) {
    assert(page < 2);
    if (op == MK61_COLOR_PAGES_BEGIN_V2 + 1) {
        if (rebased_page >= 0) {
            assert(late_rows == 120 && page == visible_page && checked_frames == 2483 - 2387);
            if (getenv("GRAM_NO_SPARE")) return 0; /* Legacy rejects the second reservation. */
            early_rows = late_rows = 0;
            rebased_page = -1;
        }
        assert(early_rows < 80 && (!early_rows || page == target));
        target = page;
        unsigned a = logical_origin(page), b = logical_origin(page ^ 1);
        bool first = (a + 200) % 480 == b;
        assert(first || (b + 200) % 480 == a);
        shifted_origin = (a + (first ? 400 : 80)) % 480;
        early_start = first ? 0 : 120;
        late_start = first ? 80 : 0;
        for (unsigned i = 0; i < 80; ++i) {
            unsigned row = (shifted_origin + early_start + i) % 480;
            assert((row + 480 - a) % 480 >= 200 && (row + 480 - b) % 480 >= 200);
        }
        spare_write = true;
        return first ? 3 : 4;
    }
    assert(early_rows == 80 && target == page && page != visible_page && rebased_page == -1);
    origin[page] = shifted_origin;
    rebased_page = (int)page;
    mock_page = page;
    spare_write = false;
    return 1;
}
