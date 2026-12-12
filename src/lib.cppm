module;
#include <rstd/enum.hpp>
export module ligif;
export import rstd;
export import licolor;
export import limediameta;

using namespace rstd::prelude;

namespace ligif
{
struct StreamDecoderState;
struct AnimationDecoderState;
using rstd::alloc::SharedAllocator;
} // namespace ligif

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

enum class Disposal
{
    Unspecified,
    Keep,
    Background,
    Previous
};

struct FrameInfo {
    u32      left {}, top {}, width {}, height {}, delay_ms {};
    Disposal disposal = Disposal::Unspecified;
};

struct AnimationFrame {
    FrameInfo            info;
    licolor::PixelBuffer pixels;
};

struct DecodeLimits {
    usize                 max_input_bytes { 256 * 1024 * 1024 };
    usize                 max_output_bytes { 256 * 1024 * 1024 };
    limediameta::Metadata metadata {};
};

auto matches_signature(slice<u8> bytes) noexcept -> bool;

class AnimationDecoder {
    Option<Box<AnimationDecoderState, SharedAllocator>> state_;
    Header                                              header_ {};
    u32                                                 loops_ { 1 };
    bool                                                ended_ { false };
    explicit AnimationDecoder(Box<AnimationDecoderState, SharedAllocator> state) noexcept;
    friend class StreamDecoder;

public:
    AnimationDecoder(AnimationDecoder&& other) noexcept;
    auto operator=(AnimationDecoder&& other) noexcept -> AnimationDecoder&;
    ~AnimationDecoder();

    auto info() const noexcept -> Header;
    // Total plays, including the first play. Zero means infinite. Extensions can update this.
    auto loop_count() const noexcept -> u32;
    // Returns an owned logical-screen image, or None after the trailer. An error ends decoding.
    auto next_frame() -> GifResult<Option<AnimationFrame>>;
    auto next_frame(SharedAllocator output) -> GifResult<Option<AnimationFrame>>;
};

class StreamDecoder {
    Option<Box<StreamDecoderState, SharedAllocator>> state_;
    explicit StreamDecoder(Box<StreamDecoderState, SharedAllocator> state) noexcept;

public:
    template<typename Reader>
        requires rstd::Impled<Reader, rstd::io::Read>
    static auto open(Reader                       input,
                     DecodeLimits                 limits            = {},
                     usize                        max_working_bytes = usize(256 * 1024 * 1024),
                     rstd::alloc::SharedAllocator working = {}) -> GifResult<StreamDecoder> {
        using ReadBox = Box<dyn<rstd::io::Read>, rstd::alloc::SharedAllocator>;
        auto owned    = ReadBox::try_make_in(working.clone(), rstd::move(input));
        if (owned.is_err()) return Err(Error::Allocation());
        return open(owned.unwrap(), limits, max_working_bytes, rstd::move(working));
    }

    StreamDecoder(const StreamDecoder&)                    = delete;
    auto operator=(const StreamDecoder&) -> StreamDecoder& = delete;
    StreamDecoder(StreamDecoder&& other) noexcept;
    auto operator=(StreamDecoder&& other) noexcept -> StreamDecoder&;
    ~StreamDecoder();

    // Reads the logical screen header. The working limit covers LZW and any compositing buffers.
    static auto open(Box<dyn<rstd::io::Read>, rstd::alloc::SharedAllocator> input,
                     DecodeLimits                                           limits = {},
                     usize           max_working_bytes = usize(256 * 1024 * 1024),
                     SharedAllocator allocator         = {}) -> GifResult<StreamDecoder>;
    // Copies up to 13 already-read bytes. The reader starts immediately after the prefix.
    static auto open_with_prefix(Box<dyn<rstd::io::Read>, rstd::alloc::SharedAllocator> input,
                                 slice<u8>                                              prefix,
                                 DecodeLimits                                           limits = {},
                                 usize           max_working_bytes = usize(256 * 1024 * 1024),
                                 SharedAllocator allocator = {}) -> GifResult<StreamDecoder>;
    template<typename Reader>
        requires rstd::Impled<Reader, rstd::io::Read>
    static auto open_with_prefix(Reader       input,
                                 slice<u8>    prefix,
                                 DecodeLimits limits                  = {},
                                 usize        max_working_bytes       = usize(256 * 1024 * 1024),
                                 rstd::alloc::SharedAllocator working = {})
        -> GifResult<StreamDecoder> {
        using ReadBox = Box<dyn<rstd::io::Read>, rstd::alloc::SharedAllocator>;
        auto owned    = ReadBox::try_make_in(working.clone(), rstd::move(input));
        if (owned.is_err()) return Err(Error::Allocation());
        return open_with_prefix(
            owned.unwrap(), prefix, limits, max_working_bytes, rstd::move(working));
    }
    auto info() const& noexcept [[clang::lifetimebound]] -> const Header&;
    auto info() const&& -> const Header& = delete;

    // Draws the first image on a transparent canvas and consumes through the GIF trailer.
    auto decode() && -> GifResult<Image>;
    auto decode(SharedAllocator output) && -> GifResult<Image>;
    // Reads through the first image descriptor so leading animation extensions are available.
    auto into_animation() && -> GifResult<AnimationDecoder>;
};

auto decode(slice<u8>       bytes,
            DecodeLimits    limits            = {},
            usize           max_working_bytes = usize(256 * 1024 * 1024),
            SharedAllocator allocator         = {}) -> GifResult<Image>;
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
