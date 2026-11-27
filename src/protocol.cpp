#include "protocol.h"

#include <cstdint>
#include <string_view>

std::string encodeFrame(const std::string& payload) {
    std::string_view p = payload;
    if (p.size() > MAX_FRAME_SIZE) {
        p = p.substr(0, MAX_FRAME_SIZE);
    }
    const auto length = static_cast<std::uint32_t>(p.size());
    const std::uint8_t header[] = {
        static_cast<std::uint8_t>((length >> 24U) & 0xFFU),
        static_cast<std::uint8_t>((length >> 16U) & 0xFFU),
        static_cast<std::uint8_t>((length >> 8U) & 0xFFU),
        static_cast<std::uint8_t>(length & 0xFFU),
    };
    std::string frame(kFrameHeaderSize, '\0');

    // The protocol always sends the length most-significant byte first.
    for (std::size_t i = 0; i < kFrameHeaderSize; ++i) {
        frame[i] = static_cast<char>(header[i]);
    }
    frame.append(p.data(), p.size());
    return frame;
}

void FrameDecoder::feed(const char* data, std::size_t len) {
    if (has_error_ || len == 0) {
        return;
    }

    bytes_.insert(bytes_.end(), data, data + len);
    updateErrorState();
}

std::optional<std::string> FrameDecoder::next() {
    // If an error occurred or fewer bytes than a header remain, no frame can be read.
    if (has_error_ || (bytes_.size() - read_offset_) < kFrameHeaderSize) {
        return std::nullopt;
    }

    const std::size_t length = currentLength();
    if (length == 0 || length > MAX_FRAME_SIZE) {
        has_error_ = true;
        return std::nullopt;
    }
    // Verify that the full frame payload has been received into the buffer.
    if ((bytes_.size() - read_offset_) < kFrameHeaderSize + length) {
        return std::nullopt;
    }

    // Extract payload from the current read offset without an expensive front erasure.
    std::string payload(bytes_.data() + read_offset_ + kFrameHeaderSize, length);

    // Advance read offset over the consumed frame header and payload.
    read_offset_ += kFrameHeaderSize + length;

    // Compact the buffer when the read offset passes half of its size to reclaim memory
    // with amortized O(1) cost rather than O(N) on every individual frame.
    if (read_offset_ > bytes_.size() / 2) {
        bytes_.erase(bytes_.begin(), bytes_.begin() + read_offset_);
        read_offset_ = 0;
    }

    updateErrorState();
    return payload;
}

bool FrameDecoder::hasError() const {
    return has_error_;
}

void FrameDecoder::updateErrorState() {
    // Check pending frames starting from the current read offset.
    std::size_t offset = read_offset_;
    while (bytes_.size() - offset >= kFrameHeaderSize) {
        const std::size_t length =
            (static_cast<std::size_t>(static_cast<std::uint8_t>(bytes_[offset])) << 24U) |
            (static_cast<std::size_t>(static_cast<std::uint8_t>(bytes_[offset + 1])) << 16U) |
            (static_cast<std::size_t>(static_cast<std::uint8_t>(bytes_[offset + 2])) << 8U) |
            static_cast<std::size_t>(static_cast<std::uint8_t>(bytes_[offset + 3]));
        if (length == 0 || length > MAX_FRAME_SIZE) {
            has_error_ = true;
            return;
        }
        if (bytes_.size() - offset < kFrameHeaderSize + length) {
            return;
        }
        offset += kFrameHeaderSize + length;
    }
}

std::size_t FrameDecoder::currentLength() const {
    // Read the 4-byte big-endian frame length at the current read offset.
        return (static_cast<std::size_t>(static_cast<std::uint8_t>(bytes_[read_offset_])) << 24U) |
            (static_cast<std::size_t>(static_cast<std::uint8_t>(bytes_[read_offset_ + 1])) << 16U) |
            (static_cast<std::size_t>(static_cast<std::uint8_t>(bytes_[read_offset_ + 2])) << 8U) |
            static_cast<std::size_t>(static_cast<std::uint8_t>(bytes_[read_offset_ + 3]));
}
