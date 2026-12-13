// Synthesises skies with a fixed horizontal stripe pattern (plus vignetting, a
// random gradient and noise per frame) and checks that build + apply removes it.

#include "flatfield.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <random>
#include <vector>

using namespace ff;
using vips::VImage;

namespace {

constexpr int kWidth = 320;
constexpr int kHeight = 240;

int failures = 0;

#define CHECK(cond)                                                                \
    do {                                                                           \
        if (!(cond)) {                                                             \
            std::cerr << "FAILED " << __FILE__ << ":" << __LINE__ << ": " #cond "\n"; \
            ++failures;                                                            \
        }                                                                          \
    } while (0)

double stripe(int y) { return 1.0 + 0.04 * std::sin(y * 0.9) + (y % 11 == 0 ? 0.03 : 0.0); }

double vignette(int x, int y)
{
    const double dx = (x - kWidth / 2.0) / (kWidth / 2.0);
    const double dy = (y - kHeight / 2.0) / (kHeight / 2.0);
    return 1.0 - 0.15 * (dx * dx + dy * dy) / 2.0;
}

// Writes an RGB TIFF; level is a fraction of full scale, tilt a gradient strength.
void write_sky(const fs::path& path, bool sixteen_bit, double level, double tilt_x, double tilt_y,
               double noise, std::mt19937& rng)
{
    const double max = sixteen_bit ? 65535.0 : 255.0;
    std::normal_distribution<double> gauss(0.0, noise);
    std::vector<uint16_t> pixels16;
    std::vector<uint8_t> pixels8;
    for (int y = 0; y < kHeight; ++y)
        for (int x = 0; x < kWidth; ++x)
            for (int c = 0; c < 3; ++c) {
                const double tint = 1.0 - 0.1 * c;
                const double tilt = 1.0 + tilt_x * (x - kWidth / 2.0) / kWidth + tilt_y * (y - kHeight / 2.0) / kHeight;
                const double v = level * tint * tilt * stripe(y) * vignette(x, y) * (1.0 + gauss(rng));
                const double scaled = std::min(max, std::max(0.0, std::round(v * max)));
                if (sixteen_bit)
                    pixels16.push_back(static_cast<uint16_t>(scaled));
                else
                    pixels8.push_back(static_cast<uint8_t>(scaled));
            }

    const VImage image = sixteen_bit
        ? VImage::new_from_memory_copy(pixels16.data(), pixels16.size() * 2, kWidth, kHeight, 3, VIPS_FORMAT_USHORT)
        : VImage::new_from_memory_copy(pixels8.data(), pixels8.size(), kWidth, kHeight, 3, VIPS_FORMAT_UCHAR);
    image.copy(VImage::option()->set("interpretation", sixteen_bit ? "rgb16" : "srgb"))
        .write_to_file(path.string().c_str());
}

// Row-to-row roughness of the row means: ignores smooth gradients, responds to stripes.
double stripe_roughness(const VImage& image)
{
    const VImage floats = image.cast(VIPS_FORMAT_DOUBLE);
    std::vector<double> rows(floats.height(), 0.0);
    size_t size = 0;
    double* data = static_cast<double*>(floats.write_to_memory(&size));
    for (int y = 0; y < floats.height(); ++y)
        for (int x = 0; x < floats.width() * floats.bands(); ++x)
            rows[y] += data[static_cast<size_t>(y) * floats.width() * floats.bands() + x];
    g_free(data);

    double mean = 0.0;
    for (double& r : rows) {
        r /= floats.width() * floats.bands();
        mean += r / rows.size();
    }
    double sum = 0.0;
    for (size_t y = 1; y + 1 < rows.size(); ++y) {
        const double d = rows[y] - 0.5 * (rows[y - 1] + rows[y + 1]);
        sum += d * d;
    }
    return std::sqrt(sum / (rows.size() - 2)) / mean;
}

void run_case(const fs::path& dir, bool sixteen_bit, const BuildOptions& options, bool expect_vignette_removed)
{
    fs::create_directories(dir);
    std::mt19937 rng(1234);
    std::uniform_real_distribution<double> tilt(-0.05, 0.05);
    std::vector<fs::path> sky;
    for (int i = 0; i < 9; ++i) {
        sky.push_back(dir / ("sky" + std::to_string(i) + ".tif"));
        write_sky(sky.back(), sixteen_bit, 0.55 + 0.01 * i, tilt(rng), tilt(rng), 0.003, rng);
    }
    const fs::path subject = dir / "subject.tif";
    write_sky(subject, sixteen_bit, 0.6, 0.0, 0.0, 0.0, rng);

    const fs::path flat_path = dir / "flat.tif";
    save_flat(build_flat(sky, options), flat_path);
    const VImage gain = load_gain(flat_path);

    const fs::path out = dir / "out" / "subject.tif";
    save_corrected(apply_gain(open_image(subject), gain, options.gamma), out, "lzw");

    const VImage before = VImage::new_from_file(subject.string().c_str());
    const VImage after = VImage::new_from_file(out.string().c_str());
    CHECK(after.format() == before.format());
    CHECK(after.width() == before.width() && after.height() == before.height());
    CHECK(after.bands() == 3);
    CHECK(after.interpretation() == before.interpretation());

    const double rough_before = stripe_roughness(before);
    const double rough_after = stripe_roughness(after);
    std::cout << (sixteen_bit ? "16" : " 8") << " bit: stripe roughness " << rough_before << " -> " << rough_after << "\n";
    CHECK(rough_before > 0.01);
    CHECK(rough_after < rough_before / 8.0);

    if (expect_vignette_removed) {
        // Corners and centre should now have the same brightness.
        const double corner = after.extract_area(0, 0, 20, 20).avg();
        const double centre = after.extract_area(kWidth / 2 - 10, kHeight / 2 - 10, 20, 20).avg();
        CHECK(std::abs(corner / centre - 1.0) < 0.03);
    }
}

} // namespace

int main()
{
    if (VIPS_INIT("flatfield_tests"))
        vips_error_exit(nullptr);
    vips_cache_set_max(0);

    const fs::path dir = fs::temp_directory_path() / "flatfield_tests";
    fs::remove_all(dir);
    fs::create_directories(dir);

    try {
        run_case(dir / "full16", true, BuildOptions{}, true);

        BuildOptions profile;
        profile.statistic = Statistic::Mean;
        profile.profile = Profile::Rows;
        profile.highpass_sigma = 20.0;
        run_case(dir / "profile8", false, profile, false);

        profile.profile = Profile::Both;
        run_case(dir / "both8", false, profile, false);
    } catch (const std::exception& e) {
        std::cerr << "exception: " << e.what() << "\n";
        ++failures;
    }

    fs::remove_all(dir);
    vips_shutdown();
    std::cout << (failures == 0 ? "all tests passed\n" : "tests failed\n");
    return failures == 0 ? 0 : 1;
}
