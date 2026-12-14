// SPDX-License-Identifier: Apache-2.0

// Additional tests on the shipping 0x4E packet. Keep a CPU-side RGB565 oracle.
static void test_os30_alpha_and_reuse() {
    printf("TEST os30_alpha_and_reuse\n");
    gpu_init();
    preload_with_sentinel();
    const int W = 36, H = 9;
    const uint16_t texel = 0xe51b;
    sdram_write_u16_le(TEX_BASE_BYTE, texel);
    auto p = make_vert_tri_surface();
    p.flags = SPAN_PERSP | (1u << 7) | (1u << 1);
    p.z_mode = 0; p.fb_major_step = 166; p.fb_minor_step = 2;
    p.tex_addr = TEX_BASE_BYTE; p.tex_width = 1; p.tex_w_mask = p.tex_h_mask = 0;
    p.fb_base = FB_BASE_BYTE + 2;
    p.const_alpha = 128;
    const int16_t vx[3] = {0,32*16,0}, vy[3] = {0,0,8};
    auto draw = [&]() {
        emit_set_tri_state_raw(p,0,320,0,200);
        emit_blend_tri(vx,vy);
    };
    auto addr = [&](int x, int y) { return FB_BASE_BYTE + 166u*y + 2u*x; };
    // Opaque pass gives the exact mask for a non-word-aligned row pitch.
    bool covered[H][W]; int n = 0;
    p.flags &= ~(1u << 1); draw();
    if (!submit_and_wait()) { check_fail("os30_alpha_and_reuse","opaque timeout"); return; }
    for (int y = 0; y < H; ++y) for (int x = 0; x < W; ++x) {
        covered[y][x] = sdram_read_u16_le(addr(x,y)) == texel;
        n += covered[y][x];
        if (covered[y][x] && (!x || x > 32 || y >= 8)) {
            check_fail("os30_alpha_and_reuse","unexpected extent"); return;
        }
    }
    if (n < 100) { check_fail("os30_alpha_and_reuse","opaque coverage"); return; }
    p.flags |= 1u << 1;
    auto source_over = [&](int alpha, int dst) {
        auto mix = [&](int shift, int mask) {
            int s = (texel >> shift) & mask, d = (dst >> shift) & mask;
            return ((s*alpha + d*(255-alpha) + 127)/255) << shift;
        };
        return mix(11,31) | mix(5,63) | mix(0,31);
    };
    auto layer = [&](int alpha, int ref) {
        // HLP mode 5 (source-over), GT-only alpha test, implicit A8=255.
        ring_cmd(0x60,3); ring_write((alpha << 8) | 0x85); ring_write(0); ring_write(0);
        ring_cmd(0x63,2); ring_write(0); ring_write((1u<<19) | (4u<<16) | ref);
        draw();
    };
    int checked = 0;
    for (int step = 0; step < 4; ++step) {
        // Reuse the same addresses after a fence, a flush, then a hard reset.
        if (step == 2) issue_tex_flush();
        if (step == 3) gpu_init();
        for (int y = 0; y < H; ++y) for (int x = 0; x < W; ++x)
            sdram_write_u16_le(addr(x,y), tcbf_pattern(x+3*step,y+2*step));
        if (step != 0) layer(97, 97*255-1);
        layer(215, 215*255); // equality must reject
        if (step != 0) layer(139, 139*255-1);
        if (!submit_and_wait()) { check_fail("os30_alpha_and_reuse","blend timeout"); return; }
        for (int y = 0; y < H; ++y) for (int x = 0; x < W; ++x) {
            uint16_t got = sdram_read_u16_le(addr(x,y));
            uint16_t want = tcbf_pattern(x+3*step,y+2*step);
            if (step && covered[y][x]) want = source_over(139,source_over(97,want));
            ++checked;
            if (got != want) {
                char reason[144];
                snprintf(reason,sizeof reason,"step=%d (%d,%d) got=%04x expected=%04x",step,x,y,got,want);
                check_fail("os30_alpha_and_reuse",reason); return;
            }
        }
    }
    printf("  alpha coverage=%d checked=%d\n",n,checked);
    check_pass("os30_alpha_and_reuse");
}
