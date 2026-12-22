// Run from compare_go.py with pinned vpx and gowebper checkouts.
// The parent transfers an input once. Only the codec calls are timed.
package main

import (
	"bufio"
	"bytes"
	"encoding/binary"
	"fmt"
	"image"
	"io"
	"os"
	"time"

	"github.com/eringen/gowebper"
	"github.com/gen2brain/vpx/webp"
)

func serve(r io.Reader, w *bufio.Writer) error {
	var input, result []byte
	var rgba *image.NRGBA
	var enc bytes.Buffer
	alternate := gowebper.NewEncoder(&gowebper.Options{Level: gowebper.LevelFastest})
	order := binary.LittleEndian
	for {
		var request [5]uint32 // width, height, length, iterations (0 for warm-up), operation
		if err := binary.Read(r, order, &request); err != nil {
			if err == io.EOF {
				return nil
			}
			return err
		}
		width, height, n, count := int(request[0]), int(request[1]), int(request[2]), int(request[3])
		if count == 0 {
			input = make([]byte, n)
			if _, err := io.ReadFull(r, input); err != nil {
				return err
			}
			rgba = nil
			if request[4] != 1 {
				if n != width*height*4 {
					return fmt.Errorf("invalid RGBA length")
				}
				rgba = &image.NRGBA{Pix: input, Stride: 4 * width, Rect: image.Rect(0, 0, width, height)}
			}
		}

		var decoded image.Image
		start := time.Now()
		if rgba != nil {
			for range max(1, count) {
				enc.Reset()
				var err error
				if request[4] == 2 {
					err = alternate.Encode(&enc, rgba)
				} else {
					err = webp.Encode(&enc, rgba, webp.EncodeOptions{Lossless: true, Exact: true, Method: 0})
				}
				if err != nil {
					return err
				}
				result = enc.Bytes()
			}
		} else {
			for range max(1, count) {
				// ReaderAt + Seeker lets the decoder read from the original slice.
				m, err := webp.Decode(bytes.NewReader(input))
				if err != nil {
					return err
				}
				decoded = m
			}
		}
		ns := time.Since(start).Nanoseconds()
		if rgba == nil {
			pix, ok := decoded.(*image.NRGBA)
			if !ok || pix.Stride != 4*pix.Rect.Dx() || pix.Rect.Dx() != width || pix.Rect.Dy() != height {
				return fmt.Errorf("unexpected decoded image %T %v", decoded, decoded.Bounds())
			}
			result = pix.Pix
		}
		if err := binary.Write(w, order, [2]uint64{uint64(ns), uint64(len(result))}); err != nil {
			return err
		}
		if count == 0 {
			if _, err := w.Write(result); err != nil {
				return err
			}
		}
		if err := w.Flush(); err != nil {
			return err
		}
	}
}
func main() {
	if err := serve(bufio.NewReader(os.Stdin), bufio.NewWriter(os.Stdout)); err != nil {
		fmt.Fprintln(os.Stderr, err)
		os.Exit(1)
	}
}
