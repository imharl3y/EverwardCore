#include "game/Crafting.hpp"
#include "game/Inventory.hpp"

#ifdef EVERWARD_WINSQLITE
#include <winsqlite/winsqlite3.h>
#else
#include <sqlite3.h>
#endif

#include <algorithm>
#include <charconv>
#include <cmath>
#include <fstream>
#include <limits>
#include <stdexcept>
#include <string_view>

namespace everward {
namespace {
using Key = std::uint32_t;
using Size = std::int64_t;
using Tags = std::set<std::string>;
constexpr int slots = 501;

void check(bool ok, char const* message = "Invalid crafting data") {
    if (!ok) throw std::invalid_argument(message);
}

auto const& get(auto const& entries, auto const& key) {
    auto it = entries.find(key);
    check(it != entries.end(),"Unknown crafting rule or station");
    return it->second;
}

Key keyOf(std::string const& s) {
    Key n{};
    auto end = s.data()+s.size();
    auto [last,err] = std::from_chars(s.data(),end,n);
    check(err == std::errc{} && last == end && std::to_string(n) == s);
    return n;
}

// Materialize each nested local document in one SQLite traversal. The tree
// exists only while converting a catalog or validating a saved history.
struct Node {
    std::string type, text;
    Size integer{};
    double real{};
    std::map<std::string,Node> fields;
    std::vector<Node> elements;

    auto const& object() const { check(type == "object"); return fields; }
    auto const& list() const { check(type == "array"); return elements; }
    Node const& operator[](std::string const& key) const { return get(object(),key); }
    bool missing() const { return type == "null"; }
    std::string const& str() const { check(type == "text" && !text.empty()); return text; }
    bool flag() const { check(type == "true" || type == "false"); return type == "true"; }
    int n(int low = 0, int high = 1000000000) const {
        check(type == "integer" && integer >= low && integer <= high);
        return static_cast<int>(integer);
    }
    double number() const {
        check((type == "integer" || type == "real") && std::isfinite(real) && std::abs(real) <= 1e9);
        return real;
    }
    Tags tags() const {
        Tags out;
        for (auto& e : list()) out.insert(e.str());
        return out;
    }
    std::vector<double> values() const {
        std::vector<double> out;
        for (auto& e : list()) out.push_back(e.number());
        return out;
    }
};

Node parse(std::string const& bytes) {
    check(!bytes.empty() && bytes.size() <= 32*1024*1024 && bytes.find('\0') == bytes.npos);
    sqlite3* db{};
    int rc = sqlite3_open(":memory:",&db);
    std::unique_ptr<sqlite3,decltype(&sqlite3_close)> connection(db,sqlite3_close);
    check(rc == SQLITE_OK,"Cannot open crafting parser");
    sqlite3_stmt* s{};
    check(sqlite3_prepare_v2(db,"SELECT id,parent,key,type,atom FROM json_tree(?1) WHERE json_valid(?1)",
                             -1,&s,nullptr) == SQLITE_OK,"Crafting requires SQLite JSON support");
    std::unique_ptr<sqlite3_stmt,decltype(&sqlite3_finalize)> statement(s,sqlite3_finalize);
    check(sqlite3_bind_text(s,1,bytes.data(),static_cast<int>(bytes.size()),SQLITE_STATIC) == SQLITE_OK);
    auto text = [&](int col) {
        auto c = reinterpret_cast<char const*>(sqlite3_column_text(s,col));
        check(c && std::char_traits<char>::length(c) == static_cast<std::size_t>(sqlite3_column_bytes(s,col)));
        return std::string(c);
    };
    Node root;
    std::vector<std::pair<Size,Node*>> path;
    while ((rc = sqlite3_step(s)) == SQLITE_ROW) {
        Node* node = &root;
        if (sqlite3_column_type(s,1) != SQLITE_NULL) {
            auto parent = sqlite3_column_int64(s,1);
            while (!path.empty() && path.back().first != parent) path.pop_back();
            check(!path.empty() && path.size() < 32);
            auto& base = *path.back().second;
            if (base.type == "array") node = &base.elements.emplace_back();
            else {
                auto [it,added] = base.fields.try_emplace(text(2));
                check(added,"Duplicate key in crafting document");
                node = &it->second;
            }
        }
        node->type = text(3);
        if (node->type == "object" || node->type == "array")
            path.emplace_back(sqlite3_column_int64(s,0),node);
        else if (node->type == "text") node->text = text(4);
        else if (node->type == "integer" || node->type == "real") {
            if (node->type == "integer") check(sqlite3_column_type(s,4) == SQLITE_INTEGER);
            node->integer = sqlite3_column_int64(s,4);
            node->real = sqlite3_column_double(s,4);
        }
    }
    check(rc == SQLITE_DONE && root.type == "object");
    return root;
}

Node load(std::filesystem::path const& file) {
    auto size = std::filesystem::file_size(file);
    check(size && size <= 32*1024*1024);
    std::string data(static_cast<std::size_t>(size),'\0');
    std::ifstream input(file,std::ios::binary);
    check(bool(input.read(data.data(),static_cast<std::streamsize>(size))),"Cannot read crafting catalog");
    return parse(data);
}

struct Material {
    std::string name;
    int stack{}, tier{}, scoreBonus{}, durability{}, cap{};
    double primary{}, secondary{}, extra{};
    std::array<int,5> perks{};
    std::array<std::string,5> buckets;
    Tags classes;
};

struct Trait { Tags required, excluded, labels; };
struct Bucket { double chance{}; std::vector<int> members; };
struct Skill {
    std::vector<double> rolls;
    std::map<int,std::vector<double>> scores;
};

struct Formula {
    Recipe info;
    std::vector<std::pair<std::string,int>> stations;
    int baseScore{}, score{-1}, seconds{}, limit{}, unlock{}, reward{};
    Key event{};
    bool first{}, noBonus{}, procedural{};
    double chance{};
    std::vector<double> up, down;

