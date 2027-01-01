#pragma once

#include "game/Inventory.hpp"
#include "game/NativePerks.hpp"
#ifdef EVERWARD_WINSQLITE
#include <winsqlite/winsqlite3.h>
#else
#include <sqlite3.h>
#endif

#include <algorithm>
#include <bit>
#include <cmath>
#include <charconv>
#include <memory>
#include <random>
#include <set>
#include <string_view>
#include <vector>

namespace everward {
// Native item definitions, shared by operator grants and earned gear.
// Source rows share the numbering and transaction used for .lookup item.
class NativeGear {
public:
    struct Definition {
        std::string type,source,set;
        int tier{},stack{},durability{},minimum{},maximum{},fixed{};
        bool bound{},perks{},azothStaff{};
        std::string_view excluded() const {
            if (type.empty()) return "placeholder";
            if ((source=="ai" && !azothStaff) || source=="isleofnight") return "npc";
            if (type=="currency") return "currency";
            if (!stack) return "no-inventory-stack";
            if (stack<0) return "invalid-stack";
            return {};
        }
    };
private:
    std::map<int,Definition> definitions_;
    std::map<std::string,std::map<int,std::string>> sets_;
    std::map<int,std::pair<int,int>> stacks_;
    using Tags=std::set<std::string>;
    struct Trait {
        int index{};
        Tags required,excluded,labels;
    };
    struct Bucket {
        double chance{};
        std::vector<std::string> entries;
        std::vector<double> weights;
    };
    struct Gear {
        int score{};
        Tags classes;
        std::array<std::string,5> fixed,roll;
    };
    std::map<std::string,Trait> traits_;
    std::map<std::string,Bucket> buckets_;
    std::map<int,Gear> gear_;

