#include <rstd/test/gtest.hpp>
import ligif;

using namespace rstd::prelude;
using namespace rstd::literals;
namespace io = rstd::io;

namespace
{
struct ShortAnimationReader {
    slice<u8>      bytes;
    mut_ref<usize> position;
};
} // namespace

namespace rstd
{
template<>
struct Impl<io::Read, ShortAnimationReader> : DefaultInImpl<io::Read, ShortAnimationReader> {
    auto read(mut_ref<u8[]> output) -> io::Result<usize> {
        auto& input    = this->self();
        auto& position = input.position.get_mut();
        if (output.len() == usize() || position == input.bytes.len()) return Ok(usize());
        output[usize()] = input.bytes[position++];
        return Ok(usize(1));
    }
};
} // namespace rstd

namespace
{
using ligif::Disposal;

constexpr auto screen       = "GIF89a\x03\0\x02\0\x81\x03\0"
                              "\x02\x04\x06\xa0\0\0\0\xb0\0\0\0\xc0"_bytes;
constexpr auto trailer      = "\x3b"_bytes;
constexpr auto first_pixels = "\0\0\0\0\xa0\0\0\xff\xa0\0\0\xff"
                              "\0\0\0\0\xa0\0\0\xff\xa0\0\0\xff"_bytes;

// Each literal follows a Clear, so these streams keep a fixed three-bit code width.
constexpr auto index_zero        = "\x44\x01"_bytes;
constexpr auto index_one         = "\x4c\x01"_bytes;
constexpr auto index_two         = "\x54\x01"_bytes;
constexpr auto four_ones         = "\x0c\xc3\x30\x05"_bytes;
constexpr auto one_zero_zero_one = "\x0c\x41\x30\x05"_bytes;
constexpr auto three_zero        = "\x1c\x51"_bytes;

void append_frame(Vec<u8>&  gif,
                  u8        left,
                  u8        top,
                  u8        width,
                  u8        height,
                  slice<u8> compressed,
                  slice<u8> local = {}) {
    const auto descriptor =
        array<u8, 10> { u8(0x2c), left, u8(),   top,  u8(),
                        width,    u8(), height, u8(), local.len() == usize() ? u8() : u8(0x81) };
    gif.extend_from_slice(descriptor.as_slice());
    gif.extend_from_slice(local);
    gif.push(u8(2));
    gif.push(u8(compressed.len().to_primitive()));
    gif.extend_from_slice(compressed);
    gif.push(u8());
}

auto compositing_gif() -> Vec<u8> {
    Vec<u8> gif;
    gif.extend_from_slice(screen);
    gif.extend_from_slice("\x21\xf9\x04\x04\x07\0\0\0"_bytes);
    append_frame(gif, u8(1), u8(), u8(2), u8(2), four_ones);
    gif.extend_from_slice("\x21\xf9\x04\x0d\x09\0\0\0"_bytes);
    append_frame(
        gif, u8(), u8(), u8(2), u8(2), one_zero_zero_one, "\0\0\0\xe0\xd0\0\0\xb0\0\0\0\xc0"_bytes);
    append_frame(gif, u8(2), u8(1), u8(1), u8(1), index_two);
    gif.extend_from_slice("\x21\xf9\x04\x08\x01\0\0\0"_bytes);
    append_frame(gif, u8(1), u8(), u8(1), u8(1), index_two);
    gif.extend_from_slice("\x21\xf9\x04\x09\xff\xff\0\0"_bytes);
    append_frame(gif, u8(1), u8(1), u8(2), u8(1), three_zero);
    append_frame(gif, u8(), u8(), u8(1), u8(1), index_zero);
    gif.extend_from_slice(trailer);
    return gif;
}

auto open_animation(slice<u8>           bytes,
                    ligif::DecodeLimits limits        = {},
                    usize               working_bytes = usize(256 * 1024 * 1024))
    -> ligif::GifResult<ligif::AnimationDecoder> {
    auto opened = ligif::StreamDecoder::open(
        Box<dyn<io::Read>>::make(io::Cursor(bytes)), limits, working_bytes);
    if (opened.is_err()) return Err(opened.unwrap_err());
    return opened.unwrap().into_animation();
}

auto first_frame(slice<u8> bytes, usize working_bytes)
    -> ligif::GifResult<Option<ligif::AnimationFrame>> {
    auto opened = open_animation(bytes, {}, working_bytes);
    if (opened.is_err()) return Err(opened.unwrap_err());
    auto animation = opened.unwrap();
    return animation.next_frame();
}

struct ExpectedFrame {
    ligif::FrameInfo info;
    slice<u8>        pixels;
};

void expect_frame(const ligif::AnimationFrame& frame, ExpectedFrame expected) {
    EXPECT_EQ(frame.info.left, expected.info.left);
    EXPECT_EQ(frame.info.top, expected.info.top);
    EXPECT_EQ(frame.info.width, expected.info.width);
    EXPECT_EQ(frame.info.height, expected.info.height);
    EXPECT_EQ(frame.info.delay_ms, expected.info.delay_ms);
    EXPECT_TRUE(frame.info.disposal == expected.info.disposal);
    EXPECT_EQ(frame.pixels.width(), u32(3));
    EXPECT_EQ(frame.pixels.height(), u32(2));
    EXPECT_TRUE(frame.pixels.format() == licolor::PixelFormat::Rgba8);
    EXPECT_EQ(frame.pixels.bytes(), expected.pixels);
}
} // namespace

