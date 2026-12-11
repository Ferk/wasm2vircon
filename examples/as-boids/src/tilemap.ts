// Scroll the packed island map using tinted BIOS glyphs.
import * as v from "./vircon";
import { islandMap } from "./island_map";

@unmanaged class TilemapState { x: i32; y: i32; size: i32; }
const state = changetype<TilemapState>(memory.data(offsetof<TilemapState>()));

export function reset(): void { state.x = 0; state.y = 0; state.size = 16; }
export function count(): i32 { return state.size; }
export function setCount(n: i32): void { state.size = min(32, max(4, n)); }
export function update(): void {
  state.x = (state.x + 3) & 4095;
  state.y = (state.y + 1) & 4095;
}
function offset(camera: i32, size: i32): i32 { return (camera & 15) * size / 16; }
export function cells(): u32 {
  const size = state.size;
  return <u32>(((640 + offset(state.x, size) + size - 1) / size) *
    ((360 + offset(state.y, size) + size - 1) / size));
}
export function draw(): void {
  const size = state.size, cx = state.x, cy = state.y;
  v.selectTexture(-1);
  v.drawingScale(<f32>size / 10, <f32>size / 20);
  let row = cy >> 4;
  for (let y = -offset(cy, size); y < 360; y += size, ++row) {
    let col = cx >> 4;
    for (let x = -offset(cx, size); x < 640; x += size, ++col) {
      const cell = col & 255;
      const bits = load<u8>(islandMap + <usize>((row & 255) * 32 + (cell >> 3)));
      const land = (<i32>bits & (1 << (cell & 7))) != 0;
      v.selectRegion(land ? 35 : 46);
      v.multiplyColor(land ? 0xff64dc70 : 0xffffa05a);
      v.drawRegionZoomedAt(x, y);
    }
  }
  v.multiplyColor(v.WHITE);
  v.selectRegion(118);
  for (let i = 0; i < 16; ++i)
    v.drawRegionZoomedAt((i * 43 + cx) % (640 - size), 80 + (i * 29 + cy) % (280 - size));
  v.drawingScale(1, 1);
}
