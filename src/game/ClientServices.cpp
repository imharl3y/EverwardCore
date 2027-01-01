#include "game/ClientServices.hpp"

#ifdef EVERWARD_NATIVE_TRANSPORT
#include "game/Character.hpp"
#include "game/NativeProfile.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <ctime>
#include <iostream>
#include <stdexcept>
#include <utility>

#include <boost/crc.hpp>
#include <boost/json/src.hpp>
#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/rand.h>

namespace everward {
namespace {
namespace json=boost::json;

constexpr std::string_view issuer="https://tokenservice.amazongames.com/games/new-world";
constexpr std::string_view worldVersion="JAVELIN_RC_6012284_nw-rc-retail-ptch-978_SERVER_LOOSE";
constexpr std::string_view realm="Wayfarer", plain="text/plain; charset=utf-8";
constexpr std::string_view started="2020-01-01T00:00:00.000Z";
constexpr std::int64_t lifetime=24*3600;
constexpr int slots=6;

// The channel's public service directory. Every address in it is redirected
// to this listener by the test client.
constexpr std::string_view directory=R"({"channelName":"Retail","fra-prod":{"displayName":"EU Central",
"localizedName":"@mm_eu_central","poolId":"us-east-1:0de93f7c-814e-4d48-a8fd-b6efc2f9ed93","publicApis":[
{"awsRegion":"us-east-1","version":"1.0","apiEndpoint":"2mfrik7h83.execute-api.us-east-1.amazonaws.com","clientTag":"authStack","stage":"prod"},
{"awsRegion":"eu-central-1","version":"1.0","apiEndpoint":"u433g9r00c.execute-api.eu-central-1.amazonaws.com","clientTag":"loginGateway","stage":"prod"},
{"awsRegion":"eu-central-1","version":"1.0","apiEndpoint":"8otrnl8e8d.execute-api.eu-central-1.amazonaws.com","clientTag":"JavelinGatewayServiceV2","stage":"prod"},
{"awsRegion":"eu-central-1","version":"1.0","apiEndpoint":"d1w0bfy6smo4d1.cloudfront.net","clientTag":"JavelinGatewayService-CF"}]},
"platformMetadata":{"ENTITLEMENTS.STEAM_APP_ID.1063730":{"app":"STEAM_APP_ID.1063730"},
"OMNI.STEAM_APP_ID.1063730":{"omniTokenUrl":"https://tokenservice.amazongames.com","nwTokenUrl":"https://prod.newworld.com/",
"omniStage":"prod","omniGameAlias":"new-world"}}})";

std::int64_t seconds() {
    return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}

std::string stamp(std::int64_t at,char const* form) {
    auto time=static_cast<std::time_t>(at);
    std::tm parts{};
#ifdef _WIN32
    gmtime_s(&parts,&time);
#else
    gmtime_r(&time,&parts);
#endif
    char text[40];
    return {text,std::strftime(text,sizeof text,form,&parts)};
}

std::string random(std::size_t size) {
    std::string bytes(size,'\0');
    if (RAND_bytes(reinterpret_cast<unsigned char*>(bytes.data()),static_cast<int>(size))!=1)
        throw std::runtime_error("Cannot create a local session token");
    return bytes;
}

std::string digest(std::string_view data) {
    std::string hash(32,'\0');
    if (EVP_Digest(data.data(),data.size(),reinterpret_cast<unsigned char*>(hash.data()),nullptr,EVP_sha256(),nullptr)!=1)
        throw std::runtime_error("Cannot derive a local identifier");
    return hash;
}

std::string hex(std::string_view bytes) {
    constexpr char digits[]="0123456789abcdef";
    std::string text;
    for (unsigned char b:bytes) { text+=digits[b>>4]; text+=digits[b&15]; }
    return text;
}

std::string base64(std::string_view bytes) {
    std::string text(4*((bytes.size()+2)/3)+1,'\0');
    text.resize(static_cast<std::size_t>(EVP_EncodeBlock(reinterpret_cast<unsigned char*>(text.data()),
        reinterpret_cast<unsigned char const*>(bytes.data()),static_cast<int>(bytes.size()))));
    return text;
}