TEST(GifAnimation, CompositesAndDisposesFrameRectangles) {
    const auto gif    = compositing_gif();
    auto       opened = open_animation(gif.as_slice());
    ASSERT_TRUE(opened.is_ok());
    auto animation = opened.unwrap();
    EXPECT_EQ(animation.loop_count(), u32(1));
    EXPECT_EQ(animation.info().width, u32(3));
    EXPECT_EQ(animation.info().height, u32(2));

    auto first = animation.next_frame();
    ASSERT_TRUE(first.is_ok());
    auto retained = first.unwrap();
    ASSERT_TRUE(retained.is_some());
    expect_frame(*retained,
                 { { u32(1), u32(), u32(2), u32(2), u32(70), Disposal::Keep }, first_pixels });

    const auto rest = array<ExpectedFrame, 5> {
        ExpectedFrame { { u32(), u32(), u32(2), u32(2), u32(90), Disposal::Previous },
                        "\xe0\xd0\0\xff\xa0\0\0\xff\xa0\0\0\xff"
                        "\0\0\0\0\xe0\xd0\0\xff\xa0\0\0\xff"_bytes },
        ExpectedFrame { { u32(2), u32(1), u32(1), u32(1) },
                        "\0\0\0\0\xa0\0\0\xff\xa0\0\0\xff"
                        "\0\0\0\0\xa0\0\0\xff\0\xb0\0\xff"_bytes },
        ExpectedFrame { { u32(1), u32(), u32(1), u32(1), u32(10), Disposal::Background },
                        "\0\0\0\0\0\xb0\0\xff\xa0\0\0\xff"
                        "\0\0\0\0\xa0\0\0\xff\0\xb0\0\xff"_bytes },
        ExpectedFrame { { u32(1), u32(1), u32(2), u32(1), u32(655350), Disposal::Background },
                        "\0\0\0\0\0\0\xc0\xff\xa0\0\0\xff"
                        "\0\0\0\0\0\0\xc0\xff\0\xb0\0\xff"_bytes },
        ExpectedFrame { { u32(), u32(), u32(1), u32(1) },
                        "\x02\x04\x06\xff\0\0\xc0\xff\xa0\0\0\xff"
                        "\0\0\0\0\0\0\0\0\0\0\0\0"_bytes },
    };
    for (const auto& expected : rest.as_slice()) {
        auto decoded = animation.next_frame();
        ASSERT_TRUE(decoded.is_ok());
        auto frame = decoded.unwrap();
        ASSERT_TRUE(frame.is_some());
        expect_frame(*frame, expected);
    }
    auto end = animation.next_frame();
    ASSERT_TRUE(end.is_ok());
    EXPECT_TRUE(end.unwrap().is_none());
    EXPECT_EQ(retained->pixels.bytes(), first_pixels);
    auto legacy = ligif::decode(gif.as_slice());
    ASSERT_TRUE(legacy.is_ok());
    auto image = legacy.unwrap();
    EXPECT_EQ(image.pixels.bytes(), first_pixels);
}

