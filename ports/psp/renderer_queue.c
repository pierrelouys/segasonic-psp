/* SPDX-License-Identifier: BSD-3-Clause */
#include "renderer_queue.h"

#include <string.h>

static bool rect_valid(const s32_psp_rect *rect)
{
    return rect->w > 0 && rect->h > 0;
}

static bool power_of_two(uint16_t value)
{
    return value && (value & (uint16_t)(value - 1u)) == 0;
}

static bool command_valid(const s32_psp_draw_command *command)
{
    const s32_psp_texture_ref *texture;
    size_t bytes_per_pixel = 0;
    size_t minimum_size;
    if (!command) return false;
    texture = &command->texture;
    if (!texture->handle && !texture->pixels) return false;
    if (!rect_valid(&command->source) || !rect_valid(&command->destination)) return false;
    if (command->flags & (uint8_t)~(S32_PSP_DRAW_CLIP | S32_PSP_DRAW_FLIP_X |
        S32_PSP_DRAW_FLIP_Y | S32_PSP_DRAW_TRANSPARENT_ZERO)) return false;
    if ((command->flags & S32_PSP_DRAW_CLIP) && !rect_valid(&command->clip)) return false;
    if (command->blend > S32_PSP_BLEND_SUBTRACT) return false;
    if (texture->format > S32_PSP_TEXTURE_RGBA8888) return false;
    if (texture->flags & (uint8_t)~(S32_PSP_TEXTURE_SWIZZLED | S32_PSP_TEXTURE_EXTERNAL | S32_PSP_TEXTURE_SPRITES)) return false;
    if (!(texture->flags & S32_PSP_TEXTURE_EXTERNAL))
    {
        if (!texture->pixels || !texture->data_size || !texture->width || !texture->height ||
            texture->storage_width < texture->width || texture->storage_height < texture->height ||
            texture->storage_width > 512 || texture->storage_height > 512 ||
            !power_of_two(texture->storage_width) || !power_of_two(texture->storage_height) ||
            command->source.x < 0 || command->source.y < 0 ||
            (uint32_t)command->source.x + (uint32_t)command->source.w > texture->width ||
            (uint32_t)command->source.y + (uint32_t)command->source.h > texture->height)
            return false;
        switch ((s32_psp_texture_format)texture->format)
        {
        case S32_PSP_TEXTURE_PSM_T4:
            if (!command->palette || !command->palette_entries || command->palette_entries > 16 ||
                (texture->storage_width & 1u))
                return false;
            minimum_size = (size_t)texture->storage_width * texture->storage_height / 2u;
            break;
        case S32_PSP_TEXTURE_PSM_T8:
            if (!command->palette || !command->palette_entries || command->palette_entries > 256)
                return false;
            minimum_size = (size_t)texture->storage_width * texture->storage_height;
            break;
        case S32_PSP_TEXTURE_ABGR1555:
        case S32_PSP_TEXTURE_BGR565:
            bytes_per_pixel = 2;
            minimum_size = (size_t)texture->storage_width * texture->storage_height * bytes_per_pixel;
            break;
        case S32_PSP_TEXTURE_RGBA8888:
            bytes_per_pixel = 4;
            minimum_size = (size_t)texture->storage_width * texture->storage_height * bytes_per_pixel;
            break;
        default:
            return false;
        }
        if (minimum_size > texture->data_size) return false;
    }
    return true;
}

void s32_psp_draw_queue_reset(s32_psp_draw_queue *queue)
{
    if (!queue) return;
    queue->count = 0;
    queue->high_water = 0;
    queue->rejected = 0;
}

bool s32_psp_draw_queue_push(s32_psp_draw_queue *queue,
    const s32_psp_draw_command *command)
{
    if (!queue || !command_valid(command))
    {
        if (queue) queue->rejected++;
        return false;
    }
    if (queue->count >= S32_PSP_RENDER_QUEUE_CAPACITY)
    {
        queue->rejected++;
        return false;
    }
    queue->commands[queue->count++] = *command;
    if (queue->count > queue->high_water) queue->high_water = queue->count;
    return true;
}

static bool same_texture_state(const s32_psp_draw_command *a,
    const s32_psp_draw_command *b)
{
    const s32_psp_texture_ref *ta = &a->texture;
    const s32_psp_texture_ref *tb = &b->texture;
    return ta->handle == tb->handle && ta->pixels == tb->pixels &&
        ta->data_size == tb->data_size && ta->width == tb->width &&
        ta->height == tb->height && ta->storage_width == tb->storage_width &&
        ta->storage_height == tb->storage_height && ta->format == tb->format &&
        ta->flags == tb->flags;
}

static bool same_palette_state(const s32_psp_draw_command *a,
    const s32_psp_draw_command *b)
{
    if (a->palette != b->palette) return false;
    if (!a->palette) return true;
    return a->palette_epoch == b->palette_epoch &&
        a->palette_entries == b->palette_entries && a->palette_base == b->palette_base &&
        a->palette_shift == b->palette_shift && a->palette_mask == b->palette_mask;
}

static bool same_batch_state(const s32_psp_draw_command *a,
    const s32_psp_draw_command *b)
{
    if (!same_texture_state(a, b) || !same_palette_state(a, b) ||
        a->priority != b->priority || a->blend != b->blend ||
        a->alpha != b->alpha || a->flags != b->flags)
        return false;
    if (a->flags & S32_PSP_DRAW_CLIP)
        return a->clip.x == b->clip.x && a->clip.y == b->clip.y &&
            a->clip.w == b->clip.w && a->clip.h == b->clip.h;
    return true;
}

bool s32_psp_draw_queue_flush(s32_psp_draw_queue *queue,
    const s32_psp_draw_backend *backend, s32_psp_draw_stats *stats)
{
    const s32_psp_draw_command *previous = NULL;
    bool submit_ok = true;
    bool end_ok;
    if (!queue || !backend || !backend->begin || !backend->submit || !backend->end || !stats)
        return false;
    stats->last_queue_count = queue->count;
    if (queue->high_water > stats->queue_high_water)
        stats->queue_high_water = queue->high_water;
    if (!backend->begin(backend->userdata))
    {
        stats->begin_failures++;
        return false;
    }
    for (uint32_t i = 0; i < queue->count; i++)
    {
        const s32_psp_draw_command *command = &queue->commands[i];
        if (!backend->submit(backend->userdata, command))
        {
            stats->submit_failures++;
            submit_ok = false;
            break;
        }
        stats->commands++;
        if (!previous || !same_batch_state(previous, command))
            stats->batches++;
        if (previous && !same_texture_state(previous, command))
            stats->texture_changes++;
        if (previous && !same_palette_state(previous, command))
            stats->palette_changes++;
        previous = command;
    }
    /* end() is mandatory after a successful begin(), including submit failure. */
    end_ok = backend->end(backend->userdata);
    if (!end_ok) stats->end_failures++;
    if (!submit_ok || !end_ok) return false;
    queue->count = 0;
    return true;
}
