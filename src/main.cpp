#include "flatfield.hpp"

#include <initializer_list>
#include <iostream>
#include <set>
#include <stdexcept>
#include <string>
#include <system_error>
#include <vector>

namespace {

using namespace ff;

constexpr const char* kUsage = R"(Usage:
  flatfield build [options] [-o FLAT.tif] SKY_IMAGE_OR_DIR...
  flatfield apply [options] -f FLAT.tif -o OUTPUT_DIR IMAGE_OR_DIR...

Corrects shutter-slit banding in RGB TIFFs (8 or 16 bit per channel). Run on
linear data, or pass the same --gamma to both steps.

build: estimate the flat field from images of (nearly) featureless sky
  -o, --output FILE       32-bit float flat field TIFF to write (default:
                          flat_STAT_PROFILE.tif, e.g. flat_median_rows.tif);
                          an 8-bit preview FILE_preview.png is always written;
                          with --profile both, the row-only and column-only
                          flat fields are also written as FILE_rows.tif and
                          FILE_cols.tif (each with its own preview)
      --stat median|mean  how to combine the sky images (default: median)
      --profile none|rows|cols|both
                          reduce the flat field to one gain per row (horizontal
                          stripes), per column (vertical stripes) or both
                          (row gain x column gain); averages out noise and
                          scene content (default: none)
      --highpass SIGMA    drop structure larger than SIGMA pixels (vignetting,
                          sky gradient) and keep only the fine pattern
      --gamma G           encoding gamma of the input (default: 1 = linear)

apply: divide images by the flat field
  -f, --flat FILE         flat field written by 'build' (required)
  -o, --output-dir DIR    where to write the corrected TIFFs (required)
      --suffix TEXT       append TEXT to output file names
      --gamma G           encoding gamma of the input (default: 1 = linear)
      --compression none|lzw|deflate
                          TIFF compression of the output (default: lzw)

common:
  -r, --recursive         descend into subdirectories
  -h, --help              show this help
)";

struct UsageError : std::runtime_error {
    using std::runtime_error::runtime_error;
};

double parse_number(const std::string& option, const std::string& text, double min_exclusive)
{
    size_t used = 0;
    double value = 0.0;
    try {
        value = std::stod(text, &used);
    } catch (const std::exception&) {
        used = 0;
    }
    if (used != text.size() || !(value > min_exclusive))
        throw UsageError("invalid value for " + option + ": " + text);
    return value;
}

template <typename T>
T parse_choice(const std::string& option, const std::string& text, std::initializer_list<std::pair<const char*, T>> choices)
{
    for (const auto& [name, value] : choices)
        if (text == name)
            return value;
    throw UsageError("invalid value for " + option + ": " + text);
}

struct CommandLine {
    std::vector<std::string> positional;
    std::string output;
    std::string flat;
    std::string suffix;
    std::string compression = "lzw";
    BuildOptions build;
    bool recursive = false;
    bool help = false;
};

CommandLine parse(int argc, char** argv, bool is_build)
{
    CommandLine cmd;
    for (int i = 2; i < argc; ++i) {
        std::string arg = argv[i];
        std::string inline_value;
        bool has_inline_value = false;
        if (arg.rfind("--", 0) == 0) {
            const size_t eq = arg.find('=');
            if (eq != std::string::npos) {
                inline_value = arg.substr(eq + 1);
                arg.resize(eq);
                has_inline_value = true;
            }
        }
        auto value = [&]() -> std::string {
            if (has_inline_value)
                return inline_value;
            if (i + 1 >= argc)
                throw UsageError("missing value for " + arg);
            return argv[++i];
        };

        if (arg == "-h" || arg == "--help") {
            cmd.help = true;
        } else if (arg == "-r" || arg == "--recursive") {
            cmd.recursive = true;
        } else if (arg == "--gamma") {
            cmd.build.gamma = parse_number(arg, value(), 0.0);
        } else if (is_build && (arg == "-o" || arg == "--output")) {
            cmd.output = value();
        } else if (is_build && arg == "--stat") {
            cmd.build.statistic = parse_choice<Statistic>(arg, value(), {{"median", Statistic::Median}, {"mean", Statistic::Mean}});
        } else if (is_build && arg == "--profile") {
            cmd.build.profile = parse_choice<Profile>(
                arg, value(), {{"none", Profile::None}, {"rows", Profile::Rows}, {"cols", Profile::Cols}, {"both", Profile::Both}});
        } else if (is_build && arg == "--highpass") {
            cmd.build.highpass_sigma = parse_number(arg, value(), 0.0);
        } else if (!is_build && (arg == "-f" || arg == "--flat")) {
            cmd.flat = value();
        } else if (!is_build && (arg == "-o" || arg == "--output-dir")) {
            cmd.output = value();
        } else if (!is_build && arg == "--suffix") {
            cmd.suffix = value();
        } else if (!is_build && arg == "--compression") {
            cmd.compression = parse_choice<std::string>(arg, value(), {{"none", "none"}, {"lzw", "lzw"}, {"deflate", "deflate"}});
        } else if (arg.size() > 1 && arg[0] == '-') {
            throw UsageError("unknown option: " + arg);
        } else {
            cmd.positional.push_back(arg);
        }
    }
    return cmd;
}