TEST(GifAnimation, ScopesGraphicsControlAndNormalizesReservedDisposal) {
    Vec<u8> gif;
    gif.extend_from_slice(screen);
    gif.extend_from_slice("\x21\xf9\x04\x10\x01\0\0\0"_bytes);
    append_frame(gif, u8(1), u8(), u8(1), u8(1), index_one);
    gif.extend_from_slice("\x21\xf9\x04\x0d\x05\0\0\0"
                          "\x21\x01\x0c\0\0\0\0\x01\0\x01\0\x01\x01\0\x01"
                          "\x01\x54\0"_bytes);
    append_frame(gif, u8(), u8(), u8(1), u8(1), index_zero);
    gif.extend_from_slice("\x21\xf9\x04\x1c\x06\0\0\0"_bytes);
    append_frame(gif, u8(2), u8(), u8(1), u8(1), index_two);
    append_frame(gif, u8(), u8(1), u8(1), u8(1), index_one);
    gif.extend_from_slice(trailer);

    auto animation = open_animation(gif.as_slice()).unwrap();
    auto previous  = animation.next_frame().unwrap().unwrap();
    EXPECT_EQ(previous.info.delay_ms, u32(10));
    EXPECT_TRUE(previous.info.disposal == Disposal::Previous);
    auto after_text = animation.next_frame().unwrap().unwrap();
    EXPECT_EQ(after_text.info.delay_ms, u32());
    EXPECT_TRUE(after_text.info.disposal == Disposal::Unspecified);
    EXPECT_EQ(after_text.pixels.bytes(),
              "\x02\x04\x06\xff\0\0\0\0\0\0\0\0"
              "\0\0\0\0\0\0\0\0\0\0\0\0"_bytes);
    auto reserved = animation.next_frame().unwrap().unwrap();
    EXPECT_EQ(reserved.info.delay_ms, u32(60));
    EXPECT_TRUE(reserved.info.disposal == Disposal::Unspecified);
    auto after_reserved = animation.next_frame().unwrap().unwrap();
    EXPECT_EQ(after_reserved.pixels.bytes(),
              "\x02\x04\x06\xff\0\0\0\0\0\xb0\0\xff"
              "\xa0\0\0\xff\0\0\0\0\0\0\0\0"_bytes);
}

TEST(GifAnimation, ReportsLoopCountAndReadsExactlyThroughTrailer) {
    Vec<u8> gif;
    gif.extend_from_slice(screen);
    gif.extend_from_slice("\x21\xff\x0bNETSCAPE2.0\x03\x01\0\0\0"_bytes);
    append_frame(gif, u8(), u8(), u8(1), u8(1), index_zero);
    gif.extend_from_slice("\x21\xff\x0b"
                          "ANIMEXTS1.0\x03\x01\xff\xff\0"_bytes);
    append_frame(gif, u8(), u8(), u8(1), u8(1), index_one);
    gif.extend_from_slice(trailer);
    const auto length = gif.as_slice().len();
    gif.extend_from_slice("next GIF"_bytes);

    constexpr usize prefix_size(8);
    usize           position = prefix_size;
    auto            reader   = Box<dyn<io::Read>>::make(
        ShortAnimationReader { gif.as_slice(), mut_ref<usize>::from_ref(position) });
    auto opened =
        ligif::StreamDecoder::open_with_prefix(rstd::move(reader),
                                               gif.as_slice().subslice(usize(), prefix_size),
                                               { .max_input_bytes = length });
    ASSERT_TRUE(opened.is_ok());
    auto upgraded = opened.unwrap().into_animation();
    ASSERT_TRUE(upgraded.is_ok());
    auto animation = upgraded.unwrap();
    EXPECT_EQ(animation.loop_count(), u32());
    EXPECT_LT(position, length);

    auto first = animation.next_frame();
    ASSERT_TRUE(first.is_ok());
    EXPECT_TRUE(first.unwrap().is_some());
    EXPECT_EQ(animation.loop_count(), u32());
    auto second = animation.next_frame();
    ASSERT_TRUE(second.is_ok());
    EXPECT_TRUE(second.unwrap().is_some());
    EXPECT_EQ(animation.loop_count(), u32(65536));
    EXPECT_LT(position, length);

    auto end = animation.next_frame();
    ASSERT_TRUE(end.is_ok());
    EXPECT_TRUE(end.unwrap().is_none());
    auto repeated = animation.next_frame();
    ASSERT_TRUE(repeated.is_ok());
    EXPECT_TRUE(repeated.unwrap().is_none());
    EXPECT_EQ(position, length);
}

