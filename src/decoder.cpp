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

auto read_input(Box<dyn<io::Read>, rstd::alloc::SharedAllocator>& input, mut_ref<u8[]> bytes)
    -> GifResult<empty> {
    auto read = io::read_exact(input, bytes);
    if (read.is_ok()) return Ok(empty {});
    auto error = read.unwrap_err();
    if (error.kind() == io::ErrorKind { io::ErrorKind::UnexpectedEof })
        return Err(Error::UnexpectedEof());
    return Err(Error::Io(rstd::move(error)));
}

struct GifInput {
    Box<dyn<io::Read>, rstd::alloc::SharedAllocator> reader;
    usize                                            remaining;
    limediameta::Metadata                            metadata {};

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

static_assert(sizeof(licolor::Srgba8) == 4);

struct Palette {
    array<licolor::Srgba8, 256> colors {};
    usize                       count {};

    auto expand(slice<u8> indices, mut_ref<u8[]> row, unsigned transparent) const noexcept -> bool {
        const auto length = indices.len().to_primitive();
        const auto size   = count.to_primitive();
        // The caller bounds the RGBA span to exactly four bytes per index.
        [[unsafe]] {
            const auto* input  = indices.as_raw_ptr();
            auto*       output = row.as_raw_ptr();
            const auto* table  = colors.data();
            if (size == 256 && transparent == 256) {
                for (size_t i = 0; i < length; ++i)
                    __builtin_memcpy(output + 4 * i, table + unsigned(input[i]), 4);
            } else {
                for (size_t i = 0; i < length; ++i) {
                    const auto index = unsigned(input[i]);
                    if (index >= size) return false;
                    if (index != transparent) __builtin_memcpy(output + 4 * i, table + index, 4);
                }
            }
        }
        return true;
    }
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

struct GraphicControl {
    Option<u8> transparency;
    u32        delay_ms {};
    Disposal   disposal = Disposal::Unspecified;
};

struct SourceFrame {
    Frame          rect;
    GraphicControl control;

    auto info() const noexcept -> FrameInfo {
        return { u32(rect.left.to_primitive()),
                 u32(rect.top.to_primitive()),
                 u32(rect.width.to_primitive()),
                 u32(rect.height.to_primitive()),
                 control.delay_ms,
                 control.disposal };
    }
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

auto disposal_method(unsigned packed) noexcept -> Disposal {
    switch ((packed >> 2u) & 7u) {
    case 1: return Disposal::Keep;
    case 2: return Disposal::Background;
    case 3:
    case 4: return Disposal::Previous;
    default: return Disposal::Unspecified;
    }
}

auto read_xmp(GifInput& input) -> GifResult<empty> {
    // XMP is stored verbatim. GIF sub-block length bytes are also part of the packet.
    constexpr usize trailer_size(258);
    const auto      limit = input.metadata.max_packet_bytes().saturating_add(trailer_size);
    auto            made  = input.metadata.allocate(usize());
    if (made.is_err()) return Err(Error::Allocation());
    auto bytes = made.unwrap();
    for (;;) {
        auto length = input.octet();
        if (length.is_err()) return Err(length.unwrap_err());
        auto       n     = usize(length.unwrap().to_primitive());
        const auto extra = n + usize(1);
        if (extra > limit - bytes.len()) return Err(Error::LimitExceeded());
        if (extra > bytes.capacity() - bytes.len()) {
            const auto grow = rstd::min(limit - bytes.len(), rstd::cmp::max(extra, bytes.len()));
            if (bytes.try_reserve_exact(grow).is_err()) return Err(Error::Allocation());
        }
        bytes.push(n.as_cast<u8>());
        if (n == usize()) break;
        auto offset = bytes.len();
        bytes.resize(offset + n, u8());
        auto read = input.read(bytes.deref_mut().subslice(offset, n));
        if (read.is_err()) return read;
    }
    if (bytes.len() < trailer_size) return Err(Error::InvalidData());
    const auto end = bytes.len() - trailer_size;
    if (bytes[end] != u8(1)) return Err(Error::InvalidData());
    for (unsigned i = 0; i < 256; ++i)
        if (bytes[end + usize(1 + i)] != u8(255 - i)) return Err(Error::InvalidData());
    bytes.truncate(end);
    if (input.metadata.store(limediameta::PacketKind::Xmp, rstd::move(bytes)).is_err())
        return Err(Error::LimitExceeded());
    return Ok(empty {});
}

auto read_application(GifInput& input, u32& loop_count) -> GifResult<empty> {
    array<u8, 11> identifier {};
    auto          read = input.read(identifier.as_mut_slice());
    if (read.is_err()) return read;
    const auto name = identifier.as_slice();
    if (name == "XMP DataXMP"_bytes && input.metadata.wants(limediameta::PacketKind::Xmp))
        return read_xmp(input);
    if (name != "NETSCAPE2.0"_bytes && name != "ANIMEXTS1.0"_bytes) return input.skip_subblocks();

    auto length = input.octet();
    if (length.is_err()) return Err(length.unwrap_err());
    const auto count = length.unwrap();
    if (count == u8()) return Ok(empty {});
    if (count == u8(3)) {
        array<u8, 3> payload {};
        auto         decoded = input.read(payload.as_mut_slice());
        if (decoded.is_err()) return decoded;
        const auto bytes = payload.as_slice();
        if (bytes[usize()] == u8(1)) {
            const auto repeats = le16(bytes, usize(1)).to_primitive();
            loop_count         = u32(repeats == 0 ? 0 : repeats + 1);
        }
    } else {
        auto skipped = input.skip(usize(count.to_primitive()));
        if (skipped.is_err()) return skipped;
    }
    return input.skip_subblocks();
}

auto read_extension(GifInput& input, GraphicControl& graphic, u32& loop_count) -> GifResult<empty> {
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
            const auto packed    = bytes[usize()].to_primitive();
            graphic.transparency = (packed & 1u) ? Some(bytes[usize(3)]) : None();
            graphic.delay_ms     = u32(le16(bytes, usize(1)).to_primitive() * 10u);
            graphic.disposal     = disposal_method(packed);
            return Ok(empty {});
        }
        if (label == 0xff) return read_application(input, loop_count);
        auto skipped = input.skip(usize(expected_size.to_primitive()));
        if (skipped.is_err()) return skipped;
        graphic = {};
    }
    return input.skip_subblocks();
}

struct FrameOutput {
    Frame                 frame;
    licolor::PixelViewMut canvas;
    unsigned              transparent;
    usize                 written {}, x {}, y {};
    usize                 pass {};

