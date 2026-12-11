// Scroll the packed island map using tinted BIOS glyphs.
package main

var islandX, islandY, tileSize int32

func resetTilemap() { islandX, islandY, tileSize = 0, 0, 16 }

func setTileSize(n int32) {
	if n < 4 {
		n = 4
	}
	if n > 32 {
		n = 32
	}
	tileSize = n
}

func updateTilemap() {
	islandX = (islandX + 3) & 4095
	islandY = (islandY + 1) & 4095
}

func tileOffset(camera int32) int32 { return (camera & 15) * tileSize / 16 }

func visibleTileCount() uint32 {
	return uint32(((640 + tileOffset(islandX) + tileSize - 1) / tileSize) *
		((360 + tileOffset(islandY) + tileSize - 1) / tileSize))
}

func drawTilemap() {
	size := tileSize
	virconGPUSelectTexture(-1)
	virconGPUSetDrawingScale(float32(size)/10, float32(size)/20)
	row := islandY >> 4
	for y := -tileOffset(islandY); y < 360; y += size {
		col := islandX >> 4
		for x := -tileOffset(islandX); x < 640; x += size {
			cell := col & 255
			if islandMap[(row&255)*32+(cell>>3)]&(1<<uint(cell&7)) != 0 {
				virconGPUSelectRegion('#')
				virconGPUSetMultiplyColor(-10167184) // 0xff64dc70
			} else {
				virconGPUSelectRegion('.')
				virconGPUSetMultiplyColor(-24486) // 0xffffa05a
			}
			virconGPUSetDrawingPoint(x, y)
			virconGPUDrawRegionZoomed()
			col++
		}
		row++
	}
	virconGPUSetMultiplyColor(colorWhite)
	virconGPUSelectRegion('v')
	for i := int32(0); i < 16; i++ {
		virconGPUSetDrawingPoint((i*43+islandX)%(640-size), 80+(i*29+islandY)%(280-size))
		virconGPUDrawRegionZoomed()
	}
	virconGPUSetDrawingScale(1, 1)
}
