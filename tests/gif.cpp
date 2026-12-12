#include <rstd/test/gtest.hpp>
import ligif;

using namespace rstd::prelude;
using namespace rstd::literals;
namespace io = rstd::io;

namespace
{
struct FragmentedInput {
    slice<u8>      bytes;
    mut_ref<usize> position;
    usize          fragment;
    usize          fail_at        = usize::MAX;
    bool           interrupt_once = false;
};
} // namespace

namespace rstd
{
template<>
struct Impl<io::Read, FragmentedInput> : DefaultInImpl<io::Read, FragmentedInput> {
    auto read(mut_ref<u8[]> output) -> io::Result<usize> {
        auto& input    = this->self();
        auto& position = input.position.get_mut();
        if (input.interrupt_once) {
            input.interrupt_once = false;
            return Err(io::Error::from_kind({ io::ErrorKind::Interrupted }));
        }
        if (position >= input.fail_at)
            return Err(io::Error::from_kind({ io::ErrorKind::BrokenPipe }));
        auto count = rstd::min(output.len(), input.bytes.len() - position);
        count      = rstd::min(rstd::min(count, input.fragment), input.fail_at - position);
        rstd::slice_::copy_from_slice(output.subslice(usize(), count),
                                      input.bytes.subslice(position, count));
        position += count;
        return Ok(count);
    }
};
} // namespace rstd

namespace
{
// The fixture splits fixed three-bit codes into single-byte GIF sub-blocks.
constexpr auto opaque        = "\x47\x49\x46\x38\x37\x61\x03\x00\x02\x00\x81\x00\x00\x00\x00\x00"
                               "\x11\x22\x33\x44\x55\x66\x77\x88\x99\x2c\x00\x00\x00\x00\x03\x00"
                               "\x02\x00\x00\x02\x01\x0c\x01\xc5\x01\x11\x01\x1c\x01\x55\x00\x3b"_bytes;
constexpr auto opaque_pixels = "\x11\x22\x33\xff\x44\x55\x66\xff\x77\x88\x99\xff\x00\x00\x00\xff"
                               "\x77\x88\x99\xff\x44\x55\x66\xff"_bytes;
constexpr auto animated      = "\x47\x49\x46\x38\x39\x61\x03\x00\x02\x00\x81\x00\x00\x00\x00\x00"
                               "\x11\x22\x33\x44\x55\x66\x77\x88\x99\x21\xff\x0b\x4e\x45\x54\x53"
                               "\x43\x41\x50\x45\x32\x2e\x30\x03\x01\x00\x00\x00\x21\xfe\x0b\x47"
                               "\x49\x46\x20\x63\x6f\x6d\x6d\x65\x6e\x74\x00\x2c\x00\x00\x00\x00"
                               "\x03\x00\x02\x00\x00\x02\x01\x0c\x01\xc5\x01\x11\x01\x1c\x01\x55"
                               "\x00\x2c\x00\x00\x00\x00\x03\x00\x02\x00\x00\x02\x01\x0c\x01\xc3"
                               "\x01\x30\x01\x0c\x01\x53\x00\x3b"_bytes;
constexpr auto first_palette_only =
    "\x47\x49\x46\x38\x39\x61\x01\x00\x01\x00\x00\x00\x00\x2c\x00\x00"
    "\x00\x00\x01\x00\x01\x00\x80\x01\x02\x03\x10\x20\x30\x02\x01\x4c"
    "\x01\x01\x00\x2c\x00\x00\x00\x00\x01\x00\x01\x00\x00\x02\x01\x44"
    "\x01\x01\x00\x3b"_bytes;
constexpr auto interlaced       = "\x47\x49\x46\x38\x39\x61\x04\x00\x0b\x00\x81\x00\x00\x00\x00\x00"
                                  "\x11\x22\x33\x44\x55\x66\x77\x88\x99\x21\xf9\x04\x01\x00\x00\x03"
                                  "\x00\x21\xfe\x0b\x47\x49\x46\x20\x63\x6f\x6d\x6d\x65\x6e\x74\x00"
                                  "\x2c\x01\x00\x01\x00\x02\x00\x09\x00\xc1\x01\x02\x03\x10\x20\x30"
                                  "\x40\x50\x60\x70\x80\x90\x02\x01\x04\x01\x43\x01\x30\x01\x04\x01"
                                  "\x43\x01\x71\x01\x14\x01\xc7\x01\x50\x01\x1c\x01\xc1\x01\x50\x01"
                                  "\x1c\x01\x51\x00\x3b"_bytes;
constexpr auto plain_scope      = "\x47\x49\x46\x38\x39\x61\x01\x00\x01\x00\x81\x00\x00\x00\x00\x00"
                                  "\x11\x22\x33\x44\x55\x66\x77\x88\x99\x21\xf9\x04\x01\x00\x00\x03"
                                  "\x00\x21\x01\x0c\x00\x00\x00\x00\x03\x00\x02\x00\x01\x01\x00\x01"
                                  "\x01\x54\x00\x2c\x00\x00\x00\x00\x01\x00\x01\x00\x00\x02\x01\x5c"
                                  "\x01\x01\x00\x3b"_bytes;
constexpr auto invalid_rect     = "\x47\x49\x46\x38\x39\x61\x02\x00\x01\x00\x81\x00\x00\x00\x00\x00"
                                  "\x11\x22\x33\x44\x55\x66\x77\x88\x99\x2c\x01\x00\x00\x00\x02\x00"
                                  "\x01\x00\x00\x02\x01\x04\x01\x53\x00\x3b"_bytes;
constexpr auto invalid_palette  = "\x47\x49\x46\x38\x39\x61\x01\x00\x01\x00\x80\x00\x00\x00\x00\x00"
                                  "\x11\x22\x33\x2c\x00\x00\x00\x00\x01\x00\x01\x00\x00\x02\x01\x54"
                                  "\x01\x01\x00\x3b"_bytes;
constexpr auto incomplete_frame = "\x47\x49\x46\x38\x39\x61\x02\x00\x01\x00\x81\x00\x00\x00\x00\x00"
                                  "\x11\x22\x33\x44\x55\x66\x77\x88\x99\x2c\x00\x00\x00\x00\x02\x00"
                                  "\x01\x00\x00\x02\x01\x4c\x01\x01\x00\x3b"_bytes;
} // namespace