std::string urlBase64(std::string_view bytes) {
    auto text=base64(bytes);
    while (text.ends_with('=')) text.pop_back();
    std::ranges::replace(text,'+','-');
    std::ranges::replace(text,'/','_');
    return text;
}

std::string uuid(std::string bytes) {
    bytes.resize(16);
    bytes[6]=static_cast<char>((bytes[6]&0x0f)|0x40);
    bytes[8]=static_cast<char>((bytes[8]&0x3f)|0x80);
    auto text=hex(bytes);
    for (auto at:{20,16,12,8}) text.insert(static_cast<std::size_t>(at),1,'-');
    return text;
}

ClientReply reply(json::object const& body,std::string_view type="application/json") {
    return {200,std::string(type),json::serialize(body),{},false};
}

ClientReply raw(std::string body,std::string_view type="application/json") {
    return {200,std::string(type),std::move(body),{},false};
}

ClientReply asFile(ClientReply answer) {
    answer.file=true;
    return answer;
}

// The client reads its error codes from any of these fields.
ClientReply refusal(std::string_view code,unsigned status=400) {
    ClientReply answer=reply({{"__type",code},{"code",code},{"Code",code},{"ErrorCode",code},{"message",code},{"Message",code}});
    answer.status=status;
    answer.error=code;
    return answer;
}

// Content files repeat their text for every language of the client.
json::object localized(json::object entry) {
    json::object result=entry;
    for (std::string_view language:{"de-DE","es-ES","es-MX","fr-FR","it-IT","pl-PL","pt-BR"})
        for (auto const& field:entry)
            result[std::string(language)+'-'+std::string(field.key())]=field.value();
    return result;
}

constexpr std::string_view newsTitle="Everward",
    newsText="You are signed in to EverwardCore, the native server on this computer. "
             "This is a practice session. Nothing you do in it is saved.",
    panelPath="/images/local/5e2c0a71b9d84f36a0c7e913.dds", tilePath="/images/local/5e2c0a71b9d84f36a0c7e914.dds",
    imageHost="https://client.content-service.amazongames.com";

// A dark gradient in the client's own UI texture layout: a DX10 header with
// the engine's marker, one BC1 sRGB surface and no mip levels.
std::string gradient(unsigned width,unsigned height) {
    std::string out="DDS ";
    auto put=[&](std::uint32_t value,int bytes=4) {
        while (bytes--) { out+=static_cast<char>(value); value>>=8; }
    };
    for (auto value:{124u,0x1007u,height,width,0u,0u,1u}) put(value);
    for (auto value:{0u,0x800u,0u,0u,0u,0u,0u}) put(value);
    for (int i=0;i<4;++i) put(0x3f800000); // 1.0
    for (auto value:{32u,4u,0x30315844u,0u,0u,0u,0u,0u}) put(value);
    for (auto value:{0x1000u,0u,1u,12u,0x43525946u,72u,3u,0u,1u,0u}) put(value);
    for (unsigned row=0,rows=height/4;row<rows;++row) {
        auto level=(rows-row)*10/rows;
        auto colour=((level/2+1)<<11)|((level+4)<<5)|(level+5);
        for (unsigned column=0;column<width/4;++column) { put(colour,2); put(0,2); put(0); }
    }
    return out;
}

// Binary AZ ObjectStream elements, as in the retail visualsBlob.
std::string element(std::string_view type,std::uint32_t name,std::string_view value) {
    auto big=[](std::uint32_t n) {
        std::string bytes;
        for (int shift:{24,16,8,0}) bytes+=static_cast<char>(n>>shift);
        return bytes;
    };
    bool small=value.size()<8;
    std::string out(1,static_cast<char>(0x08|0x40|0x10|(small ? value.size() : 0x21)));
    out+=big(name);
    out+=type;
    if (!small) out+=static_cast<char>(value.size());
    out+=value;
    out+='\0';
    return out;
}

std::string bytes(std::string_view digits) {
    std::string out;
    auto digit=[](char c){ return c<='9' ? c-'0' : c-'a'+10; };
    for (std::size_t i=0;i+1<digits.size();i+=2) out+=static_cast<char>((digit(digits[i])<<4)|digit(digits[i+1]));
    return out;
}

