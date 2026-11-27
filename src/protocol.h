#pragma once

#include <cstddef>
#include <optional>
#include <string>
#include <vector>

constexpr std::size_t kFrameHeaderSize = 4;
constexpr std::size_t MAX_FRAME_SIZE = 65536;
constexpr std::size_t kMaximumPayloadSize = MAX_FRAME_SIZE;

// Creates one wire-format frame from a payload no larger than the protocol limit.
std::string encodeFrame(const std::string& payload);

class FrameDecoder {
public:
    // Stores bytes until next() has a complete frame to return.
    void feed(const char* data, std::size_t len);

    // Returns one complete payload and leaves later bytes for the next call.
    std::optional<std::string> next();

    bool hasError() const;

private:
    void updateErrorState();
    std::size_t currentLength() const;

    std::vector<char> bytes_;
    // Read offset into bytes_ buffer to track consumed frames without front erasure.
    std::size_t read_offset_ = 0;
    bool has_error_ = false;
};
