#pragma once

#include <cstdint>
#include <string_view>

namespace everward {
// These are storage section IDs, not ordinals in a list of item strings.
// Empty means the current client layout does not expose a section for the ID.
std::string_view storageCategory(std::uint64_t id);
std::string_view legacyStorageCategory(std::string_view queueName);
} // namespace everward

#ifdef EVERWARD_NATIVE_TRANSPORT
#include <array>
#include <optional>
#include <span>
#include <string>

namespace everward {
// The target is derived from the authenticated character, never trusted
// from a packet. Keys are a settlement actor, item UUID, or validated UI category.
struct StorageMessage {
    enum Kind { select, deposit, withdraw, depositClass, withdrawClass };
    Kind kind;
    std::string key;
    int count{};
};

class StorageReceiver {
public:
    explicit StorageReceiver(std::string_view character);
    std::optional<StorageMessage> decode(std::span<std::uint8_t const>) const;

private:
    std::array<std::uint8_t,16> player_{};
};

std::string localChannelTicket();
} // namespace everward
#endif