// Character selection reads the portrait from base64 of zlib of JSON. The JSON
// holds the object stream with one character per byte, outside of UTF-8.
std::string publishedData(NativeCharacter const& c) {
    constexpr std::array<std::string_view,13> fields{"gender","race","skintone","hairstyle","facialhair","haircolor",
        "facialhaircolor","eyecolor","facemark","scar","tattoo","tattoocolor","backstory"};
    auto const text=bytes("03aaab3f5c475a669ebcd5fa4db353c9");
    std::string blob("\0\0\0\0\3\x88",6); // version 3, one versioned element
    blob+='\3';
    blob+=bytes("144c75767fba4250b0c8f06803657d79");
    blob+=element(text,tradeKey("playername"),c.name);
    blob+=element(text,tradeKey("companyname"),"");
    for (std::size_t i=0;i<fields.size();++i) blob+=element(text,tradeKey(fields[i]),c.look.names[i]);
    blob+=element(bytes("72b9409a7d1a48319cfefcb3fadd3426"),466303597,std::string_view("\0",1));
    blob.append(2,'\0');

    std::string doc=R"({"currency": 0, "visualsBlob": ")";
    for (unsigned char b:blob) {
        if (b<32) { doc+="\\u00"; doc+=hex(std::string_view(reinterpret_cast<char const*>(&b),1)); }
        else {
            if (b=='"' || b=='\\') doc+='\\';
            doc+=static_cast<char>(b);
        }
    }
    doc+=R"(", "position": {"x": 0.0, "y": 0.0, "z": 0.0}, "currentLevel": )"+std::to_string(c.level)+
         R"(, "worldId": ")"+c.worldId+"\"}";
    // A single stored block needs no compressor.
    if (doc.size()>65535) throw std::invalid_argument("Oversized character portrait");
    std::uint32_t a=1,b=0;
    for (unsigned char ch:doc) { a=(a+ch)%65521; b=(b+a)%65521; }
    auto size=static_cast<unsigned>(doc.size());
    std::string packed("\x78\x01\x01",3);
    for (auto n:{size,size>>8,~size,~size>>8}) packed+=static_cast<char>(n);
    packed+=doc;
    for (auto n:{b>>8,b,a>>8,a}) packed+=static_cast<char>(n);
    return base64(packed);
}

json::object worldInfo(std::string const& id) {
    return {{"MaxAccountCharacters",slots},{"PublicName",realm},{"PublicStatusCode",2048},{"TransferToRegion",""},
        {"WorldId",id},{"WorldName","standalone"},{"WorldSet","CrossPlay"},{"WorldStatus","ACTIVE"},
        {"WorldType","OpenWorld"},{"WorldVersion",worldVersion},
        {"WorldMetrics",{{"QueueSize",0},{"QueueWaitTimeSec",0},{"WorldAgeDays",1},{"WorldPopulationStatus","low"}}},
        {"ConnectionCount",1},{"MaxConnectionCount",100},{"IsFull",false},{"IsRecommended",true},{"IsSelectable",true}};
}

json::object characterInfo(NativeCharacter const& c,std::string const& persona,std::string const& day) {
    constexpr std::array<char const*,8> icons{"genderIndex","raceIndex","skintoneIndex","hairIndex","hairColorIndex",
        "facialHairIndex","facialHairColorIndex","backgroundColorIndex"};
    json::object icon;
    for (std::size_t i=0;i<icons.size();++i) icon[icons[i]]=c.look.icon[i];
    json::object social{{"playerIconData",icon},{"currentGuildId",""},{"playerLevel",c.level},{"playerPronoun",0},
        {"playerFaction",0},{"isPlayerFFAFlagged",false},{"deathEffectCount",0}};
    auto lower=c.name;
    for (auto& ch:lower) if (ch>='A' && ch<='Z') ch=static_cast<char>(ch-'A'+'a');
    return {{"CharacterId",c.uuid},{"CreatedDate",day},{"FtueCompleted",true},{"IsNameLatent",false},{"IsTrialOwner",false},
        {"LocationGroupId","DEFAULT"},{"LocationId","000"},{"ModifiedDate",day},{"Name",c.name},{"NameLatentDate",day},
        {"NameModifiedDate",day},{"NeedsTransfer",false},{"NeedsTransferDate",day},{"NormalizedName",lower},
        {"OwnerState","STANDARD"},{"PermanentAppOwner",true},{"PermanentAppOwnerCreated",true},{"PersonaId",persona},
        {"PublishedData",publishedData(c)},{"PublishedElapsedSeconds",1},{"PublishedSocialElapsedSeconds",1},
        {"PublishedSocialSource","SERVER"},{"PublishedSource","SERVER"},{"SocialData",json::serialize(social)},
        {"Status","ACTIVE"},{"TransferCrossRegionCooldownEndTime",0},{"TransferData",nullptr},
        {"TransferFreeCooldownEndTime",0},{"Transferrable",false},{"WorldId",c.worldId},{"IsFreshStart",false}};
}