    void next_row() noexcept {
        x = usize();
        if (! frame.interlaced) {
            ++y;
            return;
        }
        constexpr array<usize, 4> starts { usize(0), usize(4), usize(2), usize(1) };
        constexpr array<usize, 4> steps { usize(8), usize(8), usize(4), usize(2) };
        y += steps[pass];
        while (y >= frame.height && pass < usize(3)) y = starts[++pass];
    }

    auto append(slice<u8> indices, const Palette& palette) -> GifResult<empty> {
        if (indices.len() > frame.width * frame.height - written) return Err(Error::InvalidData());
        usize offset {};
        while (offset < indices.len()) {
            const auto count = rstd::min(frame.width - x, indices.len() - offset);
            const auto start = (frame.top + y) * canvas.stride + (frame.left + x) * usize(4);
            auto       row   = canvas.bytes.subslice(start, count * usize(4));
            if (! palette.expand(indices.subslice(offset, count), row, transparent))
                return Err(Error::InvalidData());
            offset += count;
            x += count;
            if (x == frame.width) next_row();
        }
        written += indices.len();
        return Ok(empty {});
    }
};

auto decode_frame(GifInput&              input,
                  FrameOutput&           output,
                  const Palette&         palette,
                  usize                  max_working_bytes,
                  const SharedAllocator& allocator) -> GifResult<empty> {
    auto code_size = input.lzw_code_size();
    if (code_size.is_err()) return Err(code_size.unwrap_err());
    const auto pixels = output.frame.width * output.frame.height;
    auto       made   = licompto::LzwDecoder::make(code_size.unwrap(),
                                                   u64(pixels.to_primitive()),
                                                   max_working_bytes,
                                                   allocator.clone(),
                                                   licompto::LzwTermination::OutputSize);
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
        if (size == usize()) return Err(Error::UnexpectedEof());
        auto read = input.read(compressed.as_mut_slice().subslice(usize(), size));
        if (read.is_err()) return read;
        const auto bytes = compressed.as_slice().subslice(usize(), size);
        usize      consumed {};
        for (;;) {
            auto step =
                decoder.process(bytes.subslice(consumed, size - consumed), indices.as_mut_slice());
            if (step.is_err()) return Err(Error::InvalidData());
            const auto progress = step.unwrap();
            consumed += progress.consumed;
            auto written =
                output.append(indices.as_slice().subslice(usize(), progress.written), palette);
            if (written.is_err()) return written;
            // Some encoders omit the LZW end code after the last pixel.
            if (progress.status == licompto::StreamStatus::StreamEnd) return input.skip_subblocks();
            if (progress.status == licompto::StreamStatus::NeedInput) break;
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

auto draw_frame(GifInput&              input,
                SourceFrame            frame,
                const Palette&         global,
                licolor::PixelViewMut  canvas,
                usize                  max_working_bytes,
                bool                   allow_grayscale,
                const SharedAllocator& allocator) -> GifResult<empty> {
    const auto  transparent = frame.control.transparency.is_some()
                                  ? unsigned(frame.control.transparency->to_primitive())
                                  : 256u;
    FrameOutput output { frame.rect, canvas, transparent };
    if (frame.rect.local_colors == usize() && global.count != usize())
        return decode_frame(input, output, global, max_working_bytes, allocator);

    Palette local {};
    if (frame.rect.local_colors != usize()) {
        auto read = read_palette(input, frame.rect.local_colors, local);
        if (read.is_err()) return read;
    } else {
        if (! allow_grayscale) return Err(Error::InvalidData());
        local.count = usize(256);
        for (unsigned i = 0; i < 256; ++i) local.colors[usize(i)] = { u8(i), u8(i), u8(i) };
    }
    return decode_frame(input, output, local, max_working_bytes, allocator);
}

auto raster(u32 width, u32 height, usize limit, const SharedAllocator& allocator)
    -> GifResult<licolor::PixelBuffer> {
    auto allocated = licolor::PixelBuffer::make(
        width, height, licolor::PixelFormat::Rgba8, limit, allocator.clone());
    if (allocated.is_err()) {
        switch (allocated.unwrap_err()) {
        case licolor::PixelError::LimitExceeded: return Err(Error::LimitExceeded());
        case licolor::PixelError::Allocation: return Err(Error::Allocation());
        default: return Err(Error::InvalidData());
        }
    }
    return Ok(allocated.unwrap());
}

void fill_rect(licolor::PixelViewMut destination, licolor::Srgba8 color) {
    for (u32 y {}; y < destination.height; ++y) {
        auto row = destination.row(y).unwrap();
        [[unsafe]] {
            auto* output = row.as_raw_ptr();
            for (size_t i = 0; i < row.len().to_primitive(); i += 4)
                __builtin_memcpy(output + i, &color, 4);
        }
    }
}
} // namespace

struct StreamDecoderState {
    GifInput        input;
    Header          header;
    usize           global_colors, max_output_bytes, max_working_bytes;
    usize           background_index;
    SharedAllocator allocator;
    Palette         global {};
    u32             loop_count { 1 };

    auto read_global_palette() -> GifResult<empty> {
        return read_palette(input, global_colors, global);
    }

    auto next_source_frame() -> GifResult<Option<SourceFrame>> {
        GraphicControl control {};
        for (;;) {
            auto next = input.octet();
            if (next.is_err()) return Err(next.unwrap_err());
            const auto tag = next.unwrap();
            if (tag == trailer) return Ok(Option<SourceFrame> {});
            if (tag == extension) {
                auto read = read_extension(input, control, loop_count);
                if (read.is_err()) return Err(read.unwrap_err());
                continue;
            }
            if (tag != image_separator) return Err(Error::InvalidData());
            auto descriptor = read_frame(input, header);
            if (descriptor.is_err()) return Err(descriptor.unwrap_err());
            return Ok(Option<SourceFrame>(Some(SourceFrame { descriptor.unwrap(), control })));
        }
    }

    auto background(GraphicControl control) const noexcept -> licolor::Srgba8 {
        if (control.transparency.is_some() || background_index >= global.count)
            return { u8(), u8(), u8(), u8() };
        return global.colors[background_index];
    }
};

struct AnimationDecoderState {
    Box<StreamDecoderState, SharedAllocator> stream;
    licolor::PixelBuffer                     canvas;
    Option<SourceFrame>                      pending;
    bool                                     at_first_frame = true;

    auto render(SourceFrame frame, const SharedAllocator& output_memory)
        -> GifResult<AnimationFrame> {
        const auto metadata = frame.info();
        const auto draw     = [&](licolor::PixelBuffer& target) {
            return draw_frame(stream->input,
                              frame,
                              stream->global,
                              target.view_mut(),
                              stream->max_working_bytes - canvas.bytes().len(),
                              ! at_first_frame,
                              stream->allocator);
        };
        const bool restore = metadata.disposal == Disposal::Previous;
        if (! restore) {
            auto drawn = draw(canvas);
            if (drawn.is_err()) return Err(drawn.unwrap_err());
        }
        auto output =
            raster(canvas.width(), canvas.height(), stream->max_output_bytes, output_memory);
        if (output.is_err()) return Err(output.unwrap_err());
        auto pixels = output.unwrap();
        rstd::slice_::copy_from_slice(pixels.view_mut().bytes, canvas.bytes());

        if (restore) {
            // The output owns this frame, so the canvas can stay at its previous contents.
            auto drawn = draw(pixels);
            if (drawn.is_err()) return Err(drawn.unwrap_err());
        } else if (metadata.disposal == Disposal::Background) {
            auto part = canvas.view_mut()
                            .subview(metadata.left, metadata.top, metadata.width, metadata.height)
                            .unwrap();
            fill_rect(part, stream->background(frame.control));
        }
        at_first_frame = false;
        return Ok(AnimationFrame { metadata, rstd::move(pixels) });
    }

    auto next_frame(const SharedAllocator& output) -> GifResult<Option<AnimationFrame>> {
        auto frame = pending.take();
        if (frame.is_none()) {
            auto read = stream->next_source_frame();
            if (read.is_err()) return Err(read.unwrap_err());
            frame = read.unwrap();
            if (frame.is_none()) return Ok(Option<AnimationFrame> {});
        }
        auto image = render(frame.unwrap(), output);
        if (image.is_err()) return Err(image.unwrap_err());
        return Ok(Option<AnimationFrame>(Some(image.unwrap())));
    }
};

auto matches_signature(slice<u8> bytes) noexcept -> bool {
    if (bytes.len() < usize(6)) return false;
    const auto signature = bytes.subslice(usize(), usize(6));
    return signature == "GIF87a"_bytes || signature == "GIF89a"_bytes;
}

AnimationDecoder::AnimationDecoder(Box<AnimationDecoderState, SharedAllocator> state) noexcept
    : state_(Some(rstd::move(state))),
      header_((*state_)->stream->header),
      loops_((*state_)->stream->loop_count) {
}

AnimationDecoder::AnimationDecoder(AnimationDecoder&& other) noexcept
    : state_(other.state_.take()),
      header_(rstd::exchange(other.header_, Header {})),
      loops_(rstd::exchange(other.loops_, u32(1))),
      ended_(rstd::exchange(other.ended_, false)) {
}

auto AnimationDecoder::operator=(AnimationDecoder&& other) noexcept -> AnimationDecoder& {
    if (this != &other) {
        state_  = other.state_.take();
        header_ = rstd::exchange(other.header_, Header {});
        loops_  = rstd::exchange(other.loops_, u32(1));
        ended_  = rstd::exchange(other.ended_, false);
    }
    return *this;
}

AnimationDecoder::~AnimationDecoder() = default;

auto AnimationDecoder::info() const noexcept -> Header {
    return header_;
}

auto AnimationDecoder::loop_count() const noexcept -> u32 {
    return loops_;
}

auto AnimationDecoder::next_frame() -> GifResult<Option<AnimationFrame>> {
    return next_frame(state_.is_some() ? (*state_)->stream->allocator.clone() : SharedAllocator {});
}

auto AnimationDecoder::next_frame(SharedAllocator output) -> GifResult<Option<AnimationFrame>> {
    if (ended_) return Ok(Option<AnimationFrame> {});
    if (state_.is_none()) return Err(Error::InvalidState());
    auto frame = (*state_)->next_frame(output);
    loops_     = (*state_)->stream->loop_count;
    if (frame.is_err()) {
        state_ = None();
        return Err(frame.unwrap_err());
    }
    if (frame->is_none()) {
        state_ = None();
        ended_ = true;
    }
    return frame;
}

StreamDecoder::StreamDecoder(Box<StreamDecoderState, SharedAllocator> state) noexcept
    : state_(Some(rstd::move(state))) {
}

StreamDecoder::StreamDecoder(StreamDecoder&& other) noexcept: state_(other.state_.take()) {
}

auto StreamDecoder::operator=(StreamDecoder&& other) noexcept -> StreamDecoder& {
    if (this != &other) state_ = other.state_.take();
    return *this;
}

StreamDecoder::~StreamDecoder() = default;

auto StreamDecoder::open(Box<dyn<io::Read>, rstd::alloc::SharedAllocator> input,
                         DecodeLimits                                     limits,
                         usize                                            max_working_bytes,
                         SharedAllocator allocator) -> GifResult<StreamDecoder> {
    return open_with_prefix(
        rstd::move(input), {}, limits, max_working_bytes, rstd::move(allocator));
}

auto StreamDecoder::open_with_prefix(Box<dyn<io::Read>, rstd::alloc::SharedAllocator> input,
                                     slice<u8>                                        prefix,
                                     DecodeLimits                                     limits,
                                     usize           max_working_bytes,
                                     SharedAllocator allocator) -> GifResult<StreamDecoder> {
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
    auto control = allocator.clone();
    auto state   = Box<StreamDecoderState, SharedAllocator>::try_make_in(
        rstd::move(control),
        StreamDecoderState {
            { rstd::move(input), limits.max_input_bytes - header_size, limits.metadata },
            header,
            palette_size(bytes[usize(10)]),
            limits.max_output_bytes,
            max_working_bytes,
            usize(bytes[usize(11)].to_primitive()),
            rstd::move(allocator) });
    if (state.is_err()) return Err(Error::Allocation());
    return Ok(StreamDecoder(state.unwrap()));
}

auto StreamDecoder::info() const& noexcept -> const Header& {
    static constexpr Header empty_header {};
    return state_.is_some() ? (*state_)->header : empty_header;
}

auto StreamDecoder::decode() && -> GifResult<Image> {
    auto output = state_.is_some() ? (*state_)->allocator.clone() : SharedAllocator {};
    return rstd::move(*this).decode(rstd::move(output));
}

auto StreamDecoder::decode(SharedAllocator output_memory) && -> GifResult<Image> {
    if (state_.is_none()) return Err(Error::InvalidState());
    auto       state  = state_.take().unwrap();
    const auto header = state->header;
    auto       read   = state->read_global_palette();
    if (read.is_err()) return Err(read.unwrap_err());
    auto first = state->next_source_frame();
    if (first.is_err()) return Err(first.unwrap_err());
    auto frame = first.unwrap();
    if (frame.is_none()) return Err(Error::InvalidData());

    auto output = raster(header.width, header.height, state->max_output_bytes, output_memory);
    if (output.is_err()) return Err(output.unwrap_err());
    auto pixels = output.unwrap();
    auto drawn  = draw_frame(state->input,
                             frame.unwrap(),
                             state->global,
                             pixels.view_mut(),
                             state->max_working_bytes,
                             false,
                             state->allocator);
    if (drawn.is_err()) return Err(drawn.unwrap_err());

    for (;;) {
        auto next = state->next_source_frame();
        if (next.is_err()) return Err(next.unwrap_err());
        auto later = next.unwrap();
        if (later.is_none()) return Ok(Image { header, rstd::move(pixels) });
        auto skipped = skip_frame(state->input, later.unwrap().rect);
        if (skipped.is_err()) return Err(skipped.unwrap_err());
    }
}

auto StreamDecoder::into_animation() && -> GifResult<AnimationDecoder> {
    if (state_.is_none()) return Err(Error::InvalidState());
    auto state = state_.take().unwrap();
    auto read  = state->read_global_palette();
    if (read.is_err()) return Err(read.unwrap_err());
    auto first = state->next_source_frame();
    if (first.is_err()) return Err(first.unwrap_err());
    auto frame = first.unwrap();
    if (frame.is_none()) return Err(Error::InvalidData());
    auto canvas = raster(
        state->header.width, state->header.height, state->max_working_bytes, state->allocator);
    if (canvas.is_err()) return Err(canvas.unwrap_err());
    auto control = state->allocator.clone();
    auto made    = Box<AnimationDecoderState, SharedAllocator>::try_make_in(
        rstd::move(control), AnimationDecoderState { rstd::move(state), canvas.unwrap(), frame });
    if (made.is_err()) return Err(Error::Allocation());
    return Ok(AnimationDecoder(made.unwrap()));
}

auto decode(slice<u8>       bytes,
            DecodeLimits    limits,
            usize           max_working_bytes,
            SharedAllocator allocator) -> GifResult<Image> {
    auto input =
        Box<dyn<io::Read>, SharedAllocator>::try_make_in(allocator.clone(), io::Cursor(bytes));
    if (input.is_err()) return Err(Error::Allocation());
    auto opened =
        StreamDecoder::open(input.unwrap(), limits, max_working_bytes, rstd::move(allocator));
    if (opened.is_err()) return Err(opened.unwrap_err());
    return opened.unwrap().decode();
}
} // namespace ligif
