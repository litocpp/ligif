#if LITO_FEAT_GIFLIB
#include <gif_lib.h>
#include <string.h>
#endif
#include <rstd/macro.hpp>

import ligif;
import rstd.bench;

using namespace rstd::prelude;
using namespace rstd::literals;
using namespace rstd::bench;

namespace
{
auto error_message(const auto& error) -> String {
    return rstd::format("{}", error);
}

#if LITO_FEAT_GIFLIB
class GiflibReader {
    slice<u8>    input_;
    GifFileType* gif_ {};

    static auto read(GifFileType* gif, GifByteType* destination, int requested) -> int {
        if (requested <= 0) return 0;
        [[unsafe]] {
            auto&      remaining = static_cast<GiflibReader*>(gif->UserData)->input_;
            const auto count     = rstd::min(remaining.len(), usize(requested));
            if (count == usize()) return 0;
            memcpy(destination, remaining.as_raw_ptr(), count.to_primitive());
            remaining = remaining.subslice(count, remaining.len() - count);
            return static_cast<int>(count.to_primitive());
        }
    }

public:
    explicit GiflibReader(slice<u8> input): input_(input) {}
    GiflibReader(const GiflibReader&)                    = delete;
    auto operator=(const GiflibReader&) -> GiflibReader& = delete;
    ~GiflibReader() {
        [[unsafe]] {
            if (gif_) DGifCloseFile(gif_, nullptr);
        }
    }

    auto decode() -> Result<licolor::PixelBuffer, String> {
        [[unsafe]] {
            int error {};
            gif_ = DGifOpen(this, read, &error);
            if (! gif_) return Err(rstd::format("DGifOpen failed ({})", i32(error)));
            if (DGifSlurp(gif_) != GIF_OK)
                return Err(rstd::format("DGifSlurp failed ({})", i32(gif_->Error)));
            if (gif_->ImageCount != 1) return Err("giflib case requires one image"_Str);

            const auto& frame   = gif_->SavedImages[0];
            const auto& rect    = frame.ImageDesc;
            const auto* palette = rect.ColorMap ? rect.ColorMap : gif_->SColorMap;
            if (! palette || rect.Width <= 0 || rect.Height <= 0 || rect.Left < 0 || rect.Top < 0 ||
                rect.Left + rect.Width > gif_->SWidth || rect.Top + rect.Height > gif_->SHeight)
                return Err("giflib returned an invalid image rectangle or palette"_Str);

            GraphicsControlBlock control {};
            const auto           transparent = DGifSavedExtensionToGCB(gif_, 0, &control) == GIF_OK
                                                   ? control.TransparentColor
                                                   : NO_TRANSPARENT_COLOR;
            auto output = licolor::PixelBuffer::make(u32(gif_->SWidth),
                                                     u32(gif_->SHeight),
                                                     licolor::PixelFormat::Rgba8,
                                                     ligif::DecodeLimits {}.max_output_bytes);
            if (output.is_err()) return Err("cannot allocate giflib RGBA canvas"_Str);
            auto        pixels  = output.unwrap();
            const auto  stride  = pixels.stride().to_primitive();
            auto*       canvas  = reinterpret_cast<unsigned char*>(pixels.bytes_mut().as_raw_ptr());
            const auto* indices = frame.RasterBits;
            for (int y = 0; y < rect.Height; ++y) {
                auto* pixel = canvas + (rect.Top + y) * stride + rect.Left * 4;
                for (int x = 0; x < rect.Width; ++x, ++indices, pixel += 4) {
                    const int index = *indices;
                    if (index >= palette->ColorCount)
                        return Err("giflib palette index out of range"_Str);
                    if (index == transparent) continue;
                    const auto& color = palette->Colors[index];
                    pixel[0]          = color.Red;
                    pixel[1]          = color.Green;
                    pixel[2]          = color.Blue;
                    pixel[3]          = 255;
                }
            }
            return Ok(rstd::move(pixels));
        }
    }
};
#endif

struct AnimationInfo {
    ligif::Header header;
    u64           frames {};
};

auto read_animation(slice<u8> input, auto observe) -> Result<AnimationInfo, String> {
    auto stream = rstd_try(
        ligif::StreamDecoder::open(rstd::io::Cursor(input)).map_err(error_message<ligif::Error>));
    auto animation =
        rstd_try(rstd::move(stream).into_animation().map_err(error_message<ligif::Error>));
    AnimationInfo info { animation.info() };
    for (;;) {
        auto frame = rstd_try(animation.next_frame().map_err(error_message<ligif::Error>));
        if (frame.is_none()) return Ok(info);
        observe(frame->pixels.bytes());
        ++info.frames;
    }
}

auto add_case(Suite&   suite,
              ref<str> operation,
              ref<str> implementation,
              usize    input_size,
              u64      canvas_pixels,
              u64      frames,
              auto     run) -> Result<empty, String> {
    CaseDescriptor descriptor { .id             = rstd::format("{}/{}", operation, implementation),
                                .suite          = "gif"_Str,
                                .revision       = "1"_Str,
                                .implementation = String::make(implementation) };
    return suite.add_function(rstd::move(descriptor), [=](Bench& bench, ref<str> name) {
        RunConfig config { .unit                = "gif"_Str,
                           .bytes_per_iteration = u64(input_size.to_primitive()) };
        config.quantities.push({ "frames"_Str, WorkUnit::Count, frames });
        config.quantities.push({ "pixels"_Str, WorkUnit::Count, canvas_pixels * frames });
        auto measured = bench.run_fallible(name, run, rstd::move(config));
        return complete_measurement(rstd::move(measured), Ok(empty {}));
    });
}

auto bench_file(Runner& runner, ref<str> name) -> Result<bool, String> {
    const auto path = rstd::path::PathBuf::from(name);
    const auto bytes =
        rstd_try(rstd::fs::read(path.as_path()).map_err(error_message<rstd::io::Error>));
    const auto input = bytes.as_slice();
    const auto info  = rstd_try(read_animation(input, [](slice<u8>) {
    }));
    const auto pixels =
        u64(info.header.width.to_primitive()) * u64(info.header.height.to_primitive());
    const auto decode_frame = [input] {
        return ligif::decode(input).map_err(error_message<ligif::Error>);
    };
    const auto observe = [](slice<u8> rgba) {
        rstd::hint::black_box(rgba);
    };

    Suite suite;
    rstd_try(add_case(suite,
                      "frame"_str,
                      "ligif"_str,
                      input.len(),
                      pixels,
                      u64(1),
                      [=]() -> Result<empty, String> {
                          const auto image = rstd_try(decode_frame());
                          observe(image.pixels.bytes());
                          return Ok(empty {});
                      }));
    if (info.frames > u64(1)) {
        rstd_try(add_case(suite,
                          "animation"_str,
                          "ligif"_str,
                          input.len(),
                          pixels,
                          info.frames,
                          [=]() -> Result<empty, String> {
                              rstd_try(read_animation(input, observe));
                              return Ok(empty {});
                          }));
    }
#if LITO_FEAT_GIFLIB
    if (info.frames == u64(1)) {
        const auto native    = rstd_try(decode_frame());
        const auto reference = rstd_try(GiflibReader(input).decode());
        if (native.header.width != reference.width() ||
            native.header.height != reference.height() ||
            native.pixels.bytes() != reference.bytes())
            return Err("ligif and giflib produced different RGBA canvases"_Str);
        rstd_try(add_case(suite,
                          "frame"_str,
                          "giflib"_str,
                          input.len(),
                          pixels,
                          u64(1),
                          [=]() -> Result<empty, String> {
                              const auto image = rstd_try(GiflibReader(input).decode());
                              observe(image.bytes());
                              return Ok(empty {});
                          }));
    }
#endif

    rstd::io::println("{} ({}×{}, {} frames, {} input bytes)",
                      name,
                      info.header.width,
                      info.header.height,
                      info.frames,
                      input.len());
    ConsoleRenderer renderer;
    for (usize i {}; i < suite.len(); ++i) renderer.include(suite.descriptor(i).id.as_str());
    auto            output = rstd::io::stdout();
    ConsoleReporter reporter { output, rstd::move(renderer) };
    return Ok(rstd_try(runner.run(suite, reporter)).passed());
}
} // namespace