json::array identities(std::string const& steam,std::string const& persona,std::string const& ags,std::string const& agsPersona) {
    json::object platform{{"identityType","steam"},{"identityId",steam},{"ageGroup","UNKNOWN"},{"personaId",persona},
                          {"platform","steam"}};
    json::object account{{"identityType","ags"},{"isNewAccount",false},{"identityId",ags},{"ageGroup","UNKNOWN"},
                         {"type","shadow"},{"personaId",agsPersona},{"displayNameUpdateReason","AUTO_GENERATED"}};
    json::array list;
    list.emplace_back(std::move(platform));
    list.emplace_back(std::move(account));
    return list;
}

// Only the character id of a queue request. The same body carries the
// client's Steam ticket, so parse in memory that is wiped afterwards.
std::string requestedCharacter(std::string_view body) {
    struct Buffer {
        std::array<unsigned char,65536> data;
        ~Buffer() { OPENSSL_cleanse(data.data(),data.size()); }
    };
    auto buffer=std::make_unique<Buffer>();
    std::string id;
    if (body.size()>16384) return id;
    try {
        json::static_resource memory(buffer->data.data(),buffer->data.size());
        auto doc=json::parse(json::string_view(body.data(),body.size()),&memory);
        auto const& field=doc.at("LoginQueueRequest").at("CharacterId").as_string();
        id.assign(field.data(),field.size());
    } catch (std::exception const&) { return {}; }
    for (auto& ch:id) if (ch>='A' && ch<='Z') ch=static_cast<char>(ch-'A'+'a');
    return validUuid(id) ? id : std::string{};
}

json::object position(std::string const& world,std::string const& ticket) {
    return {{"TicketId",world+'_'+ticket},{"AllowQueueTransfer",false},{"EstimatedTime",0},{"Position",0},
            {"RefreshInterval",2},{"QueueName","DEFAULT000"}};
}
} // namespace

ClientServices::ClientServices(std::string steamId,std::function<unsigned short()> worldPort,Player player)
    : steam_(std::move(steamId)),worldPort_(std::move(worldPort)),player_(std::move(player)) {
    // The same made-up identities as the Python host, so that settings the
    // client keeps per account carry over.
    auto made=[&](char const* kind) { return uuid(digest(std::string(kind)+' '+steam_)); };
    persona_="amzn1.developerPersonaId."+made("persona");
    ags_="amzn1.ags.id.user.s.v1."+made("account");
    agsPersona_="amzn1.developerPersonaId."+made("ags persona");
}

void ClientServices::enter(decltype(Player::choose) choose,decltype(Player::open) open) {
    player_.choose=std::move(choose);
    player_.open=std::move(open);
}

ClientReply ClientServices::answer(ClientRequest const& r) {
    if (!player_.valid()) return refusal("UnauthorizedException",401);
    bool get=r.method=="GET", post=r.method=="POST";
    if (get && r.path=="/STEAM_APP_ID.1063730.json") return raw(std::string(directory));
    if (get && r.path=="/ping") return raw("healthy: "+std::string(r.host)+' ',"text/plain");
    if (r.path.starts_with("/players/")) return store(r);
    if (r.path.starts_with("/prod/game/")) {
        try { return queue(r); }
        catch (std::exception const&) {
            std::cerr<<"Native menu request refused\n";
            return refusal("InternalError",500);
        }
    }
    if (get && (r.path.starts_with("/newsstories/") || r.path.starts_with("/marketingtiles/") ||
                r.path.starts_with("/motd/") || r.path.starts_with("/images/"))) return content(r);
    if (post || r.path=="/prod/credentials/omni") return account(r);
    return refusal("NotFound",404);
}