    static std::string field(sqlite3_stmt* row,int i) {
        auto text=sqlite3_column_text(row,i);
        if (!text) return {};
        std::string result(reinterpret_cast<char const*>(text));
        for (char& ch:result) if (ch>='A' && ch<='Z') ch=static_cast<char>(ch+'a'-'A');
        return result;
    }
    static Tags tags(std::string_view value) {
        Tags out;
        while (!value.empty()) {
            auto n=value.find_first_of("+,");
            auto t=value.substr(0,n);
            auto first=t.find_first_not_of(" \t");
            if (first!=t.npos) out.emplace(t.substr(first,t.find_last_not_of(" \t")-first+1));
            if (n==value.npos) break;
            value.remove_prefix(n+1);
        }
        return out;
    }
    static bool overlap(Tags const& a,Tags const& b) {
        return std::ranges::any_of(a,[&](auto const& key){return b.contains(key);});
    }
    // Same client table order as craft_import. Fold the high and low halves
    // of the 32 x 64 bit product without relying on a compiler-wide integer.
    static std::uint64_t spot(std::string_view name) {
        std::uint64_t key=tradeKey(name);
        auto lo=key*0x630458e9ULL;
        auto hi=key*0xde5fb9d2ULL+(lo>>32);
        return ((hi<<32)|(lo&0xffffffffULL))+(hi>>32);
    }
    // Filter before drawing so an incompatible or already used trait cannot
    // consume a guaranteed roll. Nested buckets retain their own weights.
    Trait const* choose(Bucket const& bucket,Tags const& classes,Tags const& used,
                        Item const& item,std::set<int> const& rejected,std::mt19937& rng,int depth=0) const {
        if (depth>8) return nullptr;
        std::vector<Trait const*> candidates;
        std::vector<double> weights;
        for (std::size_t i=0;i<bucket.entries.size();++i) {
            auto const& member=bucket.entries[i];
            if (bucket.weights[i]<=0) continue;
            Trait const* pick=nullptr;
            if (member.starts_with("[pbid]")) {
                auto nested=buckets_.find(member.substr(6));
                if (nested!=buckets_.end()) pick=choose(nested->second,classes,used,item,rejected,rng,depth+1);
            } else if (auto it=traits_.find(member); it!=traits_.end()) {
                auto const& t=it->second;
                if (!rejected.contains(t.index) &&
                    (t.required.empty() || overlap(t.required,classes)) && !overlap(t.excluded,classes)
                    && !overlap(t.labels,used) && std::ranges::find(item.perks,t.index)==item.perks.end())
                    pick=&t;
            }
            if (pick) {
                candidates.push_back(pick);
                weights.push_back(bucket.weights[i]);
            }
        }
        if (candidates.empty()) return nullptr;
        return candidates[std::discrete_distribution<std::size_t>(weights.begin(),weights.end())(rng)];
    }
    bool populate(Item& item,Gear const& gear,std::mt19937& rng,std::string* reason) const {
        if (!item.score) item.score=gear.score;
        Tags used;
        // Reserve all fixed slots first, including sockets after a random slot.
        for (std::size_t i=0;i<5;++i) {
            if (gear.fixed[i].empty()) continue;
            auto it=traits_.find(gear.fixed[i]);
            if (it==traits_.end()) {
                if (reason) *reason="Unknown fixed perk for slot "+std::to_string(i+1)+" in "+gear.fixed[i];
                return false;
            }
            item.perks[i]=it->second.index;
            used.insert(it->second.labels.begin(),it->second.labels.end());
        }
        std::array<Bucket const*,5> selected{};
        for (std::size_t i=0;i<5;++i) {
            auto const& name=gear.roll[i];
            if (item.perks[i] || name.empty()) continue;
            // Track gear's optional last slot has two eligible score bands.
            if (i==4 && name=="perkbucket_trackbucket5_chance" &&
                !((item.score>=600 && item.score<=625) || (item.score>=675 && item.score<=1000))) continue;
            auto it=buckets_.find(name);
            if (it==buckets_.end()) {
                if (reason) *reason="Unknown perk pool for slot "+std::to_string(i+1)+" in "+name;
                return false;
            }
            auto const& bucket=it->second;
            if (!std::bernoulli_distribution(bucket.chance)(rng)) continue;
            selected[i]=&bucket;
        }
        // A weighted draw can consume the only compatible trait for a
        // later guaranteed slot. Retry just that prefix without replacement.
        // Preserve the original chance rolls and all authored fixed sockets.
        std::size_t deepest{};
        int budget=128;
        auto fill=[&](auto&& self,std::size_t i,Tags const& taken) -> bool {
            while (i<selected.size() && !selected[i]) ++i;
            if (i==selected.size()) return true;
            deepest=std::max(deepest,i);
            std::set<int> rejected;
            while (budget>0) {
                --budget;
                auto chosen=choose(*selected[i],gear.classes,taken,item,rejected,rng);
                if (!chosen) break;
                item.perks[i]=chosen->index;
                auto next=taken;
                next.insert(chosen->labels.begin(),chosen->labels.end());
                if (self(self,i+1,next)) return true;
                item.perks[i]=0;
                rejected.insert(chosen->index);
            }
            return false;
        };
        if (fill(fill,0,used)) return true;
        if (reason) *reason=std::string(budget ? "No compatible perk for slot " : "Perk search limit at slot ")+
                           std::to_string(deepest+1)+" in "+gear.roll[deepest];
        return false;
    }

public:
    bool load(sqlite3* db) {
        auto rows=[&](std::string const& sql,auto visit) {
            sqlite3_stmt* raw{};
            if (sqlite3_prepare_v2(db,sql.c_str(),-1,&raw,nullptr)!=SQLITE_OK) return false;
            std::unique_ptr<sqlite3_stmt,decltype(&sqlite3_finalize)> stmt(raw,sqlite3_finalize);
            int rc;
            while ((rc=sqlite3_step(raw))==SQLITE_ROW) if (!visit(raw)) return false;
            return rc==SQLITE_DONE;
        };
        const std::string root="sharedassets/springboardentitites/datatables/";
        int index=0;
        NativePerks::Catalog catalog;
        for (auto sheet:{"javelindata_perks_gems","javelindata_perks_deprecated","javelindata_perks_infix",
                         "javelindata_perks_artifacts","javelindata_perks_2025",
                         "equipmentsetbonuses/javelindata_perks_equipmentsetbonusesinfix","javelindata_perks"}) {
            std::vector<std::pair<std::string,Trait>> list;
            if (!rows("SELECT PerkID,ItemClass,ExcludeItemClass,ExclusiveLabels FROM \""+root+sheet+
                      "\" WHERE PerkID<>'' ORDER BY rowid",[&](sqlite3_stmt* r) {
                list.emplace_back(field(r,0),Trait{0,tags(field(r,1)),tags(field(r,2)),tags(field(r,3))});
                return true;
            }) || list.empty()) return false;
            auto mask=std::bit_ceil(list.size())-1;
            std::stable_sort(list.begin(),list.end(),[&](auto const& a,auto const& b) {
                return (spot(a.first)&mask)>(spot(b.first)&mask);
            });
            for (auto& [name,trait]:list) {
                catalog.add(name);
                trait.index=++index;
                traits_.try_emplace(name,std::move(trait));
            }
        }
        if (!catalog.matches()) return false;
        if (!rows("SELECT EquipmentSetId,Perk1Threshold,Perk1,Perk2Threshold,Perk2,Perk3Threshold,Perk3 FROM \""+
                  root+"equipmentsetbonuses/javelindata_equipmentsets\"",[&](sqlite3_stmt* r) {
            auto& steps=sets_[field(r,0)];
            for (int i=1;i<=5;i+=2) {
                int n=sqlite3_column_int(r,i);
                auto perk=field(r,i+1);
                if (n>0 && !perk.empty()) steps.emplace(n,std::move(perk));
            }
            return true;
        })) return false;
        std::map<std::string,Bucket> raw;
        if (!rows("SELECT * FROM \""+root+"javelindata_perkbuckets\" ORDER BY rowid",[&](sqlite3_stmt* r) {
            Bucket bucket;
            std::string id;
            bucket.chance=1.;
            for (int i=0;i<sqlite3_column_count(r);++i) {
                if (sqlite3_column_type(r,i)==SQLITE_NULL) continue;
                std::string_view col=sqlite3_column_name(r,i);
                if (col=="PerkBucketID") id=field(r,i);
                else if (col=="PerkChance") bucket.chance=sqlite3_column_double(r,i);
                else if (col.starts_with("Perk") && col.size()>4 && col[4]>='0' && col[4]<='9')
                    bucket.entries.push_back(field(r,i));
            }
            if (!std::isfinite(bucket.chance) || bucket.chance<0 || bucket.chance>1) return false;
            if (!id.empty()) raw.try_emplace(id,std::move(bucket));
            return true;
        })) return false;
        for (auto& [id,bucket]:raw) {
            if (id.ends_with("_weights")) continue;
            auto weights=raw.find(id+"_weights");
            if (weights==raw.end() || weights->second.entries.size()!=bucket.entries.size()) return false;
            for (auto const& value:weights->second.entries) {
                double weight{};
                auto end=value.data()+value.size();
                auto result=std::from_chars(value.data(),end,weight);
                if (result.ec!=std::errc{} || result.ptr!=end || !std::isfinite(weight) || weight<0) return false;
                bucket.weights.push_back(weight);
            }
            buckets_.emplace(id,std::move(bucket));
        }
        return !buckets_.empty();
    }

