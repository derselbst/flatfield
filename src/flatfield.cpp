#include "flatfield.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <iostream>
#include <set>
#include <stdexcept>
#include <system_error>

namespace ff {

using vips::VImage;

namespace {

// Gains above 1/kMinFlat are never applied; guards against division by ~0 in
// dark corners or dead pixels.
constexpr double kMinFlat = 0.02;

double max_value(VipsBandFormat format)
{
    switch (format) {
    case VIPS_FORMAT_UCHAR:
        return 255.0;
    case VIPS_FORMAT_USHORT:
        return 65535.0;
    default:
        throw std::runtime_error("only 8 and 16 bit per channel images are supported");
    }
}

void check_rgb(const VImage& image, const std::string& what)
{
    if (image.bands() != 3)
        throw std::runtime_error(what + ": expected an RGB image with 3 bands, found " +
                                 std::to_string(image.bands()));
    try {
        max_value(image.format());
    } catch (const std::exception& e) {
        throw std::runtime_error(what + ": " + e.what());
    }
}

// Scales to [0, 1] and removes the encoding gamma.
VImage to_linear(const VImage& image, double gamma)
{
    VImage x = image.cast(VIPS_FORMAT_FLOAT) * (1.0 / max_value(image.format()));
    return gamma == 1.0 ? x : x.pow(gamma);
}

std::vector<double> band_means(const VImage& image)
{
    // vips_stats: row 0 covers all bands, row b + 1 is band b; column 4 is the mean.
    VImage stats = image.stats();
    std::vector<double> means;
    for (int b = 0; b < image.bands(); ++b)
        means.push_back(stats.getpoint(4, b + 1).at(0));
    return means;
}

// Each sky image is divided by its own band means so that frames of different
// overall brightness contribute equally.
VImage normalized_sky(const fs::path& path, double gamma)
{
    const std::vector<double> means = band_means(to_linear(open_image(path), gamma));
    for (double m : means)
        if (!(m > 0.0))
            throw std::runtime_error(path.string() + ": image is completely black");
    return to_linear(open_image(path), gamma) / means;
}

VImage median_of(const std::vector<VImage>& images)
{
    const int n = static_cast<int>(images.size());
    auto rank = [&](int index) {
        return VImage::bandrank(images, VImage::option()->set("index", index));
    };
    if (n % 2 == 1)
        return rank(n / 2);
    return (rank(n / 2 - 1) + rank(n / 2)) * 0.5;
}

VImage gaussian(const VImage& image, double sigma)
{
    return image.gaussblur(sigma, VImage::option()->set("precision", "float")->set("min_ampl", 0.05));
}

// profile / its Gaussian blur. The profile is extended past both ends by point
// reflection (2*edge - mirror), which keeps linear trends intact; plain edge
// extension would bias the blur there and leave a ramp in the first/last ~sigma lines.
VImage highpass_profile(const VImage& profile, double sigma, bool rows)
{
    const int n = rows ? profile.height() : profile.width();
    const int pad = std::min(n - 1, static_cast<int>(std::ceil(4.0 * sigma)));
    if (pad < 1)
        return profile / gaussian(profile, sigma);

    // Pixels [start, start + count) along the profile axis.
    auto slice = [&](int start, int count) {
        return rows ? profile.crop(0, start, 1, count) : profile.crop(start, 0, count, 1);
    };
    auto reflect = [&](int edge, int start) {
        const VImage mirrored = slice(start, pad).flip(rows ? VIPS_DIRECTION_VERTICAL : VIPS_DIRECTION_HORIZONTAL);
        const VImage anchor = slice(edge, 1);
        return (rows ? anchor.replicate(1, pad) : anchor.replicate(pad, 1)) * 2.0 - mirrored;
    };
    const VImage before = reflect(0, 1);
    const VImage after = reflect(n - 1, n - 1 - pad);

    const VipsDirection axis = rows ? VIPS_DIRECTION_VERTICAL : VIPS_DIRECTION_HORIZONTAL;
    const VImage extended = before.join(profile, axis).join(after, axis);
    const VImage blurred = gaussian(extended, sigma);
    return profile / (rows ? blurred.crop(0, pad, 1, n) : blurred.crop(pad, 0, n, 1));
}

VImage fit_to(VImage image, int width, int height)
{
    if (image.width() > width || image.height() > height)
        image = image.crop(0, 0, std::min(width, image.width()), std::min(height, image.height()));
    if (image.width() < width || image.height() < height)
        image = image.embed(0, 0, width, height, VImage::option()->set("extend", "copy"));
    return image;
}

// Gaussian blur; large sigmas are done on a reduced copy to keep them cheap.
VImage lowpass(const VImage& image, double sigma)
{
    const int k = std::max(1, static_cast<int>(sigma / 4.0));
    if (k == 1)
        return gaussian(image, sigma);

    VImage reduced = gaussian(image.resize(1.0 / k), sigma / k);
    VImage big = reduced.resize(static_cast<double>(image.width()) / reduced.width(),
                                VImage::option()->set("vscale", static_cast<double>(image.height()) / reduced.height()));
    return fit_to(big, image.width(), image.height());
}

bool is_tiff(const fs::path& path)
{
    std::string ext = path.extension().string();
    std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return std::tolower(c); });
    return ext == ".tif" || ext == ".tiff";
}

} // namespace