ClientReply ClientServices::account(ClientRequest const& r) const {
    auto now=seconds();
    if (r.host.starts_with("tokenservice.") && r.path=="/games/new-world/tokens") {
        std::cerr<<"Native game sign-in accepted\n";
        auto known=identities(steam_,persona_,ags_,agsPersona_);
        json::object claims{{"sub",persona_},{"az_platform_name","steam"},{"az_ags_identity",ags_},{"az_platform_id",steam_},
            {"az_version","2"},{"iss",issuer},{"az_game","new-world"},{"az_region","US"},
            {"sid","amzn1.ags.session."+uuid(random(16))},
            {"aud",json::array{"amzn1.organizationId.prod.new-world","EOS.prod.new-world"}},{"az_persona_id",persona_},
            {"nbf",now},{"az_platform","steam"},{"az_ags_persona_id",agsPersona_},{"az_platform_age_group","UNKNOWN"},
            {"az_identities",known},{"exp",now+lifetime},{"iat",now},{"az_ags_type","shadow"},{"az_ags_age_group","UNKNOWN"}};
        json::object head{{"jku",std::string(issuer)+"/.well-known/openid-configuration/jwks.json"},{"kid","local"},
                          {"typ","JWT"},{"alg","RS256"}};
        auto jwt=[&] {
            return urlBase64(json::serialize(head))+'.'+urlBase64(json::serialize(claims))+'.'+urlBase64(random(256));
        };
        auto user=known[1].as_object();
        user["displayName"]="Player#0000";
        return reply({{"accessToken",jwt()},{"accessTokenExpirationDate",(now+lifetime)*1000},{"expiresIn",lifetime},
            {"fallbackToken",jwt()},{"platformAccount",known[0]},{"account",user},
            {"auxiliaryPlatformAccounts",json::array{}},{"penalties",json::array{}},{"region","US"}});
    }
    if (r.path=="/auth/platform/user/code")
        return reply({{"userCode","LOCALONE"},{"userCodeQRUri","https://id.amazongames.com/qr/linking?code=LOCALONE"},
            {"userCodeActivationUri","https://id.amazongames.com/activate?code=LOCALONE"},{"expiresIn",900},
            {"fastPollingRateSeconds",10},{"slowPollingRateSeconds",30}});
    if (r.path=="/federated/identities/user") return raw("{}");
    std::string const key="ASIALOCAL00000000000", secret(40,'0');
    std::string session;
    for (int i=0;i<40;++i) session+="local";
    if (r.path=="/prod/credentials/omni")
        return reply({{"accessKeyId",key},{"secretAccessKey",secret},{"sessionToken",session},
                      {"expiration",(now+lifetime)*1000}},plain);
    if (r.host.starts_with("sts.") && r.path=="/")
        return raw(R"(<AssumeRoleResponse xmlns="https://sts.amazonaws.com/doc/2011-06-15/"><AssumeRoleResult><AssumedRoleUser>)"
            "<AssumedRoleId>AROA0000000000000LOCAL:local</AssumedRoleId>"
            "<Arn>arn:aws:sts::000000000000:assumed-role/local/local</Arn></AssumedRoleUser><Credentials>"
            "<AccessKeyId>"+key+"</AccessKeyId><SecretAccessKey>"+secret+"</SecretAccessKey><SessionToken>"+session+
            "</SessionToken><Expiration>"+stamp(now+lifetime,"%Y-%m-%dT%H:%M:%SZ")+"</Expiration></Credentials></AssumeRoleResult>"
            "<ResponseMetadata><RequestId>"+uuid(random(16))+"</RequestId></ResponseMetadata></AssumeRoleResponse>","text/xml");
    if (r.host.starts_with("kinesis.") && r.path=="/") {
        // Telemetry is acknowledged and dropped.
        std::size_t count=1;
        try { count=json::parse(json::string_view(r.body.data(),r.body.size())).at("Records").as_array().size(); }
        catch (std::exception const&) {}
        json::array records;
        for (std::size_t i=0;i<std::min<std::size_t>(count,500);++i)
            records.emplace_back(json::object{{"SequenceNumber",std::to_string(now*1000000000+static_cast<std::int64_t>(i))},
                                              {"ShardId","shardId-000000000000"}});
        return reply({{"FailedRecordCount",0},{"Records",records}},"application/x-amz-json-1.1");
    }
    return refusal("NotFound",404);
}

