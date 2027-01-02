// Shared by the desktop and the taskbar.

// Icons are drawn as premultiplied alpha. Some come without it (bright speckles) or with
// no alpha at all, so they are put right here.
static void fix_alpha(HBITMAP image) {
    BITMAP b;
    if (!image || !GetObjectW(image, sizeof b, &b) || b.bmBitsPixel != 32 || b.bmWidth <= 0 ||
        b.bmWidth > 512 || abs(b.bmHeight) > 512)
        return;
    int w = b.bmWidth, h = abs(b.bmHeight);
    BITMAPINFO info = { .bmiHeader = { sizeof(BITMAPINFOHEADER), w, -h, 1, 32, BI_RGB, 0, 0, 0, 0, 0 } };
    uint8_t *pixels = malloc((size_t)w * h * 4);
    HDC dc = GetDC(NULL);
    if (pixels && GetDIBits(dc, image, 0, (UINT)h, pixels, &info, DIB_RGB_COLORS) == h) {
        bool any_alpha = false, straight = false;
        for (uint8_t *p = pixels, *end = pixels + (size_t)w * h * 4; p < end; p += 4) {
            if (p[3]) any_alpha = true;
            if (p[0] > p[3] || p[1] > p[3] || p[2] > p[3]) straight = true;
        }
        if (straight) {
            for (uint8_t *p = pixels, *end = pixels + (size_t)w * h * 4; p < end; p += 4) {
                if (!any_alpha) p[3] = 255;
                else
                    for (int k = 0; k < 3; k++) p[k] = (uint8_t)((p[k] * p[3] + 127) / 255);
            }
            SetDIBits(dc, image, 0, (UINT)h, pixels, &info, DIB_RGB_COLORS);
        }
    }
    ReleaseDC(NULL, dc);
    free(pixels);
}
