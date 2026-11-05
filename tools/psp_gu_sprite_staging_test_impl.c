/* Test implementation appended after the production PSP compositor code by
   test_psp_sprite_staging_c.py. The fake textures deliberately use the PSP
   renderer's power-of-two backing dimensions and padded pitch. */
struct SDL_Texture {
    int width, height, pitch, format;
    uint16_t *pixels;
    int locked;
    int blend_mode;
    Uint8 alpha;
};

static const char *test_sdl_error = "";
static SDL_Texture *test_render_target;
static SDL_Texture *test_copy_textures[64];
static Uint8 test_copy_alpha[64];
static unsigned test_copy_count;
static unsigned test_lock_calls;
static unsigned test_fail_lock_call;
static unsigned test_malloc_calls;
static unsigned test_fail_malloc_call;
SDL_Texture *SDL_CreateTexture(SDL_Renderer *renderer_arg, int format, int access,
                               int width, int height)
{
    SDL_Texture *texture;
    int backing_width = 1, backing_height = 1;
    (void)renderer_arg; (void)format; (void)access;
    while (backing_width < width) backing_width <<= 1;
    while (backing_height < height) backing_height <<= 1;
    texture = (SDL_Texture *)calloc(1, sizeof(*texture));
    if (!texture) return NULL;
    texture->format = format;
    texture->width = backing_width;
    texture->height = backing_height;
    texture->pitch = backing_width * (int)sizeof(uint16_t);
    texture->pixels = (uint16_t *)calloc((size_t)backing_width * backing_height,
                                         sizeof(uint16_t));
    if (!texture->pixels) { free(texture); return NULL; }
    texture->alpha = 255;
    return texture;
}
void SDL_DestroyTexture(SDL_Texture *texture)
{
    if (texture) { free(texture->pixels); free(texture); }
}
int SDL_SetTextureScaleMode(SDL_Texture *texture, int mode)
{ (void)texture; (void)mode; return 0; }
int SDL_SetTextureBlendMode(SDL_Texture *texture, int mode)
{ if (texture) texture->blend_mode = mode; return 0; }
int SDL_LockTexture(SDL_Texture *texture, const SDL_Rect *rect, void **pixels, int *pitch)
{
    (void)rect;
    test_lock_calls++;
    if (!texture || texture->locked || test_lock_calls == test_fail_lock_call) return -1;
    texture->locked = 1;
    *pixels = texture->pixels;
    *pitch = texture->pitch;
    return 0;
}
void SDL_UnlockTexture(SDL_Texture *texture)
{ if (texture) texture->locked = 0; }
void *SDL_malloc(size_t size) { test_malloc_calls++; if (test_malloc_calls == test_fail_malloc_call) return NULL; return malloc(size); }
void SDL_free(void *memory) { free(memory); }
void *SDL_realloc(void *memory, size_t size) { return realloc(memory, size); }
const char *SDL_GetError(void) { return test_sdl_error; }
int SDL_SetTextureAlphaMod(SDL_Texture *texture, Uint8 alpha)
{ if (texture) texture->alpha = alpha; return 0; }
int SDL_SetRenderTarget(SDL_Renderer *renderer_arg, SDL_Texture *texture)
{ (void)renderer_arg; test_render_target = texture; return 0; }
void SDL_RenderSetViewport(SDL_Renderer *renderer_arg, const SDL_Rect *rect)
{ (void)renderer_arg; (void)rect; }
void SDL_RenderSetClipRect(SDL_Renderer *renderer_arg, const SDL_Rect *rect)
{ (void)renderer_arg; (void)rect; }
int SDL_SetRenderDrawColor(SDL_Renderer *renderer_arg, Uint8 r, Uint8 g, Uint8 b, Uint8 a)
{ (void)renderer_arg; (void)r; (void)g; (void)b; (void)a; return 0; }
int SDL_RenderClear(SDL_Renderer *renderer_arg) { (void)renderer_arg; if (test_render_target) memset(test_render_target->pixels, 0, (size_t)test_render_target->width * test_render_target->height * 2); return 0; }
int SDL_RenderCopy(SDL_Renderer *renderer_arg, SDL_Texture *texture,
                   const SDL_Rect *source, const SDL_Rect *destination)
{ (void)renderer_arg; (void)source; (void)destination; if (test_copy_count < 64) { test_copy_textures[test_copy_count] = texture; test_copy_alpha[test_copy_count] = texture ? texture->alpha : 0; test_copy_count++; } return 0; }