// The client crashes on a content file without an ETag and expects at least
// one entry in both the news and the tiles.
ClientReply ClientServices::content(ClientRequest const& r) const {
    if (r.path==panelPath || r.path==tilePath)
        return asFile(raw(r.path==panelPath ? gradient(1692,800) : gradient(652,360),"image/vnd-ms.dds"));
    if (r.path.starts_with("/newsstories/")) {
        auto story=localized({{"backgroundImage",std::string(imageHost)+std::string(panelPath)},{"buttonText",newsTitle},
            {"content",newsText},{"convertToLocalTimeZone",false},{"internalName","everward-news-1"},
            {"popUpOnReturnToMenu",false},{"popupCount",1},{"popupMode","UsePopUpCount"},{"tabTitle",newsTitle},
            {"timeDisplayMode","None"},{"title",newsTitle}});
        json::array list;
        list.emplace_back(std::move(story));
        return asFile(reply({{"newsStories",std::move(list)}}));
    }
    if (r.path.starts_with("/marketingtiles/")) {
        auto tile=localized({{"description",newsText},{"imgKey",std::string(imageHost)+std::string(tilePath)},
            {"internalName","everward-tile-1"},{"shouldDisplay",true},{"isVideoUrl",false},{"title",newsTitle},
            {"urlToOpen",""}});
        json::array list;
        list.emplace_back(std::move(tile));
        return asFile(reply({{"tileData",std::move(list)}}));
    }
    if (r.path.starts_with("/motd/")) {
        json::object worlds;
        for (auto const& c:player_.roster()) {
            worlds[c.worldId]=localized({{"announcement",""},{"warning",""}});
            break;
        }
        return asFile(reply({{"globalAnnouncement",localized({{"title",newsTitle},{"description",newsText}})},
            {"worldSets",{{"standalone",localized({{"setName",realm}})}}},{"worlds",worlds}}));
    }
    return asFile(refusal("NotFound",404));
}

