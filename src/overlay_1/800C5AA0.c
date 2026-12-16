extern s32 D_800E1F70, D_800E1F6C, D_800E1F68, D_800E1F44, D_800E4990, D_800E4A9C; extern s32 D_800E1F48[8]; extern s32 D_800E4858[8], D_800E4878[8]; extern f32 D_800E1F78; void func_800C3A44(s32, s32); void func_800C5AA0(s32 a) {
    s32 i, j, n, v;
    for (i = 0; i < D_800E1F70; i++) {
        if (D_800E4858[i] == D_800E1F6C) break;
    }
#ifdef TARGET_PC
    /* Updates can outrun draws. If the outgoing animation ends before the destination's
       six draws of deferred cleanup, keep it pending until 800C5C9C retires that entry.
       Otherwise the cache hit clears the target but leaves phase 2 to switch again. */
    if (i < D_800E1F70 && D_800E4990 == 0 && D_800E4A9C == 2) {
        D_800E1F78 = 0.0f;
        return;
    }
#endif
    D_800E1F44 = D_800E1F68;
    if (D_800E1F48[0] == D_800E1F6C) {
        for (j = 0; j < 7; j++) D_800E1F48[j] = D_800E1F48[j + 1];
        D_800E1F48[7] = 0;
    }  else {
        for (j = 7; j > 0; j--) D_800E1F48[j] = D_800E1F48[j - 1];
        D_800E1F48[0] = D_800E1F68;
    }
    n = D_800E1F70;
    if (i < n) {
        v = D_800E1F6C;
        D_800E1F6C = 0;
        D_800E1F70--;
        D_800E1F68 = v;
        for (j = i; j < D_800E1F70; j++) {
            D_800E4858[j] = D_800E4858[j + 1];
            D_800E4878[j] = D_800E4878[j + 1];
        }
    }  else {
        D_800E1F70 = n + 1;
        D_800E4858[n] = D_800E1F68;
        D_800E4878[n] = 0;
        D_800E1F68 = D_800E1F6C;
        D_800E1F6C = 0;
        func_800C3A44(a, D_800E1F68);
    }
    if (D_800E4990 != 0) {
        D_800E4A9C = 0;
        D_800E4990 = 0;
        D_800E1F78 = 1.0f;
    }
}