static uint32_t test_rng_state = 0x6512ab39u;
static uint32_t test_random(void)
{
    test_rng_state ^= test_rng_state << 13;
    test_rng_state ^= test_rng_state >> 17;
    test_rng_state ^= test_rng_state << 5;
    return test_rng_state;
}

static uint16_t test_reference_color(const s32_video_gu_frame *frame,
                                     const s32_video_gu_surface *surface,
                                     uint16_t pixel)
{
    const unsigned index = (surface->palette_base +
        (((pixel >> surface->shift) & 0xfff0u) + (pixel & 0x0fu))) & 0x3fffu;
    const uint16_t color = frame->palette[index];
    const int red = psp_gu_clamp5((color & 31) + (int8_t)surface->offsets[0]);
    const int green = psp_gu_clamp5(((color >> 5) & 31) + (int8_t)surface->offsets[1]);
    const int blue = psp_gu_clamp5(((color >> 10) & 31) + (int8_t)surface->offsets[2]);
    return (uint16_t)(0x8000u | red | (green << 5) | (blue << 10));
}

static void test_actual_sprite_shadow_staging(void)
{
    static const unsigned shifts[4] = { 14, 13, 12, 11 };
    static const unsigned masks[4] = { 1, 3, 7, 15 };
    uint16_t palette[0x4000];
    uint16_t *sprites = (uint16_t *)malloc(S32_VIDEO_MAX_WIDTH * S32_VIDEO_HEIGHT * sizeof(uint16_t));
    bool rows[S32_VIDEO_HEIGHT];
    uint16_t row_left[S32_VIDEO_HEIGHT], row_right[S32_VIDEO_HEIGHT];
    s32_video_gu_surface surfaces[16];
    s32_video_gu_frame frame;
    psp_gu_sprite_box boxes[16], shadow_boxes[16];
    uint16_t *reference[16], *shadow_reference[16];

    assert(sprites);
    for (unsigned i = 0; i < 0x4000; i++) palette[i] = (uint16_t)(test_random() & 0x7fffu);
    for (unsigned group = 0; group < 16; group++) {
        reference[group] = (uint16_t *)calloc(S32_VIDEO_MAX_WIDTH * S32_VIDEO_HEIGHT, 2);
        shadow_reference[group] = (uint16_t *)calloc(S32_VIDEO_MAX_WIDTH * S32_VIDEO_HEIGHT, 2);
        assert(reference[group] && shadow_reference[group]);
    }
    memset(&frame, 0, sizeof(frame));
    frame.width = S32_VIDEO_MAX_WIDTH;
    frame.stride = S32_VIDEO_MAX_WIDTH;
    frame.left = 0; frame.right = S32_VIDEO_MAX_WIDTH - 1;
    frame.top = 0; frame.bottom = S32_VIDEO_HEIGHT - 1;
    frame.palette = palette;
    frame.sprites = sprites;
    frame.sprite_rows = rows;

    for (unsigned frame_number = 0; frame_number < 80; frame_number++) {
        const unsigned mode = frame_number % 4;
        const unsigned shift = shifts[mode];
        const unsigned group_mask = masks[mode];
        const unsigned group_count = group_mask + 1;
        frame.palette_epoch = frame_number + 1;
        frame.sprite_group_shift = (uint8_t)shift;
        frame.sprite_group_mask = (uint8_t)group_mask;
        frame.sprite_flips = (uint8_t)(test_random() & 3u);
        frame.sprite_bits = (uint16_t)(((1u << shift) - 1u) & 0x3fffu);
        frame.shadow_mask = (frame_number & 1u) ? 0x8000u : 0;
        frame.shadow_pen = (uint16_t)(0x7ffeu & frame.sprite_bits);
        memset(rows, 1, sizeof(rows));
        for (unsigned y = 0; y < S32_VIDEO_HEIGHT; y++) {
            row_left[y] = UINT16_MAX;
            row_right[y] = 0;
        }
        for (unsigned group = 0; group < 16; group++) {
            memset(&surfaces[group], 0, sizeof(surfaces[group]));
            surfaces[group].is_sprite = true;
            surfaces[group].index = (uint8_t)group;
            surfaces[group].palette_epoch = 1;
            surfaces[group].palette_base = (uint16_t)((group * 0x100u) & 0x3f00u);
            surfaces[group].shift = 0;
        }
        frame.surfaces = surfaces;
        frame.surface_count = (int)group_count;
        frame.sprite_left = row_left;
        frame.sprite_right = row_right;
        memset(sprites, 0xff, S32_VIDEO_MAX_WIDTH * S32_VIDEO_HEIGHT * sizeof(uint16_t));

        for (unsigned n = 0; n < 2500; n++) {
            const unsigned x = test_random() % S32_VIDEO_MAX_WIDTH;
            const unsigned y = test_random() % S32_VIDEO_HEIGHT;
            const unsigned group = test_random() % group_count;
            const unsigned kind = test_random() % 8;
            uint16_t pen = (uint16_t)(test_random() & frame.sprite_bits);
            uint16_t pixel;
            if (kind == 0) pen = frame.shadow_pen;
            if (kind <= 1)
                pixel = (uint16_t)((group << shift) | pen); /* explicit or bit-15 shadow */
            else
                pixel = (uint16_t)(0x8000u | (group << shift) | pen);
            if (kind == 1) pixel &= 0x7fffu;
            sprites[y * S32_VIDEO_MAX_WIDTH + x] = pixel;
        }
        for (unsigned y = 0; y < S32_VIDEO_HEIGHT; y++)
            for (unsigned x = 0; x < S32_VIDEO_MAX_WIDTH; x++)
                if (sprites[y * S32_VIDEO_MAX_WIDTH + x] != 0xffffu) {
                    if (row_left[y] == UINT16_MAX) row_left[y] = row_right[y] = (uint16_t)x;
                    else {
                        if (x < row_left[y]) row_left[y] = (uint16_t)x;
                        if (x > row_right[y]) row_right[y] = (uint16_t)x;
                    }
                }

        assert(psp_gu_prepare_sprite_groups(&frame, boxes, shadow_boxes));
        for (unsigned group = 0; group < group_count; group++) {
            memset(reference[group], 0, S32_VIDEO_MAX_WIDTH * S32_VIDEO_HEIGHT * 2);
            memset(shadow_reference[group], 0, S32_VIDEO_MAX_WIDTH * S32_VIDEO_HEIGHT * 2);
        }
        for (unsigned y = 0; y < S32_VIDEO_HEIGHT; y++) {
            const unsigned sy = (frame.sprite_flips & 2u) ? S32_VIDEO_HEIGHT - 1u - y : y;
            for (unsigned x = 0; x < S32_VIDEO_MAX_WIDTH; x++) {
                const unsigned sx = (frame.sprite_flips & 1u) ? S32_VIDEO_MAX_WIDTH - 1u - x : x;
                const uint16_t pixel = sprites[sy * S32_VIDEO_MAX_WIDTH + sx];
                unsigned group;
                bool shadow;
                if (pixel == 0xffffu) continue;
                group = (pixel >> shift) & group_mask;
                shadow = (((~pixel) & frame.shadow_mask) != 0) ||
                    ((pixel & 0x7fffu) != 0x7fffu &&
                     ((pixel & frame.sprite_bits & 0x7ffeu) == frame.shadow_pen));
                if (shadow)
                    shadow_reference[group][y * S32_VIDEO_MAX_WIDTH + x] = 0x8000u;
                else
                    reference[group][y * S32_VIDEO_MAX_WIDTH + x] =
                        test_reference_color(&frame, &surfaces[group], pixel & frame.sprite_bits);
            }
        }
        for (unsigned group = 0; group < group_count; group++) {
            const unsigned pair = group >> 1;
            const unsigned half = group & 1u;
            SDL_Texture *sprite_texture = psp_gu_sprite_atlases[pair];
            SDL_Texture *shadow_texture = psp_gu_shadow_atlases[pair];
            for (unsigned y = 0; y < S32_VIDEO_HEIGHT; y++) {
                for (unsigned x = 0; x < S32_VIDEO_MAX_WIDTH; x++) {
                    const size_t atlas_offset = (size_t)(half * S32_VIDEO_HEIGHT + y) *
                        (sprite_texture->pitch / 2) + x;
                    const size_t ref_offset = (size_t)y * S32_VIDEO_MAX_WIDTH + x;
                    assert(sprite_texture->pixels[atlas_offset] == reference[group][ref_offset]);
                    assert(shadow_texture->pixels[(size_t)(half * S32_VIDEO_HEIGHT + y) *
                        (shadow_texture->pitch / 2) + x] == shadow_reference[group][ref_offset]);
                }
            }
        }
    }
    assert(psp_gu_sprite_prepare_failures[PSP_GU_SPRITE_FAIL_POSITION_CAPACITY] == 0);
    assert(psp_gu_sprite_prepare_failures[PSP_GU_SPRITE_FAIL_POSITION_ALLOC] == 0);
    assert(psp_gu_sprite_position_count == 0 && psp_gu_sprite_position_capacity == 0);
    assert(psp_gu_sprite_position_allocations == 0);
    assert(psp_gu_sprite_previous_clear_texels != 0);
    assert(psp_gu_shadow_previous_clear_texels != 0);
    assert(psp_gu_sprite_scan_pixels < psp_gu_sprite_scan_candidates);

    /* An identical frame should retain the atlas texels and boxes without even
       locking a texture. This is the common idle/mostly-static sprite case. */
    {
        const unsigned locks_before = test_lock_calls;
        psp_gu_sprite_box reused[16], reused_shadow[16];
        assert(psp_gu_prepare_sprite_groups(&frame, reused, reused_shadow));
        assert(test_lock_calls == locks_before);
        assert(psp_gu_sprite_rows_reused != 0);
        for (unsigned group = 0; group < 16; group++) {
            assert(reused[group].used == boxes[group].used);
            assert(reused_shadow[group].used == shadow_boxes[group].used);
            if (boxes[group].used) {
                assert(reused[group].left == boxes[group].left);
                assert(reused[group].right == boxes[group].right);
                assert(reused[group].top == boxes[group].top);
                assert(reused[group].bottom == boxes[group].bottom);
            }
        }
    }

    /* Fail the second atlas lock while clearing old spans. The partial frame must
       invalidate all retained spans and force complete atlas clears on recovery. */
    surfaces[0].palette_epoch++;
    test_fail_lock_call = test_lock_calls + 2;
    assert(!psp_gu_prepare_sprite_groups(&frame, (psp_gu_sprite_box[16]){{0}},
                                         (psp_gu_sprite_box[16]){{0}}));
    test_fail_lock_call = 0;
    for (unsigned pair = 0; pair < PSP_GU_SPRITE_ATLAS_COUNT; pair++) {
        assert(!psp_gu_sprite_atlas_cleared[pair]);
        assert(!psp_gu_shadow_atlas_cleared[pair]);
        if (psp_gu_sprite_atlases[pair]) assert(!psp_gu_sprite_atlases[pair]->locked);
        if (psp_gu_shadow_atlases[pair]) assert(!psp_gu_shadow_atlases[pair]->locked);
    }
    {
        psp_gu_sprite_box recovered[16], recovered_shadow[16];
        assert(psp_gu_prepare_sprite_groups(&frame, recovered, recovered_shadow));
        for (unsigned group = 0; group < 16; group++) {
            const unsigned pair = group >> 1;
            const unsigned half = group & 1u;
            SDL_Texture *sprite_texture = psp_gu_sprite_atlases[pair];
            SDL_Texture *shadow_texture = psp_gu_shadow_atlases[pair];
            for (unsigned y = 0; y < S32_VIDEO_HEIGHT; y++)
                for (unsigned x = 0; x < S32_VIDEO_MAX_WIDTH; x++) {
                    const size_t atlas_offset = (size_t)(half * S32_VIDEO_HEIGHT + y) *
                        (sprite_texture->pitch / 2) + x;
                    const size_t ref_offset = (size_t)y * S32_VIDEO_MAX_WIDTH + x;
                    assert(sprite_texture->pixels[atlas_offset] == reference[group][ref_offset]);
                    assert(shadow_texture->pixels[(size_t)(half * S32_VIDEO_HEIGHT + y) *
                        (shadow_texture->pitch / 2) + x] == shadow_reference[group][ref_offset]);
                }
        }
    }
    for (unsigned group = 0; group < 16; group++) {
        free(reference[group]);
        free(shadow_reference[group]);
    }
    free(sprites);
}