std::vector<InputFile> collect_inputs(const std::vector<std::string>& args, bool recursive)
{
    std::vector<InputFile> result;
    std::set<fs::path> seen;
    auto add = [&](const fs::path& path, const fs::path& relative) {
        if (seen.insert(fs::weakly_canonical(path)).second)
            result.push_back({path, relative});
    };

    for (const std::string& arg : args) {
        const fs::path path(arg);
        std::error_code ec;
        if (fs::is_directory(path, ec)) {
            std::vector<fs::path> found;
            auto scan = [&](auto it) {
                for (const auto& entry : it)
                    if (entry.is_regular_file() && is_tiff(entry.path()))
                        found.push_back(entry.path());
            };
            if (recursive)
                scan(fs::recursive_directory_iterator(path));
            else
                scan(fs::directory_iterator(path));
            std::sort(found.begin(), found.end());
            if (found.empty())
                std::cerr << "warning: no TIFF files found in " << path << "\n";
            for (const fs::path& file : found)
                add(file, fs::relative(file, path));
        } else if (fs::is_regular_file(path, ec)) {
            add(path, path.filename());
        } else {
            throw std::runtime_error("not a file or directory: " + arg);
        }
    }
    return result;
}

VImage open_image(const fs::path& path)
{
    return VImage::new_from_file(path.string().c_str(), VImage::option()->set("access", "sequential"));
}

