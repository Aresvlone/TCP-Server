#include "protocol.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <string>

namespace {

TEST(FrameDecoderTest, UsesFourByteBigEndianHeader) {
    const std::string frame = encodeFrame("hello");

    ASSERT_EQ(frame.size(), kFrameHeaderSize + 5);
    EXPECT_EQ(static_cast<unsigned char>(frame[0]), 0U);
    EXPECT_EQ(static_cast<unsigned char>(frame[1]), 0U);
    EXPECT_EQ(static_cast<unsigned char>(frame[2]), 0U);
    EXPECT_EQ(static_cast<unsigned char>(frame[3]), 5U);
}

TEST(FrameDecoderTest, HandlesHeaderSplitAcrossFeeds) {
    const std::string frame = encodeFrame("hello");
    FrameDecoder decoder;

    decoder.feed(frame.data(), 2);
    EXPECT_FALSE(decoder.next().has_value());
    decoder.feed(frame.data() + 2, frame.size() - 2);

    const auto payload = decoder.next();
    ASSERT_TRUE(payload.has_value());
    EXPECT_EQ(*payload, "hello");
}

TEST(FrameDecoderTest, HandlesPayloadSplitAcrossFeeds) {
    const std::string frame = encodeFrame("hello");
    FrameDecoder decoder;

    decoder.feed(frame.data(), kFrameHeaderSize + 2);
    EXPECT_FALSE(decoder.next().has_value());
    decoder.feed(frame.data() + kFrameHeaderSize + 2, 3);

    const auto payload = decoder.next();
    ASSERT_TRUE(payload.has_value());
    EXPECT_EQ(*payload, "hello");
}

TEST(FrameDecoderTest, ReturnsSeveralFramesFromOneFeed) {
    const std::string frames = encodeFrame("first") + encodeFrame("second");
    FrameDecoder decoder;

    decoder.feed(frames.data(), frames.size());

    const auto first = decoder.next();
    const auto second = decoder.next();
    EXPECT_EQ(first, std::optional<std::string>("first"));
    EXPECT_EQ(second, std::optional<std::string>("second"));
    EXPECT_FALSE(decoder.next().has_value());
}

TEST(FrameDecoderTest, KeepsLeftoverBytesForTheNextFeed) {
    const std::string first = encodeFrame("first");
    const std::string second = encodeFrame("second");
    FrameDecoder decoder;

    decoder.feed((first + second).data(), first.size() + kFrameHeaderSize + 2);
    const auto first_payload = decoder.next();
    ASSERT_TRUE(first_payload.has_value());
    EXPECT_EQ(*first_payload, "first");
    EXPECT_FALSE(decoder.next().has_value());

    decoder.feed(second.data() + kFrameHeaderSize + 2, 4);
    const auto second_payload = decoder.next();
    ASSERT_TRUE(second_payload.has_value());
    EXPECT_EQ(*second_payload, "second");
}

TEST(FrameDecoderTest, RejectsZeroLength) {
    const char invalid_header[] = {0, 0, 0, 0};
    FrameDecoder decoder;

    decoder.feed(invalid_header, sizeof(invalid_header));

    EXPECT_TRUE(decoder.hasError());
    EXPECT_FALSE(decoder.next().has_value());
}

TEST(FrameDecoderTest, RejectsOversizedLength) {
    const char invalid_header[] = {0, 1, 0, 1};
    FrameDecoder decoder;

    decoder.feed(invalid_header, sizeof(invalid_header));

    EXPECT_TRUE(decoder.hasError());
    EXPECT_FALSE(decoder.next().has_value());
}

TEST(FrameDecoderTest, RejectsFrameLargerThanMaximum) {
    const std::uint32_t length = static_cast<std::uint32_t>(MAX_FRAME_SIZE + 1);
    const std::string header{
        static_cast<char>((length >> 24U) & 0xFFU),
        static_cast<char>((length >> 16U) & 0xFFU),
        static_cast<char>((length >> 8U) & 0xFFU),
        static_cast<char>(length & 0xFFU),
    };
    FrameDecoder decoder;

    decoder.feed(header.data(), header.size());

    EXPECT_TRUE(decoder.hasError());
    EXPECT_FALSE(decoder.next().has_value());
}

TEST(FrameDecoderTest, HandlesManySmallFramesInOneFeed) {
    // Test for requirement #3: Verifies that many small frames in a single feed
    // are decoded sequentially using read offset, exercising buffer compaction
    // when the read offset passes half the buffer size without data corruption.
    constexpr int kNumFrames = 200;
    std::string combined;
    for (int i = 0; i < kNumFrames; ++i) {
        combined += encodeFrame("msg" + std::to_string(i));
    }

    FrameDecoder decoder;
    decoder.feed(combined.data(), combined.size());

    for (int i = 0; i < kNumFrames; ++i) {
        const auto payload = decoder.next();
        ASSERT_TRUE(payload.has_value());
        EXPECT_EQ(*payload, "msg" + std::to_string(i));
    }
    EXPECT_FALSE(decoder.next().has_value());
    EXPECT_FALSE(decoder.hasError());
}

}  // namespace