TEST(Gif, DetectsBothSignatures) {
    EXPECT_TRUE(ligif::matches_signature(opaque));
    EXPECT_TRUE(ligif::matches_signature(animated.subslice(usize(), usize(6))));
    EXPECT_FALSE(ligif::matches_signature("GIF88a"_bytes));
    EXPECT_FALSE(ligif::matches_signature("GIF89"_bytes));
}

TEST(Gif, ReadsGlobalPaletteAndSplitLzwCodes) {
    auto decoded = ligif::decode(opaque);
    ASSERT_TRUE(decoded.is_ok());
    auto image = decoded.unwrap();
    EXPECT_EQ(image.header.width, u32(3));
    EXPECT_EQ(image.header.height, u32(2));
    EXPECT_TRUE(image.header.pixel_format() == licolor::PixelFormat::Rgba8);
    EXPECT_EQ(image.pixels.bytes(), opaque_pixels);
}

TEST(Gif, MapsInterlacedOffsetAndLocalTransparency) {
    auto decoded = ligif::decode(interlaced);
    ASSERT_TRUE(decoded.is_ok());
    auto image = decoded.unwrap();
    ASSERT_EQ(image.pixels.width(), u32(4));
    ASSERT_EQ(image.pixels.height(), u32(11));
    constexpr auto palette = "\x01\x02\x03\xff\x10\x20\x30\xff\x40\x50\x60\xff\0\0\0\0"_bytes;
    auto           bytes   = image.pixels.bytes();
    for (usize y {}; y < usize(11); ++y) {
        for (usize x {}; x < usize(4); ++x) {
            const auto inside = x >= usize(1) && x <= usize(2) && y >= usize(1) && y <= usize(9);
            const auto index  = inside ? (y + x - usize(2)) % usize(4) : usize(3);
            const auto got    = bytes.subslice((y * usize(4) + x) * usize(4), usize(4));
            EXPECT_EQ(got, palette.subslice(index * usize(4), usize(4)));
        }
    }
}

TEST(Gif, ReaderResumesFromPrefixAndStopsAtTrailer) {
    Vec<u8> source;
    source.extend_from_slice(animated);
    source.extend_from_slice("after GIF"_bytes);
    constexpr usize prefix_size(8);
    usize           position = prefix_size;
    auto            reader   = Box<dyn<io::Read>>::make(FragmentedInput {
        source.as_slice(), mut_ref<usize>::from_ref(position), usize(1), usize::MAX, true });
    auto            opened =
        ligif::StreamDecoder::open_with_prefix(rstd::move(reader),
                                               source.as_slice().subslice(usize(), prefix_size),
                                               { .max_input_bytes = animated.len() });
    ASSERT_TRUE(opened.is_ok());
    EXPECT_LT(position, animated.len());
    auto stream = opened.unwrap();
    EXPECT_EQ(stream.info().width, u32(3));
    auto decoded = rstd::move(stream).decode();
    ASSERT_TRUE(decoded.is_ok());
    auto image = decoded.unwrap();
    EXPECT_EQ(image.pixels.bytes(), opaque_pixels);
    EXPECT_EQ(position, animated.len());
}

