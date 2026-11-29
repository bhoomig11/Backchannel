#ifndef BACKCHANNEL_STORE_H
#define BACKCHANNEL_STORE_H

#include <optional>
#include <string>
#include <unordered_map>

namespace backchannel::server {

// Key-history bytes
// Not thread-safe
class Store {
  public:
    void append(const std::string &key, const std::string &value);
    std::optional<std::string> get(const std::string &key) const;

  private:
    std::unordered_map<std::string, std::string> data_;
};

} // namespace backchannel::server

#endif // BACKCHANNEL_STORE_H