auto main(int argc, const char* const* argv) -> int {
    [[unsafe]] { rstd::env::args_init(argc, argv); }
    RunnerOptions options;
    options.sampling.warmup_iterations = u64(1);
    Vec<String> paths;
    auto        args = rstd::env::args();
    args.next();
    while (auto arg = args.next()) {
        if (*arg == "--help"_str) {
            rstd::io::println(
                "Usage: ligif-bench [--case=OPERATION/CODEC] [--iterations=N] GIF...\n"
                "Cases: frame/ligif, animation/ligif (multi-frame inputs), frame/giflib "
                "(single-frame inputs).\n"
                "Build with --features giflib to enable the pkg-config libgif comparison.\n"
                "Local inputs can go in benches/data/.");
            return 0;
        }
        if (auto id = arg->as_str().strip_prefix("--case="_str)) {
            options.id = Some(String::make(*id));
        } else if (auto count = arg->as_str().strip_prefix("--iterations="_str)) {
            auto iterations = rstd::from_str<u64>(*count);
            if (iterations.is_err() || *iterations == u64()) {
                rstd::io::eprintln("--iterations requires a positive integer");
                return 2;
            }
            options.sampling.epochs                 = usize(1);
            options.sampling.exact_epoch_iterations = Some(iterations.unwrap());
        } else {
            paths.push(arg.unwrap());
        }
    }
    if (paths.is_empty()) {
        rstd::io::eprintln("Pass at least one GIF file. See --help.");
        return 2;
    }
    Runner runner(rstd::move(options));
    bool   passed = true;
    for (const auto& path : paths) {
        auto result = bench_file(runner, path.as_str());
        if (result.is_err()) {
            rstd::io::eprintln("{}: {}", path, result.unwrap_err());
            passed = false;
        } else {
            passed &= *result;
        }
    }
    return passed ? 0 : 1;
}