    bool accepts(Station const& station) const {
        return std::ranges::any_of(stations,[&](auto& entry) {
            return station.type == entry.first && station.tier >= entry.second;
        });
    }
};

double distance(Vec3 a, Vec3 b) { return std::hypot(a.x-b.x,a.y-b.y,a.z-b.z); }

bool overlaps(Tags const& a, Tags const& b) {
    return std::ranges::any_of(a,[&](auto& s){ return b.contains(s); });
}

void consume(std::map<int,Item>& bag, int definition, Size& needed) {
    for (auto it = bag.begin(); it != bag.end() && needed;) {
        auto& item = it->second;
        if (item.definition == definition) {
            auto amount = static_cast<int>(std::min<Size>(needed,item.count));
            item.count -= amount;
            needed -= amount;
            if (!item.count) {
                it = bag.erase(it);
                continue;
            }
        }
        ++it;
    }
}
} // namespace

struct Crafting::Book {
    std::map<std::string,Station> stations;
    std::map<std::string,Vec3> centers;
    std::map<Key,Formula> formulas;
    std::map<Key,Skill> skills;
    std::map<int,Material> items;
    std::map<Key,int> ingredients;
    std::map<int,Key> ids;
    std::map<Key,std::set<int>> usable;
    std::map<std::string,Bucket> rolls;
    std::map<int,Trait> traits;

    explicit Book(std::filesystem::path const& directory) {
        readStations(load(directory/"stations.json"));
        auto buildings=directory/"station-buildings.json";
        if (std::filesystem::exists(buildings)) readBuildings(load(buildings));
        auto markers=directory/"station-markers.json";
        if (std::filesystem::exists(markers)) readStations(load(markers),true);
        readRules(load(directory/"crafting.json"));
    }

    static std::array<std::uint8_t,16> guid(Node const& asset) {
        auto const& fields=asset.list();
        check(fields.size()==2 && fields[0].str().size()==32);
        std::array<std::uint8_t,16> out;
        auto data=fields[0].str().data();
        for (auto& byte:out) {
            auto [end,ec]=std::from_chars(data,data+2,byte,16);
            check(ec==std::errc{} && end==data+2);
            data+=2;
        }
        return out;
    }

