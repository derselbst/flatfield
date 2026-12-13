# flatfield

Removes the fixed stripe pattern that a focal-plane shutter leaves in very short
exposures (1/1000 s and faster), before the frames are stitched. Works on RGB
TIFFs with 8 or 16 bits per channel and uses [libvips](https://www.libvips.org/)
for all pixel processing, so images are streamed and never fully decoded at once.

1. **build**: estimate the flat field from images of featureless sky taken with
   the *same shutter speed, aperture and ISO* as the panorama.
2. **apply**: divide every panorama frame by it.

## Build

Requires CMake >= 3.16, a C++17 compiler and libvips 8.x with its C++ bindings
(`libvips-dev` on Debian/Ubuntu, `vips` on Homebrew).

    cmake -S . -B build
    cmake --build build
    ctest --test-dir build --output-on-failure

## Usage

    flatfield build -o flat_1000.tif sky/*.tif
    flatfield apply -f flat_1000.tif -o corrected/ pano_frames/

`build` and `apply` accept files and directories (all `*.tif`/`*.tiff` inside;
add `-r` to descend). `apply` keeps the relative directory layout below the
output directory, never overwrites its input, and writes each file via a
temporary name so an interrupted run leaves no truncated TIFFs. Metadata such as
the ICC profile is carried over. Failures on single images are reported and the
run continues; the exit status is then 1.

### build options

| Option | Meaning |
| --- | --- |
| `-o FILE` | 32-bit float flat field TIFF (default `flat_<stat>_<profile>.tif`, e.g. `flat_median_rows.tif`). An 8-bit preview `<FILE>_preview.png` (mid grey means "no correction") is always written next to it. With `--profile both`, the row-only and column-only flat fields are also written as `<FILE>_rows.tif` and `<FILE>_cols.tif`, each with its own preview |
| `--stat median\|mean` | how sky images are combined (default `median`, which rejects clouds and birds; use at least ~9 frames pointing at different parts of the sky) |
| `--profile rows\|cols\|both` | reduce the flat field to one gain per row (horizontal stripes), per column (vertical stripes), or both (row gain × column gain). Much less noise, since a stripe pattern is one-dimensional |
| `--highpass SIGMA` | remove structure larger than SIGMA pixels (vignetting, sky gradient), keeping only the fine pattern. Use this when the sky frames are not uniform, or to leave vignetting to the stitcher |
| `--gamma G` | encoding gamma of the input (default 1 = linear) |

Each sky image is first divided by its own per-channel mean, so frames of
different brightness contribute equally, and the flat field is normalised to a
mean of 1 per channel. Gains are limited to 50x.

### apply options

| Option | Meaning |
| --- | --- |
| `-f FILE` | flat field from `build` (required) |
| `-o DIR` | output directory (required) |
| `--suffix TEXT` | append TEXT to output names, e.g. to write next to the originals |
| `--gamma G` | must match the value used for `build` |
| `--compression none\|lzw\|deflate` | output compression (default `lzw`) |

## Notes

* The division is only correct on **linear** data. Convert the RAWs to linear
  TIFFs (for example `dcraw -4 -T`), or pass the same `--gamma` (e.g. 2.2) to both
  steps for gamma-encoded files.
* Build one flat field per shutter speed/aperture/ISO combination. All images
  must have the same size and orientation as the sky frames.
* Without `--highpass` the flat field also contains the lens vignetting, so
  switch the stitcher's own vignetting correction off to avoid correcting twice.
* The flat field and its inverse are held in memory as 32-bit floats (12 bytes
  per pixel each).
