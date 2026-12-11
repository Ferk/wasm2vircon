/* Scrolling BIOS glyph workload. Zoom is expressed as tile width in pixels. */
#ifndef BENCHMARK_TILEMAP_H
#define BENCHMARK_TILEMAP_H

void reset_tilemap(void);
int get_tile_size(void);
unsigned get_visible_tile_count(void);
void set_tile_size(int size);
void update_tilemap(void);
void draw_tilemap(void);

#endif
