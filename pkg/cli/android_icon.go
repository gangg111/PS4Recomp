// SPDX-License-Identifier: GPL-2.0-or-later

package cli

import (
	"fmt"
	"image"
	"image/draw"
	"image/png"
	"os"
	"path/filepath"
)

// The launcher icon is an adaptive icon (scripts/build-android-apk.py): a 108 dp layer of which
// the launcher shows the middle 72 dp through its mask. The picture fills those 72 dp, so the
// mask only rounds its corners and nothing of it is cut away. Sizes are for xxxhdpi (4 px per dp),
// the densest screens; the launcher scales it down for the others.
const (
	iconLayerPx   = 108 * 4
	iconVisiblePx = 72 * 4
)

// androidIcon writes the APK's launcher icon layer to dir and returns its path: made from
// cfg.Icon, or else from the game's sce_sys/icon0.png. Without either it returns "" (the APK then
// has the system's default icon).
func androidIcon(cfg *Config, dir string) (string, error) {
	src := cfg.Icon
	if src == "" {
		if cfg.AppDir == "" {
			return "", nil
		}
		src = filepath.Join(cfg.AppDir, "sce_sys", "icon0.png")
		if _, err := os.Stat(src); err != nil {
			logf("             no -icon and no %s: the APK has the default icon\n", src)
			return "", nil
		}
	}
	f, err := os.Open(src)
	if err != nil {
		return "", fmt.Errorf("icon: %w", err)
	}
	pic, err := png.Decode(f)
	f.Close()
	if err != nil {
		return "", fmt.Errorf("icon %s: %w", src, err)
	}
	layer := iconLayer(pic)
	out := filepath.Join(dir, "icon_foreground.png")
	w, err := os.Create(out)
	if err != nil {
		return "", fmt.Errorf("icon: %w", err)
	}
	if err := png.Encode(w, layer); err != nil {
		w.Close()
		return "", fmt.Errorf("icon: %w", err)
	}
	if err := w.Close(); err != nil {
		return "", fmt.Errorf("icon: %w", err)
	}
	logf("             icon: %s (%dx%d)\n", src, pic.Bounds().Dx(), pic.Bounds().Dy())
	return out, nil
}

// iconLayer is the icon's foreground layer: the picture, its middle square if it is not square,
// scaled to iconVisiblePx and centred on a transparent iconLayerPx square.
func iconLayer(pic image.Image) *image.RGBA {
	b := pic.Bounds()
	side := min(b.Dx(), b.Dy())
	crop := image.Rect(0, 0, side, side)
	srcPix := image.NewRGBA(crop) // premultiplied, so averaging keeps transparent edges clean
	draw.Draw(srcPix, crop, pic, image.Pt(b.Min.X+(b.Dx()-side)/2, b.Min.Y+(b.Dy()-side)/2), draw.Src)

	layer := image.NewRGBA(image.Rect(0, 0, iconLayerPx, iconLayerPx))
	off := (iconLayerPx - iconVisiblePx) / 2
	n := iconVisiblePx
	for y := 0; y < n; y++ {
		y0, y1 := span(y, n, side)
		for x := 0; x < n; x++ {
			x0, x1 := span(x, n, side)
			var r, g, bl, a, cnt uint32
			for sy := y0; sy < y1; sy++ {
				row := srcPix.Pix[sy*srcPix.Stride+x0*4 : sy*srcPix.Stride+x1*4]
				for i := 0; i < len(row); i += 4 {
					r += uint32(row[i])
					g += uint32(row[i+1])
					bl += uint32(row[i+2])
					a += uint32(row[i+3])
				}
				cnt += uint32(x1 - x0)
			}
			d := layer.Pix[(off+y)*layer.Stride+(off+x)*4:]
			d[0] = uint8((r + cnt/2) / cnt)
			d[1] = uint8((g + cnt/2) / cnt)
			d[2] = uint8((bl + cnt/2) / cnt)
			d[3] = uint8((a + cnt/2) / cnt)
		}
	}
	return layer
}

// span is the range of the side source pixels destination pixel i of n covers (box filter); at
// least one pixel, so a picture smaller than the icon is enlarged by repetition.
func span(i, n, side int) (int, int) {
	lo := i * side / n
	hi := (i + 1) * side / n
	if hi <= lo {
		hi = lo + 1
	}
	return lo, hi
}
