#ifndef BACKCHANNEL_WIRE_H
#define BACKCHANNEL_WIRE_H

#include <cstddef>
#include <cstdint>
#include <string>

// Big-endian encoding shared by the client and Raft codecs.
namespace backchannel::wire {

template <typename T>
void put(std::string &out, T value) {
    for (int shift = static_cast<int>(sizeof(T) - 1) * 8; shift >= 0; shift -= 8) {
        out.push_back(static_cast<char>(value >> shift));
    }
}

inline void put_bool(std::string &out, bool value) {
    put(out, static_cast<std::uint8_t>(value ? 1 : 0));
}

inline void put_bytes(std::string &out, const std::string &bytes) {
    put(out, static_cast<std::uint32_t>(bytes.size()));
    out += bytes;
}

// Bounds-checked reads from a payload. Every get returns false on truncation.
class Reader {
  public:
    explicit Reader(const std::string &in) : in_(in) {}

    template <typename T>
    bool get(T &out) {
        if (in_.size() - pos_ < sizeof(T)) {
            return false;
        }
        std::uint64_t value = 0;
        for (std::size_t i = 0; i < sizeof(T); ++i) {
            value = (value << 8) | static_cast<unsigned char>(in_[pos_++]);
        }
        out = static_cast<T>(value);
        return true;
    }

    // Accepts only 0 and 1.
    bool get_bool(bool &out) {
        std::uint8_t value;
        if (!get(value) || value > 1) {
            return false;
        }
        out = value == 1;
        return true;
    }

    bool get_bytes(std::string &out) {
        std::uint32_t len;
        return get(len) && get_raw(out, len);
    }

    // Exactly n bytes, with no length prefix.
    bool get_raw(std::string &out, std::size_t n) {
        if (in_.size() - pos_ < n) {
            return false;
        }
        out = in_.substr(pos_, n);
        pos_ += n;
        return true;
    }

    bool done() const { return pos_ == in_.size(); }

  private:
    const std::string &in_;
    std::size_t pos_ = 0;
};

} // namespace backchannel::wire

#endif // BACKCHANNEL_WIRE_H
