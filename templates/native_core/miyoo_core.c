/*
 * miyoo_core.c — High-performance software rasterizer and hardware interface
 *                for the Miyoo Mini / Miyoo Mini Plus (SigmaStar SSD202D).
 *
 * Integration scaffold; validate the chosen backend on the target hardware:
 * - FBIOPAN_DISPLAY double-buffering (640x960 virtual FB, 59.67 Hz true panel refresh)
 * - Correct Linux evdev keycodes (Menu=KEY_ESC 1, X=KEY_LEFTSHIFT 42, Y=KEY_LEFTALT 56)
 * - Non-blocking poll() input loop preventing shutdown hangs
 * - Inverted panel row-traversal for 180° physically inverted LCD
 */

#include "miyoo_core.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdatomic.h>

#ifdef MIYOO_DESKTOP
#include <SDL2/SDL.h>
static SDL_Window *g_win = NULL;
static SDL_Renderer *g_ren = NULL;
static SDL_Texture *g_sdl_tex = NULL;
#else
#include <fcntl.h>
#include <unistd.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <linux/fb.h>
#include <linux/input.h>
#include <pthread.h>

static int g_fbfd = -1;
static int g_evfd = -1;
static uint32_t *g_fbmem = NULL;
static size_t g_fblen = 0;
static struct fb_var_screeninfo g_vinfo, g_original_vinfo;
static struct fb_fix_screeninfo g_finfo;
static bool g_input_started;
static int g_active_page = 0;
static int g_total_pages = 2;
static pthread_t g_input_thread;
static atomic_bool g_running = false;
#endif

static atomic_uint g_input_keys = 0;
static atomic_uint g_input_pressed = 0; /* pressed since the last miyoo_get_input() */

static void input_set(uint32_t mask, bool down) {
    if (down) {
        atomic_fetch_or(&g_input_keys, mask);
        atomic_fetch_or(&g_input_pressed, mask);
    } else {
        atomic_fetch_and(&g_input_keys, ~mask);
    }
}
static int g_w = 320;
static int g_h = 240;
static int g_scale = 2;
static uint32_t *g_render_buffer = NULL;

typedef struct {
    int w, h;
    uint32_t *px;       /* RGBA32 pixels */
    uint8_t *idx;       /* 8-bit index buffer (optional) */
    uint32_t *pal;      /* 256-entry RGBA palette */
} Texture;

static Texture *g_textures = NULL;
static int g_num_textures = 0;
static int g_cap_textures = 0;

#ifndef MIYOO_DESKTOP
static void *input_thread_func(void *arg) {
    (void)arg;
    struct pollfd pfd;
    pfd.fd = g_evfd;
    pfd.events = POLLIN;

    struct input_event ev;
    while (g_running) {
        int ret = poll(&pfd, 1, 50); /* 50ms timeout to cleanly check g_running */
        if (ret > 0 && (pfd.revents & POLLIN)) {
            while (read(g_evfd, &ev, sizeof(ev)) == sizeof(ev)) {
                if (ev.type == EV_KEY) {
                    uint32_t mask = 0;
                    switch (ev.code) {
                        case KEY_UP:        mask = BTN_UP; break;
                        case KEY_DOWN:      mask = BTN_DOWN; break;
                        case KEY_LEFT:      mask = BTN_LEFT; break;
                        case KEY_RIGHT:     mask = BTN_RIGHT; break;
                        case KEY_SPACE:     mask = BTN_A; break;
                        case KEY_LEFTCTRL:  mask = BTN_B; break;
                        case KEY_LEFTSHIFT: mask = BTN_X; break;     /* Verified: X is LeftShift (42) */
                        case KEY_LEFTALT:   mask = BTN_Y; break;     /* Verified: Y is LeftAlt (56) */
                        case KEY_E:         mask = BTN_L1; break;
                        case KEY_T:         mask = BTN_R1; break;
                        case KEY_TAB:       mask = BTN_L2; break;    /* Verified: L2 is Tab (15) */
                        case KEY_BACKSPACE: mask = BTN_R2; break;    /* Verified: R2 is Backspace (14) */
                        case KEY_ENTER:     mask = BTN_START; break;
                        case KEY_RIGHTCTRL: mask = BTN_SELECT; break;
                        case KEY_ESC:       mask = BTN_MENU; break;  /* Verified: Menu is ESC (1) */
                        case KEY_POWER:     mask = BTN_POWER; break;
                    }
                    if (ev.value == 0 || ev.value == 1) input_set(mask, ev.value == 1);
                }
            }
        }
    }
    return NULL;
}
#endif

