module ligif;
import licompto;

using namespace rstd::prelude;
using namespace rstd::literals;

namespace ligif
{
namespace
{
namespace io = rstd::io;

constexpr usize header_size(13);
constexpr u8    extension(0x21), image_separator(0x2c), trailer(0x3b);

auto read_input(Box<dyn<io::Read>>& input, mut_ref<u8[]> bytes) -> GifResult<empty> {
    auto read = io::read_exact(input, bytes);
    if (read.is_ok()) return Ok(empty {});
    auto error = read.unwrap_err();
    if (error.kind() == io::ErrorKind { io::ErrorKind::UnexpectedEof })
        return Err(Error::UnexpectedEof());
    return Err(Error::Io(rstd::move(error)));
}

struct GifInput {
    Box<dyn<io::Read>> reader;
    usize              remaining;

    auto read(mut_ref<u8[]> bytes) -> GifResult<empty> {
        const auto size = bytes.len();
        if (size > remaining) return Err(Error::LimitExceeded());
        auto result = read_input(reader, bytes);
        if (result.is_ok()) remaining -= size;
        return result;
    }

    auto octet() -> GifResult<u8> {
        array<u8, 1> byte {};
        auto         result = read(byte.as_mut_slice());
        if (result.is_err()) return Err(result.unwrap_err());
        return Ok(byte.as_slice()[usize()]);
    }

    auto skip(usize size) -> GifResult<empty> {
        array<u8, 255> discard {};
        while (size != usize()) {
            const auto count   = rstd::min(size, usize(255));
            auto       skipped = read(discard.as_mut_slice().subslice(usize(), count));
            if (skipped.is_err()) return skipped;
            size -= count;
        }
        return Ok(empty {});
    }

    auto skip_subblocks() -> GifResult<empty> {
        for (;;) {
            auto length = octet();
            if (length.is_err()) return Err(length.unwrap_err());
            const auto size = usize(length.unwrap().to_primitive());
            if (size == usize()) return Ok(empty {});
            auto skipped = skip(size);
            if (skipped.is_err()) return skipped;
        }
    }

    auto lzw_code_size() -> GifResult<u8> {
        auto read_size = octet();
        if (read_size.is_err()) return Err(read_size.unwrap_err());
        const auto size = read_size.unwrap();
        if (size < u8(2) || size > u8(8)) return Err(Error::InvalidData());
        return Ok(size);
    }
};

auto le16(slice<u8> bytes, usize offset) noexcept -> usize {
    return usize(u16::from_le_bytes({ bytes[offset], bytes[offset + usize(1)] }).to_primitive());
}

auto palette_size(u8 packed) noexcept -> usize {
    const auto flags = packed.to_primitive();
    return (flags & 128u) ? usize(2u << (flags & 7u)) : usize();
}

struct Palette {
    array<licolor::Rgb8, 256> colors {};
    usize                     count {};
};

auto read_palette(GifInput& input, usize size, Palette& palette) -> GifResult<empty> {
    palette.count = size;
    if (size == usize()) return Ok(empty {});
    array<u8, 768> bytes {};
    auto           read = input.read(bytes.as_mut_slice().subslice(usize(), size * usize(3)));
    if (read.is_err()) return read;
    const auto packed = bytes.as_slice();
    for (usize i {}; i < size; ++i) {
        const auto start  = i * usize(3);
        palette.colors[i] = { packed[start], packed[start + usize(1)], packed[start + usize(2)] };
    }
    return Ok(empty {});
}

struct Frame {
    usize left, top, width, height, local_colors;
    bool  interlaced;
};

auto read_frame(GifInput& input, Header header) -> GifResult<Frame> {
    array<u8, 9> descriptor {};
    auto         read = input.read(descriptor.as_mut_slice());
    if (read.is_err()) return Err(read.unwrap_err());
    const auto bytes  = descriptor.as_slice();
    const auto packed = bytes[usize(8)];
    Frame      frame {
        le16(bytes, usize(0)), le16(bytes, usize(2)), le16(bytes, usize(4)),
        le16(bytes, usize(6)), palette_size(packed),  (packed.to_primitive() & 64u) != 0
    };
    const auto width  = usize(header.width.to_primitive());
    const auto height = usize(header.height.to_primitive());
    if (frame.width == usize() || frame.height == usize() || frame.left > width ||
        frame.top > height || frame.width > width - frame.left || frame.height > height - frame.top)
        return Err(Error::InvalidData());
    return Ok(frame);
}

auto read_extension(GifInput& input, Option<u8>& transparency) -> GifResult<empty> {
    auto read_label = input.octet();
    if (read_label.is_err()) return Err(read_label.unwrap_err());
    const auto label = read_label.unwrap().to_primitive();
    if (label == 0xf9 || label == 0x01 || label == 0xff) {
        const auto expected_size = u8(label == 0xf9 ? 4 : label == 0x01 ? 12 : 11);
        auto       length        = input.octet();
        if (length.is_err()) return Err(length.unwrap_err());
        if (length.unwrap() != expected_size) return Err(Error::InvalidData());
        if (label == 0xf9) {
            array<u8, 5> control {};
            auto         read = input.read(control.as_mut_slice());
            if (read.is_err()) return read;
            const auto bytes = control.as_slice();
            if (bytes[usize(4)] != u8()) return Err(Error::InvalidData());
            transparency = (bytes[usize()].to_primitive() & 1u) ? Some(bytes[usize(3)]) : None();
            return Ok(empty {});
        }
        auto skipped = input.skip(usize(expected_size.to_primitive()));
        if (skipped.is_err()) return skipped;
        if (label == 0x01) transparency = None();
    }
    return input.skip_subblocks();
}

struct FrameOutput {
    Frame                 frame;
    licolor::PixelViewMut canvas;
    Option<u8>            transparency;
    usize                 written {}, x {}, y {};
    usize                 pass {};