TEST(GifAnimation, AcceptsMissingLzwEndCodeAfterAllPixels) {
    Vec<u8> gif;
    gif.extend_from_slice(screen);
    append_frame(gif, u8(), u8(), u8(1), u8(1), "\x0c"_bytes);
    append_frame(gif, u8(), u8(), u8(1), u8(1), index_two);
    gif.extend_from_slice(trailer);

    auto decoded = ligif::decode(gif.as_slice());
    ASSERT_TRUE(decoded.is_ok());
    auto image = decoded.unwrap();
    EXPECT_EQ(image.pixels.bytes().subslice(usize(), usize(4)), "\xa0\0\0\xff"_bytes);

    auto animation = open_animation(gif.as_slice()).unwrap();
    auto first     = animation.next_frame().unwrap().unwrap();
    EXPECT_EQ(first.pixels.bytes(), image.pixels.bytes());
    auto second = animation.next_frame().unwrap().unwrap();
    EXPECT_EQ(second.pixels.bytes().subslice(usize(), usize(4)), "\0\xb0\0\xff"_bytes);
    EXPECT_TRUE(animation.next_frame().unwrap().is_none());
}

TEST(GifAnimation, MissingLzwEndCodeRequiresAllPixelsAndBlockTerminator) {
    Vec<u8> gif;
    gif.extend_from_slice(screen);
    append_frame(gif, u8(), u8(), u8(1), u8(1), "\x0c"_bytes);
    const auto without_terminator = gif.as_slice().subslice(usize(), gif.len() - usize(1));
    auto       truncated          = first_frame(without_terminator, usize::MAX);
    ASSERT_TRUE(truncated.is_err());
    EXPECT_TRUE(truncated.unwrap_err().is_UnexpectedEof());

    append_frame(gif, u8(), u8(), u8(2), u8(1), "\x0c"_bytes);
    gif.extend_from_slice(trailer);
    auto animation = open_animation(gif.as_slice()).unwrap();
    ASSERT_TRUE(animation.next_frame().unwrap().is_some());
    auto short_frame = animation.next_frame();
    ASSERT_TRUE(short_frame.is_err());
    EXPECT_TRUE(short_frame.unwrap_err().is_UnexpectedEof());
}

TEST(GifAnimation, SkipsCodesAndSubblocksAfterTheLastPixel) {
    Vec<u8> gif;
    gif.extend_from_slice(screen);
    // Clear, 1, invalid code 7. A second sub-block contains record markers.
    append_frame(gif, u8(), u8(), u8(1), u8(1), "\xcc\x01"_bytes);
    gif.truncate(gif.len() - usize(1));
    gif.extend_from_slice("\x03\xff\x2c"_bytes);
    auto truncated = first_frame(gif.as_slice(), usize::MAX);
    ASSERT_TRUE(truncated.is_err());
    EXPECT_TRUE(truncated.unwrap_err().is_UnexpectedEof());
    gif.extend_from_slice("\x3b\0"_bytes);

    append_frame(gif, u8(), u8(), u8(2), u8(1), "\x8c\x01"_bytes);
    append_frame(gif, u8(), u8(), u8(1), u8(1), index_two);
    gif.extend_from_slice(trailer);

    auto animation = open_animation(gif.as_slice()).unwrap();
    auto first     = animation.next_frame().unwrap().unwrap();
    EXPECT_EQ(first.pixels.bytes().subslice(usize(), usize(4)), "\xa0\0\0\xff"_bytes);
    auto second = animation.next_frame().unwrap().unwrap();
    EXPECT_EQ(second.pixels.bytes().subslice(usize(), usize(8)), "\xa0\0\0\xff\xa0\0\0\xff"_bytes);
    auto third = animation.next_frame().unwrap().unwrap();
    EXPECT_EQ(third.pixels.bytes().subslice(usize(), usize(4)), "\0\xb0\0\xff"_bytes);
    EXPECT_TRUE(animation.next_frame().unwrap().is_none());
}

