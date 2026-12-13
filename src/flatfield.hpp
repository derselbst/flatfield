#pragma once

#include <filesystem>
#include <string>
#include <vector>

#include <vips/vips8>

namespace ff {

namespace fs = std::filesystem;

enum class Statistic { Median, Mean };

// Which axis the correction depends on. Rows: one gain per image row (horizontal
// stripes), Cols: one gain per column (vertical stripes), Both: the product of
// the two.
enum class Profile { None, Rows, Cols, Both };

struct BuildOptions {
    Statistic statistic = Statistic::Median;
    Profile profile = Profile::None;
    // If > 0, structure larger than this many pixels (vignetting, sky gradient)
    // is removed from the flat field, leaving only the fine pattern.
    double highpass_sigma = 0.0;
    // Encoding gamma of the pixel data. 1.0 means the data is already linear.
    double gamma = 1.0;
};

struct InputFile {
    fs::path path;
    fs::path relative; // location below the directory it was found in
};

// Expands files and directories into a sorted, de-duplicated list of TIFF files.
std::vector<InputFile> collect_inputs(const std::vector<std::string>& args, bool recursive);

// Opens an image for a single top-to-bottom pass.
vips::VImage open_image(const fs::path& path);

// Row-only and column-only flat fields, filled in when the profile is Both.
struct FlatParts {
    vips::VImage rows;
    vips::VImage cols;
};

// Pass 1: estimates the flat field (per-band mean 1.0) from sky images.
vips::VImage build_flat(const std::vector<fs::path>& sky_images, const BuildOptions& options,
                        FlatParts* parts = nullptr);
void save_flat(const vips::VImage& flat, const fs::path& path);
// 8-bit visualisation of the flat field, mid grey meaning "no correction".
vips::VImage preview_flat(const vips::VImage& flat);

// Pass 2: loads a flat field and returns 1/flat held in memory.
vips::VImage load_gain(const fs::path& flat_path);
vips::VImage apply_gain(const vips::VImage& image, const vips::VImage& gain, double gamma);
// Writes via a temporary file so an interrupted run never leaves a truncated TIFF.
void save_corrected(const vips::VImage& image, const fs::path& path, const std::string& compression);

} // namespace ff