ClientReply ClientServices::store(ClientRequest const& r) const {
    bool get=r.method=="GET", post=r.method=="POST";
    if (r.path.find("/games/new-world/")==r.path.npos) return refusal("NotFound",404);
    if (post && r.path.ends_with("/entitlements/sync")) return {202,"application/json",{},{},false};
    if (get && r.path.ends_with("/entitlements")) {
        auto id=uuid(digest("entitlement "+steam_));
        return raw(R"({"hasMoreResults":false,"paginationToken":null,"entitlements":[{"name":"Standalone","id":"standalone-1",)"
            R"("type":"Durable","alias":"standalone","amount":{"instanceIds":[{"id":")"+id+
            R"(","metadata":{}}],"totalAmount":1},"lastUpdatedDate":")"+std::string(started)+R"(","externalItems":[]}]})");
    }
    if (auto at=r.path.rfind("/stores/"); get && at!=r.path.npos) {
        auto alias=r.path.substr(at+8);
        if (alias.empty() || !std::ranges::all_of(alias,[](unsigned char c){return std::isalnum(c);})) return refusal("NotFound",404);
        json::array places;
        for (int i=1;i<=6;++i)
            places.emplace_back(json::object{{"slotType","Static"},{"metadata","{\"position\": \""+std::to_string(i)+"\"}"},
                                             {"offers",json::array{}}});
        json::array stores;
        stores.emplace_back(json::object{{"metadata",R"({"visible":"false"})"},{"slots",places},
                                         {"nextScheduleStartDate",nullptr},{"alias",alias}});
        return reply({{"currencyCode","USD"},{"stores",stores},{"countryCode","US"},{"etag","local"}});
    }
    if (get && r.path.ends_with("/catalog"))
        return asFile(raw(R"({"offers":[{"isRefundable":false,"acquisitionCount":0,"entitlements":[{"duration":null,"metadata":null,)"
            R"("description":"Standalone","name":"Standalone","id":"standalone-1","type":"Durable","alias":"standalone","amount":1,)"
            R"("externalItems":[]}],"items":[],"endDate":null,"startDate":"2020-01-01T00:00:00.000Z","inGameCurrencyPrices":[],)"
            R"("virtualCurrencyPrices":[],"productStartDate":"2020-01-01T00:00:00.000Z","productEndDate":null,"offerType":"MTx",)"
            R"("metadata":"{\"visible\":\"false\"}","description":"Standalone","name":"Standalone","type":"PRODUCT",)"
            R"("alias":"standalone","productId":"standalone-1","offerId":"standalone-1","maxAcquisitionCount":0,)"
            R"("requiredItems":null,"externalOfferId":null,"price":{"currencyCode":"USD","countryCode":"US",)"
            R"("salesPriceWithDiscount":0.0,"discountPercentage":0,"originalPrice":0.0}}],"currencyCode":"USD",)"
            R"("countryCode":"US","etag":"local"})"));
    if (post && r.path.ends_with("/privacy-settings")) {
        json::array settings;
        auto add=[&](std::string_view alias,json::array allowed) {
            settings.emplace_back(json::object{{"value","Everyone"},{"defaultValue","Everyone"},{"status","DEFAULT"},
                {"alias",alias},{"errorCode",nullptr},{"allowedValues",std::move(allowed)},{"lastUpdateTimeMs",0},
                {"lastUpdateDate",nullptr}});
        };
        add("who-can-I-communicate-with-via-public-or-group-text-chat",{"NoOne","Everyone"});
        add("who-can-send-me-a-friend-request",{"NoOne","Everyone"});
        add("who-can-I-communicate-with-via-text-messages-or-private-text-chat",{"NoOne","Friends","Everyone"});
        add("who-can-see-my-online-status",{"OnlyMe","Friends","Everyone"});
        add("who-can-I-communicate-with-via-voice",{"NoOne","Friends","Everyone"});
        return reply({{"settings",settings}});
    }
    return refusal("NotFound",404);
}

ClientReply ClientServices::queue(ClientRequest const& r) {
    if (r.method=="GET" && r.path=="/prod/game/getlogininfo/jwt/omni") {
        auto roster=player_.roster();
        auto day=stamp(seconds(),"%Y-%m-%dT%H:%M:%S.000Z");
        json::array worlds,recommended,characters;
        if (!roster.empty()) {
            auto info=worldInfo(roster.front().worldId);
            recommended.emplace_back(json::object{{"RecommendationType","default"},{"World",info}});
            worlds.emplace_back(std::move(info));
        }
        for (auto const& c:roster) characters.emplace_back(characterInfo(c,persona_,day));
        if (!listed_) std::cerr<<"Native character list sent, characters="<<roster.size()<<'\n';
        listed_=true;
        return reply({{"LoginInfoList",{{"Worlds",worlds},{"RecommendedWorlds",recommended},{"Characters",characters},
            {"NameReservations",json::array{}},{"MaxChannelCharacters",slots},{"CrossRegionTransferCooldownMins",1440},
            {"PendingWorldMerges",json::array{}}}}},plain);
    }
    constexpr std::string_view login="/prod/game/login/queue/v2/", suffix="/jwt/omni";
    if (r.method!="POST" || !r.path.starts_with(login)) {
        // New, renamed or deleted characters would not be kept.
        std::cerr<<"Native menu request not supported: character changes\n";
        return refusal("CharacterNameInvalid");
    }
    if (r.path==std::string(login)+"jwt/omni") {
        auto wanted=requestedCharacter(r.body);
        auto roster=player_.roster();
        auto found=std::ranges::find(roster,wanted,&NativeCharacter::uuid);
        if (wanted.empty() || found==roster.end() || !player_.choose(wanted)) {
            std::cerr<<"Native character selection refused\n";
            auto denied=reply({{"message","CharacterNotFound"}});
            denied.status=400;
            return denied;
        }
        chosen_=wanted;
        world_=found->worldId;
        ticket_=uuid(random(16));
        issued_=false;
        std::cerr<<"Native character selected\n";
        return reply({{"LoginQueueResponse",position(world_,ticket_)}},plain);
    }
    auto missing=[] {
        auto denied=reply({{"message","TicketNotFound"}});
        denied.status=400;
        return denied;
    };
    if (ticket_.empty() || r.path!=std::string(login)+world_+'_'+ticket_+std::string(suffix)) return missing();
    auto response=position(world_,ticket_);
    switch (player_.open(ticket_,chosen_)) {
        case Player::Entry::refused: return missing();
        case Player::Entry::waiting: break;
        case Player::Entry::ready:
            if (!issued_) std::cerr<<"Native world ticket issued\n";
            issued_=true;
            response["Token"]=json::parse(token(ticket_,chosen_,world_));
    }
    return reply({{"LoginQueueResponse",response}},plain);
}