VImage build_flat(const std::vector<fs::path>& sky_images, const BuildOptions& options, FlatParts* parts)
{
    if (sky_images.empty())
        throw std::runtime_error("no sky images given");

    std::vector<VImage> normalized;
    int width = 0;
    int height = 0;
    for (const fs::path& path : sky_images) {
        // Header only; pixels are decoded later in a streaming pass.
        const VImage header = VImage::new_from_file(path.string().c_str());
        check_rgb(header, path.string());
        if (normalized.empty()) {
            width = header.width();
            height = header.height();
        } else if (header.width() != width || header.height() != height) {
            throw std::runtime_error(path.string() + ": size " + std::to_string(header.width()) + "x" +
                                     std::to_string(header.height()) + " differs from " + std::to_string(width) +
                                     "x" + std::to_string(height));
        }
        normalized.push_back(normalized_sky(path, options.gamma));
    }

    VImage combined;
    if (normalized.size() == 1)
        combined = normalized[0];
    else if (options.statistic == Statistic::Mean)
        combined = VImage::sum(normalized) / static_cast<double>(normalized.size());
    else
        combined = median_of(normalized);

    auto finish = [](VImage image) {
        image = image / band_means(image);
        return (image < kMinFlat).ifthenelse(kMinFlat, image);
    };

    VImage flat;
    if (options.profile == Profile::None) {
        flat = combined.copy_memory();
        if (options.highpass_sigma > 0.0)
            flat = (flat / lowpass(flat, options.highpass_sigma)).copy_memory();
    } else {
        // Both profiles read the sky images; they are sequential, so only decode them once.
        if (options.profile == Profile::Both)
            combined = combined.copy_memory();
        auto stripes = [&](bool rows) {
            VImage profile = (rows ? combined.shrinkh(width) : combined.shrinkv(height)).copy_memory();
            if (options.highpass_sigma > 0.0)
                profile = highpass_profile(profile, options.highpass_sigma, rows).copy_memory();
            return rows ? profile.replicate(width, 1) : profile.replicate(1, height);
        };
        // Each profile has mean ~1, so their product is a separable row x column model.
        if (options.profile == Profile::Both) {
            const VImage row_flat = finish(stripes(true)).copy_memory();
            const VImage col_flat = finish(stripes(false)).copy_memory();
            if (parts) {
                parts->rows = row_flat;
                parts->cols = col_flat;
            }
            flat = (row_flat * col_flat).copy_memory();
        } else {
            flat = stripes(options.profile == Profile::Rows);
        }
    }

    return finish(flat);
}

void save_flat(const VImage& flat, const fs::path& path)
{
    flat.write_to_file(path.string().c_str(),
                       VImage::option()->set("compression", "deflate")->set("predictor", "float"));
}

VImage preview_flat(const VImage& flat)
{
    const double d = std::max({std::abs(flat.min() - 1.0), std::abs(flat.max() - 1.0), 1e-6});
    return flat.linear(127.5 / d, 127.5 - 127.5 / d).cast(VIPS_FORMAT_UCHAR);
}

VImage load_gain(const fs::path& flat_path)
{
    const VImage flat = VImage::new_from_file(flat_path.string().c_str());
    if (flat.bands() != 3 || flat.format() != VIPS_FORMAT_FLOAT)
        throw std::runtime_error(flat_path.string() + ": not a 3-band 32-bit float flat field image");
    return flat.pow(-1.0).copy_memory();
}

VImage apply_gain(const VImage& image, const VImage& gain, double gamma)
{
    check_rgb(image, "input image");
    if (image.width() != gain.width() || image.height() != gain.height())
        throw std::runtime_error("size " + std::to_string(image.width()) + "x" + std::to_string(image.height()) +
                                 " does not match the flat field (" + std::to_string(gain.width()) + "x" +
                                 std::to_string(gain.height()) + ")");

    VImage x = to_linear(image, gamma) * gain;
    if (gamma != 1.0)
        x = x.pow(1.0 / gamma);
    // cast() saturates but truncates, so round explicitly.
    return x.linear(max_value(image.format()), 0.5)
        .cast(image.format())
        .copy(VImage::option()->set("interpretation", vips_enum_nick(VIPS_TYPE_INTERPRETATION, image.interpretation())));
}

void save_corrected(const VImage& image, const fs::path& path, const std::string& compression)
{
    if (!path.parent_path().empty())
        fs::create_directories(path.parent_path());

    fs::path tmp = path;
    tmp.replace_filename(path.stem().string() + ".partial" + path.extension().string());

    const double bytes = static_cast<double>(image.width()) * image.height() * image.bands() *
                         (image.format() == VIPS_FORMAT_USHORT ? 2 : 1);
    try {
        image.write_to_file(tmp.string().c_str(),
                            VImage::option()->set("compression", compression.c_str())->set("bigtiff", bytes > 3.5e9));
        fs::rename(tmp, path);
    } catch (...) {
        std::error_code ec;
        fs::remove(tmp, ec);
        throw;
    }
}

} // namespace ff