static void test_direct_layer_lock_transaction(void)
{
    uint16_t *pixels[8];
    int strides[8];
    const uint32_t first_mask = (1u << 0) | (1u << 3) | (1u << 7);
    const uint32_t second_mask = (1u << 1) | (1u << 2) | (1u << 4);
    uint64_t success_before = psp_gu_direct_layer_locks;
    uint64_t failures_before = psp_gu_direct_layer_lock_failures;
    assert(psp_gu_layer_targets_lock(pixels, strides, first_mask, NULL));
    assert(psp_gu_direct_layer_locks == success_before + 1);
    for (unsigned layer = 0; layer < 8; layer++) {
        if (first_mask & (1u << layer)) {
            assert(pixels[layer] != NULL);
            assert(strides[layer] == S32_VIDEO_MAX_WIDTH);
            pixels[layer][7 * strides[layer] + 19] = (uint16_t)(0x8000u | layer);
            assert(!psp_gu_layer_textures[layer] || !psp_gu_layer_textures[layer]->locked);
        } else {
            assert(pixels[layer] == NULL);
            assert(strides[layer] == 0);
        }
    }
    psp_gu_layer_targets_unlock(NULL);

    /* Fail the second missing raw-buffer allocation. The transaction must release
       the first pending buffer and must not publish any partial target pointers. */
    test_fail_malloc_call = test_malloc_calls + 2;
    assert(!psp_gu_layer_targets_lock(pixels, strides, second_mask, NULL));
    test_fail_malloc_call = 0;
    assert(psp_gu_direct_layer_lock_failures == failures_before + 1);
    assert(psp_gu_layer_last_failure_stage == 1);
    for (unsigned layer = 0; layer < 8; layer++) {
        assert(pixels[layer] == NULL);
        assert(strides[layer] == 0);
    }

    assert(psp_gu_layer_targets_lock(pixels, strides, second_mask, NULL));
    psp_gu_layer_targets_unlock(NULL);
    for (unsigned layer = 0; layer < 8; layer++) {
        if (first_mask & (1u << layer)) assert(psp_gu_layer_raw_buffers[layer] != NULL);
        if (second_mask & (1u << layer)) assert(psp_gu_layer_raw_buffers[layer] != NULL);
    }
    for (unsigned layer = 0; layer < 8; layer++) {
        SDL_free(psp_gu_layer_raw_buffers[layer]);
        psp_gu_layer_raw_buffers[layer] = NULL;
    }
}