TEST(GifAnimation, InvalidLaterImageDoesNotChangeFirstImageDecoding) {
    Vec<u8> gif;
    gif.extend_from_slice(screen);
    append_frame(gif, u8(), u8(), u8(1), u8(1), index_zero);
    append_frame(gif, u8(), u8(), u8(1), u8(1), "\x05"_bytes);
    gif.extend_from_slice(trailer);

    EXPECT_TRUE(ligif::decode(gif.as_slice()).is_ok());
    auto animation = open_animation(gif.as_slice()).unwrap();
    auto first     = animation.next_frame();
    ASSERT_TRUE(first.is_ok());
    EXPECT_TRUE(first.unwrap().is_some());
    auto corrupt = animation.next_frame();
    ASSERT_TRUE(corrupt.is_err());
    EXPECT_TRUE(corrupt.unwrap_err().is_InvalidData());
    auto failed = animation.next_frame();
    ASSERT_TRUE(failed.is_err());
    EXPECT_TRUE(failed.unwrap_err().is_InvalidState());
}

TEST(GifAnimation, AppliesBudgetsAcrossTheStream) {
    Vec<u8> gif;
    gif.extend_from_slice(screen);
    append_frame(gif, u8(), u8(), u8(1), u8(1), index_one);
    append_frame(gif, u8(), u8(), u8(1), u8(1), index_two);
    gif.extend_from_slice(trailer);
    const auto bytes          = gif.as_slice();
    const auto before_trailer = bytes.len() - usize(1);

    auto output = open_animation(bytes, { .max_output_bytes = usize(23) });
    ASSERT_TRUE(output.is_err());
    EXPECT_TRUE(output.unwrap_err().is_LimitExceeded());
    auto scratch = first_frame(bytes, usize(24));
    ASSERT_TRUE(scratch.is_err());
    EXPECT_TRUE(scratch.unwrap_err().is_LimitExceeded());

    auto capped =
        open_animation(bytes, { .max_input_bytes = before_trailer, .max_output_bytes = usize(24) })
            .unwrap();
    EXPECT_TRUE(capped.next_frame().unwrap().is_some());
    EXPECT_TRUE(capped.next_frame().unwrap().is_some());
    auto limit = capped.next_frame();
    ASSERT_TRUE(limit.is_err());
    EXPECT_TRUE(limit.unwrap_err().is_LimitExceeded());

    auto truncated = open_animation(bytes.subslice(usize(), before_trailer)).unwrap();
    EXPECT_TRUE(truncated.next_frame().unwrap().is_some());
    EXPECT_TRUE(truncated.next_frame().unwrap().is_some());
    auto missing = truncated.next_frame();
    ASSERT_TRUE(missing.is_err());
    EXPECT_TRUE(missing.unwrap_err().is_UnexpectedEof());
}

TEST(GifAnimation, UsesGrayIndicesWhenOnlyTheLaterImageLacksAPalette) {
    Vec<u8> gif;
    gif.extend_from_slice("GIF89a\x03\0\x02\0\0\0\0"_bytes);
    append_frame(gif, u8(), u8(), u8(1), u8(1), index_one, "\0\0\0\xa0\0\0\0\xb0\0\0\0\xc0"_bytes);
    append_frame(gif, u8(1), u8(), u8(1), u8(1), index_two);
    gif.extend_from_slice(trailer);
    auto animation = open_animation(gif.as_slice()).unwrap();
    EXPECT_TRUE(animation.next_frame().unwrap().is_some());
    auto second = animation.next_frame().unwrap().unwrap();
    EXPECT_EQ(second.pixels.bytes(),
              "\xa0\0\0\xff\x02\x02\x02\xff\0\0\0\0"
              "\0\0\0\0\0\0\0\0\0\0\0\0"_bytes);
}