    void readBuildings(Node const& doc) {
        check(doc["format"].n()==1);
        for (auto const& row:doc["buildings"].list()) {
            auto it=stations.find(row["id"].str());
            check(it!=stations.end(),"Unknown station building");
            auto& station=it->second;
            check(!station.building && !station.bounds.empty() &&
                  guid(row["station"])==station.asset && static_cast<Key>(row["station"].list()[1].n())==station.subId &&
                  std::abs(row["yaw"].number()-station.yaw)<1e-5,"Station building index is stale");
            auto asset=guid(row["asset"]);
            Vec3 p{row["x"].number(),row["y"].number(),row["z"].number()};
            check(asset!=station.asset && asset!=decltype(asset){} &&
                  std::abs(p.z-station.position.z)<1e-5 &&
                  row["path"].str().starts_with("slices/structures/crafting/"),"Invalid station building");
            station.building=Station::Building{asset,static_cast<Key>(row["asset"].list()[1].n()),p};
        }
        for (auto const& [id,s]:stations)
            check(s.bounds.empty() || s.building.has_value(),"Missing station building");
    }

    void readStations(Node const& doc,bool local=false) {
        check(doc["format"].n() == 1);
        if (!local && doc.fields.contains("settlements")) {
            for (auto const& town:doc["settlements"].list()) {
                if (!town.fields.contains("x") || !town.fields.contains("y")) continue;
                centers.emplace(town["key"].str(),Vec3{town["x"].number(),town["y"].number(),0});
            }
        }
        for (auto& row : doc["stations"].list()) {
            Station s{row["id"].str(),row["type"].str(),row["settlement"].str(),row["tier"].n(),
                      {row["x"].number(),row["y"].number(),row["z"].number()}};
            check(s.settlement.size() == 32 && s.settlement.find_first_not_of("0123456789abcdef") == s.settlement.npos);
            if (local) {
                check(s.id.starts_with("local/") && s.tier>0 && !row.fields.contains("fragments"));
                s.clientPlaced=true;
                s.label=row["label"].str();
                check(s.label.size()<=512 && row["tag"].type=="text");
                s.tag=row["tag"].text;
                // Later full catalogs take precedence over old marker supplements.
                if (std::ranges::any_of(stations,[&](auto const& pair) {
                    auto const& other=pair.second;
                    return other.settlement==s.settlement && other.type==s.type &&
                        distance(s.position,other.position)<3;
                })) continue;
            } else if (row.fields.contains("fragments")) {
                s.label=row["label"].str();
                s.tag=row["tag"].str();
                s.yaw=row["yaw"].number();
                check(s.label.size()<=512);
                s.asset=guid(row["asset"]);
                s.subId=row["asset"].list()[1].n();
                std::set<int> used;
                std::size_t index{};
                for(auto field:{"gde","structure","position","placement"}) {
                    auto slot=row["fragments"][field].n(0,65535);
                    check(used.insert(slot).second);
                    s.fragments[index++]=static_cast<std::uint16_t>(slot);
                }
                for(auto const& bound:row["bounds"].list()) {
                    auto slot=bound.n(0,65535);
                    check(used.insert(slot).second);
                    s.bounds.push_back(static_cast<std::uint16_t>(slot));
                }
                check(!s.bounds.empty() && s.bounds.size()<=32);
            }
            check(stations.emplace(s.id,s).second,"Duplicate crafting station");
        }
        check(!stations.empty());
    }

