#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

#include "faulttwin/core/json.hpp"

namespace faulttwin::core {

/// Builds one JSON object in member order. Values given to raw() must already be valid JSON
/// (for example the result of another builder's done()). Strings are escaped with json_quote,
/// non-finite numbers become null.
class JsonObjectBuilder {
  public:
    JsonObjectBuilder& raw(std::string_view key, std::string_view json) {
        text_ += first_ ? "" : ",";
        first_ = false;
        text_ += json_quote(key);
        text_ += ':';
        text_ += json;
        return *this;
    }
    JsonObjectBuilder& str(std::string_view key, std::string_view value) {
        return raw(key, json_quote(value));
    }
    JsonObjectBuilder& num(std::string_view key, std::optional<double> value) {
        return raw(key, json_number(value));
    }
    JsonObjectBuilder& integer(std::string_view key, std::int64_t value) {
        return raw(key, std::to_string(value));
    }
    JsonObjectBuilder& uinteger(std::string_view key, std::uint64_t value) {
        return raw(key, std::to_string(value));
    }
    JsonObjectBuilder& boolean(std::string_view key, bool value) {
        return raw(key, value ? "true" : "false");
    }
    JsonObjectBuilder& null(std::string_view key) { return raw(key, "null"); }
    [[nodiscard]] std::string done() const { return text_ + "}"; }

  private:
    std::string text_{"{"};
    bool first_{true};
};

/// Builds one JSON array; add() takes already-encoded JSON values.
class JsonArrayBuilder {
  public:
    JsonArrayBuilder& add(std::string_view json) {
        text_ += first_ ? "" : ",";
        first_ = false;
        text_ += json;
        return *this;
    }
    JsonArrayBuilder& add_str(std::string_view value) { return add(json_quote(value)); }
    [[nodiscard]] std::string done() const { return text_ + "]"; }

  private:
    std::string text_{"["};
    bool first_{true};
};

}  // namespace faulttwin::core