TEST(GifAnimation, LastPaletteIndexCanBeOpaqueOrTransparent) {
    Vec<u8> gif;
    gif.extend_from_slice("GIF89a\x01\0\x01\0\x87\0\0"_bytes);
    for (unsigned i = 0; i < 255; ++i) gif.extend_from_slice("\0\0\0"_bytes);
    gif.extend_from_slice("\x12\x34\x56"_bytes);

    // Clear, color 255, End at nine bits per code.
    constexpr auto frame = "\x2c\0\0\0\0\x01\0\x01\0\0\x08\x04\0\xff\x05\x04\0"_bytes;
    gif.extend_from_slice("\x21\xf9\x04\x0c\0\0\0\0"_bytes);
    gif.extend_from_slice(frame);
    gif.extend_from_slice("\x21\xf9\x04\x01\0\0\xff\0"_bytes);
    gif.extend_from_slice(frame);
    gif.extend_from_slice(trailer);

    auto animation   = open_animation(gif.as_slice()).unwrap();
    auto opaque      = animation.next_frame().unwrap().unwrap();
    auto transparent = animation.next_frame().unwrap().unwrap();
    EXPECT_EQ(opaque.pixels.bytes(), "\x12\x34\x56\xff"_bytes);
    EXPECT_EQ(transparent.pixels.bytes(), "\0\0\0\0"_bytes);
}

TEST(GifAnimation, RestorePreviousLeavesTheCanvasIntact) {
    Vec<u8> gif;
    gif.extend_from_slice("GIF89a\xff\0\xff\0\x80\0\0"
                          "\0\0\0\xa0\0\0"_bytes);
    gif.extend_from_slice("\x21\xf9\x04\x0c\0\0\0\0"_bytes);
    append_frame(gif, u8(123), u8(200), u8(1), u8(1), index_one);
    append_frame(gif, u8(), u8(), u8(1), u8(1), index_one);
    gif.extend_from_slice(trailer);

    constexpr usize canvas_bytes(255 * 255 * 4);
    constexpr usize offset((200 * 255 + 123) * 4);
    auto            animation = open_animation(gif.as_slice(),
                                               { .max_output_bytes = canvas_bytes },
                                               canvas_bytes + usize(32 * 1024))
                                    .unwrap();
    auto            first     = animation.next_frame().unwrap().unwrap();
    EXPECT_EQ(first.pixels.bytes().subslice(offset, usize(4)), "\xa0\0\0\xff"_bytes);
    auto second = animation.next_frame().unwrap().unwrap();
    EXPECT_EQ(second.pixels.bytes().subslice(offset, usize(4)), "\0\0\0\0"_bytes);
}

TEST(GifAnimation, InterlacedRowsCrossOutputChunksWithoutASecondWorkingCanvas) {
    Vec<u8> gif;
    gif.extend_from_slice("GIF89a\x04\x01\x28\0\x80\0\0"
                          "\0\0\0\xa0\0\0"_bytes);
    gif.extend_from_slice("\x21\xf9\x04\x0c\0\0\0\0"_bytes);
    gif.extend_from_slice("\x2c\0\0\0\0\x04\x01\x28\0\x40\x02"_bytes);
    // One sub-block per 260-pixel row. The first interlace pass is red.
    for (unsigned y = 0; y < 40; ++y) {
        gif.push(u8(195));
        const auto group = y < 5 ? "\x0c\xc3\x30"_bytes : "\x04\x41\x10"_bytes;
        for (unsigned i = 0; i < 65; ++i) gif.extend_from_slice(group);
    }
    gif.extend_from_slice("\x01\x05\0"_bytes);
    append_frame(gif, u8(), u8(), u8(1), u8(1), index_one);
    gif.extend_from_slice(trailer);

    constexpr usize canvas_bytes(260 * 40 * 4);
    auto            animation = open_animation(gif.as_slice(),
                                               { .max_output_bytes = canvas_bytes },
                                               canvas_bytes + usize(32 * 1024))
                                    .unwrap();
    auto            first     = animation.next_frame().unwrap().unwrap();
    auto            second    = animation.next_frame().unwrap().unwrap();
    for (unsigned y = 0; y < 40; ++y) {
        const auto expected = y % 8 == 0 ? "\xa0\0\0\xff"_bytes : "\0\0\0\xff"_bytes;
        const auto start    = usize(y * 260 * 4);
        EXPECT_EQ(first.pixels.bytes().subslice(start, usize(4)), expected);
        EXPECT_EQ(first.pixels.bytes().subslice(start + usize(259 * 4), usize(4)), expected);
    }
    EXPECT_EQ(second.pixels.bytes().subslice(usize(), usize(8)), "\xa0\0\0\xff\0\0\0\0"_bytes);
    EXPECT_TRUE(animation.next_frame().unwrap().is_none());
}
