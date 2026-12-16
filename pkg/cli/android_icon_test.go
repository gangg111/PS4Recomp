// SPDX-License-Identifier: GPL-2.0-or-later

package cli

import (
	"image"
	"image/color"
	"testing"
)

func TestIconLayer(t *testing.T) {
	// 600x576: the middle 576 square is kept (12 columns cut on each side). In it the left half is
	// opaque red, the right half a 1 px black and white checkerboard; scaled by 2 to 288 px.
	src := image.NewNRGBA(image.Rect(0, 0, 600, 576))
	for y := 0; y < 576; y++ {
		for x := 0; x < 600; x++ {
			cx := x - 12
			switch {
			case cx < 0 || cx >= 576:
				src.Set(x, y, color.NRGBA{0, 0, 255, 255}) // cut away: must not show
			case cx < 288:
				src.Set(x, y, color.NRGBA{255, 0, 0, 255})
			case (cx+y)%2 == 0:
				src.Set(x, y, color.NRGBA{255, 255, 255, 255})
			default:
				src.Set(x, y, color.NRGBA{0, 0, 0, 255})
			}
		}
	}
	layer := iconLayer(src)
	if b := layer.Bounds(); b.Dx() != 432 || b.Dy() != 432 {
		t.Fatalf("layer %v, want 432x432", b)
	}
	at := func(x, y int) color.RGBA { return layer.RGBAAt(x, y) }
	// The picture spans 72..359 in both axes; outside it the layer is transparent.
	for _, p := range [][2]int{{0, 0}, {71, 200}, {360, 200}, {200, 71}, {200, 360}, {431, 431}} {
		if c := at(p[0], p[1]); c != (color.RGBA{}) {
			t.Errorf("(%d,%d) = %v, want transparent", p[0], p[1], c)
		}
	}
	// Red half: destination columns 72..215 (source columns 0..287).
	for _, p := range [][2]int{{72, 72}, {215, 359}, {140, 200}} {
		if c := at(p[0], p[1]); c != (color.RGBA{255, 0, 0, 255}) {
			t.Errorf("(%d,%d) = %v, want opaque red", p[0], p[1], c)
		}
	}
	// Checkerboard half: each 2x2 block is two white and two black pixels, (2*255+2)/4 = 128.
	for _, p := range [][2]int{{216, 72}, {359, 359}, {300, 150}} {
		if c := at(p[0], p[1]); c != (color.RGBA{128, 128, 128, 255}) {
			t.Errorf("(%d,%d) = %v, want grey 128", p[0], p[1], c)
		}
	}
}

func TestIconLayerSmallPicture(t *testing.T) {
	// 2x2 picture: each source pixel becomes a 144 px square.
	src := image.NewNRGBA(image.Rect(0, 0, 2, 2))
	src.Set(0, 0, color.NRGBA{10, 20, 30, 255})
	src.Set(1, 1, color.NRGBA{200, 100, 50, 255})
	layer := iconLayer(src)
	if c := layer.RGBAAt(72, 72); c != (color.RGBA{10, 20, 30, 255}) {
		t.Errorf("top left %v", c)
	}
	if c := layer.RGBAAt(215, 215); c != (color.RGBA{10, 20, 30, 255}) {
		t.Errorf("end of top left square %v", c)
	}
	if c := layer.RGBAAt(216, 216); c != (color.RGBA{200, 100, 50, 255}) {
		t.Errorf("bottom right %v", c)
	}
	if c := layer.RGBAAt(216, 72); c != (color.RGBA{}) {
		t.Errorf("top right %v, want transparent", c)
	}
}