std::string ClientServices::token(std::string const& ticket,std::string const& id,std::string const& world) const {
    auto now=seconds();
    auto address="127.0.0.1:"+std::to_string(worldPort_());
    auto known=identities(steam_,persona_,ags_,agsPersona_);
    json::object claims{{"aud","[amzn1.organizationId.prod.new-world EOS.prod.new-world]"},{"az_ags_age_group","UNKNOWN"},
        {"az_ags_identity",ags_},{"az_ags_persona_id",agsPersona_},{"az_ags_type","shadow"},{"az_game","new-world"},
        {"az_identities",json::serialize(known)},{"az_persona_id",persona_},{"az_platform","steam"},
        {"az_platform_age_group","UNKNOWN"},{"az_platform_id",steam_},{"az_platform_name","steam"},{"az_region","US"},
        {"az_version","2"},{"exp",std::to_string(now+lifetime)},{"iat",std::to_string(now)},{"iss",issuer},
        {"nbf",std::to_string(now)},{"sid","amzn1.ags.session."+uuid(random(16))},{"sub",persona_}};
    return json::serialize(json::object{{"TokenVersion",10},{"HostHash",base64(digest(address))},{"AccountAge",1},
        {"CharacterId",id},{"GenerateTime",now},{"IssueTime",now},{"IsPermanentAppOwner",true},{"IsTrialOwner",false},
        {"JwtClaims",json::serialize(claims)},{"PersonaId",persona_},{"RepAddress",address},{"TicketId",ticket},
        {"SteamAppId",1063730},{"SteamUserId",steam_},{"ChannelId","STEAM_APP_ID.1063730"},{"LocationGroupId","DEFAULT"},
        {"LocationId","000"},{"WorldId",world},{"Signature",hex(random(256))}});
}

bool registersWith(std::span<std::uint8_t const> bundle,std::string_view ticket,
                   std::string_view character,std::string_view world) {
    constexpr std::size_t header=27;
    if (bundle.size()<header || bundle.size()>16384 || ticket.size()!=36 || character.empty() || world.empty()) return false;
    auto number=[&](std::size_t at) {
        return (std::uint32_t(bundle[at])<<24)|(bundle[at+1]<<16)|(bundle[at+2]<<8)|bundle[at+3];
    };
    auto body=bundle.subspan(8);
    if (number(4)!=body.size()) return false;
    boost::crc_32_type crc;
    crc.process_bytes(body.data(),body.size());
    if (crc.checksum()!=number(0)) return false;
    // Addressed to no entity, one message, registration request.
    if (std::ranges::any_of(body.first(16),[](auto b){return b!=0;}) || body[16]!=0 || body[17]!=1 || body[18]!=19) return false;
    std::string_view text(reinterpret_cast<char const*>(body.data()),body.size());
    if (text.find(character)==text.npos || text.find(world)==text.npos) return false;
    int matches=0;
    for (auto at=text.find('$');at!=text.npos;at=text.find('$',at+1)) // 36, the length prefix of an id
        if (at+1+ticket.size()<=text.size() && CRYPTO_memcmp(text.data()+at+1,ticket.data(),ticket.size())==0) ++matches;
    return matches==1;
}
} // namespace everward
#endif
