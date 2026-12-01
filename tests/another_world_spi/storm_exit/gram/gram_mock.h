static uint16_t physical_gram[480*320];
static unsigned shifted_origin, early_start, late_start, early_rows, late_rows, target;
static bool spare_write;
static int rebased_page = -1;
static unsigned logical_origin(unsigned page) {
    return rebased_page == (int)page ? shifted_origin : 200u * (page ^ (getenv("GRAM_SWAP") != NULL));
}
static unsigned gram_at(unsigned origin,unsigned pos) {
    return ((60+origin+pos/320)%480)*320 + pos%320;
}
static unsigned gram_service(unsigned op, unsigned page) {
    assert(page<2);
    if(op==MK61_COLOR_PAGES_BEGIN_V2+1) {
        assert(rebased_page==-1 && early_rows<80);
        if(early_rows) assert(target==page);
        target=page;
        bool first=logical_origin(page)==0;
        shifted_origin=first?400:280; early_start=first?0:120; late_start=first?80:0;
        spare_write=true;
        return first?3:4;
    }
    assert(early_rows==80 && target==page && page!=visible_page && rebased_page==-1);
    rebased_page=(int)page; mock_page=page; spare_write=false; return 1;
}
