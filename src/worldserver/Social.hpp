#pragma once
#include "database/Database.hpp"

#include <algorithm>
#include <charconv>
#include <cstddef>
#include <iomanip>
#include <iterator>
#include <locale>
#include <sstream>
#include <span>
#include <stdexcept>
#include <string_view>
#include <utility>

// Offline console requests run on one authorized actor. The database revision
// protects the whole change, including both sides of a friendship or handover.
// No presence, account name or launcher credential is exposed to another player.
namespace everward::social {
using Id = std::int64_t;
using Links = std::set<Id>;
inline constexpr std::string_view ranks[]{"governor","consul","officer","settler"};
constexpr int governor=0, consul=1, officer=2, settler=3;
constexpr std::size_t groupSize=5;
// Storage limits for this backend. Keep a single character's data bounded.
constexpr std::size_t companySize=100, maxLinks=512, maxPending=128, maxBytes=65536;

inline void require(bool ok,char const* reason="Invalid social data") {
    if (!ok) throw std::invalid_argument(reason);
}

struct Member {
    Id leader{}, chief{};
    int rank=settler;
    std::string company; // Only the governor holds the name.
    Links friends, blocked, requests, parties, companies; // invitations are inbound
    bool operator==(Member const&) const = default;
};
using Roster=std::map<Id,Member>;

inline std::string companyName(std::string_view input) {
    std::string result;
    bool letter=false;
    for (char c:input) {
        if (c==' ' && (result.empty() || result.back()==' ')) continue;
        bool alpha=(c>='a' && c<='z') || (c>='A' && c<='Z');
        require(alpha || (c>='0' && c<='9') || c==' ' || c=='-' || c=='\'',"Invalid company name");
        letter|=alpha;
        result.push_back(c);
    }
    if (!result.empty() && result.back()==' ') result.pop_back();
    require(letter && result.size()>=3 && result.size()<=25,"Invalid company name");
    return result;
}

inline std::string folded(std::string name) {
    for (auto& c:name) if (c>='A' && c<='Z') c=static_cast<char>(c-'A'+'a');
    return name;
}

// Persist UUIDs throughout. Reusing a numeric entity slot must never inherit
// another character's invitations or grant administrative privileges.
inline Roster read(Profiles const& profiles) {
    std::map<std::string,Id> byUuid;
    for (auto const& [id,c]:profiles)
        require(id>0 && id==c.id && validUuid(c.uuid) && byUuid.emplace(c.uuid,id).second);
    Roster all;
    for (auto const& [id,c]:profiles) {
        auto& m=all[id];
        auto it=c.extensions.find("social");
        if (it==c.extensions.end()) continue;
        require(it->second.size()<=maxBytes);
        std::istringstream in(it->second);
        in.imbue(std::locale::classic());
        auto ref=[&] {
            std::string uuid;
            require(bool(in>>uuid));
            if (uuid=="-") return Id{};
            auto found=byUuid.find(uuid);
            require(found!=byUuid.end(),"Missing social identity");
            return found->second;
        };
        std::string version;
        require(bool(in>>version) && version=="v1" && ref()==id);
        m.leader=ref();
        m.chief=ref();
        require(bool(in>>m.rank>>std::quoted(m.company)));
        for (auto set:{&m.friends,&m.blocked,&m.requests,&m.parties,&m.companies}) {
            std::size_t size{};
            require(bool(in>>size) && size<=maxLinks);
            for (std::size_t i=0;i<size;++i) {
                auto peer=ref();
                require(peer && peer!=id && set->insert(peer).second);
            }
        }
        in>>std::ws;
        require(in.eof());
    }
    return all;
}

inline std::string encode(Profiles const& profiles,Id id,Member const& m) {
    auto ref=[&](Id n)->std::string_view { return n ? std::string_view(profiles.at(n).uuid) : "-"; };
    std::ostringstream out;
    out.imbue(std::locale::classic());
    out<<"v1 "<<ref(id)<<' '<<ref(m.leader)<<' '<<ref(m.chief)<<' '<<m.rank<<' '<<std::quoted(m.company);
    for (auto set:{&m.friends,&m.blocked,&m.requests,&m.parties,&m.companies}) {
        out<<' '<<set->size();
        for (auto peer:*set) out<<' '<<ref(peer);
    }
    require(bool(out) && out.view().size()<=maxBytes);
    return out.str();
}

inline void validate(Roster const& all) {
    std::set<std::string> names;
    std::map<Id,std::size_t> party,company,sent;
    for (auto const& [id,m]:all) {
        require(m.friends.size()<=maxLinks && m.blocked.size()<=maxLinks,"Social list full");
        if (m.leader) {
            require(all.at(m.leader).leader==m.leader && m.parties.empty());
            require(++party[m.leader]<=groupSize,"Group full");
        }
        if (m.chief) {
            require(m.companies.empty() && all.at(m.chief).chief==m.chief && m.rank>=governor &&
                    m.rank<=settler && (m.rank==governor)==(id==m.chief));
            require(++company[m.chief]<=companySize,"Company full");
        } else require(m.rank==settler);
        if (m.chief==id) {
            require(m.company==companyName(m.company));
            require(names.insert(folded(m.company)).second,"Company name unavailable");
        } else require(m.company.empty());
        for (auto peer:m.friends)
            require(all.at(peer).friends.contains(id) && !m.blocked.contains(peer));
        for (auto set:{&m.requests,&m.parties,&m.companies}) {
            require(set->size()<=maxPending,"Invitation list full");
            for (auto sender:*set) {
                auto const& from=all.at(sender);
                require(!m.blocked.contains(sender) && !from.blocked.contains(id));
                require(++sent[sender]<=maxPending,"Too many outgoing invitations");
                if (set==&m.requests) require(!m.friends.contains(sender) && !from.requests.contains(id));
                if (set==&m.parties) require(!from.leader || from.leader==sender);
                if (set==&m.companies) require(from.chief && from.rank<=officer);
            }
        }
    }
    for (auto const& entry:party) require(entry.second>=2);
}

inline void show(Roster const& all,Id id,std::ostream& out) {
    auto const& m=all.at(id);
    auto list=[&](std::string_view label,Links const& ids) {
        out<<label;
        for (auto k:ids) out<<' '<<k;
        out<<'\n';
    };
    list("friends",m.friends);
    list("blocked",m.blocked);
    list("friend-invites",m.requests);
    list("group-invites",m.parties);
    for (auto sender:m.companies)
        out<<"company-invite "<<sender<<' '<<std::quoted(all.at(all.at(sender).chief).company)<<'\n';
    if (m.leader) out<<"group-leader "<<m.leader<<'\n';
    if (m.chief) out<<"company "<<std::quoted(all.at(m.chief).company)<<'\n';
    for (auto const& [k,n]:all) {
        if (m.leader && n.leader==m.leader) out<<"group-member "<<k<<'\n';
        if (m.chief && n.chief==m.chief) out<<"company-member "<<k<<' '<<ranks[n.rank]<<'\n';
        if (n.requests.contains(id)) out<<"sent friend "<<k<<'\n';
        if (n.parties.contains(id)) out<<"sent group "<<k<<'\n';
        if (n.companies.contains(id)) out<<"sent company "<<k<<'\n';
    }
}

inline void revoke(Roster& all,Id sender,Links Member::* pending) {
    for (auto& [id,m]:all) (m.*pending).erase(sender);
}

inline void groupLeader(Roster& all,Id old,Id next) {
    revoke(all,old,&Member::parties);
    for (auto& [id,m]:all) if (m.leader==old) m.leader=next;
}

inline void leaveGroup(Roster& all,Id id) {
    auto& m=all.at(id);
    require(m.leader!=0,"Not in a group");
    auto old=m.leader;
    m.leader=0;
    Links rest;
    for (auto const& [k,n]:all) if (n.leader==old) rest.insert(k);
    if (rest.size()==1) groupLeader(all,old,0);
    else if (id==old) groupLeader(all,old,*rest.begin());
}

inline void govern(Roster& all,Id old,Id next) {
    auto& from=all.at(old);
    auto& to=all.at(next);
    to.company=std::exchange(from.company,std::string{});
    to.rank=governor;
    from.rank=consul;
    for (auto& [id,m]:all) if (m.chief==old) m.chief=next;
}

inline void leaveCompany(Roster& all,Id id) {
    auto& m=all.at(id);
    require(m.chief!=0,"Not in a company");
    if (m.chief==id) {
        Id next{};
        for (auto const& [k,n]:all)
            if (k!=id && n.chief==id && (!next || n.rank<all.at(next).rank)) next=k;
        if (next) govern(all,id,next);
    }
    revoke(all,id,&Member::companies);
    m.chief=0;
    m.company.clear();
    m.rank=settler;
}

inline void change(Roster& all,Id id,std::span<char* const> args) {
    using View=std::string_view;
    auto& m=all.at(id);
    auto kind=View(args[0]);
    require(args.size()>=2 && args.size()<=4,"Expected a social action");
    auto action=View(args[1]);
    if (kind=="company" && action=="create") {
        require(args.size()==3 && !m.chief,"Expected an unaffiliated player and one company name");
        m.company=companyName(args[2]);
        m.companies.clear();
        m.chief=id;
        m.rank=governor;
        return;
    }
    if (action=="leave" && args.size()==2) {
        if (kind=="group") return leaveGroup(all,id);
        if (kind=="company") return leaveCompany(all,id);
    }
    bool blocking=kind=="block" || kind=="unblock";
    bool ranking=kind=="company" && action=="rank";
    require(args.size()==(blocking ? 2u : ranking ? 4u : 3u),"Wrong social argument count");
    auto target=View(args[blocking ? 1 : 2]);
    Id who{};
    auto end=target.data()+target.size();
    auto [pos,error]=std::from_chars(target.data(),end,who);
    require(error==std::errc{} && pos==end && who!=id && all.contains(who),"Invalid other character");
    auto& n=all.at(who);
    if (blocking) {
        if (kind=="unblock") {
            require(m.blocked.erase(who)!=0,"Not blocked");
            return;
        }
        require(m.blocked.insert(who).second,"Already blocked");
        for (auto set:{&Member::friends,&Member::requests,&Member::parties,&Member::companies}) {
            (m.*set).erase(who);
            (n.*set).erase(id);
        }
        return;
    }
    require(kind=="friend" || kind=="company" || kind=="group","Unknown social action");
    if (kind=="group" && (action=="kick" || action=="leader")) {
        require(m.leader==id && n.leader==id,"Only the group leader can manage members");
        if (action=="kick") leaveGroup(all,who);
        else groupLeader(all,id,who);
        return;
    }
    if (kind=="company" && (action=="kick" || ranking)) {
        require(m.chief && n.chief==m.chief && m.rank<n.rank,"Cannot manage that member");
        if (action=="kick") return leaveCompany(all,who);
        auto r=std::ranges::find(ranks,View(args[3]));
        require(r!=std::end(ranks),"Unknown company rank");
        int rank=static_cast<int>(r-std::begin(ranks));
        require((m.rank==governor || m.rank<rank) && rank!=n.rank,"Cannot assign that rank");
        if (rank==governor) govern(all,id,who);
        else {
            n.rank=rank;
            if (rank>officer) revoke(all,who,&Member::companies);
        }
        return;
    }
    if (kind=="friend" && action=="remove") {
        require(m.friends.erase(who)!=0,"Not friends");
        n.friends.erase(id);
        return;
    }
    auto pending=kind=="friend" ? &Member::requests : kind=="group" ? &Member::parties : &Member::companies;
    auto& incoming=m.*pending;
    auto& outgoing=n.*pending;
    if (action=="cancel") {
        require(outgoing.erase(id)!=0,"No outgoing invitation");
        return;
    }
    if (action=="decline") {
        require(incoming.erase(who)!=0,"No incoming invitation");
        return;
    }
    require(!m.blocked.contains(who) && !n.blocked.contains(id),"Invitation unavailable");
    if (kind=="friend" && action=="invite" && incoming.contains(who)) action="accept";
    if (action=="invite") {
        if (kind=="friend") require(!m.friends.contains(who),"Already friends");
        if (kind=="group") {
            require((!m.leader || m.leader==id) && !n.leader,"Cannot invite to this group");
            require(std::ranges::count_if(all,[&](auto& row){return row.second.leader==id;})<std::ptrdiff_t(groupSize),"Group full");
        }
        if (kind=="company") {
            require(m.chief && m.rank<=officer && !n.chief,"Cannot invite to this company");
            require(std::ranges::count_if(all,[&](auto& row){return row.second.chief==m.chief;})<std::ptrdiff_t(companySize),"Company full");
        }
        require(outgoing.insert(id).second,"Already invited");
        return;
    }
    require(action=="accept" && incoming.erase(who)!=0,"No matching invitation");
    if (kind=="friend") {
        m.friends.insert(who);
        n.friends.insert(id);
    } else if (kind=="group") {
        require(!m.leader && (!n.leader || n.leader==who),"Group changed");
        revoke(all,id,&Member::parties);
        m.leader=n.leader=who;
        m.parties.clear();
        n.parties.clear();
    } else {
        require(!m.chief && n.chief && n.rank<=officer,"Company changed");
        m.chief=n.chief;
        m.rank=settler;
        m.companies.clear();
    }
}

inline bool execute(Profiles& profiles,Id actor,std::span<char* const> args,std::ostream& out) {
    require(profiles.contains(actor) && !args.empty(),"Expected --social ID show|friend|block|unblock|group|company");
    auto before=read(profiles);
    validate(before);
    if (args.size()==1 && std::string_view(args[0])=="show") {
        show(before,actor,out);
        return false;
    }
    auto after=before;
    change(after,actor,args);
    validate(after);

    // Stage all changed records first. Refusals have no side effects, even if
    // promotion, dissolution or a block affects more than two profiles.
    std::map<Id,decltype(Character::extensions)> changed;
    for (auto const& [id,m]:after) {
        if (m==before.at(id)) continue;
        auto& fields=changed.emplace(id,profiles.at(id).extensions).first->second;
        if (m==Member{}) fields.erase("social");
        else fields["social"]=encode(profiles,id,m);
    }
    out<<"social id="<<actor<<" action="<<args[0]<<" updated="<<changed.size()<<'\n';
    for (auto& [id,fields]:changed) profiles.at(id).extensions.swap(fields);
    return !changed.empty();
}
} // namespace everward::social
