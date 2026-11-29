#include "store.h"

namespace backchannel::server {

void Store::append(const std::string &key, const std::string &value) {
    data_[key] += value;  // a missing key starts as ""
}

std::optional<std::string> Store::get(const std::string &key) const {
    auto it = data_.find(key);
    if (it == data_.end()) {
        return std::nullopt;
    }
    return it->second;
}

} // namespace backchannel::server