    void readRules(Node const& doc) {
        auto format = doc["format"].n(1,2);
        for (auto& [name,row] : doc["skills"].object()) {
            auto id = tradeKey(name);
            check(id && !skills.contains(id));
            auto& skill = skills[id];
            skill.rolls = row["roll"].values();
            check(row["thresholds"].list().size()+1 == skill.rolls.size());
            for (auto& [k,column] : row["gear"].object()) {
                check(keyOf(k) <= 100 && column.list().size() == skill.rolls.size());
                skill.scores[static_cast<int>(keyOf(k))] = column.values();
            }
        }
        for (auto& [k,entry] : doc["buckets"]["perks"].object()) {
            auto& fields = entry.list();
            check(fields.size() == 3 && keyOf(k) > 0 && keyOf(k) <= 1000000000);
            traits.emplace(static_cast<int>(keyOf(k)),Trait{fields[0].tags(),fields[1].tags(),fields[2].tags()});
        }
        for (auto& [k,row] : doc["buckets"]["rolls"].object()) {
            auto& fields = row.list();
            check(fields.size() == 2);
            auto& roll = rolls[k];
            roll.chance = fields[0].number();
            check(roll.chance >= 0 && roll.chance <= 1);
            for (auto& entry : fields[1].list()) {
                check(traits.contains(entry.n()));
                roll.members.push_back(entry.n());
            }
        }
        for (auto& [k,row] : doc["items"].object()) {
            check(keyOf(k) > 0 && keyOf(k) < (1u<<20));
            auto& item = items[static_cast<int>(keyOf(k))];
            item.name = row["name"].str();
            if (row.fields.contains("crc")) {
                auto const& field=row["crc"];
                check(field.type=="integer" && std::in_range<Key>(field.integer));
                auto [it,unique]=ingredients.try_emplace(static_cast<Key>(field.integer),static_cast<int>(keyOf(k)));
                if (!unique) it->second=0; // ambiguous choices cannot be charged
                ids.emplace(static_cast<int>(keyOf(k)),static_cast<Key>(field.integer));
            }
            item.stack = row["stack"].n(1,10000);
            item.tier = row["tier"].n(0,100);
            item.scoreBonus = row["score_bonus"].n();
            item.primary = row["primary"].number();
            item.secondary = row["secondary"].number();
            item.extra = row["extra"].number();
            if (!row.fields.contains("durability")) continue;
            item.durability = row["durability"].n(0,8000);
            item.cap = row["cap"].n(1);
            item.classes = row["class"].tags();
            auto& perks = row["perks"].list();
            auto& buckets = row["buckets"].list();
            check(perks.size() == 5 && buckets.size() == 5 && item.stack == 1);
            for (std::size_t i = 0; i < 5; ++i) {
                item.perks[i] = perks[i].n();
                check(!item.perks[i] || traits.contains(item.perks[i]));
                if (!buckets[i].missing()) {
                    item.buckets[i] = buckets[i].str();
                    check(rolls.contains(item.buckets[i]));
                }
            }
        }
        for (auto& [raw,row] : doc["recipes"].object()) {
            auto& f = formulas[keyOf(raw)];
            auto& r = f.info;
            r.name = row["id"].str();
            r.output = row["out"].n(1);
            auto& out = get(items,r.output);
            r.quantity = row["qty"].n(1,1000);
            r.fee = row["fee"].n(0,1000000);
            r.level = row["level"].n();
            r.refining = row["refining"].flag();
            r.gear = row["gear"].flag();
            check(!r.gear || out.cap);
            if (!row["skill"].missing()) {
                r.skill = tradeKey(row["skill"].str());
                check(static_cast<std::size_t>(r.level) < get(skills,r.skill).rolls.size());
            } else check(!r.level);
            if (!row["event"].missing()) {
                auto& evt = row["event"].list();
                check(evt.size() == 2);
                f.event = tradeKey(evt[0].str());
                check(skills.contains(f.event));
                f.reward = evt[1].n(0,1000000);
            }
            f.first = !row["first"].missing();
            if (f.first) r.achievement = row["first"].n();
            if (row.fields.contains("camp_unlock")) {
                check(format == 2 && !f.first && !f.event && !r.gear && r.quantity == 1 && out.name == r.name);
                f.unlock = row["camp_unlock"].n(1);
                r.achievement = f.unlock;
            }
            if (!row["cooldown"].missing()) {
                auto& times = row["cooldown"].list();
                check(times.size() == 2);
                f.seconds = times[0].n(1);
                f.limit = times[1].n(1);
            }
            f.noBonus = row["no_bonus"].flag();
            f.procedural = row["procedural"].flag();
            f.baseScore = row["base_score"].n();
            if (!row["score"].missing()) f.score = row["score"].n();
            f.chance = row["chance"].number();
            f.up = row["up"].values();
            f.down = row["down"].values();
            for (auto& e : row["stations"].list()) {
                auto& pair = e.list();
                check(pair.size() == 2);
                f.stations.emplace_back(pair[0].str(),pair[1].n());
            }
            check(!f.stations.empty());
            for (auto& e : row["in"].list()) {
                auto& triple = e.list();
                check(triple.size() == 3);
                auto& ingredient = r.ingredients.emplace_back();
                ingredient.count = triple[2].n(1,1000000);
                auto add = [&](int choice) {
                    check(items.contains(choice));
                    ingredient.choices.push_back(choice);
                };
                if (triple[0].str() == "item") add(triple[1].n());
                else {
                    check(triple[0].str() == "category");
                    ingredient.category = triple[1].str();
                    for (auto& pick : doc["categories"][ingredient.category].list()) add(pick.n());
                }
                check(!ingredient.choices.empty());
            }
            check(!r.ingredients.empty() && r.ingredients.size() <= 16);
            for (auto const& site:f.stations) {
                auto& inputs=usable[tradeKey(site.first)];
                for (auto const& ingredient:r.ingredients)
                    inputs.insert(ingredient.choices.begin(),ingredient.choices.end());
            }
        }
        check(!formulas.empty());
    }

