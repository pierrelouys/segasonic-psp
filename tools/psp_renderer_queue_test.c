/* SPDX-License-Identifier: BSD-3-Clause */
#include "renderer_queue.h"

/* Keep assertions active when this host test is compiled with Release/NDEBUG. */
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>
#include <stdio.h>
#include <string.h>

typedef struct mock_backend
{
    unsigned calls;
    unsigned begins;
    unsigned ends;
    unsigned fail_at;
    bool fail_begin;
    bool fail_end;
    uint8_t priorities[S32_PSP_RENDER_QUEUE_CAPACITY];
} mock_backend;

static bool mock_begin(void *userdata)
{
    mock_backend *mock = (mock_backend *)userdata;
    mock->begins++;
    return !mock->fail_begin;
}

static bool mock_end(void *userdata)
{
    mock_backend *mock = (mock_backend *)userdata;
    mock->ends++;
    return !mock->fail_end;
}

static bool mock_submit(void *userdata, const s32_psp_draw_command *command)
{
    mock_backend *mock = (mock_backend *)userdata;
    if (mock->fail_at && mock->calls + 1 == mock->fail_at) return false;
    mock->priorities[mock->calls] = command->priority;
    mock->calls++;
    return true;
}

static s32_psp_draw_command make_external_command(const void *texture,
    int source_x, unsigned priority)
{
    s32_psp_draw_command command;
    memset(&command, 0, sizeof(command));
    command.texture.handle = texture;
    command.texture.flags = S32_PSP_TEXTURE_EXTERNAL;
    command.source = (s32_psp_rect){ source_x, 0, 16, 16 };
    command.destination = (s32_psp_rect){ source_x, 0, 16, 16 };
    command.alpha = 255;
    command.priority = (uint8_t)priority;
    return command;
}

static void test_validation(void)
{
    s32_psp_draw_queue queue = {0};
    int texture = 0;
    s32_psp_draw_command command = make_external_command(&texture, 0, 0);
    assert(s32_psp_draw_queue_push(&queue, &command));
    command.texture.handle = NULL;
    assert(!s32_psp_draw_queue_push(&queue, &command));
    command = make_external_command(&texture, 0, 0);
    command.destination.w = 0;
    assert(!s32_psp_draw_queue_push(&queue, &command));
    command = make_external_command(&texture, 0, 0);
    command.flags = S32_PSP_DRAW_CLIP;
    command.clip = (s32_psp_rect){0, 0, 0, 20};
    assert(!s32_psp_draw_queue_push(&queue, &command));
    command = make_external_command(&texture, 0, 0);
    command.flags = 0x80u;
    assert(!s32_psp_draw_queue_push(&queue, &command));
    assert(queue.count == 1);
    assert(queue.rejected == 4);
}

static void test_order_and_stats(void)
{
    s32_psp_draw_queue queue = {0};
    s32_psp_draw_stats stats = {0};
    mock_backend mock = {0};
    s32_psp_draw_backend backend = { &mock, mock_begin, mock_submit, mock_end };
    int texture_a = 0, texture_b = 0;
    s32_psp_draw_command command = make_external_command(&texture_a, 0, 4);
    assert(s32_psp_draw_queue_push(&queue, &command));
    command = make_external_command(&texture_a, 16, 5);
    assert(s32_psp_draw_queue_push(&queue, &command));
    command = make_external_command(&texture_b, 32, 6);
    assert(s32_psp_draw_queue_push(&queue, &command));
    command.palette_epoch = 1;
    assert(s32_psp_draw_queue_push(&queue, &command));
    assert(s32_psp_draw_queue_flush(&queue, &backend, &stats));
    assert(queue.count == 0);
    assert(mock.calls == 4);
    assert(mock.priorities[0] == 4 && mock.priorities[1] == 5 &&
        mock.priorities[2] == 6 && mock.priorities[3] == 6);
    assert(stats.commands == 4);
    assert(stats.batches == 3); /* priority boundaries are distinct batches */
    assert(stats.texture_changes == 1);
    assert(stats.palette_changes == 0);
    assert(stats.queue_high_water == 4);
    assert(stats.last_queue_count == 4);
    assert(mock.begins == 1 && mock.ends == 1);
}

