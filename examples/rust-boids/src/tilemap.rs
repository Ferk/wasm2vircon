//! Scroll the packed island map using tinted BIOS glyphs.
use crate::vircon as v;

static MAP: &[u8; 8192] = include_bytes!("island-map.bin");
static mut CAMERA_X: i32 = 0;
static mut CAMERA_Y: i32 = 0;
static mut SIZE: i32 = 16;

pub fn reset() {
    unsafe {
        CAMERA_X = 0;
        CAMERA_Y = 0;
        SIZE = 16;
    }
}

pub fn count() -> i32 {
    unsafe { SIZE }
}

pub fn set_count(n: i32) {
    unsafe {
        SIZE = n.clamp(4, 32);
    }
}

pub fn update() {
    unsafe {
        CAMERA_X = (CAMERA_X + 3) & 4095;
        CAMERA_Y = (CAMERA_Y + 1) & 4095;
    }
}

fn offset(camera: i32, size: i32) -> i32 {
    (camera & 15) * size / 16
}

pub fn cells() -> u32 {
    let (cx, cy, size) = unsafe { (CAMERA_X, CAMERA_Y, SIZE) };
    (((640 + offset(cx, size) + size - 1) / size) * ((360 + offset(cy, size) + size - 1) / size))
        as u32
}

fn glyph(x: i32, y: i32) {
    v::set_drawing_point(x, y);
    v::draw_region_zoomed();
}

pub fn draw() {
    let (cx, cy, size) = unsafe { (CAMERA_X, CAMERA_Y, SIZE) };
    v::select_texture(-1);
    v::set_drawing_scale(size as f32 / 10.0, size as f32 / 20.0);
    let mut row = cy >> 4;
    let mut y = -offset(cy, size);
    while y < 360 {
        let mut col = cx >> 4;
        let mut x = -offset(cx, size);
        while x < 640 {
            let cell = col & 255;
            let bits = MAP[((row & 255) * 32 + (cell >> 3)) as usize];
            let land = bits & (1 << (cell & 7)) != 0;
            v::select_region(if land { b'#' } else { b'.' } as i32);
            v::set_multiply_color(if land { 0xff64dc70u32 } else { 0xffffa05a } as i32);
            glyph(x, y);
            x += size;
            col += 1;
        }
        y += size;
        row += 1;
    }
    v::set_multiply_color(-1);
    v::select_region(b'v' as i32);
    for i in 0..16 {
        glyph(
            (i * 43 + cx) % (640 - size),
            80 + (i * 29 + cy) % (280 - size),
        );
    }
    v::set_drawing_scale(1.0, 1.0);
}