    double bonus(Formula const& f, std::vector<int> const& picked, std::size_t rank) const {
        auto& lead = items.at(picked.front());
        auto chance = f.chance + lead.extra;
        auto roll = lead.primary;
        for (std::size_t i = 1; i < picked.size(); ++i) {
            auto& item = items.at(picked[i]);
            roll += item.secondary;
            if (f.info.ingredients[i].category.empty()) continue;
            int gap = item.tier - lead.tier;
            auto& steps = gap > 0 ? f.up : f.down;
            if (gap && !steps.empty())
                chance += steps[std::min(static_cast<std::size_t>(std::abs(gap)),steps.size())-1];
            chance += item.extra;
        }
        if (f.info.skill && !f.noBonus) roll += skills.at(f.info.skill).rolls.at(rank);
        return std::max(0.,chance + roll/10000.);
    }

    int score(Formula const& f, Material const& item, std::vector<int> const& picked, std::size_t rank) const {
        if (f.score >= 0) return std::min(item.cap,f.score);
        double result = f.baseScore;
        if (f.procedural && !f.noBonus)
            for (std::size_t i = 0; i < picked.size(); ++i)
                if (!f.info.ingredients[i].category.empty()) result += items.at(picked[i]).scoreBonus;
        if (f.info.skill && !f.info.refining && !f.noBonus) {
            auto& table = skills.at(f.info.skill).scores;
            auto it = table.find(std::max(1,item.tier));
            if (it != table.end()) result += it->second.at(rank);
        }
        return static_cast<int>(std::clamp(result,0.,double(item.cap)));
    }