    static constexpr char columns[]="ItemID,MaxStackSize,GearScoreOverride,MaxGearScore,MinGearScore,"
        "BindOnPickup,ItemClass,Perk1,Perk2,Perk3,Perk4,Perk5,PerkBucket1,PerkBucket2,PerkBucket3,PerkBucket4,PerkBucket5,"
        "ItemType,Tier,Durability";
    auto const& stackRules() const { return stacks_; }
    Definition const& definition(int id) const { return definitions_.at(id); }
    std::string listSets(std::string_view filter) const {
        std::string out;
        for (auto const& [key,steps]:sets_) {
            if (!key.starts_with("setbonus_") || !key.contains(filter) || steps.empty()) continue;
            if (!out.empty()) out+=" | ";
            out+=key.substr(9)+" ";
            for (auto const& step:steps) out+=std::to_string(step.first)+"/";
            out.pop_back();
        }
        return out.empty()?"No matching bonus sets":out;
    }
    std::string thresholds(Definition const& d) const {
        std::string text;
        if (auto it=sets_.find(d.set);it!=sets_.end()) {
            for (auto const& [count,perk]:it->second) {
                if (!text.empty()) text+='/';
                text+=std::to_string(count);
            }
        }
        return text;
    }
    std::string describe(int id,Inventory const& inv) const {
        if (!definitions_.contains(id)) return "No installed item metadata";
        auto const& d=definition(id);
        std::string out=d.type+" | tier "+std::to_string(d.tier)+" | stack "+std::to_string(d.stack);
        if (d.fixed) out+=" | GS "+std::to_string(d.fixed);
        else if (d.maximum || d.minimum) out+=" | GS "+std::to_string(d.minimum)+"-"+std::to_string(d.maximum);
        if (d.durability) out+=" | durability "+std::to_string(d.durability);
        if (d.bound) out+=" | binds on pickup";
        if (!d.set.empty()) {
            auto worn=std::ranges::count_if(inv.worn,[&](auto const& row) {
                auto it=definitions_.find(row.second.definition);
                return it!=definitions_.end() && it->second.set==d.set;
            });
            out+=" | "+d.set+" equipped "+std::to_string(worn)+" | thresholds "+thresholds(d);
        }
        if (!d.excluded().empty()) out+=" | "+std::string(d.excluded());
        // Inspect the configured pools independently of the gameplay RNG.
        if (auto spec=gear_.find(id);spec!=gear_.end()) {
            Item sample{};
            std::mt19937 probe(static_cast<unsigned>(id));
            std::string reason;
            for (int i=0;i<8;++i) {
                sample={};
                if (populate(sample,spec->second,probe,&reason)) continue;
                out+=" | "+reason;
                break;
            }
        }
        return out;
    }
    void add(int id,sqlite3_stmt* row,std::string_view sheet) {
        auto& d=definitions_[id];
        d.source=sheet.starts_with("mtx/") ? "mtx" : sheet.substr(sheet.rfind('_')+1);
        d.type=field(row,17);
        d.tier=sqlite3_column_int(row,18);
        d.durability=sqlite3_column_int(row,19);
        d.set=field(row,20);
        d.bound=sqlite3_column_int(row,5)!=0 && sqlite3_column_double(row,21)<1.;
        d.minimum=sqlite3_column_int(row,4);
        d.maximum=sqlite3_column_int(row,3);
        d.fixed=sqlite3_column_int(row,2);
        auto text=field(row,1);
        double limit{};
        auto end=text.data()+text.size();
        auto parsed=std::from_chars(text.data(),end,limit);
        d.stack=parsed.ec==std::errc{} && parsed.ptr==end && limit>=0 && limit<=10000 &&
                std::trunc(limit)==limit ? static_cast<int>(limit) : -1;
        auto classes=tags(field(row,6));
        // The five usable staves are filed with AI assets. They have an
        // explicit player equipment slot (38). Heartgems are single pieces
        // in slot 45 despite a zero stack field in the master item sheet.
        d.azothStaff=classes.contains("azothstaff") && classes.contains("equippabletool");
        if (!d.stack && classes.contains("heartgem") && (d.fixed || d.maximum)) d.stack=1;
        if (!d.excluded().empty()) return;
        stacks_.emplace(id,std::pair{d.stack,d.durability});
        if (d.stack>1) return;
        // This command has no source level. Honor overrides, then choose
        // the top of the definition's range for reproducible GM testing.
        int score=d.fixed ? d.fixed : (d.maximum ? d.maximum : d.minimum);
        for (int i=7;i<17;++i) if (!field(row,i).empty()) d.perks=true;
        if (!score && !d.perks) return;
        auto& g=gear_[id];
        g.score=score;
        g.classes=std::move(classes);
        for (int i=0;i<5;++i) {
            auto slot=static_cast<std::size_t>(i);
            g.fixed[slot]=field(row,7+i);
            g.roll[slot]=field(row,12+i);
        }
    }
    // Only for new quest and monster gear. Preserve an explicit drop score.
    // With no score the existing combat rules use the definition's minimum.
    bool reward(Item& item,std::mt19937& rng,std::string& reason) const {
        auto it=gear_.find(item.definition);
        if (it==gear_.end()) return true;
        auto const& d=definitions_.at(item.definition);
        if (d.type!="armor" && d.type!="weapon") return true;
        if (item.count!=1 || item.perks!=std::array<int,5>{}) return false;
        Item next=item;
        if (!next.score) next.score=d.fixed ? d.fixed : d.minimum;
        if (d.bound) next.flags|=1;
        if (!populate(next,it->second,rng,&reason)) return false;
        item=std::move(next);
        return true;
    }
    // Only sets with one unambiguous piece per armor slot qualify. Use the
    // catalog membership and equipment rules, never a guessed item name.
    std::string grantSet(EquipmentRules const& rules,Inventory& inventory,std::string name,
                         std::string const& weight,std::mt19937& rng) const {
        if (!name.starts_with("setbonus_")) name="setbonus_"+name;
        if (!sets_.contains(name) || (weight!="light" && weight!="medium" && weight!="heavy"))
            return "Use .lookup itemset then .additemset <set> <light|medium|heavy>. No items added.";
        std::array<int,5> pieces{};
        for (auto const& [id,d]:definitions_) {
            if (d.set!=name) continue;
            auto spec=gear_.find(id);
            if (spec==gear_.end() || !spec->second.classes.contains(weight) ||
                !spec->second.classes.contains("armor")) continue;
            auto slots=rules.slots(id);
            for (std::size_t slot=0;slot<pieces.size();++slot) {
                if (!slots.test(slot)) continue;
                if (slots.count()!=1 || pieces[slot]) return "Ambiguous armor slot. No items added.";
                pieces[slot]=id;
            }
        }
        if (std::ranges::find(pieces,0)!=pieces.end()) return "Incomplete armor set. No items added.";
        auto next=inventory;
        for (auto id:pieces) {
            std::string reason;
            if (!grant(rules,next,id,1,rng,&reason))
                return "Cannot grant "+std::to_string(id)+" "+reason+". No items added.";
        }
        rules.validate(next);
        inventory=std::move(next);
        return "Added 5 "+weight+" armor pieces from "+name.substr(9)+" to your bag.";
    }

    // A failed roll never publishes a partial batch or rewrites an old copy.
    bool grant(EquipmentRules const& rules,Inventory& inventory,int id,int count,std::mt19937& rng,
               std::string* reason=nullptr) const {
        if (reason) reason->clear();
        auto row=definitions_.find(id);
        if (row==definitions_.end()) {
            if (!definitions_.empty()) return false;
            rules.grant(inventory,id,count);
            return true;
        }
        auto const& d=row->second;
        if (!d.excluded().empty() || rules.stack(id)!=d.stack) {
            if (reason) *reason=d.excluded().empty() ? "Stack rule unavailable" :
                                      "Catalog only ("+std::string(d.excluded())+")";
            return false;
        }
        auto spec=gear_.find(id);
        if (spec==gear_.end()) {
            rules.grant(inventory,id,count,d.bound);
            return true;
        }
        if (rules.stack(id)!=1 || spec->second.score<0 || spec->second.score>1000) return false;
        auto next=inventory;
        rules.grant(next,id,count,d.bound);
        for (auto& [slot,item]:next.bag)
            if (!inventory.bag.contains(slot) && !populate(item,spec->second,rng,reason)) return false;
        rules.validate(next);
        inventory=std::move(next);
        return true;
    }
};
} // namespace everward
