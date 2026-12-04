module;
#include <rstd/enum.hpp>
export module ligif;
export import rstd;
export import licolor;

using namespace rstd::prelude;

namespace ligif
{
struct StreamDecoderState;
}

export namespace ligif
{
class Error {
    RSTD_ENUM(Error,
              (InvalidData),
              (UnexpectedEof),
              (LimitExceeded),
              (Allocation),
              (InvalidState),
              (Io, (rstd::io::Error cause;)))
};

template<typename T>
using GifResult = Result<T, Error>;

struct Header {
    u32 width {}, height {};

    auto pixel_format() const noexcept -> licolor::PixelFormat {
        return licolor::PixelFormat::Rgba8;
    }
};

struct Image {
    Header               header;
    licolor::PixelBuffer pixels;
};

struct DecodeLimits {
    usize max_input_bytes { 256 * 1024 * 1024 };
    usize max_output_bytes { 256 * 1024 * 1024 };
};

auto matches_signature(slice<u8> bytes) noexcept -> bool;

class StreamDecoder {
    Option<Box<StreamDecoderState>> state_;
    explicit StreamDecoder(Box<StreamDecoderState> state) noexcept;

public:
    StreamDecoder(const StreamDecoder&)                    = delete;
    auto operator=(const StreamDecoder&) -> StreamDecoder& = delete;
    StreamDecoder(StreamDecoder&& other) noexcept;
    auto operator=(StreamDecoder&& other) noexcept -> StreamDecoder&;
    ~StreamDecoder();

    // Reads the logical screen header. The working limit applies to the LZW decoder state.
    static auto open(Box<dyn<rstd::io::Read>> input,
                     DecodeLimits             limits            = {},
                     usize                    max_working_bytes = usize(256 * 1024 * 1024))
        -> GifResult<StreamDecoder>;
    // Copies up to 13 already-read bytes. The reader starts immediately after the prefix.
    static auto open_with_prefix(Box<dyn<rstd::io::Read>> input,
                                 slice<u8>                prefix,
                                 DecodeLimits             limits = {},
                                 usize max_working_bytes         = usize(256 * 1024 * 1024))
        -> GifResult<StreamDecoder>;
    auto info() const& noexcept [[clang::lifetimebound]] -> const Header&;
    auto info() const&& -> const Header& = delete;

    // Draws the first image on a transparent canvas and consumes through the GIF trailer.
    auto decode() && -> GifResult<Image>;
};

auto decode(slice<u8>    bytes,
            DecodeLimits limits            = {},
            usize        max_working_bytes = usize(256 * 1024 * 1024)) -> GifResult<Image>;
} // namespace ligif

export namespace rstd
{
template<>
struct Impl<fmt::Display, ligif::Error> : ImplBase<ligif::Error> {
    auto fmt(fmt::Formatter& f) const -> bool {
        using namespace rstd::literals;
        auto write = [&](ref<str> label) {
            return f.write_fmt(fmt::Arguments::make("GIF error: {}", label));
        };
        RSTD_MATCH(this->self()) {
            RSTD_CASE(InvalidData) {
                return write("invalid data"_str);
            }
            RSTD_CASE(UnexpectedEof) {
                return write("unexpected end of input"_str);
            }
            RSTD_CASE(LimitExceeded) {
                return write("resource limit exceeded"_str);
            }
            RSTD_CASE(Allocation) {
                return write("allocation failed"_str);
            }
            RSTD_CASE(InvalidState) {
                return write("invalid decoder state"_str);
            }
            RSTD_CASE(Io, cause) {
                return write("I/O failed"_str) && f.write_fmt(fmt::Arguments::make(": {}", cause));
            }
        }
        return false;
    }
};
template<>
struct Impl<fmt::Debug, ligif::Error> : Impl<fmt::Display, ligif::Error> {};
template<>
struct Impl<error::Error, ligif::Error> : DefaultInImpl<error::Error, ligif::Error> {
    auto source() const noexcept -> Option<error::ErrorRef> {
        RSTD_MATCH(this->self()) {
            RSTD_CASE(Io, cause) {
                return Some(dyn<error::Error>::from_ref(cause));
            }
        default: return None();
        }
    }
};
} // namespace rstd