    std::array<int,5> perks(Material const& item, std::mt19937& rng) const {
        auto selected = item.perks;
        std::set<int> taken;
        Tags labels;
        for (std::size_t i = 0; i < selected.size(); ++i) {
            auto& perk = selected[i];
            if (!perk && !item.buckets[i].empty()) {
                auto& bucket = rolls.at(item.buckets[i]);
                if (!std::bernoulli_distribution(bucket.chance)(rng)) continue;
                std::vector<int> eligible;
                for (int id : bucket.members) {
                    auto& t = traits.at(id);
                    if (!taken.contains(id) && !overlaps(labels,t.labels) &&
                        (t.required.empty() || overlaps(item.classes,t.required)) &&
                        !overlaps(item.classes,t.excluded)) eligible.push_back(id);
                }
                if (!eligible.empty())
                    perk = eligible[std::uniform_int_distribution<std::size_t>(0,eligible.size()-1)(rng)];
            }
            if (!perk) continue;
            taken.insert(perk);
            auto& additional = traits.at(perk).labels;
            labels.insert(additional.begin(),additional.end());
        }
        return selected;
    }
};

Crafting::Crafting(std::filesystem::path const& dir) : book_(std::make_shared<Book>(dir)) {}

std::string Crafting::campStands(std::uint64_t id,int tier,Vec3 at) {
    check(tier>=1 && tier<=5,"Invalid camp tier");
    auto name=campName(id);
    camps_.insert_or_assign(name,Station{name,"camp","",tier,at});
    return name;
}

Station const* Crafting::camp(std::uint64_t id) const {
    auto it=camps_.find(campName(id));
    return it==camps_.end() ? nullptr : &it->second;
}

Station const& Crafting::place(std::string const& station) const {
    auto it=camps_.find(station);
    return it==camps_.end() ? get(book_->stations,station) : it->second;
}

std::vector<Station> Crafting::nearby(Vec3 origin, double radius) const {
    check(std::isfinite(radius) && radius > 0 && std::isfinite(distance(origin,{})), "Invalid station query");
    std::vector<Station> found;
    for (auto& [id,station] : book_->stations)
        if (distance(origin,station.position) <= radius) found.push_back(station);
    std::stable_sort(found.begin(),found.end(),[&](auto& a,auto& b){
        return distance(origin,a.position) < distance(origin,b.position);
    });
    return found;
}

// Subscribe to a town as a group. A player at one end of Dunwood can
// already see its far benches, over 140 m from the town marker. Keep
// entry/exit hysteresis at the group boundary, including on elevated decks.
std::vector<Station> Crafting::stationView(Vec3 origin,std::set<std::string> const& active) const {
    std::set<std::string> visible;
    auto consider=[&](auto const& key,Vec3 point) {
        if (std::hypot(origin.x-point.x,origin.y-point.y)<=(active.contains(key)?120.:100.))
            visible.insert(key);
    };
    for (auto& [key,point]:book_->centers) consider(key,point);
    for (auto& [id,s]:book_->stations)
        if (s.clientPlaced || !s.bounds.empty()) consider(s.settlement,s.position);
    std::vector<Station> result;
    for (auto& [id,s]:book_->stations)
        if (visible.contains(s.settlement) && (s.clientPlaced || !s.bounds.empty())) result.push_back(s);
    std::stable_sort(result.begin(),result.end(),[&](auto const& a,auto const& b){
        return distance(origin,a.position)<distance(origin,b.position);
    });
    return result;
}

Station const* Crafting::placedStation(Vec3 origin,std::string_view label) const {
    if (label.empty()) return nullptr;
    Station const* match=nullptr;
    for (auto& [id,s]:book_->stations) {
        if (!s.clientPlaced || s.label!=label || !inReach(origin,id)) continue;
        if (match) return nullptr;
        match=&s;
    }
    return match;
}

std::vector<Key> Crafting::recipes(std::string const& station) const {
    auto& site = place(station);
    std::vector<Key> ids;
    for (auto& [key,f] : book_->formulas) if (f.accepts(site)) ids.push_back(key);
    return ids;
}

Recipe const& Crafting::recipe(Key id) const { return get(book_->formulas,id).info; }

bool Crafting::inReach(Vec3 origin, std::string const& station) const {
    // Its owner may pack a camp up while somebody else works at it.
    if (station.starts_with("camp/") && !camps_.contains(station)) return false;
    return distance(origin,place(station).position) <= 10;
}
std::string const& Crafting::itemName(int definition) const { return get(book_->items,definition).name; }

Crafting::Stock Crafting::stock(Character const& c,std::string const& town,Key stationType) const {
    Stock result;
    auto shed=c.storage.find(town);
    if (shed==c.storage.end()) return result;
    auto filter=book_->usable.find(stationType);
    std::map<Key,std::size_t> positions;
    for (auto const& [slot,item]:shed->second) {
        if (filter!=book_->usable.end() && !filter->second.contains(item.definition)) continue;
        auto id=book_->ids.find(item.definition);
        if (id==book_->ids.end() || !book_->ingredients.at(id->second)) continue;
        auto [index,first]=positions.try_emplace(id->second,result.size());
        if (first) result.emplace_back(id->second,0);
        auto& count=result[index->second].second;
        check(item.count>0 && static_cast<Key>(item.count)<=UINT32_MAX-count);
        count+=static_cast<Key>(item.count);
    }
    return result;
}

CraftOrder Crafting::decodeOrder(std::span<std::uint8_t const> args) const {
    auto read=[&](unsigned n) {
        check(args.size()>=n,"Short crafting order");
        Key value{};
        for (auto b:args.first(n)) value=(value<<8)|b;
        args=args.subspan(n);
        return value;
    };
    CraftOrder order;
    order.recipe=read(4);
    auto const& formula=recipe(order.recipe);
    auto quantity=read(4);
    check(quantity && quantity<=10000);
    order.quantity=static_cast<int>(quantity);
    read(4); read(2); // the book sets cost and score
    // Both lengths have a single-byte canonical VLQ. The model cannot
    // honour custom perk selection, so never charge for an altered order.
    check(read(1)==0,"Unsupported crafting perk choice");
    read(1);
    auto count=read(1);
    check(count<=7 && args.size()==count*9);
    order.choices.resize(formula.ingredients.size());
    for (Key i=0;i<count;++i) {
        read(1); read(4);
        auto crc=read(4);
        if (!crc) continue;
        check(i<order.choices.size());
        auto choice=get(book_->ingredients,crc);
        check(choice && std::ranges::find(formula.ingredients[i].choices,choice)!=formula.ingredients[i].choices.end(),
              "Unknown or incorrect material");
        order.choices[i]=choice;
    }
    return order;
}

void Crafting::read(Character& c, std::string const& json) const {
    if (json.empty()) return;
    auto doc = parse(json);
    check(doc.fields.size() == 2);
    std::set<Key> first;
    std::map<Key,std::pair<int,Size>> cooldowns;
    for (auto& n : doc["first"].list()) {
        check(n.type == "integer" && std::in_range<Key>(n.integer));
        auto key = static_cast<Key>(n.integer);
        auto& f = get(book_->formulas,key);
        check((f.first || f.unlock) && first.insert(key).second);
    }
    for (auto& [raw,node] : doc["cooldowns"].object()) {
        auto key = keyOf(raw);
        auto& f = get(book_->formulas,key);
        auto& pair = node.list();
        check(f.seconds && pair.size() == 2 && pair[1].type == "integer" && pair[1].integer >= 0);
        cooldowns[key] = {pair[0].n(1,f.limit),pair[1].integer};
    }
    c.firstCrafts = std::move(first);
    c.craftCooldowns = std::move(cooldowns);
}

CraftResult Crafting::plan(Character& c, Vec3 origin, std::string const& station,
                            Key id, int quantity, std::vector<int> const& choices,
                            Size epochSeconds, std::mt19937* rng) const {
    auto& f = get(book_->formulas,id);
    auto& r = f.info;
    auto& site = place(station);
    check(f.accepts(site),"Incorrect station type or tier");
    check(inReach(origin,station),"Station out of reach");
    check(quantity >= 1 && quantity <= 10000 && epochSeconds >= 0,"Invalid quantity or clock");
    check(choices.empty() || choices.size() == r.ingredients.size(),"Choose one item per ingredient");
    int level = c.trades.contains(r.skill) ? c.trades.at(r.skill).rank : 0;
    check(level >= r.level,"Insufficient skill");
    auto rank = static_cast<std::size_t>(level);
    if (r.skill) check(rank < book_->skills.at(r.skill).rolls.size(),"Invalid crafting rank");
    auto fee = std::max<Size>(1,Size{r.fee}*quantity);
    check(c.currency >= fee,"Insufficient copper");
    bool first = (f.first || f.unlock) && !c.firstCrafts.contains(id);
    if (f.unlock) check(quantity == 1 && first,"Invalid camp unlock");
    validateInventory(c.inventory);
    Character next = c;
    if (f.seconds) {
        auto& window = next.craftCooldowns[id];
        auto& [used,start] = window;
        check(start >= 0 && start <= epochSeconds && used >= 0,"Invalid cooldown window");
        if (!used || epochSeconds-start >= f.seconds) window = {0,epochSeconds};
        check(used <= f.limit-quantity,"Recipe on cooldown");
        used += quantity;
    }
    Size units = 0;
    std::vector<int> picked;
    std::map<int,Size> needs;
    for (std::size_t i = 0; i < r.ingredients.size(); ++i) {
        auto& ingredient = r.ingredients[i];
        int pick = choices.empty() ? 0 : choices[i];
        if (!pick && ingredient.category.empty()) pick = ingredient.choices.front();
        check(std::ranges::find(ingredient.choices,pick) != ingredient.choices.end(),"Invalid ingredient choice");
        picked.push_back(pick);
        Size count = Size{ingredient.count} * quantity;
        needs[pick] += count;
        units += count;
    }
    auto& bag = next.inventory.bag;
    auto shed = next.storage.find(site.settlement);
    for (auto& [definition,needed] : needs) {
        consume(bag,definition,needed);
        if (needed && shed != next.storage.end()) consume(shed->second,definition,needed);
        check(!needed,"Insufficient materials");
    }
    if (shed != next.storage.end() && shed->second.empty()) next.storage.erase(shed);
    auto& item = book_->items.at(r.output);
    int made = 0;
    if (!f.unlock) {
        auto stackable = [&](Item const& stack) {
            return stack.definition == r.output && !stack.flags && !stack.durability && !stack.score &&
                   !stack.x32 && stack.perks == std::array<int,5>{} && stack.count < item.stack;
        };
        int room = (slots-static_cast<int>(bag.size())) * item.stack;
        if (!r.gear)
            for (auto& [slot,stack] : bag) if (stackable(stack)) room += item.stack - stack.count;
        made = quantity * r.quantity;
        check(made <= room,"Inventory full");
        if (!rng) return {};
        if (!r.gear && made < room) {
            auto chance = std::min(book_->bonus(f,picked,rank),double(room));
            auto whole = static_cast<int>(chance);
            Size bonus = Size{whole}*quantity;
            std::bernoulli_distribution roll(chance-whole);
            if (chance > whole) for (int i = 0; i < quantity; ++i) bonus += roll(*rng);
            made = static_cast<int>(std::min<Size>(room,made+bonus*r.quantity));
        }
        int remaining = made;
        if (!r.gear) {
            for (auto& [slot,stack] : bag) {
                if (!remaining) break;
                if (!stackable(stack)) continue;
                int add = std::min(remaining,item.stack-stack.count);
                remaining -= add;
                stack.count += add;
            }
        }
        auto score = r.gear ? book_->score(f,item,picked,rank) : 0;
        for (int i = 0; remaining && i < slots; ++i) {
            if (bag.contains(i)) continue;
            Item output{newUuid(),r.output,std::min(remaining,item.stack)};
            if (r.gear) {
                output.durability = item.durability;
                output.score = score;
                output.perks = book_->perks(item,*rng);
            }
            remaining -= output.count;
            bag.emplace(i,std::move(output));
        }
        check(!remaining,"Inventory full");
    }
    if (!rng) return {}; // camp unlocks produce no item
    if (first) next.firstCrafts.insert(id);
    next.currency -= fee;
    validateInventory(next.inventory);
    c = std::move(next);
    // Event data supplies the rewarded skill and base points per ingredient
    // unit. First completion is saved independently of any XP multiplier.
    return {f.unlock ? 0 : r.output,made,fee,f.event,units*f.reward,first,f.unlock};
}

} // namespace everward
