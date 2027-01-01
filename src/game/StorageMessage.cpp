#include "game/StorageMessage.hpp"

namespace everward {
std::string_view storageCategory(std::uint64_t id) {
    // Match the 33 m_inventorySectionsStorage / m_itemClass entries written
    // by the original client in usersettings*.javsave to the UI section order
    // in lyshineui/inventory/dynamicitemlist. Keep this in that order for
    // review. The IDs are sparse and the visible order is not numerical.
    struct Section { std::uint64_t number; std::string_view category; };
    static constexpr Section sections[]={
        {85,"ui_outpostrush"}, {101,"ui_pvparenas"}, {179,"ui_catacombs"},
        {99,"ui_rewards"}, {71,"ui_weapon"}, {72,"ui_armor"}, {104,"ui_patternitem"},
        {102,"ui_runes"}, {103,"ui_mountitem"}, {74,"ui_consumable"},
        {98,"ui_basicfood"}, {91,"ui_attributefood"}, {93,"ui_tradeskillfood"},
        {83,"ui_cooking"}, {81,"ui_bait"}, {75,"ui_craftingmodifiers"},
        {77,"ui_material"}, {76,"ui_tools"}, {100,"ui_instruments"},
        {87,"ui_tuningorbs"}, {180,"ui_charms"}, {89,"ui_jewelcrafting"},
        {90,"ui_refining"}, {92,"ui_smelting"}, {94,"ui_leatherworking"},
        {95,"ui_weaving"}, {96,"ui_woodworking"}, {97,"ui_stonecutting"},
        {86,"ui_alchemy"}, {82,"ui_dye"}, {84,"ui_furniture"}, {88,"ui_quest"},
        {79,"ui_lore"}
    };
    for (auto const& section:sections)
        if (id==section.number) return section.category;
    return {};
}

std::string_view legacyStorageCategory(std::string_view queueName) {
    // The version 6 queue host used server/storage.py UI_CLASSES to turn
    // these six IDs into incorrect names before passing them to the world.
    // Recover the original number even when both categories have items.
    // Never use this for native requests or infer a class from inventory.
    constexpr std::string_view legacy[]={
        "ui_cooking","ui_furniture","ui_outpostrush","ui_alchemy","ui_bait","ui_dye"
    };
    std::uint64_t id=81;
    for (auto old:legacy) {
        if (old==queueName) return storageCategory(id);
        ++id;
    }
    return queueName;
}
} // namespace everward

#ifdef EVERWARD_NATIVE_TRANSPORT
#include <algorithm>
#include <array>
#include <charconv>
#include <stdexcept>
#include <boost/crc.hpp>
#include <openssl/evp.h>
#include <openssl/rand.h>

namespace everward {
namespace {
using Bytes=std::span<std::uint8_t const>;

std::string hexText(Bytes data,bool uuid=false) {
    constexpr char digits[]="0123456789abcdef";
    std::string result;
    for (std::size_t i=0;i<data.size();++i) {
        if (uuid && (i==4 || i==6 || i==8 || i==10)) result+='-';
        result+=digits[data[i]>>4];
        result+=digits[data[i]&15];
    }
    return result;
}
std::uint64_t bigEndian(Bytes data) {
    std::uint64_t value{};
    for (auto byte:data) value=(value<<8)|byte;
    return value;
}
} // namespace

std::string localChannelTicket() {
    std::array<std::uint8_t,32> random{};
    if (RAND_bytes(random.data(),static_cast<int>(random.size()))!=1)
        throw std::runtime_error("Cannot issue local channel ticket");
    return hexText(random);
}

// Same persistent entity reference as the host's opening.gde_ref.
StorageReceiver::StorageReceiver(std::string_view character) {
    std::string bytes="player entity ";
    if (character.size()!=36) throw std::invalid_argument("Missing player UUID");
    for (std::size_t i=0;i<character.size();) {
        if (i==8 || i==13 || i==18 || i==23) {
            if (character[i++]!='-') throw std::invalid_argument("Invalid player UUID");
            continue;
        }
        unsigned byte{};
        auto begin=character.data()+i;
        auto [end,error]=std::from_chars(begin,begin+2,byte,16);
        if (error!=std::errc{} || end!=begin+2) throw std::invalid_argument("Invalid player UUID");
        bytes+=static_cast<char>(byte);
        i+=2;
    }
    std::array<std::uint8_t,32> hash{};
    if (EVP_Digest(bytes.data(),bytes.size(),hash.data(),nullptr,EVP_sha256(),nullptr)!=1)
        throw std::runtime_error("Cannot derive player reference");
    std::copy_n(hash.begin(),16,player_.begin());
    player_[0]=(player_[0]&0xe8)|4;
    player_[3]&=0x7e;
    player_[7]&=0xfb;
}

std::optional<StorageMessage> StorageReceiver::decode(Bytes wire) const {
    // The supported handlers use the two-byte VLQ form. Check lengths
    // before subspans, and verify the full client envelope checksum.
    if ((wire.size()!=60 && wire.size()!=84 && wire.size()!=96) || bigEndian(wire.subspan(4,4))!=wire.size()-8 ||
        wire[24]!=0 || wire[25]!=1 || (wire[26]&0xc0)!=0x80) return {};
    boost::crc_32_type crc;
    crc.process_bytes(wire.data()+8,wire.size()-8);
    if (crc.checksum()!=bigEndian(wire.first(4))) return {};
    auto type=(wire[26]&63)|(wire[27]<<6);
    auto target=bigEndian(wire.subspan(28,8));
    auto entity=bigEndian(wire.subspan(36,8));
    std::uint64_t expected{};
    for (int i=7;i>=0;--i) expected=(expected<<8)|player_[i];
    if (expected!=entity || !std::equal(player_.begin(),player_.end(),wire.begin()+8)) return {};
    auto args=wire.subspan(44);
    // UpdateStorageSession selects an actor, never a display territory.
    if (type==1512 && args.size()==16 &&
        target==((entity^0x5aee2731f4323d04ULL)+0xfcf8f5029cc7d818ULL))
        return StorageMessage{StorageMessage::select,hexText(args)};
    if (target!=entity+0x5e6ea4ce9484f842ULL ||
        !std::equal(player_.begin(),player_.end(),args.begin())) return {};
    if ((type==2946 || type==2945) && args.size()==40) {
        auto category=storageCategory(bigEndian(args.last(8)));
        if (category.empty()) return {};
        return StorageMessage{type==2946 ? StorageMessage::depositClass : StorageMessage::withdrawClass,
                              std::string(category)};
    }
    if ((type!=2801 && type!=2942) || args.size()!=52) return {};
    auto count=bigEndian(args.last(4));
    if (!count || count>10000) return {};
    return StorageMessage{type==2801 ? StorageMessage::deposit : StorageMessage::withdraw,
                          hexText(args.subspan(32,16),true),static_cast<int>(count)};
}
} // namespace everward
#endif
