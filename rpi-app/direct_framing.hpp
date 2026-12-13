#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

// Direct Wi-Fi framing of v1 (protocol/spec/direct-v1.md): a 2-byte big-endian length, then the body.
// Only one body length is accepted (92: an envelope around a 54-byte LMash v1 payload). A 54 is refused
// as PlaintextForbidden, any other length as BadLength.
enum class DirectFrameError
{
    None,
    PlaintextForbidden,
    BadLength
};

// "PLAINTEXT_FORBIDDEN", "BAD_LENGTH", or "" for None: the class names of direct-v1.md.
const char* direct_error_name(DirectFrameError error);

// Incremental receiver: bytes go in as they arrive, bodies come out in stream order. After the first
// bad length the receiver is dead: next() returns false and feed() ignores input.
class DirectDeframer
{
public:
    void feed(const uint8_t* data, std::size_t size);
    bool next(std::vector<uint8_t>& body);

    DirectFrameError error() const { return error_; }
    // Bytes of a message that has not been completed yet, length prefix included.
    std::size_t pending() const { return buffer_.size(); }

private:
    // Checks the length prefix of the message at the head of the buffer.
    void check_head();

    std::vector<uint8_t> buffer_;
    DirectFrameError error_ {DirectFrameError::None};
};

// The direct-v1 frame around a body: the inverse of DirectDeframer.
std::vector<uint8_t> direct_frame(const uint8_t* body, std::size_t size);