static void test_palette_and_failure(void)
{
    s32_psp_draw_queue queue = {0};
    s32_psp_draw_stats stats = {0};
    mock_backend mock = {0};
    s32_psp_draw_backend backend = { &mock, mock_begin, mock_submit, mock_end };
    uint16_t palette[16] = {0};
    int texture = 0;
    s32_psp_draw_command command = make_external_command(&texture, 0, 1);
    command.palette = palette;
    command.palette_entries = 16;
    command.palette_epoch = 1;
    assert(s32_psp_draw_queue_push(&queue, &command));
    command.source.x = 16;
    command.palette_epoch = 2;
    assert(s32_psp_draw_queue_push(&queue, &command));
    assert(s32_psp_draw_queue_flush(&queue, &backend, &stats));
    assert(queue.count == 0);
    assert(stats.commands == 2);
    assert(stats.palette_changes == 1);
    assert(stats.batches == 2);

    command = make_external_command(&texture, 0, 1);
    assert(s32_psp_draw_queue_push(&queue, &command));
    command.source.x = 16;
    assert(s32_psp_draw_queue_push(&queue, &command));
    mock.fail_at = mock.calls + 2;
    assert(!s32_psp_draw_queue_flush(&queue, &backend, &stats));
    assert(queue.count == 2); /* retained for diagnosis; partial backend work is not transactional */
    assert(stats.commands == 3);
    assert(stats.submit_failures == 1);
    assert(mock.ends == 2); /* end() is called even after submit failure */
    s32_psp_draw_queue_reset(&queue); /* caller takes its reference-renderer fallback */
}

static void test_backend_lifecycle_failures(void)
{
    s32_psp_draw_queue queue = {0};
    s32_psp_draw_stats stats = {0};
    mock_backend mock = {0};
    s32_psp_draw_backend backend = { &mock, mock_begin, mock_submit, mock_end };
    int texture = 0;
    s32_psp_draw_command command = make_external_command(&texture, 0, 1);
    assert(s32_psp_draw_queue_push(&queue, &command));

    mock.fail_begin = true;
    assert(!s32_psp_draw_queue_flush(&queue, &backend, &stats));
    assert(mock.begins == 1 && mock.ends == 0 && mock.calls == 0);
    assert(stats.begin_failures == 1 && queue.count == 1);

    mock.fail_begin = false;
    mock.fail_end = true;
    assert(!s32_psp_draw_queue_flush(&queue, &backend, &stats));
    assert(mock.begins == 2 && mock.ends == 1 && mock.calls == 1);
    assert(stats.end_failures == 1 && queue.count == 1);
}

static void test_capacity(void)
{
    s32_psp_draw_queue queue = {0};
    int texture = 0;
    s32_psp_draw_command command = make_external_command(&texture, 0, 0);
    for (unsigned i = 0; i < S32_PSP_RENDER_QUEUE_CAPACITY; i++)
        assert(s32_psp_draw_queue_push(&queue, &command));
    assert(queue.high_water == S32_PSP_RENDER_QUEUE_CAPACITY);
    assert(!s32_psp_draw_queue_push(&queue, &command));
    assert(queue.count == S32_PSP_RENDER_QUEUE_CAPACITY);
    assert(queue.rejected == 1);
    s32_psp_draw_queue_reset(&queue);
    assert(queue.count == 0 && queue.high_water == 0 && queue.rejected == 0);
}

static void test_native_texture_requirements(void)
{
    s32_psp_draw_queue queue = {0};
    uint8_t pixels4[128];
    uint8_t pixels8[256];
    uint16_t palette4[17];
    uint16_t palette8[257];
    s32_psp_draw_command command = make_external_command(NULL, 0, 0);
    command.texture.flags = S32_PSP_TEXTURE_SWIZZLED;
    command.texture.pixels = pixels4;
    command.texture.data_size = sizeof(pixels4);
    command.texture.width = 16;
    command.texture.height = 16;
    command.texture.storage_width = 16;
    command.texture.storage_height = 16;
    command.texture.format = S32_PSP_TEXTURE_PSM_T4;
    assert(!s32_psp_draw_queue_push(&queue, &command)); /* indexed needs a CLUT */
    command.palette = palette4;
    command.palette_entries = 16;
    assert(s32_psp_draw_queue_push(&queue, &command));
    command.source.x = 15;
    command.source.w = 2;
    assert(!s32_psp_draw_queue_push(&queue, &command)); /* logical source bounds */
    command.source.x = 0;
    command.source.w = 16;
    command.palette_entries = 17;
    assert(!s32_psp_draw_queue_push(&queue, &command)); /* T4 CLUT domain is 16 */

    s32_psp_draw_queue_reset(&queue);
    command.palette = palette8;
    command.palette_entries = 256;
    command.texture.pixels = pixels8;
    command.texture.data_size = sizeof(pixels8);
    command.texture.format = S32_PSP_TEXTURE_PSM_T8;
    assert(s32_psp_draw_queue_push(&queue, &command));
    command.palette_entries = 257;
    assert(!s32_psp_draw_queue_push(&queue, &command)); /* T8 CLUT domain is 256 */
}

int main(void)
{
    test_validation();
    test_order_and_stats();
    test_palette_and_failure();
    test_backend_lifecycle_failures();
    test_capacity();
    test_native_texture_requirements();
    puts("PSP renderer command queue: validation, priority order, batching stats, lifecycle cleanup, failure retention, capacity, native texture metadata: PASS");
    return 0;
}
