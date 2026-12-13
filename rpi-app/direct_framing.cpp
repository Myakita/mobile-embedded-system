#include "direct_framing.hpp"

#include <cstddef>

namespace
{
constexpr std::size_t LENGTH_SIZE = 2;
constexpr std::size_t BODY_SIZE = 92;
constexpr std::size_t PLAINTEXT_SIZE = 54;
} // namespace

const char* direct_error_name(DirectFrameError error)
{
    switch (error)
    {
    case DirectFrameError::PlaintextForbidden:
        return "PLAINTEXT_FORBIDDEN";
    case DirectFrameError::BadLength:
        return "BAD_LENGTH";
    case DirectFrameError::None:
        return "";
    }
    return "";
}

void DirectDeframer::check_head()
{
    if (buffer_.size() < LENGTH_SIZE)
    {
        return;
    }
    const std::size_t length = (static_cast<std::size_t>(buffer_[0]) << 8) | buffer_[1];
    if (length == BODY_SIZE)
    {
        return;
    }
    error_ = length == PLAINTEXT_SIZE ? DirectFrameError::PlaintextForbidden : DirectFrameError::BadLength;
    buffer_.clear();
}

void DirectDeframer::feed(const uint8_t* data, std::size_t size)
{
    if (error_ != DirectFrameError::None)
    {
        return;
    }
    buffer_.insert(buffer_.end(), data, data + size);
    check_head();
}

bool DirectDeframer::next(std::vector<uint8_t>& body)
{
    if (error_ != DirectFrameError::None || buffer_.size() < LENGTH_SIZE + BODY_SIZE)
    {
        return false;
    }
    const auto begin = buffer_.begin() + static_cast<std::ptrdiff_t>(LENGTH_SIZE);
    const auto end = begin + static_cast<std::ptrdiff_t>(BODY_SIZE);
    body.assign(begin, end);
    buffer_.erase(buffer_.begin(), end);
    check_head();
    return true;
}

std::vector<uint8_t> direct_frame(const uint8_t* body, std::size_t size)
{
    std::vector<uint8_t> frame {static_cast<uint8_t>(size >> 8), static_cast<uint8_t>(size & 0xFF)};
    frame.insert(frame.end(), body, body + size);
    return frame;
}