TEST(Gif, PlainTextConsumesGraphicControl) {
    auto decoded = ligif::decode(plain_scope);
    ASSERT_TRUE(decoded.is_ok());
    auto image = decoded.unwrap();
    EXPECT_EQ(image.pixels.bytes(), "\x77\x88\x99\xff"_bytes);
}

TEST(Gif, SkipsLaterFrameWithoutColorTable) {
    auto decoded = ligif::decode(first_palette_only);
    ASSERT_TRUE(decoded.is_ok());
    auto image = decoded.unwrap();
    EXPECT_EQ(image.pixels.bytes(), "\x10\x20\x30\xff"_bytes);
}

TEST(Gif, ReportsShortHeaderPayloadAndTrailer) {
    const auto cuts =
        array<usize, 3> { usize(9), opaque.len() - usize(3), animated.len() - usize(1) };
    for (usize i {}; i < cuts.len(); ++i) {
        const auto source  = i == usize(2) ? animated : opaque;
        auto       decoded = ligif::decode(source.subslice(usize(), cuts[i]));
        ASSERT_TRUE(decoded.is_err());
        EXPECT_TRUE(decoded.unwrap_err().is_UnexpectedEof());
    }
}

TEST(Gif, RejectsInvalidRectanglesAndPaletteIndices) {
    for (auto bytes : { invalid_rect, invalid_palette, incomplete_frame }) {
        auto decoded = ligif::decode(bytes);
        ASSERT_TRUE(decoded.is_err());
        EXPECT_TRUE(decoded.unwrap_err().is_InvalidData());
    }
}

TEST(Gif, EnforcesInputRasterAndWorkspaceBudgets) {
    auto input = ligif::decode(opaque, { .max_input_bytes = opaque.len() - usize(1) });
    ASSERT_TRUE(input.is_err());
    EXPECT_TRUE(input.unwrap_err().is_LimitExceeded());

    auto raster = ligif::decode(opaque, { .max_output_bytes = usize(23) });
    ASSERT_TRUE(raster.is_err());
    EXPECT_TRUE(raster.unwrap_err().is_LimitExceeded());

    auto scratch = ligif::decode(opaque, {}, usize(1));
    ASSERT_TRUE(scratch.is_err());
    EXPECT_TRUE(scratch.unwrap_err().is_LimitExceeded());
}

TEST(Gif, PreservesReadErrorsWhileSkippingLaterFrames) {
    usize      position {};
    const auto stop   = animated.len() - usize(3);
    auto       reader = Box<dyn<io::Read>>::make(
        FragmentedInput { animated, mut_ref<usize>::from_ref(position), usize(3), stop });
    auto opened = ligif::StreamDecoder::open(rstd::move(reader));
    ASSERT_TRUE(opened.is_ok());
    auto decoded = opened.unwrap().decode();
    ASSERT_TRUE(decoded.is_err());
    EXPECT_TRUE(decoded.unwrap_err().is_Io());
    EXPECT_EQ(position, stop);
}

TEST(Gif, CollectsApplicationXmpThroughTheTrailer) {
    using limediameta::PacketKind;
    Vec<u8> data;
    data.extend_from_slice(animated.subslice(0_usize, animated.len() - 1_usize));
    data.extend_from_slice("\x21\xff\x0b"
                           "XMP DataXMP<x/>\x01"_bytes);
    for (unsigned i = 0; i < 256; ++i) data.push(u8(255 - i));
    data.extend_from_slice("\0\x3b"_bytes);
    auto  metadata = limediameta::Metadata::collect(4_usize).unwrap();
    usize position {};
    auto  stream =
        ligif::StreamDecoder::open(
            FragmentedInput { data.as_slice(), mut_ref<usize>::from_ref(position), 1_usize },
            { .metadata = metadata })
            .unwrap();
    auto decoder = rstd::move(stream).into_animation().unwrap();
    EXPECT_TRUE(decoder.next_frame().unwrap().is_some());
    EXPECT_TRUE(decoder.next_frame().unwrap().is_some());
    EXPECT_TRUE(metadata.bytes(PacketKind::Xmp).is_none());
    EXPECT_TRUE(decoder.next_frame().unwrap().is_none());
    EXPECT_EQ(*metadata.bytes(PacketKind::Xmp), "<x/>"_bytes);
    EXPECT_EQ(position, data.len());
    auto small = limediameta::Metadata::collect(3_usize).unwrap();
    EXPECT_TRUE(
        ligif::decode(data.as_slice(), { .metadata = small }).unwrap_err().is_LimitExceeded());
    data[data.len() - 4_usize] = 2_u8;
    EXPECT_TRUE(ligif::decode(data.as_slice()).is_ok());
    auto bad = limediameta::Metadata::collect().unwrap();
    EXPECT_TRUE(ligif::decode(data.as_slice(), { .metadata = bad }).unwrap_err().is_InvalidData());
    EXPECT_TRUE(bad.bytes(PacketKind::Xmp).is_none());
}