static void test_compositor_accepts_shadow_frame(void)
{
    uint16_t palette[0x4000];
    uint16_t *sprites = (uint16_t *)malloc(S32_VIDEO_MAX_WIDTH * S32_VIDEO_HEIGHT * sizeof(uint16_t));
    uint16_t *dummy_layer = (uint16_t *)calloc(S32_VIDEO_MAX_WIDTH * S32_VIDEO_HEIGHT, sizeof(uint16_t));
    bool rows[S32_VIDEO_HEIGHT];
    s32_video_gu_surface surfaces[2];
    s32_video_gu_frame frame;
    assert(sprites && dummy_layer);
    for (unsigned i = 0; i < 0x4000; i++) palette[i] = (uint16_t)(i & 0x7fffu);
    memset(sprites, 0xff, S32_VIDEO_MAX_WIDTH * S32_VIDEO_HEIGHT * sizeof(uint16_t));
    memset(rows, 1, sizeof(rows));
    sprites[10 * S32_VIDEO_MAX_WIDTH + 10] = 0x8001u; /* ordinary opaque sprite */
    sprites[10 * S32_VIDEO_MAX_WIDTH + 11] = 0x0002u; /* bit-15 shadow */
    memset(surfaces, 0, sizeof(surfaces));
    surfaces[0].pixels = dummy_layer;
    surfaces[0].stride = S32_VIDEO_MAX_WIDTH;
    surfaces[0].index = 7; /* opaque backdrop */
    surfaces[0].priority = 0;
    surfaces[1].is_sprite = true;
    surfaces[1].index = 0;
    surfaces[1].priority = 7;
    memset(&frame, 0, sizeof(frame));
    frame.width = S32_VIDEO_MAX_WIDTH;
    frame.stride = S32_VIDEO_MAX_WIDTH;
    frame.left = 0; frame.right = S32_VIDEO_MAX_WIDTH - 1;
    frame.top = 0; frame.bottom = S32_VIDEO_HEIGHT - 1;
    frame.palette = palette;
    frame.sprites = sprites;
    frame.sprite_rows = rows;
    frame.sprite_group_shift = 14;
    frame.sprite_group_mask = 0;
    frame.sprite_bits = 0x3fff;
    frame.shadow_mask = 0x8000;
    frame.shadow_pen = 0x3ffe;
    frame.surfaces = surfaces;
    frame.surface_count = 2;
    frame.layers_precolored = true;

    psp_gu_target = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_BGR565,
                                      SDL_TEXTUREACCESS_TARGET,
                                      S32_VIDEO_MAX_WIDTH, S32_VIDEO_HEIGHT);
    psp_gu_layer_textures[7] = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_ABGR1555,
                                                  SDL_TEXTUREACCESS_STREAMING,
                                                  S32_VIDEO_MAX_WIDTH, S32_VIDEO_HEIGHT);
    assert(psp_gu_target && psp_gu_layer_textures[7]);
    for (size_t i = 0; i < (size_t)S32_VIDEO_MAX_WIDTH * S32_VIDEO_HEIGHT; i++)
        psp_gu_layer_textures[7]->pixels[i] = 0x8000u | 31u; /* opaque red backdrop */
    test_copy_count = 0;
    assert(psp_gu_compose(&frame, NULL));
    assert(psp_gu_composed_frames == 1);
    assert(psp_gu_fallback_frames == 0);
    assert(test_copy_count == 3); /* backdrop, sprite group, shadow overlay */
    assert(test_copy_textures[0] == psp_gu_layer_textures[7]);
    assert(test_copy_textures[1] == psp_gu_sprite_atlases[0]);
    assert(test_copy_textures[2] == psp_gu_shadow_atlases[0]);
    assert(test_copy_alpha[1] == 255);
    assert(test_copy_alpha[2] == 127);
    assert(test_copy_textures[2]->alpha == 255); /* modulation restored after queued copy */

    /* An exactly unchanged frame reuses the persistent GE target without issuing
       another clear/copy sequence. A changed source sprite must invalidate it. */
    {
        const unsigned copies = test_copy_count;
        assert(psp_gu_compose(&frame, NULL));
        assert(psp_gu_cached_target_frames == 1);
        assert(psp_gu_composed_frames == 1);
        assert(test_copy_count == copies);
        sprites[10 * S32_VIDEO_MAX_WIDTH + 12] = 0x8003u;
        assert(psp_gu_compose(&frame, NULL));
        assert(psp_gu_cached_target_frames == 1);
        assert(psp_gu_composed_frames == 2);
        assert(test_copy_count > copies);
    }

    SDL_DestroyTexture(psp_gu_target); psp_gu_target = NULL;
    SDL_DestroyTexture(psp_gu_layer_textures[7]); psp_gu_layer_textures[7] = NULL;
    for (unsigned pair = 0; pair < PSP_GU_SPRITE_ATLAS_COUNT; pair++) {
        if (psp_gu_sprite_atlases[pair]) { SDL_DestroyTexture(psp_gu_sprite_atlases[pair]); psp_gu_sprite_atlases[pair] = NULL; }
        if (psp_gu_shadow_atlases[pair]) { SDL_DestroyTexture(psp_gu_shadow_atlases[pair]); psp_gu_shadow_atlases[pair] = NULL; }
        psp_gu_sprite_atlas_cleared[pair] = false;
        psp_gu_shadow_atlas_cleared[pair] = false;
    }
    memset(psp_gu_previous_sprite_spans, 0xff, sizeof(psp_gu_previous_sprite_spans));
    memset(psp_gu_previous_shadow_spans, 0xff, sizeof(psp_gu_previous_shadow_spans));
    psp_gu_sprite_spans_initialized = true;
    psp_gu_sprite_position_capacity = psp_gu_sprite_position_count = 0;
    free(sprites);
    free(dummy_layer);
}

int main(void)
{
    test_actual_sprite_shadow_staging();
    test_direct_layer_lock_transaction();
    test_compositor_accepts_shadow_frame();
    puts("PASS: actual PSP C sprite/shadow staging matches full-frame reference over 80 frames");
    puts("PASS: partial atlas-lock failure invalidates spans and full-clear recovery restores exact output");
    puts("PASS: direct layer locks return padded pitches and unwind partial failures");
    puts("PASS: compositor accepts shadow frame and submits backdrop, sprite, then half-alpha shadow");
    return 0;
}
