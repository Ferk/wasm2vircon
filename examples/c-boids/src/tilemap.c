/* Scrolling island tile draws with the BIOS font. */
#include <vircon.h>

#include "tilemap.h"
#include "workload.h"

#include "island-map.inc"

enum { MAP_SIDE = 256, MAP_MASK = MAP_SIDE - 1, MIN_TILE = 4, MAX_TILE = 32 };
static unsigned camera_x, camera_y;
static int tile_size;

/* Restart the same camera path without regenerating the map on the console. */
void reset_tilemap(void)
{
    camera_x = camera_y = 0;
    tile_size = 16;
}

/* Return the square tile size shown by the shared HUD. */
int get_tile_size(void) { return tile_size; }

/* Clamp zoom to the supported interactive range. */
void set_tile_size(int size)
{
    tile_size = size < MIN_TILE ? MIN_TILE : (size > MAX_TILE ? MAX_TILE : size);
}

/* Move by a fixed fraction of a tile per update, independent of zoom. */
void update_tilemap(void)
{
    camera_x = (camera_x + 3u) & (MAP_SIDE * 16u - 1u);
    camera_y = (camera_y + 1u) & (MAP_SIDE * 16u - 1u);
}

/* Include partially visible cells along the scrolling edges. */
unsigned get_visible_tile_count(void)
{
    unsigned size = (unsigned)tile_size;
    unsigned x_offset = (camera_x & 15u) * size / 16u;
    unsigned y_offset = (camera_y & 15u) * size / 16u;
    return ((640u + x_offset + size - 1u) / size) *
           ((360u + y_offset + size - 1u) / size);
}

/* Render packed map cells and overlay a fixed number of moving glyphs. */
void draw_tilemap(void)
{
    int size = tile_size;
    int start_x = -(int)((camera_x & 15u) * (unsigned)size / 16u);
    int start_y = -(int)((camera_y & 15u) * (unsigned)size / 16u);
    select_texture(-1);
    set_drawing_scale((float)size / 10.0f, (float)size / 20.0f);
    unsigned row = camera_y >> 4;
    for (int y = start_y; y < 360; y += size, ++row) {
        const unsigned char *tiles = island_map[row & MAP_MASK];
        unsigned column = camera_x >> 4;
        for (int x = start_x; x < 640; x += size, ++column) {
            unsigned cell = column & MAP_MASK;
            unsigned land_bits = tiles[cell >> 3];
            int land = (land_bits & (1u << (cell & 7u))) != 0;
            select_region(land ? '#' : '.');
            set_multiply_color(land ? make_color_rgb(112, 220, 100) : make_color_rgb(90, 160, 255));
            draw_region_zoomed_at(x, y);
        }
    }

    set_multiply_color(color_white);
    select_region('v');
    for (unsigned i = 0; i < 16; ++i) {
        int x = (int)((i * 43u + camera_x) % (unsigned)(640 - size));
        int y = 80 + (int)((i * 29u + camera_y) % (unsigned)(280 - size));
        draw_region_zoomed_at(x, y);
    }
    set_drawing_scale(1.0f, 1.0f);
}

/* Register the workload's presentation, controls, and timed cases. */
const Workload tilemap_workload = {
    .name = "Tilemap",
    .parameter_label = "Tile px:",
    .vertical_step = 2,
    .hud_first = 0,
    .tour_values = {16, 8},
    .reset = reset_tilemap,
    .get_parameter = get_tile_size,
    .set_parameter = set_tile_size,
    .update = update_tilemap,
    .draw = draw_tilemap,
    .detail_label = "Cells:",
    .get_detail = get_visible_tile_count,
};