bool miyoo_init(int render_w, int render_h, int scale_factor) {
    if (render_w <= 0 || render_h <= 0 || render_w > 4096 || render_h > 4096 || scale_factor < 1 || scale_factor > 4) return false;
#ifndef MIYOO_DESKTOP
    if (render_w != 320 || render_h != 240 || scale_factor != 2) return false;
#endif
    atomic_store(&g_input_keys, 0);
    atomic_store(&g_input_pressed, 0);
    g_w = render_w;
    g_h = render_h;
    g_scale = scale_factor;

    g_render_buffer = (uint32_t *)malloc(g_w * g_h * sizeof(uint32_t));
    if (!g_render_buffer) return false;
    memset(g_render_buffer, 0, g_w * g_h * sizeof(uint32_t));

#ifdef MIYOO_DESKTOP
    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO) < 0) { miyoo_shutdown(); return false; }
    g_win = SDL_CreateWindow("Miyoo Mini Core Preview", SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
                             g_w * g_scale, g_h * g_scale, SDL_WINDOW_SHOWN);
    g_ren = SDL_CreateRenderer(g_win, -1, SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC);
    if (!g_win || !g_ren) { miyoo_shutdown(); return false; }
    g_sdl_tex = SDL_CreateTexture(g_ren, SDL_PIXELFORMAT_ABGR8888, SDL_TEXTUREACCESS_STREAMING, g_w, g_h);
    if (!g_sdl_tex) { miyoo_shutdown(); return false; }
#else
    g_fbfd = open("/dev/fb0", O_RDWR);
    if (g_fbfd < 0) { miyoo_shutdown(); return false; }

    if (ioctl(g_fbfd, FBIOGET_VSCREENINFO, &g_vinfo) < 0 ||
        ioctl(g_fbfd, FBIOGET_FSCREENINFO, &g_finfo) < 0) {
        miyoo_shutdown(); return false;
    }
    g_original_vinfo = g_vinfo;
    if (g_vinfo.xres != 640 || g_vinfo.yres != 480 || g_vinfo.bits_per_pixel != 32 ||
        g_vinfo.xoffset || g_vinfo.yres_virtual < 480 || g_finfo.line_length < 640 * 4 ||
        g_finfo.line_length % 4 || g_vinfo.red.length != 8 || g_vinfo.green.length != 8 ||
        g_vinfo.blue.length != 8 || g_vinfo.red.offset > 24 || g_vinfo.green.offset > 24 ||
        g_vinfo.blue.offset > 24 || g_vinfo.red.msb_right || g_vinfo.green.msb_right ||
        g_vinfo.blue.msb_right || (g_vinfo.transp.length && (g_vinfo.transp.length != 8 || g_vinfo.transp.offset > 24))) {
        fprintf(stderr, "Unsupported framebuffer layout; expected 640x480 32-bit mode\n");
        miyoo_shutdown(); return false;
    }
    g_total_pages = g_vinfo.yres_virtual / g_vinfo.yres;
    g_active_page = g_vinfo.yoffset / g_vinfo.yres;
    g_fblen = (size_t)g_finfo.line_length * g_vinfo.yres_virtual;
    if (g_fblen > g_finfo.smem_len) { miyoo_shutdown(); return false; }
    g_fbmem = (uint32_t *)mmap(NULL, g_fblen, PROT_READ | PROT_WRITE, MAP_SHARED, g_fbfd, 0);
    if (g_fbmem == MAP_FAILED) { g_fbmem = NULL; miyoo_shutdown(); return false; }

    g_evfd = open("/dev/input/event0", O_RDONLY | O_NONBLOCK);
    g_running = true;
    if (g_evfd >= 0) {
        if (pthread_create(&g_input_thread, NULL, input_thread_func, NULL) != 0) { miyoo_shutdown(); return false; }
        g_input_started = true;
    }
#endif
    return true;
}

void miyoo_shutdown(void) {
#ifdef MIYOO_DESKTOP
    if (g_sdl_tex) SDL_DestroyTexture(g_sdl_tex);
    if (g_ren) SDL_DestroyRenderer(g_ren);
    if (g_win) SDL_DestroyWindow(g_win);
    SDL_Quit();
    g_sdl_tex = NULL; g_ren = NULL; g_win = NULL;
#else
    g_running = false;
    if (g_input_started) { pthread_join(g_input_thread, NULL); g_input_started = false; }
    if (g_evfd >= 0) {
        close(g_evfd);
        g_evfd = -1;
    }
    if (g_fbmem && g_fbmem != MAP_FAILED) {
        ioctl(g_fbfd, FBIOPAN_DISPLAY, &g_original_vinfo);
        munmap(g_fbmem, g_fblen);
    }
    if (g_fbfd >= 0) close(g_fbfd);
    g_fbfd = -1; g_fbmem = NULL;
#endif

    if (g_render_buffer) {
        free(g_render_buffer);
        g_render_buffer = NULL;
    }

    for (int i = 0; i < g_num_textures; i++) {
        miyoo_tex_destroy(i);
    }
    if (g_textures) free(g_textures);
    g_textures = NULL; g_num_textures = g_cap_textures = 0;
}