    auto append(slice<u8> indices, const Palette& palette) -> GifResult<empty> {
        if (indices.len() > frame.width * frame.height - written) return Err(Error::InvalidData());
        for (auto index : indices) {
            const auto i = usize(index.to_primitive());
            if (i >= palette.count) return Err(Error::InvalidData());
            if (transparency.is_none() || *transparency != index) {
                const auto color = palette.colors[i];
                const auto pixel = (frame.top + y) * canvas.stride + (frame.left + x) * usize(4);
                canvas.bytes[pixel + usize(0)] = color.red;
                canvas.bytes[pixel + usize(1)] = color.green;
                canvas.bytes[pixel + usize(2)] = color.blue;
                canvas.bytes[pixel + usize(3)] = u8(255);
            }
            ++written;
            ++x;
            if (x == frame.width) {
                x = usize();
                if (! frame.interlaced) {
                    ++y;
                } else {
                    constexpr array<usize, 4> starts { usize(0), usize(4), usize(2), usize(1) };
                    constexpr array<usize, 4> steps { usize(8), usize(8), usize(4), usize(2) };
                    y += steps[pass];
                    while (y >= frame.height && pass < usize(3)) y = starts[++pass];
                }
            }
        }
        return Ok(empty {});
    }
};

auto decode_frame(GifInput&      input,
                  FrameOutput&   output,
                  const Palette& palette,
                  usize          max_working_bytes) -> GifResult<empty> {
    if (palette.count == usize()) return Err(Error::InvalidData());
    auto code_size = input.lzw_code_size();
    if (code_size.is_err()) return Err(code_size.unwrap_err());
    const auto pixels = output.frame.width * output.frame.height;
    auto       made   = licompto::LzwDecoder::make(
        code_size.unwrap(), u64(pixels.to_primitive()), max_working_bytes);
    if (made.is_err()) {
        auto error = made.unwrap_err();
        if (error.is_Allocation()) return Err(Error::Allocation());
        if (error.is_LimitExceeded()) return Err(Error::LimitExceeded());
        return Err(Error::InvalidData());
    }
    auto           decoder = made.unwrap();
    array<u8, 255> compressed {};
    array<u8, 256> indices {};
    for (;;) {
        auto length = input.octet();
        if (length.is_err()) return Err(length.unwrap_err());
        const auto size = usize(length.unwrap().to_primitive());
        const auto end  = size == usize() ? licompto::InputEnd::End : licompto::InputEnd::More;
        auto       read = input.read(compressed.as_mut_slice().subslice(usize(), size));
        if (read.is_err()) return read;
        const auto bytes = compressed.as_slice().subslice(usize(), size);
        usize      consumed {};
        for (;;) {
            auto step = decoder.process(
                bytes.subslice(consumed, size - consumed), indices.as_mut_slice(), end);
            if (step.is_err()) {
                if (step.unwrap_err().is_UnexpectedEof()) return Err(Error::UnexpectedEof());
                return Err(Error::InvalidData());
            }
            const auto progress = step.unwrap();
            consumed += progress.consumed;
            auto written =
                output.append(indices.as_slice().subslice(usize(), progress.written), palette);
            if (written.is_err()) return written;
            if (progress.status == licompto::StreamStatus::StreamEnd) {
                if (output.written != pixels) return Err(Error::InvalidData());
                if (end == licompto::InputEnd::End) return Ok(empty {});
                return input.skip_subblocks();
            }
            if (progress.status == licompto::StreamStatus::NeedInput) {
                if (end == licompto::InputEnd::End) return Err(Error::UnexpectedEof());
                break;
            }
        }
    }
}

auto skip_frame(GifInput& input, Frame frame) -> GifResult<empty> {
    auto skipped = input.skip(frame.local_colors * usize(3));
    if (skipped.is_err()) return skipped;
    auto code_size = input.lzw_code_size();
    if (code_size.is_err()) return Err(code_size.unwrap_err());
    return input.skip_subblocks();
}

auto read_first_image(GifInput&      input,
                      Header         header,
                      Frame          frame,
                      const Palette& global,
                      Option<u8>     transparency,
                      usize          max_output_bytes,
                      usize          max_working_bytes) -> GifResult<licolor::PixelBuffer> {
    Palette local {};
    if (frame.local_colors != usize()) {
        auto read = read_palette(input, frame.local_colors, local);
        if (read.is_err()) return Err(read.unwrap_err());
    }
    auto allocated = licolor::PixelBuffer::make(
        header.width, header.height, header.pixel_format(), max_output_bytes);
    if (allocated.is_err()) {
        switch (allocated.unwrap_err()) {
        case licolor::PixelError::LimitExceeded: return Err(Error::LimitExceeded());
        case licolor::PixelError::Allocation: return Err(Error::Allocation());
        default: return Err(Error::InvalidData());
        }
    }
    auto        pixels = allocated.unwrap();
    FrameOutput output { frame, pixels.view_mut(), transparency };
    const auto& palette = frame.local_colors == usize() ? global : local;
    auto        decoded = decode_frame(input, output, palette, max_working_bytes);
    if (decoded.is_err()) return Err(decoded.unwrap_err());
    return Ok(rstd::move(pixels));
}
} // namespace

struct StreamDecoderState {
    GifInput input;
    Header   header;
    usize    global_colors, max_output_bytes, max_working_bytes;
};

auto matches_signature(slice<u8> bytes) noexcept -> bool {
    if (bytes.len() < usize(6)) return false;
    const auto signature = bytes.subslice(usize(), usize(6));
    return signature == "GIF87a"_bytes || signature == "GIF89a"_bytes;
}

StreamDecoder::StreamDecoder(Box<StreamDecoderState> state) noexcept
    : state_(Some(rstd::move(state))) {
}

StreamDecoder::StreamDecoder(StreamDecoder&& other) noexcept: state_(other.state_.take()) {
}

auto StreamDecoder::operator=(StreamDecoder&& other) noexcept -> StreamDecoder& {
    if (this != &other) state_ = other.state_.take();
    return *this;
}

StreamDecoder::~StreamDecoder() = default;

auto StreamDecoder::open(Box<dyn<io::Read>> input, DecodeLimits limits, usize max_working_bytes)
    -> GifResult<StreamDecoder> {
    return open_with_prefix(rstd::move(input), {}, limits, max_working_bytes);
}

auto StreamDecoder::open_with_prefix(Box<dyn<io::Read>> input,
                                     slice<u8>          prefix,
                                     DecodeLimits       limits,
                                     usize max_working_bytes) -> GifResult<StreamDecoder> {
    if (prefix.len() > header_size) return Err(Error::InvalidData());
    if (limits.max_input_bytes < header_size) return Err(Error::LimitExceeded());
    array<u8, 13> wire {};
    rstd::slice_::copy_from_slice(wire.as_mut_slice().subslice(usize(), prefix.len()), prefix);
    auto read =
        read_input(input, wire.as_mut_slice().subslice(prefix.len(), header_size - prefix.len()));
    if (read.is_err()) return Err(read.unwrap_err());
    const auto bytes = wire.as_slice();
    if (! matches_signature(bytes)) return Err(Error::InvalidData());
    const auto width  = le16(bytes, usize(6));
    const auto height = le16(bytes, usize(8));
    if (width == usize() || height == usize()) return Err(Error::InvalidData());
    const Header header { u32(width.to_primitive()), u32(height.to_primitive()) };
    const auto   raster_size = u64(width.to_primitive()) * u64(height.to_primitive()) *
                               u64(licolor::pixel_bytes(header.pixel_format()).to_primitive());
    if (raster_size > u64(limits.max_output_bytes.to_primitive()))
        return Err(Error::LimitExceeded());
    auto state = Box<StreamDecoderState>::try_make(
        StreamDecoderState { { rstd::move(input), limits.max_input_bytes - header_size },
                             header,
                             palette_size(bytes[usize(10)]),
                             limits.max_output_bytes,
                             max_working_bytes });
    if (state.is_err()) return Err(Error::Allocation());
    return Ok(StreamDecoder(state.unwrap()));
}

auto StreamDecoder::info() const& noexcept -> const Header& {
    static constexpr Header empty_header {};
    return state_.is_some() ? (*state_)->header : empty_header;
}

auto StreamDecoder::decode() && -> GifResult<Image> {
    if (state_.is_none()) return Err(Error::InvalidState());
    auto       state  = state_.take().unwrap();
    const auto header = state->header;
    Palette    global {};
    auto       read = read_palette(state->input, state->global_colors, global);
    if (read.is_err()) return Err(read.unwrap_err());
    Option<u8>                   transparency {};
    Option<licolor::PixelBuffer> pixels {};
    for (;;) {
        auto next = state->input.octet();
        if (next.is_err()) return Err(next.unwrap_err());
        const auto tag = next.unwrap();
        if (tag == trailer) {
            if (pixels.is_none()) return Err(Error::InvalidData());
            return Ok(Image { header, pixels.take().unwrap() });
        }
        if (tag == extension) {
            auto skipped = read_extension(state->input, transparency);
            if (skipped.is_err()) return Err(skipped.unwrap_err());
            continue;
        }
        if (tag != image_separator) return Err(Error::InvalidData());

        auto descriptor = read_frame(state->input, header);
        if (descriptor.is_err()) return Err(descriptor.unwrap_err());
        const auto frame = descriptor.unwrap();
        if (pixels.is_none()) {
            auto decoded = read_first_image(state->input,
                                            header,
                                            frame,
                                            global,
                                            transparency,
                                            state->max_output_bytes,
                                            state->max_working_bytes);
            if (decoded.is_err()) return Err(decoded.unwrap_err());
            pixels = Some(decoded.unwrap());
        } else {
            auto skipped = skip_frame(state->input, frame);
            if (skipped.is_err()) return Err(skipped.unwrap_err());
        }
        transparency = None();
    }
}

auto decode(slice<u8> bytes, DecodeLimits limits, usize max_working_bytes) -> GifResult<Image> {
    auto input = Box<dyn<io::Read>>::try_make(io::Cursor(bytes));
    if (input.is_err()) return Err(Error::Allocation());
    auto opened = StreamDecoder::open(input.unwrap(), limits, max_working_bytes);
    if (opened.is_err()) return Err(opened.unwrap_err());
    return opened.unwrap().decode();
}
} // namespace ligif