std::string default_flat_name(const BuildOptions& options)
{
    const char* stat = options.statistic == Statistic::Mean ? "mean" : "median";
    const char* profile = "none";
    switch (options.profile) {
    case Profile::Rows: profile = "rows"; break;
    case Profile::Cols: profile = "cols"; break;
    case Profile::Both: profile = "both"; break;
    case Profile::None: break;
    }
    return std::string("flat_") + stat + "_" + profile + ".tif";
}

int run_build(const CommandLine& cmd)
{
    if (cmd.positional.empty())
        throw UsageError("no sky images given");

    std::vector<fs::path> sky;
    for (const InputFile& file : collect_inputs(cmd.positional, cmd.recursive))
        sky.push_back(file.path);
    if (sky.empty())
        throw std::runtime_error("no TIFF files found");
    if (sky.size() < 5 && cmd.build.statistic == Statistic::Median)
        std::cerr << "warning: only " << sky.size() << " sky image(s); a median needs several to reject scene content\n";

    std::cout << "Building flat field from " << sky.size() << " image(s)...\n";
    FlatParts parts;
    const vips::VImage flat = build_flat(sky, cmd.build, &parts);
    const std::string output = cmd.output.empty() ? default_flat_name(cmd.build) : cmd.output;

    auto write = [](const vips::VImage& image, const fs::path& path) {
        save_flat(image, path);
        std::cout << "Wrote " << path.string() << " (" << image.width() << "x" << image.height() << ", gain range "
                  << image.min() << " .. " << image.max() << ")\n";

        const fs::path preview = fs::path(path).replace_extension() += "_preview.png";
        preview_flat(image).write_to_file(preview.string().c_str());
        std::cout << "Wrote preview " << preview.string() << "\n";
    };

    write(flat, output);
    if (cmd.build.profile == Profile::Both) {
        const fs::path base = fs::path(output).replace_extension();
        write(parts.rows, fs::path(base) += "_rows.tif");
        write(parts.cols, fs::path(base) += "_cols.tif");
    }
    return 0;
}

int run_apply(const CommandLine& cmd)
{
    if (cmd.flat.empty())
        throw UsageError("missing -f/--flat");
    if (cmd.output.empty())
        throw UsageError("missing -o/--output-dir");
    if (cmd.positional.empty())
        throw UsageError("no images given");

    const std::vector<InputFile> inputs = collect_inputs(cmd.positional, cmd.recursive);
    if (inputs.empty())
        throw std::runtime_error("no TIFF files found");

    const vips::VImage gain = load_gain(cmd.flat);
    const fs::path output_dir(cmd.output);

    std::set<fs::path> written;
    size_t failures = 0;
    const int count = static_cast<int>(inputs.size());
#pragma omp parallel for schedule(dynamic, 1)
    for (int i = 0; i < count; ++i) {
        const InputFile& input = inputs[i];
#pragma omp critical(ff_output)
        std::cout << "[" << i + 1 << "/" << count << "] " << input.path.string() << std::endl;
        try {
            fs::path out = output_dir / input.relative;
            if (!cmd.suffix.empty())
                out.replace_filename(out.stem().string() + cmd.suffix + out.extension().string());

            std::error_code ec;
            if (fs::exists(out, ec) && fs::equivalent(out, input.path, ec))
                throw std::runtime_error("output would overwrite the input; use another --output-dir or --suffix");
            bool inserted = false;
#pragma omp critical(ff_written)
            inserted = written.insert(fs::weakly_canonical(out)).second;
            if (!inserted)
                throw std::runtime_error("output " + out.string() + " was already written for another input");

            save_corrected(apply_gain(open_image(input.path), gain, cmd.build.gamma), out, cmd.compression);
        } catch (const std::exception& e) {
            vips_error_clear();
#pragma omp critical(ff_output)
            {
                ++failures;
                std::cerr << "error: " << input.path.string() << ": " << e.what() << "\n";
            }
        }
    }

    std::cout << "Corrected " << inputs.size() - failures << " of " << inputs.size() << " image(s)\n";
    return failures == 0 ? 0 : 1;
}

} // namespace

int main(int argc, char** argv)
{
    if (VIPS_INIT(argv[0]))
        vips_error_exit(nullptr);
    // Each file is read exactly once, so cached operations only keep files open.
    vips_cache_set_max(0);

    int status = 2;
    try {
        const std::string command = argc > 1 ? argv[1] : "";
        if (command == "build" || command == "apply") {
            const CommandLine cmd = parse(argc, argv, command == "build");
            if (cmd.help) {
                std::cout << kUsage;
                status = 0;
            } else {
                status = command == "build" ? run_build(cmd) : run_apply(cmd);
            }
        } else if (command == "-h" || command == "--help" || command == "help") {
            std::cout << kUsage;
            status = 0;
        } else {
            throw UsageError(command.empty() ? "missing command" : "unknown command: " + command);
        }
    } catch (const UsageError& e) {
        std::cerr << "error: " << e.what() << "\n\n" << kUsage;
        status = 2;
    } catch (const std::exception& e) {
        std::cerr << "error: " << e.what() << "\n";
        status = 1;
    }

    vips_shutdown();
    return status;
}