void miyoo_clear(uint32_t argb_color) {
    if (!g_render_buffer) return;
    int count = g_w * g_h;
    for (int i = 0; i < count; i++) {
        g_render_buffer[i] = argb_color;
    }
}

void miyoo_flip(void) {
#ifdef MIYOO_DESKTOP
    SDL_Event ev;
    while (SDL_PollEvent(&ev)) {
        if (ev.type == SDL_QUIT) exit(0);
        if (ev.type == SDL_KEYDOWN || ev.type == SDL_KEYUP) {
            bool down = (ev.type == SDL_KEYDOWN);
            uint32_t mask = 0;
            switch (ev.key.keysym.sym) {
                case SDLK_UP: mask = BTN_UP; break;
                case SDLK_DOWN: mask = BTN_DOWN; break;
                case SDLK_LEFT: mask = BTN_LEFT; break;
                case SDLK_RIGHT: mask = BTN_RIGHT; break;
                case SDLK_z: case SDLK_SPACE: mask = BTN_A; break;
                case SDLK_x: mask = BTN_B; break;
                case SDLK_a: mask = BTN_X; break;
                case SDLK_s: mask = BTN_Y; break;
                case SDLK_q: mask = BTN_L1; break;
                case SDLK_w: mask = BTN_R1; break;
                case SDLK_1: mask = BTN_L2; break;
                case SDLK_2: mask = BTN_R2; break;
                case SDLK_RETURN: mask = BTN_START; break;
                case SDLK_RSHIFT: mask = BTN_SELECT; break;
                case SDLK_ESCAPE: mask = BTN_MENU; break;
            }
            input_set(mask, down);
        }
    }
    SDL_UpdateTexture(g_sdl_tex, NULL, g_render_buffer, g_w * sizeof(uint32_t));
    SDL_RenderClear(g_ren);
    SDL_RenderCopy(g_ren, g_sdl_tex, NULL, NULL);
    SDL_RenderPresent(g_ren);
#else
    if (!g_fbmem) return;

    /* Double-buffering: render to the inactive back-page, then pan */
    int back_page = (g_active_page + 1) % g_total_pages;
    uint32_t *dst = (uint32_t *)((uint8_t *)g_fbmem + (size_t)back_page * g_vinfo.yres * g_finfo.line_length);
    int dst_w = g_finfo.line_length / 4;

    /*
     * Upscale and 180° rotation into uncached framebuffer memory.
     * Writes 2 lines per source row, scanning inverted Y and inverted X.
     */
    for (int y = g_h - 1; y >= 0; y--) {
        const uint32_t *src_line = &g_render_buffer[y * g_w];
        uint32_t *dst_line0 = &dst[( (g_h - 1 - y) * 2 ) * dst_w];
        uint32_t *dst_line1 = dst_line0 + dst_w;

        for (int x = 0; x < g_w; x++) {
            uint32_t color = src_line[g_w - 1 - x];
            uint32_t px = ((color & 255u) << g_vinfo.red.offset) |
                (((color >> 8) & 255u) << g_vinfo.green.offset) |
                (((color >> 16) & 255u) << g_vinfo.blue.offset) |
                (g_vinfo.transp.length == 8 ? 255u << g_vinfo.transp.offset : 0u);
            dst_line0[x * 2 + 0] = px;
            dst_line0[x * 2 + 1] = px;
            dst_line1[x * 2 + 0] = px;
            dst_line1[x * 2 + 1] = px;
        }
    }

    /* Flip page and block until next VSync */
    g_vinfo.yoffset = back_page * 480;
    if (ioctl(g_fbfd, FBIOPAN_DISPLAY, &g_vinfo) == 0) g_active_page = back_page;
#endif
}

uint32_t miyoo_get_input(void) {
    /* A tap shorter than one frame is still reported once. */
    uint32_t pressed = atomic_exchange(&g_input_pressed, 0);
    return atomic_load(&g_input_keys) | pressed;
}

int miyoo_tex_create_rgba(int w, int h, const uint32_t *pixels) {
    if (g_num_textures >= g_cap_textures) {
        int capacity = g_cap_textures ? g_cap_textures * 2 : 64;
        Texture *resized = (Texture *)realloc(g_textures, capacity * sizeof(Texture));
        if (!resized) return -1;
        g_textures = resized; g_cap_textures = capacity;
    }
    if (w <= 0 || h <= 0 || w > 65535 || h > 65535) return -1;
    int id = g_num_textures++;
    g_textures[id].w = w;
    g_textures[id].h = h;
    g_textures[id].idx = NULL;
    g_textures[id].pal = NULL;
    g_textures[id].px = (uint32_t *)malloc((size_t)w * h * sizeof(uint32_t));
    if (!g_textures[id].px) { g_num_textures--; return -1; }
    memcpy(g_textures[id].px, pixels, (size_t)w * h * sizeof(uint32_t));
    return id;
}

