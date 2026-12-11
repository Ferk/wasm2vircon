//! Scroll the packed island map using tinted BIOS glyphs.
const v = @import("vircon.zig");
const map = @embedFile("island-map.bin");
var camera: [2]i32 = .{ 0, 0 };
var size: i32 = 16;

pub fn reset() void {
    camera = .{ 0, 0 };
    size = 16;
}

pub fn count() i32 {
    return size;
}

pub fn setCount(n: i32) void {
    size = @min(32, @max(4, n));
}

pub fn update() void {
    camera = .{ (camera[0] + 3) & 4095, (camera[1] + 1) & 4095 };
}

fn offset(axis: usize) i32 {
    return @divTrunc((camera[axis] & 15) * size, 16);
}

pub fn cells() u32 {
    return @intCast(@divTrunc(640 + offset(0) + size - 1, size) *
        @divTrunc(360 + offset(1) + size - 1, size));
}

pub fn draw() void {
    const pixels: f32 = @floatFromInt(size);
    v.selectTexture(-1);
    v.setDrawingScale(pixels / 10, pixels / 20);
    var row = camera[1] >> 4;
    var y = -offset(1);
    while (y < 360) : ({
        y += size;
        row += 1;
    }) {
        var col = camera[0] >> 4;
        var x = -offset(0);
        while (x < 640) : ({
            x += size;
            col += 1;
        }) {
            const cell = col & 255;
            const bits = map[@intCast((row & 255) * 32 + (cell >> 3))];
            const land = (bits & (@as(u8, 1) << @as(u3, @truncate(@as(u32, @intCast(cell)))))) != 0;
            v.selectRegion(if (land) '#' else '.');
            v.setMultiplyColor(if (land) @bitCast(@as(u32, 0xff64dc70)) else @bitCast(@as(u32, 0xffffa05a)));
            v.drawRegionZoomedAt(x, y);
        }
    }
    v.setMultiplyColor(v.color_white);
    v.selectRegion('v');
    for (0..16) |i| {
        const n: i32 = @intCast(i);
        v.drawRegionZoomedAt(@rem(n * 43 + camera[0], 640 - size), 80 + @rem(n * 29 + camera[1], 280 - size));
    }
    v.setDrawingScale(1, 1);
}