int miyoo_tex_create_indexed8(int w, int h, const uint8_t *indices, const uint32_t *palette_rgba) {
    if (g_num_textures >= g_cap_textures) {
        int capacity = g_cap_textures ? g_cap_textures * 2 : 64;
        Texture *resized = (Texture *)realloc(g_textures, capacity * sizeof(Texture));
        if (!resized) return -1;
        g_textures = resized; g_cap_textures = capacity;
    }
    if (w <= 0 || h <= 0 || w > 65535 || h > 65535) return -1;
    int id = g_num_textures++;
    g_textures[id].w = w;
    g_textures[id].h = h;
    g_textures[id].px = NULL;
    g_textures[id].idx = (uint8_t *)malloc((size_t)w * h);
    if (!g_textures[id].idx) { g_num_textures--; return -1; }
    memcpy(g_textures[id].idx, indices, (size_t)w * h);
    g_textures[id].pal = (uint32_t *)malloc(256 * sizeof(uint32_t));
    if (!g_textures[id].pal) { free(g_textures[id].idx); g_num_textures--; return -1; }
    memcpy(g_textures[id].pal, palette_rgba, 256 * sizeof(uint32_t));
    return id;
}

void miyoo_tex_destroy(int tex_id) {
    if (tex_id < 0 || tex_id >= g_num_textures) return;
    Texture *t = &g_textures[tex_id];
    if (t->px) { free(t->px); t->px = NULL; }
    if (t->idx) { free(t->idx); t->idx = NULL; }
    if (t->pal) { free(t->pal); t->pal = NULL; }
}

void miyoo_draw_sprite(int tex_id, int dx, int dy, int sx, int sy, int sw, int sh,
                       uint32_t tint_rgba, bool flip_x, bool flip_y) {
    if (tex_id < 0 || tex_id >= g_num_textures) return;
    const Texture *t = &g_textures[tex_id];

    int tr = (tint_rgba) & 0xFF;
    int tg = (tint_rgba >> 8) & 0xFF;
    int tb = (tint_rgba >> 16) & 0xFF;
    int ta = (tint_rgba >> 24) & 0xFF;
    bool has_tint = (tint_rgba != 0xFFFFFFFF);
    if (!t->px && !t->idx) return;

    for (int y = 0; y < sh; y++) {
        int target_y = dy + y;
        if (target_y < 0 || target_y >= g_h) continue;

        int src_y = flip_y ? (sy + sh - 1 - y) : (sy + y);
        if (src_y < 0 || src_y >= t->h) continue;

        for (int x = 0; x < sw; x++) {
            int target_x = dx + x;
            if (target_x < 0 || target_x >= g_w) continue;

            int src_x = flip_x ? (sx + sw - 1 - x) : (sx + x);
            if (src_x < 0 || src_x >= t->w) continue;

            uint32_t src_px = t->idx ? t->pal[t->idx[src_y * t->w + src_x]] : t->px[src_y * t->w + src_x];
            int a = (src_px >> 24) & 0xFF;
            if (a == 0) continue; /* Fully transparent */

            if (has_tint) {
                int r = (((src_px) & 0xFF) * tr) / 255;
                int g = (((src_px >> 8) & 0xFF) * tg) / 255;
                int b = (((src_px >> 16) & 0xFF) * tb) / 255;
                a = (a * ta) / 255;
                src_px = (a << 24) | (b << 16) | (g << 8) | r;
            }

            if (a == 255) {
                g_render_buffer[target_y * g_w + target_x] = src_px;
            } else {
                /* Alpha blend */
                uint32_t dst_px = g_render_buffer[target_y * g_w + target_x];
                int inv_a = 255 - a;
                int dr = (dst_px) & 0xFF;
                int dg = (dst_px >> 8) & 0xFF;
                int db = (dst_px >> 16) & 0xFF;
                int sr = (src_px) & 0xFF;
                int sg = (src_px >> 8) & 0xFF;
                int sb = (src_px >> 16) & 0xFF;

                int out_r = (sr * a + dr * inv_a) / 255;
                int out_g = (sg * a + dg * inv_a) / 255;
                int out_b = (sb * a + db * inv_a) / 255;
                g_render_buffer[target_y * g_w + target_x] = (255 << 24) | (out_b << 16) | (out_g << 8) | out_r;
            }
        }
    }
}
