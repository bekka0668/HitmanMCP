#include "GameplayTools.h"

#include "Automation.h"
#include "InputTools.h"
#include "NativeState.h"
#include "Pathfinding.h"
#include "ReflectionTools.h"
#include "ToolArgs.h"

#include <Windows.h>

#include <IModSDK.h>
#include <Globals.h>
#include <Functions.h>

#include <Glacier/ZActor.h>
#include <Glacier/ZAction.h>
#include <Glacier/ZAIGameState.h>
#include <Glacier/ZCameraEntity.h>
#include <Glacier/ZContentKitManager.h>
#include <Glacier/ZContract.h>
#include <Glacier/ZEntity.h>
#include <Glacier/ZEntityManager.h>
#include <Glacier/ZGameTime.h>
#include <Glacier/ZHitman5.h>
#include <Glacier/ZInventory.h>
#include <Glacier/ZItem.h>
#include <Glacier/ZMath.h>
#include <Glacier/ZModule.h>
#include <Glacier/ZOutfit.h>
#include <Glacier/ZPrimitives.h>
#include <Glacier/Reflection.h>
#include <Glacier/ZScene.h>
#include <Glacier/ZSpatialEntity.h>
#include <Glacier/ZString.h>
#include <Glacier/ZTypeRegistry.h>
#include <Glacier/ZGameKeywordManager.h>

#include <algorithm>
#include <atomic>
#include <unordered_map>
#include <unordered_set>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace {
    bool IsItemIllegal(const ZItemConfigDescriptor* p_Desc);
    bool IsItemHoldable(const ZItemConfigDescriptor* p_Desc);

    std::string ToStd(const ZString& p_String) {
        return std::string(p_String.c_str(), p_String.size());
    }

    std::string ToLower(std::string p_Value) {
        std::transform(
            p_Value.begin(), p_Value.end(), p_Value.begin(),
            [](const unsigned char p_Char) { return static_cast<char>(std::tolower(p_Char)); }
        );
        return p_Value;
    }

    // Some item titles are raw localization keys such as
    // "1374a658-91d2-4abd-b339-28c7835467e8_poisonable_redwineglass_title" (the localized
    // string table is not exposed to mods). Turn those into a readable fallback label.
    std::string PrettyItemTitle(const std::string& p_Raw) {
        if (p_Raw.empty() || p_Raw.find(' ') != std::string::npos || p_Raw.find('_') == std::string::npos) {
            return p_Raw;
        }
        std::string s = p_Raw;
        const bool s_HasTitleSuffix = s.size() > 6 && s.compare(s.size() - 6, 6, "_title") == 0;
        const bool s_HasUuidPrefix = s.size() > 37 && s[8] == '-' && s[13] == '-' && s[18] == '-' && s[23] == '-' && s[36] == '_';
        if (!s_HasTitleSuffix && !s_HasUuidPrefix) {
            return p_Raw;
        }
        for (const char* s_Suffix : { "_description", "_desc", "_title" }) {
            const size_t s_Len = std::strlen(s_Suffix);
            if (s.size() > s_Len && s.compare(s.size() - s_Len, s_Len, s_Suffix) == 0) {
                s.erase(s.size() - s_Len);
            }
        }
        if (s.size() > 37 && s[8] == '-' && s[13] == '-' && s[18] == '-' && s[23] == '-' && s[36] == '_') {
            s.erase(0, 37);
        }
        std::string s_Out;
        s_Out.reserve(s.size());
        bool s_Capitalize = true;
        for (const char s_Char : s) {
            if (s_Char == '_' || s_Char == '-' || s_Char == '.') {
                if (!s_Out.empty() && s_Out.back() != ' ') {
                    s_Out.push_back(' ');
                }
                s_Capitalize = true;
            }
            else {
                s_Out.push_back(s_Capitalize ? static_cast<char>(std::toupper(static_cast<unsigned char>(s_Char))) : s_Char);
                s_Capitalize = false;
            }
        }
        return s_Out.empty() ? p_Raw : s_Out;
    }

    std::string GuidToString(const ZGuid& p_Guid) {
        if (p_Guid.IsEmpty()) {
            return {};
        }
        return ToStd(p_Guid.ToString());
    }

    nlohmann::json Vec3Json(const SVector3& p_Value) {
        return { { "x", p_Value.x }, { "y", p_Value.y }, { "z", p_Value.z } };
    }

    uint64_t GetEntityId(const ZEntityRef& p_Entity) {
        if (!p_Entity || !p_Entity->GetType()) {
            return 0;
        }
        return p_Entity->GetType()->m_nEntityID;
    }

    bool GetEntityPosition(const ZEntityRef& p_Entity, SVector3& p_Position) {
        if (!p_Entity) {
            return false;
        }
        ZSpatialEntity* s_Spatial = p_Entity.QueryInterface<ZSpatialEntity>();
        if (!s_Spatial) {
            return false;
        }
        const SMatrix s_Matrix = s_Spatial->GetObjectToWorldMatrix();
        p_Position = SVector3(s_Matrix.Trans.x, s_Matrix.Trans.y, s_Matrix.Trans.z);
        return true;
    }

    std::optional<SVector3> TryGetPlayerPosition() {
        auto s_Local = SDK()->GetLocalPlayer();
        if (!s_Local || !s_Local.m_entityRef) {
            return std::nullopt;
        }
        SVector3 s_Position{};
        if (!GetEntityPosition(s_Local.m_entityRef, s_Position)) {
            return std::nullopt;
        }
        return s_Position;
    }

    std::string GetActorNameString(ZActor* p_Actor) {
        std::string s_Name = ToStd(p_Actor->GetActorName());
        if (s_Name.empty()) {
            s_Name = ToStd(p_Actor->m_sActorName);
        }
        return s_Name;
    }

    // ZActor::IsAlive() returns false for unconscious (pacified) actors as well, and IsDead()
    // is true while IsPacified() is true on HITMAN 3 3.300.1.0. Always test IsPacified() first:
    // 0 = alive, 1 = unconscious/pacified (knockout, NOT a kill), 2 = dead.
    int ActorLifeStatus(ZActor* p_Actor) {
        if (!p_Actor) {
            return 2;
        }
        if (p_Actor->IsPacified()) {
            return 1;
        }
        return p_Actor->IsAlive() ? 0 : 2;
    }

    bool IsPlaceholderActor(ZActor* p_Actor) {
        if (!p_Actor) {
            return true;
        }
        const std::string s_Name = ToLower(GetActorNameString(p_Actor));
        if (s_Name == "john doe" || s_Name == "jane doe") {
            return true;
        }
        if (p_Actor->m_rOutfit.m_pInterfaceRef) {
            const std::string s_Common = ToLower(ToStd(p_Actor->m_rOutfit.m_pInterfaceRef->m_sCommonName));
            const std::string s_Title = ToLower(ToStd(p_Actor->m_rOutfit.m_pInterfaceRef->m_sTitle));
            const bool s_PlaceholderOutfit = s_Common.find("fix me") != std::string::npos || s_Common.find("noname") != std::string::npos ||
                s_Title.find("fix me") != std::string::npos || s_Title.find("noname") != std::string::npos;
            if (s_PlaceholderOutfit && (s_Name == "john doe" || s_Name == "jane doe" || s_Name.empty())) {
                return true;
            }
        }
        return false;
    }

    uint64_t GetActorEntityId(ZActor* p_Actor) {
        ZEntityRef s_Ref;
        p_Actor->GetID(s_Ref);
        return GetEntityId(s_Ref);
    }

    ZActor* FindActorOrThrow(const nlohmann::json& p_Args, const char* p_IdKey, const char* p_NameKey) {
        const bool s_HasId = ToolArgs::Has(p_Args, p_IdKey);
        const bool s_HasName = ToolArgs::Has(p_Args, p_NameKey);
        if (s_HasId == s_HasName) {
            throw ToolArgs::Error(std::string("Provide exactly one of '") + p_IdKey + "' or '" + p_NameKey + "'.");
        }
        if (!Globals::ActorManager) {
            throw ToolArgs::Error("Actor manager is not available yet.");
        }
        ZActorManager* s_Manager = Globals::ActorManager;
        if (s_HasId) {
            const uint64_t s_Id = ToolArgs::UInt64(p_Args, p_IdKey, true);
            for (const auto& s_Entry : s_Manager->m_activatedActors) {
                ZActor* s_Actor = s_Entry.m_pInterfaceRef;
                if (s_Actor && GetActorEntityId(s_Actor) == s_Id) {
                    return s_Actor;
                }
            }
            throw ToolArgs::Error("No active actor found with id " + std::to_string(s_Id) + ".");
        }
        const std::string s_Wanted = ToLower(ToolArgs::String(p_Args, p_NameKey, true));
        if (s_Wanted.empty()) {
            throw ToolArgs::Error(std::string("Argument '") + p_NameKey + "' must not be empty.");
        }
        ZActor* s_Partial = nullptr;
        for (const auto& s_Entry : s_Manager->m_activatedActors) {
            ZActor* s_Actor = s_Entry.m_pInterfaceRef;
            if (!s_Actor) {
                continue;
            }
            const std::string s_Name = ToLower(GetActorNameString(s_Actor));
            if (s_Name == s_Wanted) {
                return s_Actor;
            }
            if (s_Partial == nullptr && s_Name.find(s_Wanted) != std::string::npos) {
                s_Partial = s_Actor;
            }
        }
        if (s_Partial != nullptr) {
            return s_Partial;
        }
        throw ToolArgs::Error("No active actor found with name containing '" + ToolArgs::String(p_Args, p_NameKey, true) + "'.");
    }

    nlohmann::json ActorStateJson(ZActor* p_Actor) {
        const int s_Life = ActorLifeStatus(p_Actor);
        nlohmann::json s_State = {
            { "id", std::to_string(GetActorEntityId(p_Actor)) },
            { "name", GetActorNameString(p_Actor) },
            { "status", s_Life == 1 ? "unconscious" : (s_Life == 2 ? "dead" : "alive") },
            { "alive", s_Life == 0 },
            { "dead", s_Life == 2 },
            { "pacified", s_Life == 1 },
            { "hp", p_Actor->m_fCurrentHitPoints },
            { "is_target", static_cast<bool>(p_Actor->m_bContractTarget) }
        };
        if (p_Actor->m_rOutfit.m_pInterfaceRef) {
            s_State["outfit"] = {
                { "id", GuidToString(p_Actor->m_rOutfit.m_pInterfaceRef->m_sId) },
                { "name", ToStd(p_Actor->m_rOutfit.m_pInterfaceRef->m_sCommonName) },
                { "title", ToStd(p_Actor->m_rOutfit.m_pInterfaceRef->m_sTitle) },
                { "charset", p_Actor->m_nOutfitCharset },
                { "variation", p_Actor->m_nOutfitVariation }
            };
        }
        return s_State;
    }

    nlohmann::json PlayerOutfitJson() {
        auto s_Local = SDK()->GetLocalPlayer();
        if (!s_Local || !s_Local.m_pInterfaceRef) {
            return nullptr;
        }
        ZHitman5* s_Hitman = s_Local.m_pInterfaceRef;
        nlohmann::json s_Outfit = {
            { "id", GuidToString(s_Hitman->m_InitialOutfitId) },
            { "charset", s_Hitman->m_nOutfitCharset },
            { "variation", s_Hitman->m_nOutfitVariation }
        };
        if (s_Hitman->m_rOutfitKit.m_pInterfaceRef) {
            const ZGlobalOutfitKit* s_Kit = s_Hitman->m_rOutfitKit.m_pInterfaceRef;
            s_Outfit["name"] = ToStd(s_Kit->m_sCommonName);
            s_Outfit["title"] = ToStd(s_Kit->m_sTitle);
            s_Outfit["kit_id"] = GuidToString(s_Kit->m_sId);
        }
        return s_Outfit;
    }

    int VariationCount(const ZGlobalOutfitKit* p_Kit, const int p_Charset, const ECharSetCharacterType p_Type) {
        if (!p_Kit || p_Charset < 0 || static_cast<size_t>(p_Charset) >= static_cast<size_t>(p_Kit->m_aCharSets.size())) {
            return 0;
        }
        const auto* s_Collection = p_Kit->m_aCharSets[static_cast<size_t>(p_Charset)].m_pInterfaceRef;
        if (!s_Collection) {
            return 0;
        }
        const size_t s_TypeIndex = static_cast<size_t>(p_Type);
        if (s_TypeIndex >= static_cast<size_t>(s_Collection->m_aCharacters.size())) {
            return 0;
        }
        const auto* s_Character = s_Collection->m_aCharacters[s_TypeIndex].m_pInterfaceRef;
        return s_Character ? static_cast<int>(s_Character->m_aVariations.size()) : 0;
    }

    struct OutfitEntry {
        TEntityRef<ZGlobalOutfitKit> m_Ref;
        std::string m_CommonName;
        std::string m_Title;
        std::string m_Id;
    };

    std::vector<OutfitEntry> CollectOutfits() {
        std::vector<OutfitEntry> s_Outfits;
        if (!Globals::ContentKitManager) {
            return s_Outfits;
        }
        for (const auto& s_Pair : Globals::ContentKitManager->m_repositoryGlobalOutfitKits) {
            const auto& s_Ref = s_Pair.second;
            const ZGlobalOutfitKit* s_Kit = s_Ref.m_pInterfaceRef;
            if (!s_Kit) {
                continue;
            }
            OutfitEntry s_Entry;
            s_Entry.m_Ref = s_Ref;
            s_Entry.m_CommonName = ToStd(s_Kit->m_sCommonName);
            s_Entry.m_Title = ToStd(s_Kit->m_sTitle);
            s_Entry.m_Id = GuidToString(s_Kit->m_sId);
            s_Outfits.push_back(std::move(s_Entry));
        }
        return s_Outfits;
    }

    const char* OutfitCategoryName(const int p_Value) {
        switch (p_Value) {
            case 0: return "Undefined"; case 1: return "Fallback";
            case 2: return "47Suit"; case 3: return "47Training"; case 4: return "47Marrakesh";
            case 5: return "47Sapienza"; case 6: return "47Bangkok"; case 7: return "47Colorado";
            case 8: return "47Hokkaido"; case 9: return "47Preorder"; case 10: return "47Columbia";
            case 11: return "47Island"; case 12: return "47Mumbai"; case 13: return "47NewZealand";
            case 14: return "47StartClassy"; case 15: return "47StartOutfit"; case 16: return "47Suburbia";
            case 17: return "Bodyguard"; case 18: return "CameraMan"; case 19: return "Chef";
            case 20: return "Cleaner"; case 21: return "Cop"; case 22: return "Crew";
            case 23: return "DaSilva"; case 24: return "Gardner"; case 25: return "Hazmat";
            case 26: return "HouseStaff"; case 27: return "Maintenance"; case 28: return "Officer";
            case 29: return "Priest"; case 30: return "Printer"; case 31: return "Scientist";
            case 32: return "Security"; case 33: return "Sheik"; case 34: return "Stylist";
            case 35: return "Waiter"; case 36: return "Busker"; case 37: return "Caddie";
            case 38: return "ChurchStaff"; case 39: return "Cyclist"; case 40: return "Filmcrew";
            case 41: return "Fortune"; case 42: return "Hippie"; case 43: return "Investor";
            case 44: return "KGB"; case 45: return "Lawyer"; case 46: return "Kruger";
            case 47: return "Masseur"; case 48: return "Mechanic"; case 49: return "Norfolk";
            case 50: return "Plague"; case 51: return "Psych"; case 52: return "Shopkeep";
            case 53: return "Soldier"; case 54: return "Tux"; case 55: return "Vampire";
            case 56: return "YachtCrew"; case 57: return "Exterminator"; case 58: return "SoundCrew";
            case 59: return "Intern"; case 60: return "Stalker"; case 61: return "Scarecrow";
            case 62: return "Hacker"; case 63: return "SpecOps"; case 64: return "Berg";
            case 65: return "Morgue"; case 66: return "Surgeon"; case 67: return "Doctor";
            case 68: return "Director"; case 69: return "Ninja"; case 70: return "Baseball";
            case 71: return "KillBill"; case 72: return "Pilot"; case 73: return "Yoga";
            default: return "Other";
        }
    }

    const char* OutfitTypeName(const int p_Value) {
        switch (p_Value) {
            case 0: return "None"; case 1: return "Suit"; case 2: return "Guard";
            case 3: return "Worker"; case 4: return "Waiter"; case 5: return "LucasGrey";
            default: return "Unknown";
        }
    }

    // Coarse, non-authoritative access hint derived from the outfit's own flags. The real
    // legality is decided by the game's trespass zones; the HUD shows TRESPASSING/COMPROMISED
    // when the current outfit is not allowed where you stand. Matching the outfits of people
    // already in an area is the most reliable in-game signal.
    std::string OutfitAccessHint(const ZGlobalOutfitKit* p_Kit, const std::string& p_Title) {
        if (!p_Kit) {
            return {};
        }
        const std::string s_Title = ToLower(p_Title);
        const int s_Category = static_cast<int>(p_Kit->m_eOutfitAICategory);
        // AI categories: 17 Bodyguard, 21 Cop, 28 Officer, 32 Security, 44 KGB, 53 Soldier, 63 SpecOps.
        const bool s_AuthorityCategory = (s_Category == 17 || s_Category == 21 || s_Category == 28 || s_Category == 32 || s_Category == 44 || s_Category == 53 || s_Category == 63);
        // 19 Chef, 20 Cleaner, 22 Crew, 24 Gardner, 26 HouseStaff, 27 Maintenance, 31 Scientist, 35 Waiter, 47 Masseur, 48 Mechanic, 52 Shopkeep, 56 YachtCrew.
        const bool s_StaffCategory = (s_Category == 19 || s_Category == 20 || s_Category == 22 || s_Category == 24 || s_Category == 26 || s_Category == 27 || s_Category == 31 || s_Category == 35 || s_Category == 47 || s_Category == 48 || s_Category == 52 || s_Category == 56);
        if (p_Kit->m_bIsHitmanSuit) {
            return "Player suit/tuxedo: fine in public/guest areas; expect TRESPASSING in staff, security and private zones.";
        }
        if (p_Kit->m_bAuthorityFigure || p_Kit->m_eOutfitType == EOutfitType::eOT_Guard || s_AuthorityCategory) {
            return "Authority/guard outfit (Security/Bodyguard/Cop/etc.): usually accepted in security and restricted areas and near guards; may be unwelcome in some staff-only zones.";
        }
        if (s_StaffCategory || p_Kit->m_eOutfitType == EOutfitType::eOT_Waiter || p_Kit->m_eOutfitType == EOutfitType::eOT_Worker ||
            s_Title.find("crew") != std::string::npos || s_Title.find("staff") != std::string::npos || s_Title.find("engineer") != std::string::npos || s_Title.find("mechanic") != std::string::npos) {
            return "Staff/crew outfit (Crew/Waiter/Mechanic/etc.): usually accepted in service/crew areas and public decks; may still be TRESPASSING in security/private zones (e.g. upper decks) unless the local staff wear the same outfit.";
        }
        if (p_Kit->m_eOutfitType == EOutfitType::eOT_Suit) {
            return "Civilian/guest outfit: fine in public/party areas; expect TRESPASSING in staff, security and private zones.";
        }
        return "Outfit-specific access: legal where NPCs wear the same outfit; check the HUD for TRESPASSING/COMPROMISED.";
    }

    nlohmann::json OutfitEntryJson(const OutfitEntry& p_Entry) {
        const ZGlobalOutfitKit* s_Kit = p_Entry.m_Ref.m_pInterfaceRef;
        nlohmann::json s_Json = {
            { "id", p_Entry.m_Id },
            { "name", p_Entry.m_CommonName },
            { "title", p_Entry.m_Title },
            { "entity_id", std::to_string(GetEntityId(p_Entry.m_Ref.m_entityRef)) },
            { "hero_disguise_available", s_Kit ? s_Kit->m_bHeroDisguiseAvailable : false },
            { "is_hitman_suit", s_Kit ? s_Kit->m_bIsHitmanSuit : false },
            { "weapons_allowed", s_Kit ? s_Kit->m_bWeaponsAllowed : false },
            { "authority_figure", s_Kit ? s_Kit->m_bAuthorityFigure : false },
            { "outfit_type", s_Kit ? OutfitTypeName(static_cast<int>(s_Kit->m_eOutfitType)) : "Unknown" },
            { "ai_category", s_Kit ? OutfitCategoryName(static_cast<int>(s_Kit->m_eOutfitAICategory)) : "Other" },
            { "access_hint", OutfitAccessHint(s_Kit, p_Entry.m_Title) },
            { "charset_count", s_Kit ? static_cast<int>(s_Kit->m_aCharSets.size()) : 0 }
        };
        if (s_Kit) {
            nlohmann::json s_Charsets = nlohmann::json::array();
            const size_t s_Count = (std::min)(static_cast<size_t>(s_Kit->m_aCharSets.size()), size_t{ 8 });
            for (size_t i = 0; i < s_Count; ++i) {
                s_Charsets.push_back({
                    { "index", static_cast<int>(i) },
                    { "actor_variations", VariationCount(s_Kit, static_cast<int>(i), ECharSetCharacterType::ECSCT_Actor) },
                    { "nude_variations", VariationCount(s_Kit, static_cast<int>(i), ECharSetCharacterType::ECSCT_Nude) },
                    { "hero_variations", VariationCount(s_Kit, static_cast<int>(i), ECharSetCharacterType::ECSCT_HeroA) }
                });
            }
            s_Json["charsets"] = std::move(s_Charsets);
        }
        return s_Json;
    }

    // -------------------------------------------------------------------------
    // Tool implementations
    // -------------------------------------------------------------------------

    nlohmann::json ToolListOutfits(const nlohmann::json& p_Args) {
        if (!Globals::ContentKitManager) {
            throw ToolArgs::Error("The content kit manager is not available yet.");
        }
        const std::string s_Query = ToLower(ToolArgs::String(p_Args, "query", false));
        const int s_Limit = static_cast<int>(ToolArgs::ClampedInt(p_Args, "limit", 60, 1, 1000));
        const std::vector<OutfitEntry> s_Outfits = CollectOutfits();
        nlohmann::json s_List = nlohmann::json::array();
        int s_TotalMatching = 0;
        for (const auto& s_Entry : s_Outfits) {
            if (!s_Query.empty()) {
                const std::string s_Haystack = ToLower(s_Entry.m_CommonName + "\n" + s_Entry.m_Title + "\n" + s_Entry.m_Id);
                if (s_Haystack.find(s_Query) == std::string::npos) {
                    continue;
                }
            }
            ++s_TotalMatching;
            if (static_cast<int>(s_List.size()) < s_Limit) {
                s_List.push_back(OutfitEntryJson(s_Entry));
            }
        }
        return {
            { "ok", true },
            { "total_outfits", static_cast<int>(s_Outfits.size()) },
            { "total_matching", s_TotalMatching },
            { "count", static_cast<int>(s_List.size()) },
            { "outfits", std::move(s_List) }
        };
    }

    nlohmann::json ToolSetDisguise(const nlohmann::json& p_Args) {
        if (!Globals::ContentKitManager) {
            throw ToolArgs::Error("The content kit manager is not available yet.");
        }
        if (!Functions::ZHitman5_SetOutfit || !Functions::ZActor_SetOutfit) {
            throw ToolArgs::Error("Outfit functions are not available.");
        }

        const std::string s_Target = ToLower(ToolArgs::String(p_Args, "target", false, "player"));
        if (s_Target != "player" && s_Target != "actor" && s_Target != "npc") {
            throw ToolArgs::Error("Argument 'target' must be 'player' or 'actor'.");
        }
        const bool s_PlayerTarget = (s_Target == "player");

        ZActor* s_TargetActor = nullptr;
        if (!s_PlayerTarget) {
            ZActorManager* s_Manager = Globals::ActorManager;
            if (!s_Manager) {
                throw ToolArgs::Error("Actor manager is not available yet.");
            }
            for (const auto& s_Entry : s_Manager->m_activatedActors) {
                ZActor* s_Actor = s_Entry.m_pInterfaceRef;
                if (!s_Actor) {
                    continue;
                }
                bool s_Matches = false;
                if (ToolArgs::Has(p_Args, "actor_id")) {
                    s_Matches = (GetActorEntityId(s_Actor) == ToolArgs::UInt64(p_Args, "actor_id", true));
                }
                else if (ToolArgs::Has(p_Args, "actor_name")) {
                    s_Matches = ToLower(GetActorNameString(s_Actor)).find(ToLower(ToolArgs::String(p_Args, "actor_name", true))) != std::string::npos;
                }
                if (s_Matches) {
                    s_TargetActor = s_Actor;
                    break;
                }
            }
            if (!s_TargetActor) {
                throw ToolArgs::Error("Target actor was not found. Provide 'actor_id' or 'actor_name' with target='actor'.");
            }
        }

        TEntityRef<ZGlobalOutfitKit> s_KitRef;
        int s_Charset = static_cast<int>(ToolArgs::Int(p_Args, "charset", false, 0));
        int s_Variation = static_cast<int>(ToolArgs::Int(p_Args, "variation", false, 0));
        bool s_CopiedFromActorCharset = false;

        if (ToolArgs::Has(p_Args, "from_actor") || ToolArgs::Has(p_Args, "from_actor_id")) {
            ZActor* s_Source = ToolArgs::Has(p_Args, "from_actor_id")
                ? FindActorOrThrow(p_Args, "from_actor_id", "__never__")
                : FindActorOrThrow(p_Args, "__never__", "from_actor");
            if (!s_Source->m_rOutfit.m_pInterfaceRef) {
                throw ToolArgs::Error("The source actor has no outfit kit.");
            }
            s_KitRef = s_Source->m_rOutfit;
            if (!ToolArgs::Has(p_Args, "charset")) {
                s_Charset = s_Source->m_nOutfitCharset;
                s_CopiedFromActorCharset = true;
            }
            if (!ToolArgs::Has(p_Args, "variation")) {
                s_Variation = s_Source->m_nOutfitVariation;
            }
        }
        else {
            const std::string s_WantedRaw = ToolArgs::String(p_Args, "outfit", true);
            const std::string s_Wanted = ToLower(s_WantedRaw);
            if (s_Wanted.empty()) {
                throw ToolArgs::Error("Argument 'outfit' must not be empty.");
            }
            const std::vector<OutfitEntry> s_Outfits = CollectOutfits();
            const OutfitEntry* s_Exact = nullptr;
            const OutfitEntry* s_Partial = nullptr;
            int s_PartialCount = 0;
            for (const auto& s_Entry : s_Outfits) {
                const std::string s_Name = ToLower(s_Entry.m_CommonName);
                const std::string s_Title = ToLower(s_Entry.m_Title);
                const std::string s_Id = ToLower(s_Entry.m_Id);
                if (s_Name == s_Wanted || s_Title == s_Wanted || s_Id == s_Wanted) {
                    s_Exact = &s_Entry;
                    break;
                }
                if (s_Partial == nullptr &&
                    (s_Name.find(s_Wanted) != std::string::npos ||
                     s_Title.find(s_Wanted) != std::string::npos ||
                     (!s_Id.empty() && s_Id.find(s_Wanted) != std::string::npos))) {
                    s_Partial = &s_Entry;
                    s_PartialCount = 1;
                }
                else if (s_Partial != nullptr) {
                    const bool s_MatchesPartial =
                        s_Name.find(s_Wanted) != std::string::npos ||
                        s_Title.find(s_Wanted) != std::string::npos ||
                        (!s_Id.empty() && s_Id.find(s_Wanted) != std::string::npos);
                    if (s_MatchesPartial) {
                        ++s_PartialCount;
                    }
                }
            }
            const OutfitEntry* s_Chosen = s_Exact ? s_Exact : s_Partial;
            if (!s_Chosen) {
                throw ToolArgs::Error("No outfit kit matches '" + s_WantedRaw + "'. Use list_outfits to see available outfit names/titles/ids.");
            }
            s_KitRef = s_Chosen->m_Ref;
        }

        const ZGlobalOutfitKit* s_Kit = s_KitRef.m_pInterfaceRef;
        if (!s_Kit) {
            throw ToolArgs::Error("Selected outfit kit is not loaded.");
        }
        const int s_CharsetCount = static_cast<int>(s_Kit->m_aCharSets.size());
        if (s_Charset < 0 || s_Charset >= s_CharsetCount) {
            throw ToolArgs::Error(
                "charset " + std::to_string(s_Charset) + " is out of range for outfit '" + ToStd(s_Kit->m_sCommonName) +
                "' (valid: 0.." + std::to_string(s_CharsetCount - 1) + ")."
            );
        }
        const int s_PlayerVariations = VariationCount(s_Kit, s_Charset, ECharSetCharacterType::ECSCT_HeroA);
        const int s_ActorVariations = VariationCount(s_Kit, s_Charset, ECharSetCharacterType::ECSCT_Actor);
        const int s_MaxVariations = (std::max)(s_PlayerVariations, s_ActorVariations);
        if (s_Variation < 0 || (s_MaxVariations > 0 && s_Variation >= s_MaxVariations)) {
            throw ToolArgs::Error(
                "variation " + std::to_string(s_Variation) + " is out of range for outfit '" + ToStd(s_Kit->m_sCommonName) +
                "' charset " + std::to_string(s_Charset) + " (actor variations: " + std::to_string(s_ActorVariations) +
                ", hero variations: " + std::to_string(s_PlayerVariations) + ")."
            );
        }

        const bool s_EnableModifiers = ToolArgs::Bool(p_Args, "enable_modifiers", false, false);

        if (s_PlayerTarget) {
            auto s_Local = SDK()->GetLocalPlayer();
            if (!s_Local || !s_Local.m_pInterfaceRef) {
                throw ToolArgs::Error("No local player is available right now.");
            }
            Functions::ZHitman5_SetOutfit->Call(s_Local.m_pInterfaceRef, s_KitRef, s_Charset, s_Variation, s_EnableModifiers, false);
            // Rebuild/cache the exact trespass zone map for the new outfit now (parallel,
            // disk-cached) so the next get_situation / plan_path is instant and exact.
            const uint64_t s_PrefetchStart = GetTickCount64();
            const bool s_Prefetched = Pathfinding::PrefetchExactTrespassMap(GuidToString(s_Kit->m_sId));
            const int64_t s_PrefetchMs = static_cast<int64_t>(GetTickCount64() - s_PrefetchStart);
            return {
                { "ok", true },
                { "target", "player" },
                { "trespass_map_prefetched", s_Prefetched },
                { "trespass_map_build_ms", s_PrefetchMs },
                { "applied", {
                    { "id", GuidToString(s_Kit->m_sId) },
                    { "name", ToStd(s_Kit->m_sCommonName) },
                    { "title", ToStd(s_Kit->m_sTitle) },
                    { "charset", s_Charset },
                    { "variation", s_Variation },
                    { "charset_from_source_actor", s_CopiedFromActorCharset }
                } },
                { "player_outfit", PlayerOutfitJson() }
            };
        }

        Functions::ZActor_SetOutfit->Call(s_TargetActor, s_KitRef, s_Charset, s_Variation, false);
        return {
            { "ok", true },
            { "target", "actor" },
            { "applied", {
                { "id", GuidToString(s_Kit->m_sId) },
                { "name", ToStd(s_Kit->m_sCommonName) },
                { "title", ToStd(s_Kit->m_sTitle) },
                { "charset", s_Charset },
                { "variation", s_Variation }
            } },
            { "actor", ActorStateJson(s_TargetActor) }
        };
    }

    nlohmann::json ToolKillActor(const nlohmann::json& p_Args) {
        if (!Functions::ZActor_KillActor) {
            throw ToolArgs::Error("ZActor_KillActor is not available.");
        }
        ZActor* s_Actor = ToolArgs::Has(p_Args, "actor_id") || ToolArgs::Has(p_Args, "actor_name")
            ? FindActorOrThrow(p_Args, "actor_id", "actor_name")
            : FindActorOrThrow(p_Args, "id", "name");

        EDamageEvent s_Event = EDamageEvent::eDE_UNDEFINED;
        EDeathBehavior s_Behavior = EDeathBehavior::eDB_IMPACT_ANIM;
        const std::string s_EventName = ToLower(ToolArgs::String(p_Args, "damage_event", false, "undefined"));
        if (s_EventName == "undefined") s_Event = EDamageEvent::eDE_UNDEFINED;
        else if (s_EventName == "subdue") s_Event = EDamageEvent::eDE_Subdue;
        else if (s_EventName == "shoot") s_Event = EDamageEvent::eDE_Shoot;
        else if (s_EventName == "poison") s_Event = EDamageEvent::eDE_Poison;
        else if (s_EventName == "pushover") s_Event = EDamageEvent::eDE_PushOver;
        else if (s_EventName == "accident") s_Event = EDamageEvent::eDE_Drop;
        else throw ToolArgs::Error("Unknown damage_event '" + s_EventName + "'. Use undefined, subdue, shoot, poison, pushover, or accident.");
        const std::string s_BehaviorName = ToLower(ToolArgs::String(p_Args, "death_behavior", false, "impact_anim"));
        if (s_BehaviorName == "impact_anim") s_Behavior = EDeathBehavior::eDB_IMPACT_ANIM;
        else if (s_BehaviorName == "no_impact_anim") s_Behavior = EDeathBehavior::eDB_NO_IMPACT_ANIM;
        else if (s_BehaviorName == "no_velocity") s_Behavior = EDeathBehavior::eDB_NO_VELOCITY;
        else if (s_BehaviorName == "no_ragdoll") s_Behavior = EDeathBehavior::eDB_NO_RAGDOLL;
        else throw ToolArgs::Error("Unknown death_behavior '" + s_BehaviorName + "'. Use impact_anim, no_impact_anim, no_velocity, or no_ragdoll.");

        TEntityRef<IItem> s_Item;
        TEntityRef<ZSetpieceEntity> s_Setpiece;
        Functions::ZActor_KillActor->Call(s_Actor, s_Item, s_Setpiece, s_Event, s_Behavior);
        return {
            { "ok", true },
            { "damage_event", s_EventName },
            { "death_behavior", s_BehaviorName },
            { "actor", ActorStateJson(s_Actor) }
        };
    }

    // -------------------------------------------------------------------------
    // Witness / isolation analysis helpers
    // -------------------------------------------------------------------------

    bool GetActorPositionInWorld(ZActor* p_Actor, SVector3& p_Position) {
        ZEntityRef s_Ref;
        p_Actor->GetID(s_Ref);
        return GetEntityPosition(s_Ref, p_Position);
    }

    struct NearbyActor {
        ZActor* m_Actor = nullptr;
        std::string m_Name;
        SVector3 m_Position{};
        double m_PlayerDistance = 0.0;
        std::string m_OutfitTitle;
        std::string m_OutfitId;
        bool m_Alive = false;
        bool m_IsTarget = false;
        bool m_IsGuard = false;
        bool m_IsEnforcer = false;          // can see through the player's current disguise
        bool m_IsPotentialEnforcer = false;
    };

    double Distance3D(const SVector3& p_A, const SVector3& p_B) {
        const double s_Dx = static_cast<double>(p_A.x) - p_B.x;
        const double s_Dy = static_cast<double>(p_A.y) - p_B.y;
        const double s_Dz = static_cast<double>(p_A.z) - p_B.z;
        return std::sqrt(s_Dx * s_Dx + s_Dy * s_Dy + s_Dz * s_Dz);
    }

    std::vector<NearbyActor> CollectActiveActors(const std::optional<SVector3>& p_PlayerPos) {
        std::vector<NearbyActor> s_List;
        if (!Globals::ActorManager) {
            return s_List;
        }
        for (const auto& s_Entry : Globals::ActorManager->m_activatedActors) {
            ZActor* s_Actor = s_Entry.m_pInterfaceRef;
            if (!s_Actor || IsPlaceholderActor(s_Actor)) {
                continue;
            }
            NearbyActor s_Info;
            s_Info.m_Actor = s_Actor;
            s_Info.m_Name = GetActorNameString(s_Actor);
            s_Info.m_Alive = s_Actor->IsAlive();
            s_Info.m_IsTarget = static_cast<bool>(s_Actor->m_bContractTarget);
            s_Info.m_IsEnforcer = static_cast<bool>(s_Actor->m_bIsActiveEnforcer);
            s_Info.m_IsPotentialEnforcer = static_cast<bool>(s_Actor->m_bIsPotentialEnforcer);
            if (s_Actor->m_rOutfit.m_pInterfaceRef) {
                const ZGlobalOutfitKit* s_Kit = s_Actor->m_rOutfit.m_pInterfaceRef;
                s_Info.m_OutfitTitle = ToStd(s_Kit->m_sTitle);
                s_Info.m_OutfitId = GuidToString(s_Kit->m_sId);
                const int s_Cat = static_cast<int>(s_Kit->m_eOutfitAICategory);
                const std::string s_TitleLower = ToLower(s_Info.m_OutfitTitle);
                s_Info.m_IsGuard = s_Kit->m_bAuthorityFigure || s_Kit->m_eOutfitType == EOutfitType::eOT_Guard ||
                    s_Cat == 17 || s_Cat == 21 || s_Cat == 28 || s_Cat == 32 || s_Cat == 44 || s_Cat == 53 || s_Cat == 63 ||
                    s_TitleLower.find("guard") != std::string::npos || s_TitleLower.find("security") != std::string::npos ||
                    s_TitleLower.find("bodyguard") != std::string::npos;
            }
            if (!GetActorPositionInWorld(s_Actor, s_Info.m_Position)) {
                continue;
            }
            if (p_PlayerPos.has_value()) {
                s_Info.m_PlayerDistance = Distance3D(s_Info.m_Position, *p_PlayerPos);
            }
            s_List.push_back(std::move(s_Info));
        }
        return s_List;
    }

    // ---------------------------------------------------------------------
    // Mission run ledger (get_mission_status / get_area_intel / run report)
    // ---------------------------------------------------------------------
    const char* SituationStatus(const ZAIGameState& p_State);

    int AlertLevelFromStatus(const std::string& p_Status) {
        if (p_Status == "trespassing") return 1;
        if (p_Status == "suspicious" || p_Status == "trespassing_spotted" || p_Status == "compromised") return 2;
        if (p_Status == "searching") return 3;
        if (p_Status == "hunted") return 4;
        return 0;
    }

    const char* AlertLevelName(const int p_Level) {
        switch (p_Level) {
            case 1: return "trespassing";
            case 2: return "suspicious_or_compromised";
            case 3: return "searching";
            case 4: return "hunted_or_combat";
            default: return "clear";
        }
    }

    // Lightweight actor motion tracker (C-25/C-26): samples actor positions every ~250 ms
    // from the frame tick so get_area_intel can report approaching actors/enforcers and an
    // estimated safe window. Velocities are smoothed; they are approximate.
    struct ActorMotionSample {
        uint64_t m_LastSampleMs = 0;
        SVector3 m_LastPos{};
        SVector3 m_Vel{};
        bool m_HasVel = false;
    };
    std::unordered_map<std::string, ActorMotionSample> g_ActorMotion;
    uint64_t g_LastMotionSampleMs = 0;

    void ClearActorMotion() {
        g_ActorMotion.clear();
        g_LastMotionSampleMs = 0;
    }

    void SampleActorMotion(const uint64_t p_NowMs) {
        if (!Globals::ActorManager) {
            return;
        }
        if (g_LastMotionSampleMs != 0 && p_NowMs < g_LastMotionSampleMs + 250) {
            return;
        }
        g_LastMotionSampleMs = p_NowMs;
        for (const auto& s_Entry : Globals::ActorManager->m_activatedActors) {
            ZActor* s_Actor = s_Entry.m_pInterfaceRef;
            if (!s_Actor || IsPlaceholderActor(s_Actor)) {
                continue;
            }
            ZEntityRef s_Ref;
            s_Actor->GetID(s_Ref);
            SVector3 s_Pos{};
            if (!GetEntityPosition(s_Ref, s_Pos)) {
                continue;
            }
            const std::string s_Id = std::to_string(GetActorEntityId(s_Actor));
            ActorMotionSample& s_Sample = g_ActorMotion[s_Id];
            if (s_Sample.m_LastSampleMs != 0 && p_NowMs > s_Sample.m_LastSampleMs + 50) {
                const float s_Dt = static_cast<float>(p_NowMs - s_Sample.m_LastSampleMs) / 1000.0f;
                const SVector3 s_Inst((s_Pos.x - s_Sample.m_LastPos.x) / s_Dt, (s_Pos.y - s_Sample.m_LastPos.y) / s_Dt, (s_Pos.z - s_Sample.m_LastPos.z) / s_Dt);
                if (!s_Sample.m_HasVel) {
                    s_Sample.m_Vel = s_Inst;
                    s_Sample.m_HasVel = true;
                }
                else {
                    s_Sample.m_Vel = SVector3(
                        s_Sample.m_Vel.x * 0.6f + s_Inst.x * 0.4f,
                        s_Sample.m_Vel.y * 0.6f + s_Inst.y * 0.4f,
                        s_Sample.m_Vel.z * 0.6f + s_Inst.z * 0.4f);
                }
            }
            s_Sample.m_LastSampleMs = p_NowMs;
            s_Sample.m_LastPos = s_Pos;
        }
    }

    struct ActorMotionInfo {
        bool m_HasVel = false;
        SVector3 m_Vel{};
        float m_Speed = 0.0f;
        float m_ClosingSpeed = 0.0f; // towards the player (>0 approaching)
        bool m_Approaching = false;
    };

    ActorMotionInfo GetActorMotionInfo(const std::string& p_Id, const SVector3& p_ActorPos, const std::optional<SVector3>& p_PlayerPos) {
        ActorMotionInfo s_Info;
        const auto s_It = g_ActorMotion.find(p_Id);
        if (s_It == g_ActorMotion.end() || !s_It->second.m_HasVel) {
            return s_Info;
        }
        s_Info.m_HasVel = true;
        s_Info.m_Vel = s_It->second.m_Vel;
        s_Info.m_Speed = std::sqrt(s_Info.m_Vel.x * s_Info.m_Vel.x + s_Info.m_Vel.y * s_Info.m_Vel.y);
        if (p_PlayerPos.has_value()) {
            const float s_Dx = p_PlayerPos->x - p_ActorPos.x;
            const float s_Dy = p_PlayerPos->y - p_ActorPos.y;
            const float s_Dist = std::hypot(s_Dx, s_Dy);
            if (s_Dist > 0.05f) {
                s_Info.m_ClosingSpeed = (s_Info.m_Vel.x * s_Dx + s_Info.m_Vel.y * s_Dy) / s_Dist;
            }
            s_Info.m_Approaching = s_Info.m_ClosingSpeed > 0.25f && s_Info.m_Speed > 0.3f;
        }
        return s_Info;
    }

    // Observed during this mission run (resets when the scene is (re)loaded). It is a
    // lightweight observation ledger: actor alive -> dead/pacified transitions and alert
    // flags seen while any situation/area/mission tool was called. Used for the run report
    // and the Silent Assassin heuristic; the game's own rating readout is not read.
    struct MissionLedger {
        bool m_Active = false;
        uint64_t m_AttemptId = 0;
        uint64_t m_StartedAt = 0;
        std::string m_ResetReason = "start";
        std::string m_Resource;
        uint64_t m_SceneRef = 0; // ISceneEntity pointer: changes when the scene is reloaded
        uint64_t m_GridId = 0;   // reasoning-grid address: changes when the scene is reloaded
        std::unordered_map<std::string, int> m_ActorStatus;          // 0 alive, 1 pacified, 2 dead
        std::unordered_map<std::string, bool> m_ActorIsTarget;       // sticky: ever seen as a contract target (the flag clears on death)
        std::unordered_map<std::string, std::string> m_Names;        // actor id -> last known name
        std::unordered_set<std::string> m_NonTargetDead;
        std::unordered_set<std::string> m_NonTargetPacified;
        std::unordered_set<std::string> m_TargetDead;
        std::unordered_set<std::string> m_TargetPacified;
        bool m_TrespassingSeen = false;
        bool m_TrespassingSpottedSeen = false;
        bool m_SuspiciousSeen = false;
        bool m_CompromisedSeen = false;
        bool m_SearchingSeen = false;
        bool m_HuntedSeen = false;
        bool m_CombatSeen = false;
        bool m_BodyFoundSeen = false;
        int m_MaxAlertLevel = 0;
        std::map<int, std::string> m_HudStates;
        uint64_t m_Observations = 0;
    };
    MissionLedger g_Mission;
    uint64_t g_MissionAttemptCounter = 0;
    std::string g_PendingResetReason = "start";

    void ResetMissionLedger(const std::string& p_Reason) {
        const uint64_t s_AttemptId = ++g_MissionAttemptCounter;
        g_Mission = MissionLedger{};
        g_Mission.m_AttemptId = s_AttemptId;
        g_Mission.m_ResetReason = p_Reason;
        ClearActorMotion();
    }

    // Frame watcher: remember that a loading screen / scene unload happened even if no MCP
    // tool was called during it (save load, autosave load, mission restart, exit to menu).
    // The next observation starts a fresh ledger (attempt id increments).
    void TickMissionTracker() {
        if (!g_Mission.m_Active) {
            return;
        }
        bool sPlaying = false;
        if (Globals::Hitman5Module && Globals::Hitman5Module->m_pEntitySceneContext) {
            sPlaying = Globals::Hitman5Module->m_pEntitySceneContext->m_LoadingStage == ESceneLoadingStage::eLoading_ScenePlaying;
        }
        if (!sPlaying) {
            g_Mission.m_Active = false;
            g_PendingResetReason = "scene_reloaded_or_loading_screen";
        }
    }

    std::string CurrentSceneResourceString() {
        if (Globals::Hitman5Module && Globals::Hitman5Module->m_pEntitySceneContext) {
            return ToStd(Globals::Hitman5Module->m_pEntitySceneContext->m_SceneInitParameters.m_SceneResource);
        }
        return {};
    }

    bool ObserveMissionRun(const std::vector<NearbyActor>& p_Actors, const bool p_AllowRestart = true) {
        IModSDK* s_Sdk = SDK();
        const TEntityRef<ZHitman5> s_Local = s_Sdk ? s_Sdk->GetLocalPlayer() : TEntityRef<ZHitman5>{};
        const bool s_Playing = s_Local && s_Local.m_pInterfaceRef && Globals::Hitman5Module && Globals::Hitman5Module->m_pEntitySceneContext &&
            Globals::Hitman5Module->m_pEntitySceneContext->m_LoadingStage == ESceneLoadingStage::eLoading_ScenePlaying;
        if (!s_Playing) {
            g_Mission.m_Active = false;
            return false;
        }
        const std::string s_Resource = CurrentSceneResourceString();
        const uint64_t s_SceneRef = reinterpret_cast<uint64_t>(Globals::Hitman5Module->m_pEntitySceneContext->m_pScene.m_pInterfaceRef);
        const uint64_t s_GridId = Pathfinding::GridIdentity();
        // A different scene object or reasoning grid with the same scene resource means the
        // mission was restarted / reloaded since the last observation -> start a fresh ledger.
        const bool s_Reloaded = g_Mission.m_Active && g_Mission.m_Resource == s_Resource &&
            ((s_SceneRef != 0 && g_Mission.m_SceneRef != 0 && s_SceneRef != g_Mission.m_SceneRef) ||
             (s_GridId != 0 && g_Mission.m_GridId != 0 && s_GridId != g_Mission.m_GridId));
        if (!g_Mission.m_Active || g_Mission.m_Resource != s_Resource || s_Reloaded) {
            const bool sWasActive = g_Mission.m_Active;
            const bool sResourceChanged = sWasActive && g_Mission.m_Resource != s_Resource;
            std::string s_Reason = "start";
            if (sResourceChanged) {
                s_Reason = "mission_changed";
            }
            else if (s_Reloaded) {
                s_Reason = "scene_object_or_grid_changed";
            }
            else if (!g_PendingResetReason.empty()) {
                s_Reason = g_PendingResetReason;
            }
            ResetMissionLedger(s_Reason);
            g_PendingResetReason = "start";
            g_Mission.m_Active = true;
            g_Mission.m_Resource = s_Resource;
            g_Mission.m_StartedAt = GetTickCount64();
        }
        if (s_SceneRef != 0) {
            g_Mission.m_SceneRef = s_SceneRef;
        }
        if (s_GridId != 0) {
            g_Mission.m_GridId = s_GridId;
        }
        ++g_Mission.m_Observations;
        for (const NearbyActor& s_A : p_Actors) {
            const std::string s_Id = std::to_string(GetActorEntityId(s_A.m_Actor));
            const int s_Status = ActorLifeStatus(s_A.m_Actor);
            g_Mission.m_Names[s_Id] = s_A.m_Name;
            // m_bContractTarget is cleared when the target dies, so remember it once seen.
            const bool s_IsTarget = s_A.m_IsTarget || g_Mission.m_ActorIsTarget[s_Id];
            if (s_A.m_IsTarget) {
                g_Mission.m_ActorIsTarget[s_Id] = true;
            }
            const auto s_It = g_Mission.m_ActorStatus.find(s_Id);
            if (s_It == g_Mission.m_ActorStatus.end()) {
                g_Mission.m_ActorStatus.emplace(s_Id, s_Status); // baseline: no transition counted yet
                continue;
            }
            const int s_Prev = s_It->second;
            if (s_Prev != 0 && s_Status == 0 && p_AllowRestart) {
                // An actor we saw dead/pacified is alive again -> the mission was restarted or
                // a save was loaded (the scene identity may be reused). Start a fresh ledger.
                ResetMissionLedger("actor_alive_again_load_or_restart");
                g_PendingResetReason = "start";
                g_Mission.m_Active = true;
                g_Mission.m_Resource = s_Resource;
                g_Mission.m_StartedAt = GetTickCount64();
                return ObserveMissionRun(p_Actors, false);
            }
            s_It->second = s_Status;
            if (s_Prev == 0 && s_Status != 0) {
                if (s_IsTarget) {
                    (s_Status == 1 ? g_Mission.m_TargetPacified : g_Mission.m_TargetDead).insert(s_Id);
                }
                else {
                    (s_Status == 1 ? g_Mission.m_NonTargetPacified : g_Mission.m_NonTargetDead).insert(s_Id);
                }
            }
        }
        if (Globals::GameStatsManager) {
            const ZAIGameState& s_State = Globals::GameStatsManager->m_gameState;
            const std::string s_Status = SituationStatus(s_State);
            if (s_State.m_bTrespassing) g_Mission.m_TrespassingSeen = true;
            if (s_State.m_bHitmanTrespassingSpotted) g_Mission.m_TrespassingSpottedSeen = true;
            if (s_Status == "suspicious") g_Mission.m_SuspiciousSeen = true;
            if (s_Status == "compromised") g_Mission.m_CompromisedSeen = true;
            if (s_Status == "searching") g_Mission.m_SearchingSeen = true;
            if (s_Status == "hunted") g_Mission.m_HuntedSeen = true;
            if (s_State.m_actorCounts.m_nEnemiesInCombat > 0) g_Mission.m_CombatSeen = true;
            if (s_State.m_bBodyFound || s_State.m_bBodyFoundPacify || s_State.m_bBodyFoundMurder || s_State.m_bDeadBodySeen || s_State.m_bDeadBodySeenMurder) {
                g_Mission.m_BodyFoundSeen = true;
            }
            const int s_Level = AlertLevelFromStatus(s_Status);
            if (s_Level > g_Mission.m_MaxAlertLevel) {
                g_Mission.m_MaxAlertLevel = s_Level;
            }
        }
        const NativeState::HudStatusInfo s_Hud = NativeState::GetHudStatus();
        if (s_Hud.m_Available) {
            g_Mission.m_HudStates[s_Hud.m_State] = s_Hud.m_Text;
        }
        return true;
    }

    nlohmann::json NameListJson(const std::unordered_set<std::string>& p_Ids) {
        nlohmann::json s_List = nlohmann::json::array();
        for (const std::string& s_Id : p_Ids) {
            const auto s_It = g_Mission.m_Names.find(s_Id);
            s_List.push_back(s_It != g_Mission.m_Names.end() ? s_It->second : s_Id);
        }
        std::sort(s_List.begin(), s_List.end());
        return s_List;
    }

    // Living actors (excluding p_TargetIndex) within p_Radius of the target, nearest first.
    nlohmann::json WitnessesJson(const std::vector<NearbyActor>& p_Actors, const size_t p_TargetIndex, const double p_Radius, double& p_NearestOther, double& p_NearestGuard) {
        struct Entry {
            double m_Distance;
            size_t m_Index;
        };
        std::vector<Entry> s_Near;
        p_NearestOther = (std::numeric_limits<double>::max)();
        p_NearestGuard = (std::numeric_limits<double>::max)();
        for (size_t i = 0; i < p_Actors.size(); ++i) {
            if (i == p_TargetIndex || !p_Actors[i].m_Alive) {
                continue;
            }
            const double s_Dist = Distance3D(p_Actors[p_TargetIndex].m_Position, p_Actors[i].m_Position);
            p_NearestOther = (std::min)(p_NearestOther, s_Dist);
            if (p_Actors[i].m_IsGuard) {
                p_NearestGuard = (std::min)(p_NearestGuard, s_Dist);
            }
            if (s_Dist <= p_Radius) {
                s_Near.push_back({ s_Dist, i });
            }
        }
        std::sort(s_Near.begin(), s_Near.end(), [](const Entry& p_A, const Entry& p_B) { return p_A.m_Distance < p_B.m_Distance; });
        nlohmann::json s_Result = nlohmann::json::array();
        for (const auto& s_Entry : s_Near) {
            const NearbyActor& s_Other = p_Actors[s_Entry.m_Index];
            s_Result.push_back({
                { "name", s_Other.m_Name },
                { "distance", s_Entry.m_Distance },
                { "outfit", s_Other.m_OutfitTitle },
                { "is_guard", s_Other.m_IsGuard },
                { "is_target", s_Other.m_IsTarget }
            });
        }
        return s_Result;
    }

    double FiniteOrSentinel(const double p_Value) {
        return p_Value >= (std::numeric_limits<double>::max)() * 0.5 ? -1.0 : p_Value;
    }

    nlohmann::json ToolFindSubdueTargets(const nlohmann::json& p_Args) {
        const std::string s_OutfitFilter = ToLower(ToolArgs::String(p_Args, "outfit", false));
        const double s_WitnessRadius = ToolArgs::Number(p_Args, "witness_radius", false, 8.0);
        const bool s_HasMaxPlayerDistance = ToolArgs::Has(p_Args, "max_player_distance");
        const double s_MaxPlayerDistance = s_HasMaxPlayerDistance ? ToolArgs::Number(p_Args, "max_player_distance", true) : 0.0;
        const int s_Limit = static_cast<int>(ToolArgs::ClampedInt(p_Args, "limit", 25, 1, 200));
        const bool s_IncludeTargets = ToolArgs::Bool(p_Args, "include_targets", false, false);
        const bool s_GuardsOnly = ToolArgs::Bool(p_Args, "guards_only", false, false);
        const std::optional<SVector3> s_PlayerPos = TryGetPlayerPosition();
        const std::vector<NearbyActor> s_Actors = CollectActiveActors(s_PlayerPos);
        if (s_Actors.empty()) {
            throw ToolArgs::Error("Actor manager is not available or no actors are active.");
        }

        struct Candidate {
            double m_Isolation = 0.0;
            nlohmann::json m_Json;
        };
        std::vector<Candidate> s_Candidates;
        for (size_t i = 0; i < s_Actors.size(); ++i) {
            const NearbyActor& s_Actor = s_Actors[i];
            if (!s_Actor.m_Alive || (!s_IncludeTargets && s_Actor.m_IsTarget)) {
                continue;
            }
            if (s_GuardsOnly && !s_Actor.m_IsGuard) {
                continue;
            }
            if (!s_OutfitFilter.empty()) {
                const std::string s_Haystack = ToLower(s_Actor.m_OutfitTitle + "\n" + s_Actor.m_OutfitId);
                if (s_Haystack.find(s_OutfitFilter) == std::string::npos) {
                    continue;
                }
            }
            if (s_HasMaxPlayerDistance && (!s_PlayerPos.has_value() || s_Actor.m_PlayerDistance > s_MaxPlayerDistance)) {
                continue;
            }
            double s_NearestOther = 0.0;
            double s_NearestGuard = 0.0;
            nlohmann::json s_Witnesses = WitnessesJson(s_Actors, i, s_WitnessRadius, s_NearestOther, s_NearestGuard);
            const bool s_Isolated = s_NearestOther > s_WitnessRadius;
            nlohmann::json s_Json = {
                { "id", std::to_string(GetActorEntityId(s_Actor.m_Actor)) },
                { "name", s_Actor.m_Name },
                { "outfit", { { "title", s_Actor.m_OutfitTitle }, { "id", s_Actor.m_OutfitId }, { "is_guard_outfit", s_Actor.m_IsGuard } } },
                { "position", Vec3Json(s_Actor.m_Position) },
                { "distance_to_player", s_PlayerPos.has_value() ? s_Actor.m_PlayerDistance : 0.0 },
                { "is_target", s_Actor.m_IsTarget },
                { "is_enforcer", s_Actor.m_IsEnforcer },
                { "isolated", s_Isolated },
                { "nearest_other_actor_distance", FiniteOrSentinel(s_NearestOther) },
                { "nearest_guard_distance", FiniteOrSentinel(s_NearestGuard) },
                { "witness_radius", s_WitnessRadius },
                { "witness_count_within_radius", static_cast<int>(s_Witnesses.size()) },
                { "witnesses_within_radius", std::move(s_Witnesses) }
            };
            s_Candidates.push_back({ FiniteOrSentinel(s_NearestOther), std::move(s_Json) });
        }
        std::sort(s_Candidates.begin(), s_Candidates.end(), [](const Candidate& p_A, const Candidate& p_B) {
            return p_A.m_Isolation > p_B.m_Isolation;
        });
        nlohmann::json s_List = nlohmann::json::array();
        for (const auto& s_Candidate : s_Candidates) {
            if (static_cast<int>(s_List.size()) >= s_Limit) {
                break;
            }
            s_List.push_back(s_Candidate.m_Json);
        }
        return {
            { "ok", true },
            { "total_candidates", static_cast<int>(s_Candidates.size()) },
            { "count", static_cast<int>(s_List.size()) },
            { "note", "Sorted most isolated first (largest distance to any other living actor). 'isolated' means no other living actor is within witness_radius; guard distance tells you how far the nearest guard/authority is. Use subdue_actor with dry_run=true for a final check, or set_disguise from_actor to copy an outfit. Crowd-only actors may not appear in this list; prefer named NPCs." },
            { "candidates", std::move(s_List) }
        };
    }

    nlohmann::json ToolGetAreaIntel(const nlohmann::json& p_Args) {
        const double s_Radius = ToolArgs::Number(p_Args, "radius", false, 15.0);
        const double s_WitnessRadius = ToolArgs::Number(p_Args, "witness_radius", false, 10.0);
        const std::optional<SVector3> s_PlayerPos = TryGetPlayerPosition();
        if (!s_PlayerPos.has_value()) {
            throw ToolArgs::Error("No local player is available right now.");
        }
        const std::vector<NearbyActor> s_Actors = CollectActiveActors(s_PlayerPos);
        ObserveMissionRun(s_Actors);

        std::string s_PlayerOutfitTitle;
        std::string s_PlayerOutfitName;
        std::string s_PlayerCategory;
        std::string s_PlayerType;
        bool s_PlayerAuthority = false;
        {
            auto s_Local = SDK()->GetLocalPlayer();
            if (s_Local && s_Local.m_pInterfaceRef && s_Local.m_pInterfaceRef->m_rOutfitKit.m_pInterfaceRef) {
                const ZGlobalOutfitKit* s_Kit = s_Local.m_pInterfaceRef->m_rOutfitKit.m_pInterfaceRef;
                s_PlayerOutfitTitle = ToStd(s_Kit->m_sTitle);
                s_PlayerOutfitName = ToStd(s_Kit->m_sCommonName);
                s_PlayerCategory = OutfitCategoryName(static_cast<int>(s_Kit->m_eOutfitAICategory));
                s_PlayerType = OutfitTypeName(static_cast<int>(s_Kit->m_eOutfitType));
                s_PlayerAuthority = s_Kit->m_bAuthorityFigure;
            }
        }
        const std::string s_PlayerTitleLower = ToLower(s_PlayerOutfitTitle);

        nlohmann::json s_Nearby = nlohmann::json::array();
        std::map<std::string, std::pair<int, double>> s_Groups;
        int s_SameOutfitCount = 0;
        int s_GuardCount = 0;
        int s_EnforcerCount = 0;
        for (const auto& s_Actor : s_Actors) {
            if (!s_Actor.m_Alive || s_Actor.m_PlayerDistance > s_Radius) {
                continue;
            }
            const std::string s_TitleLower = ToLower(s_Actor.m_OutfitTitle);
            const bool s_Same = !s_TitleLower.empty() && s_TitleLower == s_PlayerTitleLower;
            if (s_Same) {
                ++s_SameOutfitCount;
            }
            if (s_Actor.m_IsGuard) {
                ++s_GuardCount;
            }
            if (s_Actor.m_IsEnforcer) {
                ++s_EnforcerCount;
            }
            auto& s_Group = s_Groups[s_Actor.m_OutfitTitle.empty() ? "(unknown)" : s_Actor.m_OutfitTitle];
            if (s_Group.first == 0 || s_Actor.m_PlayerDistance < s_Group.second) {
                s_Group.second = s_Actor.m_PlayerDistance;
            }
            ++s_Group.first;
            if (static_cast<int>(s_Nearby.size()) < 40) {
                const std::string s_ActorId = std::to_string(GetActorEntityId(s_Actor.m_Actor));
                const ActorMotionInfo s_Motion = GetActorMotionInfo(s_ActorId, s_Actor.m_Position, s_PlayerPos);
                nlohmann::json s_ActorJson = {
                    { "id", s_ActorId },
                    { "name", s_Actor.m_Name },
                    { "outfit", s_Actor.m_OutfitTitle },
                    { "distance", s_Actor.m_PlayerDistance },
                    { "same_outfit_as_player", s_Same },
                    { "is_guard_outfit", s_Actor.m_IsGuard },
                    { "is_target", s_Actor.m_IsTarget },
                    { "is_enforcer", s_Actor.m_IsEnforcer },
                    { "sees_through_disguise", s_Actor.m_IsEnforcer },
                    { "position", Vec3Json(s_Actor.m_Position) }
                };
                if (s_Motion.m_HasVel) {
                    s_ActorJson["approaching"] = s_Motion.m_Approaching;
                    s_ActorJson["closing_speed_mps"] = s_Motion.m_ClosingSpeed;
                    s_ActorJson["speed_mps"] = s_Motion.m_Speed;
                }
                s_Nearby.push_back(std::move(s_ActorJson));
            }
        }
        std::sort(s_Nearby.begin(), s_Nearby.end(), [](const nlohmann::json& p_A, const nlohmann::json& p_B) {
            return p_A["distance"].get<double>() < p_B["distance"].get<double>();
        });
        nlohmann::json s_OutfitGroups = nlohmann::json::array();
        for (const auto& [s_Title, s_Data] : s_Groups) {
            s_OutfitGroups.push_back({ { "outfit", s_Title }, { "count", s_Data.first }, { "nearest_distance", s_Data.second } });
        }
        std::string s_Hint;
        if (s_SameOutfitCount > 0) {
            s_Hint = "Other people near you wear the same outfit (" + std::to_string(s_SameOutfitCount) + "), so your outfit is likely legal here.";
        }
        else if (s_GuardCount > 0) {
            s_Hint = "No one near you shares your outfit and guards/authority figures are present (" + std::to_string(s_GuardCount) + "). If the HUD shows TRESPASSING or COMPROMISED, change disguise (list_outfits / find_subdue_targets / set_disguise from_actor) or leave the area.";
        }
        else {
            s_Hint = "No one near you shares your outfit and no guards are within range. You are probably in a public/quiet area; still watch the HUD for TRESPASSING/COMPROMISED when entering new zones.";
        }
        if (s_EnforcerCount > 0) {
            s_Hint = "WARNING: " + std::to_string(s_EnforcerCount) + " active enforcer(s) within range can see through your current disguise (listed with is_enforcer/sees_through_disguise=true). Keep out of their sight, wait for them to pass, or take them out before relying on this outfit. " + s_Hint;
        }

        // v0.11: live trespass risk (exact zones + live flag), witnesses, exposure and suspicion.
        const std::string s_OutfitKey = GameplayTools::GetPlayerOutfitKey();
        const bool s_TrespassingNow = GameplayTools::IsPlayerTrespassingNow();
        const Pathfinding::TrespassSummary s_Trespass = Pathfinding::GetTrespassSummary(s_OutfitKey);
        nlohmann::json s_TrespassRisk = {
            { "trespassing_now", s_TrespassingNow },
            { "outfit_key", s_OutfitKey },
            { "exact_available", s_Trespass.m_ExactAvailable },
            { "source", s_Trespass.m_ExactUsed ? "exact_zones" : "learned" },
            { "legal_nodes", s_Trespass.m_KnownLegalNodes },
            { "restricted_nodes", s_Trespass.m_KnownRestrictedNodes },
            { "total_nodes", s_Trespass.m_TotalNodes },
            { "note", "trespassing_now is the live game flag at the player position; node counts are for your current outfit (exact zone evaluation when source=exact_zones)." }
        };
        if (Globals::GameStatsManager) {
            const ZAIGameState& s_State = Globals::GameStatsManager->m_gameState;
            s_TrespassRisk["status"] = SituationStatus(s_State);
            s_TrespassRisk["trespassing_spotted"] = static_cast<bool>(s_State.m_bHitmanTrespassingSpotted);
        }
        s_TrespassRisk["exact_building"] = s_Trespass.m_ExactBuilding;
        s_TrespassRisk["hud_status"] = NativeState::GetHudStatusJson();

        // Witnesses: living actors within witness_radius, nearest first (up to 8).
        struct WitnessEntry { double m_Distance; const NearbyActor* m_Actor; };
        std::vector<WitnessEntry> s_WitnessesAll;
        for (const NearbyActor& s_Actor : s_Actors) {
            if (!s_Actor.m_Alive || s_Actor.m_PlayerDistance > s_WitnessRadius) {
                continue;
            }
            s_WitnessesAll.push_back({ s_Actor.m_PlayerDistance, &s_Actor });
        }
        std::sort(s_WitnessesAll.begin(), s_WitnessesAll.end(), [](const WitnessEntry& p_A, const WitnessEntry& p_B) { return p_A.m_Distance < p_B.m_Distance; });
        nlohmann::json s_WitnessList = nlohmann::json::array();
        for (const WitnessEntry& s_Entry : s_WitnessesAll) {
            if (static_cast<int>(s_WitnessList.size()) >= 8) {
                break;
            }
            const NearbyActor& s_Actor = *s_Entry.m_Actor;
            const std::string s_TitleLower = ToLower(s_Actor.m_OutfitTitle);
            s_WitnessList.push_back({
                { "id", std::to_string(GetActorEntityId(s_Actor.m_Actor)) },
                { "name", s_Actor.m_Name },
                { "distance", s_Actor.m_PlayerDistance },
                { "outfit", s_Actor.m_OutfitTitle },
                { "is_guard", s_Actor.m_IsGuard },
                { "is_enforcer", s_Actor.m_IsEnforcer },
                { "sees_through_disguise", s_Actor.m_IsEnforcer },
                { "same_outfit_as_player", !s_TitleLower.empty() && s_TitleLower == s_PlayerTitleLower }
            });
        }
        const Pathfinding::ExposureInfo s_Exposure = Pathfinding::EvaluateExposure(*s_PlayerPos, s_OutfitKey);
        const std::vector<Pathfinding::ObserverExposure> s_Observers = Pathfinding::EvaluateObservers(*s_PlayerPos, true);
        nlohmann::json s_ActiveObservers = nlohmann::json::array();
        int s_OccludedObservers = 0;
        for (const Pathfinding::ObserverExposure& s_Obs : s_Observers) {
            if (s_Obs.m_BeenOccluded) {
                ++s_OccludedObservers;
            }
            if (!s_Obs.m_InCone) {
                continue;
            }
            if (static_cast<int>(s_ActiveObservers.size()) < 8) {
                s_ActiveObservers.push_back({
                    { "name", s_Obs.m_Name },
                    { "is_guard", s_Obs.m_Guard },
                    { "is_enforcer", s_Obs.m_Enforcer },
                    { "distance", s_Obs.m_Distance },
                    { "risk", s_Obs.m_Risk },
                    { "vision_range_m", s_Obs.m_Range },
                    { "half_fov_deg", s_Obs.m_HalfFovDeg }
                });
            }
        }
        // Approaching enforcers (uses the motion tracker sampled by the frame tick).
        nlohmann::json s_ApproachingEnforcers = nlohmann::json::array();
        for (const NearbyActor& s_Actor : s_Actors) {
            if (!s_Actor.m_Alive || !s_Actor.m_IsEnforcer) {
                continue;
            }
            const ActorMotionInfo s_Motion = GetActorMotionInfo(std::to_string(GetActorEntityId(s_Actor.m_Actor)), s_Actor.m_Position, s_PlayerPos);
            if (!s_Motion.m_HasVel || !s_Motion.m_Approaching) {
                continue;
            }
            nlohmann::json s_Entry = {
                { "name", s_Actor.m_Name },
                { "outfit", s_Actor.m_OutfitTitle },
                { "distance", s_Actor.m_PlayerDistance },
                { "closing_speed_mps", s_Motion.m_ClosingSpeed },
                { "eta_to_player_seconds", s_Motion.m_ClosingSpeed > 0.05f ? s_Actor.m_PlayerDistance / s_Motion.m_ClosingSpeed : -1.0 }
            };
            s_ApproachingEnforcers.push_back(std::move(s_Entry));
            if (static_cast<int>(s_ApproachingEnforcers.size()) >= 8) {
                break;
            }
        }
        // Estimated safe window: how many seconds until any moving observer's vision cone
        // reaches the player if both keep their current velocity/facing (linear model).
        double s_SafeWindow = -1.0;
        bool s_SafeWindowCurrentCone = s_Exposure.m_InAnyCone;
        if (!s_SafeWindowCurrentCone) {
            double s_BestSeconds = 1e9;
            for (const Pathfinding::ObserverExposure& s_Obs : s_Observers) {
                const NearbyActor* s_Match = nullptr;
                for (const NearbyActor& s_Actor : s_Actors) {
                    if (!s_Actor.m_Alive) {
                        continue;
                    }
                    if (std::hypot(s_Actor.m_Position.x - s_Obs.m_Position.x, s_Actor.m_Position.y - s_Obs.m_Position.y) < 0.35f) {
                        s_Match = &s_Actor;
                        break;
                    }
                }
                if (!s_Match) {
                    continue;
                }
                const ActorMotionInfo s_Motion = GetActorMotionInfo(std::to_string(GetActorEntityId(s_Match->m_Actor)), s_Match->m_Position, s_PlayerPos);
                if (!s_Motion.m_HasVel || s_Motion.m_Speed < 0.3f) {
                    continue;
                }
                const float s_HalfFovCos = std::cos(s_Obs.m_HalfFovDeg * 0.017453292519943295f);
                for (double s_T = 0.5; s_T <= 12.0; s_T += 0.5) {
                    const float s_Fx = s_Obs.m_Position.x + s_Motion.m_Vel.x * static_cast<float>(s_T);
                    const float s_Fy = s_Obs.m_Position.y + s_Motion.m_Vel.y * static_cast<float>(s_T);
                    const float s_Dx = s_PlayerPos->x - s_Fx;
                    const float s_Dy = s_PlayerPos->y - s_Fy;
                    const float s_Dist = std::hypot(s_Dx, s_Dy);
                    if (s_Dist > s_Obs.m_Range || std::fabs(s_PlayerPos->z - s_Obs.m_Position.z) > 3.0f) {
                        continue;
                    }
                    const float s_Cos = s_Dist > 0.35f ? (s_Dx * s_Obs.m_Forward.x + s_Dy * s_Obs.m_Forward.y) / s_Dist : 1.0f;
                    if (s_Cos >= s_HalfFovCos) {
                        if (s_T < s_BestSeconds) {
                            s_BestSeconds = s_T;
                        }
                        break;
                    }
                }
            }
            if (s_BestSeconds < 1e8) {
                s_SafeWindow = s_BestSeconds;
            }
        }
        int s_WitnessesWithin6m = 0;
        for (const WitnessEntry& s_Entry : s_WitnessesAll) {
            if (s_Entry.m_Distance <= 6.0) {
                ++s_WitnessesWithin6m;
            }
        }
        nlohmann::json s_Witnesses = {
            { "radius", s_WitnessRadius },
            { "count", static_cast<int>(s_WitnessesAll.size()) },
            { "guards_nearby", s_GuardCount },
            { "enforcers_nearby", s_EnforcerCount },
            { "listed", std::move(s_WitnessList) },
            { "you_are_in_vision_cone", s_Exposure.m_InAnyCone },
            { "in_guard_cone", s_Exposure.m_InGuardCone },
            { "in_enforcer_cone", s_Exposure.m_InEnforcerCone },
            { "nearest_observer_distance", s_Exposure.m_NearestObserverDistance },
            { "top_observer", s_Exposure.m_TopObserver },
            { "exposure_risk", s_Exposure.m_Risk },
            { "active_observers", std::move(s_ActiveObservers) },
            { "occluded_observers", s_OccludedObservers },
            { "approaching_enforcers", std::move(s_ApproachingEnforcers) },
            { "estimated_safe_window_seconds", s_SafeWindowCurrentCone ? nlohmann::json(0.0) : (s_SafeWindow >= 0.0 ? nlohmann::json(s_SafeWindow) : nlohmann::json(nullptr)) },
            { "safe_window_basis", "Linear model: observer positions move with their tracked velocity and keep their current facing (ignores turning). 0 = you are in a vision cone now; null = no observer predicted to enter a cone within 12 s (or no motion samples yet)." },
            { "safe_to", {
                { "subdue", s_WitnessesWithin6m == 0 && !s_Exposure.m_InAnyCone },
                { "change_disguise", !s_Exposure.m_InAnyCone && (s_Exposure.m_NearestObserverDistance < 0.0f || s_Exposure.m_NearestObserverDistance > 5.0f) },
                { "poison", s_WitnessesWithin6m == 0 && !s_Exposure.m_InAnyCone },
                { "heuristic", true }
            } }
        };
        nlohmann::json s_Suspicion = {
            { "status", "clear" },
            { "hitman_in_vision", false },
            { "npc_question", false },
            { "npc_exclamation", false },
            { "disguise_suspicious", false },
            { "disguise_compromised", false },
            { "note", "Per-actor suspicion is not exposed by the SDK; these are the live game flags plus the enforcer/exposure data above. Check get_situation.alerts / hud_status or a screenshot." }
        };
        if (Globals::GameStatsManager) {
            const ZAIGameState& s_State = Globals::GameStatsManager->m_gameState;
            s_Suspicion["status"] = SituationStatus(s_State);
            s_Suspicion["hitman_in_vision"] = static_cast<bool>(s_State.m_bHitmanInVision);
            s_Suspicion["npc_question"] = static_cast<bool>(s_State.m_bNPCHasQuestionMark);
            s_Suspicion["npc_exclamation"] = static_cast<bool>(s_State.m_bNPCHasExclamationMark);
            s_Suspicion["disguise_suspicious"] = static_cast<bool>(s_State.m_bDisguiseSuspicious);
            s_Suspicion["disguise_compromised"] = static_cast<bool>(s_State.m_bDisguiseBroken || s_State.m_bDisguiseSuspicious || s_State.m_bDisguiseDirty || s_State.m_bDisguiseBeingInvestigated);
        }
        if (s_TrespassingNow) {
            s_Hint = "TRESPASSING: your current outfit is not allowed here (live game flag). Leave the zone or change into a matching outfit. " + s_Hint;
        }
        if (s_Exposure.m_InEnforcerCone) {
            s_Hint = "EXPOSED to an enforcer who can see through your disguise (top observer: " + s_Exposure.m_TopObserver + "). Break line of sight or wait. " + s_Hint;
        }
        return {
            { "ok", true },
            { "radius", s_Radius },
            { "player_position", Vec3Json(*s_PlayerPos) },
            { "player_outfit", {
                { "title", s_PlayerOutfitTitle }, { "name", s_PlayerOutfitName }, { "ai_category", s_PlayerCategory },
                { "outfit_type", s_PlayerType }, { "authority_figure", s_PlayerAuthority }
            } },
            { "same_outfit_actors_within_radius", s_SameOutfitCount },
            { "guard_outfits_within_radius", s_GuardCount },
            { "enforcers_within_radius", s_EnforcerCount },
            { "trespass_risk", std::move(s_TrespassRisk) },
            { "witnesses", std::move(s_Witnesses) },
            { "suspicion", std::move(s_Suspicion) },
            { "outfit_groups_within_radius", std::move(s_OutfitGroups) },
            { "actors_within_radius", std::move(s_Nearby) },
            { "hint", s_Hint }
        };
    }

    struct PendingKeyTap {
        uint64_t m_AtMs = 0;
        std::string m_Key;
        uint64_t m_HoldMs = 110;
    };
    std::vector<PendingKeyTap> g_PendingKeyTaps;

    nlohmann::json ToolInteractWithCurrentPrompt(const nlohmann::json& p_Args) {
        const double s_MaxDistance = ToolArgs::Number(p_Args, "max_distance", false, 3.0);
        const nlohmann::json s_Prompts = GameplayTools::GetInteractionPromptJson(s_MaxDistance, 6, true);
        const nlohmann::json s_Primary = s_Prompts.contains("primary") ? s_Prompts["primary"] : nlohmann::json(nullptr);
        if (!s_Primary.is_object()) {
            return {
                { "ok", false },
                { "error", "no_prompt_in_range" },
                { "hint", "No interaction candidate is in front of you right now (heuristic prompt reader). Move closer or take a screenshot to see the HUD prompt." }
            };
        }
        const std::string s_Prompt = s_Primary.value("prompt", "");
        const std::string s_Key = s_Primary.value("key", "");
        if (s_Key.empty()) {
            return { { "ok", false }, { "error", "no_key_for_prompt" }, { "prompt", s_Primary } };
        }
        if (!InputTools::EnsureForeground(true)) {
            return {
                { "ok", false },
                { "error", "not_foreground" },
                { "prompt", s_Primary },
                { "hint", "The HITMAN window is not in the foreground; call focus_game first (if that is okay for the user)." }
            };
        }
        const std::string s_PromptLower = ToLower(s_Prompt);
        const std::string s_KeySequence = s_Primary.value("key_sequence", "");
        const uint64_t s_Now = GetTickCount64();
        uint64_t s_HoldMs = 120;
        bool s_SequencePending = false;
        if (s_PromptLower.find("dump") != std::string::npos) {
            s_HoldMs = 1900; // [G] DUMP must be held ~1.8 s
        }
        const bool s_Tapped = InputTools::InjectKeyTap(s_Key.c_str(), s_HoldMs, true);
        if (s_Tapped && !s_KeySequence.empty() && s_KeySequence.find("enter") != std::string::npos) {
            g_PendingKeyTaps.push_back({ s_Now + 400, "enter", 120 });
            if (s_KeySequence.find("g") != std::string::npos && s_Key != "g") {
                g_PendingKeyTaps.push_back({ s_Now + 180, "g", 120 });
            }
            s_SequencePending = true;
        }
        return {
            { "ok", s_Tapped },
            { "prompt", s_Primary },
            { "key_pressed", s_Key },
            { "hold_ms", s_HoldMs },
            { "key_sequence", s_KeySequence },
            { "sequence_pending", s_SequencePending },
            { "note", "Presses the suggested key for the current prompt candidate (heuristic focus, not the exact HUD focus). Dump prompts hold G ~1.9 s; Unlock taps G then Enter ~0.4 s later (scheduled from the frame tick). Verify the result with get_situation / screenshot." }
        };
    }

    // Deferred Q taps for subdue_actor: after positioning behind the NPC the game needs a
    // moment to show the SUBDUE prompt, and completing the chokehold requires mashing Q
    // several times (first press grabs, further presses knock the NPC out).
    bool g_SubduePending = false;
    uint64_t g_SubdueNextTapAtMs = 0;
    uint64_t g_SubdueHoldMs = 100;
    uint64_t g_SubdueTapIntervalMs = 170;
    int g_SubdueTapsRemaining = 0;

    nlohmann::json ToolSubdueActor(const nlohmann::json& p_Args) {
        ZActor* s_Actor = ToolArgs::Has(p_Args, "actor_id") || ToolArgs::Has(p_Args, "actor_name")
            ? FindActorOrThrow(p_Args, "actor_id", "actor_name")
            : FindActorOrThrow(p_Args, "id", "name");
        const double s_WitnessRadius = ToolArgs::Number(p_Args, "witness_radius", false, 8.0);
        const bool s_DryRun = ToolArgs::Bool(p_Args, "dry_run", false, false);

        // Witness analysis: who is close enough to see/hear the takedown?
        const std::optional<SVector3> s_PlayerPos = TryGetPlayerPosition();
        const std::vector<NearbyActor> s_Actors = CollectActiveActors(s_PlayerPos);
        size_t s_TargetIndex = s_Actors.size();
        for (size_t i = 0; i < s_Actors.size(); ++i) {
            if (s_Actors[i].m_Actor == s_Actor) {
                s_TargetIndex = i;
                break;
            }
        }
        nlohmann::json s_Witnesses = nlohmann::json::array();
        double s_NearestOther = (std::numeric_limits<double>::max)();
        double s_NearestGuard = (std::numeric_limits<double>::max)();
        if (s_TargetIndex < s_Actors.size()) {
            s_Witnesses = WitnessesJson(s_Actors, s_TargetIndex, s_WitnessRadius, s_NearestOther, s_NearestGuard);
        }
        const bool s_Isolated = s_NearestOther > s_WitnessRadius;
        nlohmann::json s_Analysis = {
            { "witness_radius", s_WitnessRadius },
            { "isolated", s_Isolated },
            { "nearest_other_actor_distance", FiniteOrSentinel(s_NearestOther) },
            { "nearest_guard_distance", FiniteOrSentinel(s_NearestGuard) },
            { "witness_count_within_radius", static_cast<int>(s_Witnesses.size()) },
            { "witnesses_within_radius", s_Witnesses }
        };
        if (s_DryRun) {
            return {
                { "ok", true },
                { "dry_run", true },
                { "actor", ActorStateJson(s_Actor) },
                { "analysis", s_Analysis },
                { "note", "dry_run: nothing was moved or pressed. If analysis.isolated is true, subdue_actor should be safe from witnesses; otherwise wait for people to walk away or lure them off, or pick another target." }
            };
        }
        if (!InputTools::EnsureForeground(true)) {
            throw ToolArgs::Error("The HITMAN window is not in the foreground, so the subdue input cannot be injected. Call focus_game to bring the game to the front (if that is okay for the user), focus the game window yourself, or set steal_focus = true in hitmanmcp.ini.");
        }
        const bool s_Teleport = ToolArgs::Bool(p_Args, "teleport", false, false);
        const double s_Distance = ToolArgs::Number(p_Args, "distance", false, 0.85);
        const int64_t s_HoldMs = ToolArgs::ClampedInt(p_Args, "hold_ms", 100, 30, 5000);
        const int64_t s_DelayMs = ToolArgs::ClampedInt(p_Args, "delay_ms", 500, 0, 5000);
        const int64_t s_Taps = ToolArgs::ClampedInt(p_Args, "taps", 18, 1, 80);
        const int64_t s_TapIntervalMs = ToolArgs::ClampedInt(p_Args, "tap_interval_ms", 170, 60, 2000);

        nlohmann::json s_TeleportInfo = nullptr;
        if (s_Teleport) {
            auto s_Local = SDK()->GetLocalPlayer();
            ZSpatialEntity* s_PlayerSpatial = (s_Local && s_Local.m_entityRef)
                ? s_Local.m_entityRef.QueryInterface<ZSpatialEntity>()
                : nullptr;
            ZEntityRef s_ActorRef;
            s_Actor->GetID(s_ActorRef);
            ZSpatialEntity* s_ActorSpatial = s_ActorRef ? s_ActorRef.QueryInterface<ZSpatialEntity>() : nullptr;
            if (!s_PlayerSpatial || !s_ActorSpatial) {
                throw ToolArgs::Error("Player or actor has no spatial interface; cannot position behind the actor.");
            }
            SMatrix s_Matrix = s_ActorSpatial->GetObjectToWorldMatrix();
            SVector3 s_Forward(-s_Matrix.YAxis.x, -s_Matrix.YAxis.y, -s_Matrix.YAxis.z);
            const float s_Length = std::sqrt(s_Forward.x * s_Forward.x + s_Forward.y * s_Forward.y + s_Forward.z * s_Forward.z);
            if (s_Length > 1e-4f) {
                s_Forward = s_Forward / s_Length;
            }
            const float s_Px = s_Matrix.Trans.x - s_Forward.x * static_cast<float>(s_Distance);
            const float s_Py = s_Matrix.Trans.y - s_Forward.y * static_cast<float>(s_Distance);
            const float s_Pz = s_Matrix.Trans.z;
            // Keep the actor's facing rotation so the player looks straight at the NPC's back.
            s_Matrix.Trans = float4(s_Px, s_Py, s_Pz, 1.0f);
            s_PlayerSpatial->SetObjectToWorldMatrixFromEditor(s_Matrix);
            s_TeleportInfo = {
                { "position", { { "x", s_Px }, { "y", s_Py }, { "z", s_Pz } } },
                { "distance", s_Distance }
            };
        }

        // Q must be tapped repeatedly to finish a subdue (first tap grabs the NPC, further
        // taps complete the knockout). The first tap can be sent immediately when not
        // teleporting; the rest are paced from Tick(), or all are deferred by delay_ms.
        g_SubduePending = false;
        bool s_Tapped = false;
        uint64_t s_TapDelay = 0;
        const uint64_t s_Now = GetTickCount64();
        g_SubdueHoldMs = static_cast<uint64_t>(s_HoldMs);
        g_SubdueTapIntervalMs = static_cast<uint64_t>(s_TapIntervalMs);
        int s_TapsScheduled = static_cast<int>(s_Taps);
        if (s_Teleport && s_DelayMs > 0) {
            g_SubduePending = true;
            g_SubdueNextTapAtMs = s_Now + static_cast<uint64_t>(s_DelayMs);
            g_SubdueTapsRemaining = s_TapsScheduled;
            s_TapDelay = static_cast<uint64_t>(s_DelayMs);
        }
        else {
            s_Tapped = InputTools::InjectKeyTap("q", static_cast<uint64_t>(s_HoldMs), true);
            if (s_TapsScheduled > 1) {
                g_SubduePending = true;
                g_SubdueNextTapAtMs = s_Now + g_SubdueTapIntervalMs;
                g_SubdueTapsRemaining = s_TapsScheduled - 1;
            }
        }
        return {
            { "ok", true },
            { "tapped_key", "q" },
            { "tap_sent", s_Tapped },
            { "taps_scheduled", s_TapsScheduled },
            { "tap_interval_ms", s_TapIntervalMs },
            { "tap_deferred_ms", s_TapDelay },
            { "teleported", s_Teleport },
            { "teleport", s_TeleportInfo },
            { "actor_before", ActorStateJson(s_Actor) },
            { "analysis", s_Analysis },
            { "note", "Subdue plays out asynchronously: Q is tapped 'taps' times (default 18) every tap_interval_ms (first tap delayed by delay_ms after a teleport so the SUBDUE prompt appears) because finishing a chokehold needs repeated Q presses. Wait a few seconds (total ~ taps*interval + 1.5s), then call get_actor to confirm 'pacified'. If analysis.isolated is false there are witnesses nearby and the knockout will likely be noticed. If a popup interrupts the animation, press enter and call subdue_actor again. Pass teleport=true only if the user allowed cheats (it jumps behind the NPC)." }
        };
    }

    nlohmann::json ToolReviveActor(const nlohmann::json& p_Args) {
        if (!Functions::ZActor_ReviveActor) {
            throw ToolArgs::Error("ZActor_ReviveActor is not available.");
        }
        ZActor* s_Actor = ToolArgs::Has(p_Args, "actor_id") || ToolArgs::Has(p_Args, "actor_name")
            ? FindActorOrThrow(p_Args, "actor_id", "actor_name")
            : FindActorOrThrow(p_Args, "id", "name");
        Functions::ZActor_ReviveActor->Call(s_Actor);
        return {
            { "ok", true },
            { "actor", ActorStateJson(s_Actor) }
        };
    }

    nlohmann::json ToolListItems(const nlohmann::json& p_Args) {
        if (!Globals::EntityManager) {
            throw ToolArgs::Error("Entity manager is not available yet.");
        }
        const std::string s_Query = ToLower(ToolArgs::String(p_Args, "query", false));
        const bool s_HasMaxDistance = ToolArgs::Has(p_Args, "max_distance");
        const double s_MaxDistance = s_HasMaxDistance ? ToolArgs::Number(p_Args, "max_distance", true) : 0.0;
        const int s_Limit = static_cast<int>(ToolArgs::ClampedInt(p_Args, "limit", 50, 1, 1000));
        const std::optional<SVector3> s_PlayerPos = TryGetPlayerPosition();

        struct ItemInfo {
            double m_Distance = (std::numeric_limits<double>::max)();
            nlohmann::json m_Json;
        };
        std::vector<ItemInfo> s_Items;
        int s_TotalItems = 0;
        int s_TotalMatching = 0;

        for (const auto& s_Pair : Globals::EntityManager->m_Entities) {
            const ZEntityRef& s_Ref = s_Pair.second;
            if (!s_Ref) {
                continue;
            }
            ZHM5Item* s_Item = s_Ref.QueryInterface<ZHM5Item>();
            if (!s_Item) {
                continue;
            }
            ++s_TotalItems;
            std::string s_TitleRaw;
            std::string s_ItemId;
            bool s_Illegal = false;
            bool s_Holdable = false;
            // Only IFirearm is a gun. IItemWeapon is also implemented by melee weapons
            // (e.g. Fiber Wire), which must NOT be treated as firearms.
            const bool s_Firearm = s_Ref.QueryInterface<IFirearm>() != nullptr;
            if (const ZItemConfigDescriptor* s_Desc = s_Item->m_pItemConfigDescriptor) {
                s_TitleRaw = ToStd(s_Desc->m_sTitle);
                s_ItemId = GuidToString(s_Desc->m_ItemID);
                s_Illegal = IsItemIllegal(s_Desc);
                s_Holdable = IsItemHoldable(s_Desc);
            }
            const std::string s_Title = PrettyItemTitle(s_TitleRaw);
            if (!s_Query.empty()) {
                const std::string s_Haystack = ToLower(s_Title + "\n" + s_TitleRaw + "\n" + s_ItemId);
                if (s_Haystack.find(s_Query) == std::string::npos) {
                    continue;
                }
            }
            SVector3 s_Position{};
            const bool s_HasPosition = GetEntityPosition(s_Ref, s_Position);
            double s_Distance = (std::numeric_limits<double>::max)();
            if (s_HasPosition && s_PlayerPos.has_value()) {
                const double s_Dx = static_cast<double>(s_Position.x) - s_PlayerPos->x;
                const double s_Dy = static_cast<double>(s_Position.y) - s_PlayerPos->y;
                const double s_Dz = static_cast<double>(s_Position.z) - s_PlayerPos->z;
                s_Distance = std::sqrt(s_Dx * s_Dx + s_Dy * s_Dy + s_Dz * s_Dz);
            }
            if (s_HasMaxDistance && s_Distance > s_MaxDistance) {
                continue;
            }
            ++s_TotalMatching;
            nlohmann::json s_Json = {
                { "id", std::to_string(GetEntityId(s_Ref)) },
                { "title", s_Title },
                { "item_id", s_ItemId },
                { "has_owner", static_cast<bool>(s_Item->m_pOwner) },
                { "illegal", s_Illegal },
                { "holdable", s_Holdable },
                { "firearm", s_Firearm }
            };
            if (s_Title != s_TitleRaw) {
                s_Json["title_raw"] = s_TitleRaw;
            }
            if (s_HasPosition) {
                s_Json["position"] = Vec3Json(s_Position);
            }
            if (s_PlayerPos.has_value() && s_HasPosition) {
                s_Json["distance"] = s_Distance;
            }
            s_Items.push_back({ s_Distance, std::move(s_Json) });
        }

        std::sort(s_Items.begin(), s_Items.end(), [](const ItemInfo& p_A, const ItemInfo& p_B) {
            return p_A.m_Distance < p_B.m_Distance;
        });
        nlohmann::json s_List = nlohmann::json::array();
        for (const auto& s_Info : s_Items) {
            if (static_cast<int>(s_List.size()) >= s_Limit) {
                break;
            }
            s_List.push_back(s_Info.m_Json);
        }
        return {
            { "ok", true },
            { "total_items", s_TotalItems },
            { "total_matching", s_TotalMatching },
            { "count", static_cast<int>(s_List.size()) },
            { "items", std::move(s_List) }
        };
    }

    const char* ActionTypeFlagsText(const int32_t p_Value) {
        // EActionType is a bitmask of AT_* flags.
        static const std::pair<int32_t, const char*> s_Names[] = {
            { 1, "opendoor" }, { 2, "closedoor" }, { 4, "pickup" }, { 8, "generic" }, { 16, "remote" },
            { 32, "outfit" }, { 64, "clothbundle" }, { 128, "dragbody" }, { 256, "retrieve_from_container" },
            { 1024, "hero_movement" }, { 2048, "swapitem" }, { 4096, "dumpbody" }, { 8192, "coup_de_grace" },
            { 16384, "interaction_group" }, { 32768, "use_normal" }, { 65536, "stashpoint_pickup" },
            { 131072, "enter_closet" }, { 262144, "exit_closet" }, { 524288, "enter_safezone" },
            { 1048576, "exit_safezone" }, { 2097152, "cancel" }, { 4194304, "container_flush_body" },
            { 16777216, "place_item_in_container" }, { 33554432, "use_down" }, { 67108864, "use_hold" },
            { 134217728, "context_action" }, { 268435456, "interruptible_tap" }, { 536870912, "item_container" },
            { 1073741824, "use_quick" }
        };
        static thread_local std::string s_Buffer;
        s_Buffer.clear();
        int32_t s_Remaining = p_Value;
        if (s_Remaining < 0) {
            s_Buffer = "item_interaction";
            s_Remaining &= 0x7fffffff;
            if (s_Remaining != 0) s_Buffer += "|";
        }
        for (const auto& s_Entry : s_Names) {
            if ((s_Remaining & s_Entry.first) != 0) {
                if (!s_Buffer.empty()) s_Buffer += "|";
                s_Buffer += s_Entry.second;
                s_Remaining &= ~s_Entry.first;
            }
        }
        if (s_Remaining != 0) {
            if (!s_Buffer.empty()) s_Buffer += "|";
            s_Buffer += std::to_string(s_Remaining);
        }
        if (s_Buffer.empty()) return "invalid";
        return s_Buffer.c_str();
    }

    const char* InputActionFlagName(const int p_Value) {
        switch (p_Value) {
            case 0: return "Perform";
            case 8: return "Pickup";
            case 17: return "Door";
            case 40: return "ActivatePropQuick";
            case 41: return "ActivateProp";
            case 43: return "ActivatePropHold";
            case 44: return "ActivatePropSecondary";
            case 56: return "CloseCombat";
            case 57: return "Fiberwire";
            case 64: return "ShowItem";
            case 65: return "Reload";
            case 68: return "TakeDisguise";
            case 70: return "DragDropBody";
            case 72: return "DumpBody";
            case 74: return "SneakToggle";
            case 76: return "ActivateRun";
            case 78: return "InstinctMode";
            case 80: return "Throw";
            default: return nullptr;
        }
    }

    std::string InputActionFlagText(const int p_Value) {
        if (const char* s_Name = InputActionFlagName(p_Value)) {
            return s_Name;
        }
        return "input_" + std::to_string(p_Value);
    }

    nlohmann::json SubactionJson(const ZSubaction* p_Sub) {
        nlohmann::json s_Json = {
            { "prompt", ToStd(p_Sub->m_sPromptText) },
            { "prompt_passive", ToStd(p_Sub->m_sPromptTextPassive) },
            { "description", ToStd(p_Sub->m_sPromptDescriptionText) },
            { "input_action", static_cast<int32_t>(p_Sub->m_eInputAction) },
            { "input_action_name", InputActionFlagText(static_cast<int>(p_Sub->m_eInputAction)) },
            { "action_type", static_cast<int32_t>(p_Sub->m_eActionType) },
            { "action_type_name", ActionTypeFlagsText(static_cast<int32_t>(p_Sub->m_eActionType)) },
            { "any_angle", static_cast<bool>(p_Sub->m_bCanBeOperatedFromAnyAngle) },
            { "has_usable_condition", static_cast<bool>(p_Sub->m_rUsableCondition) },
            { "has_visible_condition", static_cast<bool>(p_Sub->m_rVisibleCondition) },
            { "has_ready_condition", static_cast<bool>(p_Sub->m_rReadyCondition) }
        };
        if (p_Sub->m_bOverrideInteractionRange) {
            s_Json["override_range"] = p_Sub->m_fOverrideInteractionRangeValue;
        }
        auto s_AddCondition = [&s_Json](const char* p_Key, const ZEntityRef& p_Ref) {
            if (!p_Ref) {
                return;
            }
            const nlohmann::json s_Desc = ReflectionTools::DescribeEntityRef(p_Ref, 8);
            if (s_Desc.is_object()) {
                s_Json[p_Key] = {
                    { "type", s_Desc.value("type", "") },
                    { "properties", s_Desc.value("properties", nlohmann::json::object()) }
                };
            }
        };
        s_AddCondition("usable_condition", p_Sub->m_rUsableCondition.m_entityRef);
        s_AddCondition("visible_condition", p_Sub->m_rVisibleCondition.m_entityRef);
        s_AddCondition("ready_condition", p_Sub->m_rReadyCondition.m_entityRef);
        SVector3 s_Pos{};
        if (p_Sub->m_rContextLocation.m_entityRef && GetEntityPosition(p_Sub->m_rContextLocation.m_entityRef, s_Pos)) {
            s_Json["context_position"] = Vec3Json(s_Pos);
        }
        if (p_Sub->m_Object && GetEntityPosition(p_Sub->m_Object, s_Pos)) {
            s_Json["object_id"] = std::to_string(GetEntityId(p_Sub->m_Object));
            s_Json["object_position"] = Vec3Json(s_Pos);
        }
        return s_Json;
    }

    nlohmann::json ToolListActions(const nlohmann::json& p_Args) {
        if (!Globals::HM5ActionManager) {
            throw ToolArgs::Error("Action manager is not available yet.");
        }
        const std::string s_Query = ToLower(ToolArgs::String(p_Args, "query", false));
        const bool s_HasMaxDistance = ToolArgs::Has(p_Args, "max_distance");
        const double s_MaxDistance = s_HasMaxDistance ? ToolArgs::Number(p_Args, "max_distance", true) : 0.0;
        const int s_Limit = static_cast<int>(ToolArgs::ClampedInt(p_Args, "limit", 50, 1, 2000));
        const bool s_IncludeSubactions = ToolArgs::Bool(p_Args, "include_subactions", false, false);
        const std::optional<SVector3> s_PlayerPos = TryGetPlayerPosition();
        const auto& s_Actions = Globals::HM5ActionManager->m_Actions;

        struct ActionInfo {
            double m_Distance = (std::numeric_limits<double>::max)();
            nlohmann::json m_Json;
        };
        std::vector<ActionInfo> s_Results;
        int s_TotalMatching = 0;

        for (size_t i = 0; i < static_cast<size_t>(s_Actions.size()); ++i) {
            ZHM5Action* s_Action = s_Actions[i];
            if (!s_Action) {
                continue;
            }
            const std::string s_Name = ToStd(s_Action->m_sActionName);
            const std::string s_DefaultItem = ToStd(s_Action->m_sDefaultItemName);
            const size_t s_SubCount = static_cast<size_t>(s_Action->m_aSubactions.size());
            nlohmann::json s_Subs = nlohmann::json::array();
            std::string s_PromptHaystack;
            std::string s_FirstPrompt;
            std::string s_FirstDescription;
            SVector3 s_FallbackPos{};
            bool s_HasFallbackPos = false;
            for (size_t j = 0; j < s_SubCount; ++j) {
                const ZSubaction* s_Sub = s_Action->m_aSubactions[j].m_pInterfaceRef;
                if (!s_Sub) {
                    continue;
                }
                const std::string s_SubPrompt = ToStd(s_Sub->m_sPromptText);
                const std::string s_SubDesc = ToStd(s_Sub->m_sPromptDescriptionText);
                if (s_FirstPrompt.empty() && !s_SubPrompt.empty()) {
                    s_FirstPrompt = s_SubPrompt;
                }
                if (s_FirstDescription.empty() && !s_SubDesc.empty()) {
                    s_FirstDescription = s_SubDesc;
                }
                s_PromptHaystack += "\n" + s_SubPrompt + "\n" + s_SubDesc;
                if (!s_HasFallbackPos) {
                    if (s_Sub->m_rContextLocation.m_entityRef && GetEntityPosition(s_Sub->m_rContextLocation.m_entityRef, s_FallbackPos)) {
                        s_HasFallbackPos = true;
                    }
                    else if (s_Sub->m_Object && GetEntityPosition(s_Sub->m_Object, s_FallbackPos)) {
                        s_HasFallbackPos = true;
                    }
                }
                if (s_IncludeSubactions) {
                    s_Subs.push_back(SubactionJson(s_Sub));
                }
            }
            if (!s_Query.empty()) {
                const std::string s_Haystack = ToLower(s_Name + "\n" + s_DefaultItem + s_PromptHaystack);
                if (s_Haystack.find(s_Query) == std::string::npos) {
                    continue;
                }
            }
            SVector3 s_Position{};
            bool s_HasPosition = false;
            if (s_Action->m_Object) {
                s_HasPosition = GetEntityPosition(s_Action->m_Object, s_Position);
            }
            if (!s_HasPosition && s_Action->m_3dPromptPosition.m_entityRef) {
                s_HasPosition = GetEntityPosition(s_Action->m_3dPromptPosition.m_entityRef, s_Position);
            }
            if (!s_HasPosition && s_HasFallbackPos) {
                s_Position = s_FallbackPos;
                s_HasPosition = true;
            }
            double s_Distance = (std::numeric_limits<double>::max)();
            if (s_HasPosition && s_PlayerPos.has_value()) {
                const double s_Dx = static_cast<double>(s_Position.x) - s_PlayerPos->x;
                const double s_Dy = static_cast<double>(s_Position.y) - s_PlayerPos->y;
                const double s_Dz = static_cast<double>(s_Position.z) - s_PlayerPos->z;
                s_Distance = std::sqrt(s_Dx * s_Dx + s_Dy * s_Dy + s_Dz * s_Dz);
            }
            if (s_HasMaxDistance && s_Distance > s_MaxDistance) {
                continue;
            }
            ++s_TotalMatching;
            nlohmann::json s_Json = {
                { "action", s_Name },
                { "default_item", s_DefaultItem },
                { "prompt", s_FirstPrompt },
                { "description", s_FirstDescription },
                { "object_id", std::to_string(GetEntityId(s_Action->m_Object)) },
                { "action_type", static_cast<int32_t>(s_Action->m_eActionType) },
                { "action_type_name", ActionTypeFlagsText(static_cast<int32_t>(s_Action->m_eActionType)) },
                { "visible", static_cast<bool>(s_Action->m_bVisible) },
                { "subaction_count", static_cast<int>(s_SubCount) }
            };
            if (s_HasPosition) {
                s_Json["position"] = Vec3Json(s_Position);
            }
            SVector3 s_PromptPos{};
            if (s_Action->m_3dPromptPosition.m_entityRef && GetEntityPosition(s_Action->m_3dPromptPosition.m_entityRef, s_PromptPos)) {
                s_Json["prompt_position"] = Vec3Json(s_PromptPos);
            }
            if (s_PlayerPos.has_value() && s_HasPosition) {
                s_Json["distance"] = s_Distance;
            }
            if (s_IncludeSubactions) {
                s_Json["subactions"] = std::move(s_Subs);
            }
            s_Results.push_back({ s_Distance, std::move(s_Json) });
        }

        std::sort(s_Results.begin(), s_Results.end(), [](const ActionInfo& p_A, const ActionInfo& p_B) {
            return p_A.m_Distance < p_B.m_Distance;
        });
        nlohmann::json s_List = nlohmann::json::array();
        for (const auto& s_Info : s_Results) {
            if (static_cast<int>(s_List.size()) >= s_Limit) {
                break;
            }
            s_List.push_back(s_Info.m_Json);
        }
        return {
            { "ok", true },
            { "total_actions", static_cast<int>(s_Actions.size()) },
            { "total_matching", s_TotalMatching },
            { "count", static_cast<int>(s_List.size()) },
            { "actions", std::move(s_List) }
        };
    }

    std::string EntityTypeNameSimple(const ZEntityRef& p_Entity) {
        if (!p_Entity || !p_Entity->GetType() || !p_Entity->GetType()->m_pInterfaceData) {
            return {};
        }
        for (const auto& s_Interface : *p_Entity->GetType()->m_pInterfaceData) {
            if (!s_Interface.m_Type || !s_Interface.m_Type->GetTypeInfo() || !s_Interface.m_Type->GetTypeInfo()->pszTypeName) {
                continue;
            }
            const char* s_Name = s_Interface.m_Type->GetTypeInfo()->pszTypeName;
            if (std::strcmp(s_Name, "ZEntity") != 0 && std::strcmp(s_Name, "void") != 0) {
                return s_Name;
            }
        }
        return {};
    }

    bool IsReadableMemoryRange(const void* p_Address, const size_t p_Size) {
        if (p_Address == nullptr || p_Size == 0) {
            return false;
        }
        MEMORY_BASIC_INFORMATION s_Info{};
        if (VirtualQuery(p_Address, &s_Info, sizeof(s_Info)) == 0) {
            return false;
        }
        if (s_Info.State != MEM_COMMIT || (s_Info.Protect & PAGE_GUARD) != 0 || (s_Info.Protect & PAGE_NOACCESS) != 0) {
            return false;
        }
        const uintptr_t s_Start = reinterpret_cast<uintptr_t>(p_Address);
        const uintptr_t s_End = reinterpret_cast<uintptr_t>(s_Info.BaseAddress) + s_Info.RegionSize;
        return s_Start + p_Size <= s_End;
    }

    // Item config flags inside ZItemConfigDescriptor::m_ItemConfig (HITMAN 3 build 3.300.1.0).
    // SItemConfig starts at descriptor + 0x50 (right after m_sTitle); in its padded region
    // byte +0xAA is the "Illegal Item" badge flag (red HUD tag; true for ICA Remote Explosive,
    // Flash Grenade and pistols, false for Coin/Camera/Lockpick/Fiber Wire/Detonator) and
    // byte +0xAB marks items that can be held/equipped (false for e.g. Detonator/Camera).
    bool ItemConfigFlag(const ZItemConfigDescriptor* p_Desc, const size_t p_ConfigOffset) {
        if (p_Desc == nullptr || !IsReadableMemoryRange(p_Desc, 0x100)) {
            return false;
        }
        const auto* s_Config = reinterpret_cast<const uint8_t*>(p_Desc) + 0x50;
        return s_Config[p_ConfigOffset] != 0;
    }

    bool IsItemIllegal(const ZItemConfigDescriptor* p_Desc) {
        return ItemConfigFlag(p_Desc, 0xAA);
    }

    bool IsItemHoldable(const ZItemConfigDescriptor* p_Desc) {
        return ItemConfigFlag(p_Desc, 0xAB);
    }

    const char* AmmoTypeName(const int p_Type) {
        switch (p_Type) {
            case 0: return "gun"; case 1: return "revolver"; case 2: return "smg"; case 3: return "rifle";
            case 4: return "shotgun"; case 5: return "sniper"; case 6: return "mg"; case 7: return "rpg";
            case 8: return "fake"; case 9: return "harmless"; case 10: return "light_pistol";
            case 11: return "dart_tranquilizer"; case 12: return "dart_emetic"; case 13: return "dart_cure";
            case 14: return "shotgun_beanbag"; case 15: return "22lr"; case 16: return "air_pellet";
            default: return "unknown";
        }
    }

    struct HeldItemState {
        bool m_FoundController = false;
        bool m_HasItem = false;
        bool m_IsFirearm = false;
        uint64_t m_EntityId = 0;
        std::string m_Title;
        std::string m_ItemId;
        int m_ItemType = -1;
        bool m_Illegal = false;
        bool m_Holdable = false;
        GameplayTools::HeldFirearmInfo m_Firearm;
    };

    // The item currently in the player's hand is tracked by ZCharacterSubcontrollerHands,
    // which holds a ZEntityRef to the held ZHM5Item at offset 0xd8 (null when both hands are
    // empty / the item is holstered in inventory or on the back).
    HeldItemState ReadHeldItem() {
        HeldItemState s_Out;
        IModSDK* s_Sdk = SDK();
        if (s_Sdk == nullptr) {
            return s_Out;
        }
        const TEntityRef<ZHitman5> s_Local = s_Sdk->GetLocalPlayer();
        if (!s_Local || !s_Local.m_pInterfaceRef || !s_Local.m_entityRef) {
            return s_Out;
        }
        ZHitman5* s_Hitman = s_Local.m_pInterfaceRef;
        ZCharacter* s_Char = s_Hitman->m_pCharacter.m_pInterfaceRef;
        if (s_Char == nullptr || !IsReadableMemoryRange(s_Char, sizeof(ZCharacter))) {
            return s_Out;
        }
        ZCharacterSubcontrollerContainer* s_Container = s_Char->m_rSubcontrollerContainer.m_pInterfaceRef;
        if (s_Container == nullptr || !IsReadableMemoryRange(s_Container, 0x1D8)) {
            return s_Out;
        }
        void* s_Hands = nullptr;
        for (const auto& s_CtrlRef : s_Container->m_aReferencedControllers) {
            if (s_CtrlRef.m_pInterfaceRef == nullptr) {
                continue;
            }
            if (EntityTypeNameSimple(s_CtrlRef.m_entityRef) == "ZCharacterSubcontrollerHands") {
                s_Hands = s_CtrlRef.m_pInterfaceRef;
                break;
            }
        }
        if (s_Hands == nullptr || !IsReadableMemoryRange(s_Hands, 0x100)) {
            return s_Out;
        }
        s_Out.m_FoundController = true;
        uint64_t s_HandObj = 0;
        std::memcpy(&s_HandObj, reinterpret_cast<const uint8_t*>(s_Hands) + 0xd8, sizeof(s_HandObj));
        if (s_HandObj == 0 || !IsReadableMemoryRange(reinterpret_cast<const void*>(s_HandObj), 0x10)) {
            return s_Out;
        }
        ZEntityRef s_Ref{};
        std::memcpy(&s_Ref, &s_HandObj, sizeof(s_Ref));
        ZHM5Item* s_Item = s_Ref.QueryInterface<ZHM5Item>();
        if (s_Item == nullptr) {
            return s_Out;
        }
        s_Out.m_HasItem = true;
        s_Out.m_EntityId = GetEntityId(s_Ref);
        s_Out.m_IsFirearm = s_Ref.QueryInterface<IFirearm>() != nullptr;
        if (IFirearm* s_Firearm = s_Ref.QueryInterface<IFirearm>()) {
            GameplayTools::HeldFirearmInfo& s_Ammo = s_Out.m_Firearm;
            s_Ammo.m_Valid = true;
            s_Ammo.m_BulletsInMagazine = static_cast<int>(s_Firearm->GetBulletsInMagazine());
            s_Ammo.m_MagazineCapacity = static_cast<int>(s_Firearm->GetMagazineCapacity());
            s_Ammo.m_AmmoType = static_cast<int>(s_Firearm->GetAmmoType());
            s_Ammo.m_InfiniteAmmo = s_Hitman->IsInfiniteAmmoEnabled();
            const TEntityRef<IFirearm> s_FirearmRef(s_Ref);
            if (s_FirearmRef) {
                s_Ammo.m_AmmoInPocket = static_cast<int>(s_Hitman->GetAmmoInPocketFor(s_FirearmRef));
            }
        }
        if (const ZItemConfigDescriptor* s_Desc = s_Item->m_pItemConfigDescriptor) {
            s_Out.m_Title = ToStd(s_Desc->m_sTitle);
            s_Out.m_ItemId = GuidToString(s_Desc->m_ItemID);
            s_Out.m_ItemType = static_cast<int>(s_Desc->m_ItemConfig.m_ItemType);
            s_Out.m_Illegal = IsItemIllegal(s_Desc);
            s_Out.m_Holdable = IsItemHoldable(s_Desc);
        }
        // GetEntityId on the hands reference returns a value that is identical for different
        // held items (it is not the runtime entity id used by list_items/get_entity). Resolve
        // the real id by finding the matching ZHM5Item in the scene nearest to the player
        // (the held item sits at the player's hand, ~0.8 m away).
        s_Out.m_EntityId = 0;
        if (Globals::EntityManager && !s_Out.m_ItemId.empty()) {
            const std::optional<SVector3> s_PlayerPos = TryGetPlayerPosition();
            if (s_PlayerPos.has_value()) {
                float s_BestDist = 3.0f;
                for (const auto& s_Pair : Globals::EntityManager->m_Entities) {
                    const ZEntityRef& s_WorldRef = s_Pair.second;
                    if (!s_WorldRef) {
                        continue;
                    }
                    ZHM5Item* s_WorldItem = s_WorldRef.QueryInterface<ZHM5Item>();
                    if (!s_WorldItem || !s_WorldItem->m_pItemConfigDescriptor) {
                        continue;
                    }
                    if (GuidToString(s_WorldItem->m_pItemConfigDescriptor->m_ItemID) != s_Out.m_ItemId) {
                        continue;
                    }
                    SVector3 s_ItemPos{};
                    if (!GetEntityPosition(s_WorldRef, s_ItemPos)) {
                        continue;
                    }
                    const float s_Dx = s_ItemPos.x - s_PlayerPos->x;
                    const float s_Dy = s_ItemPos.y - s_PlayerPos->y;
                    const float s_Dz = s_ItemPos.z - s_PlayerPos->z;
                    const float s_Dist = std::sqrt(s_Dx * s_Dx + s_Dy * s_Dy + s_Dz * s_Dz);
                    if (s_Dist < s_BestDist) {
                        s_BestDist = s_Dist;
                        s_Out.m_EntityId = GetEntityId(s_WorldRef);
                    }
                }
            }
        }
        return s_Out;
    }

    nlohmann::json AmmoJson(const GameplayTools::HeldFirearmInfo& p_Firearm) {
        if (!p_Firearm.m_Valid) {
            return nullptr;
        }
        return {
            { "in_magazine", p_Firearm.m_BulletsInMagazine },
            { "magazine_capacity", p_Firearm.m_MagazineCapacity },
            { "in_pocket", p_Firearm.m_AmmoInPocket },
            { "ammo_type", p_Firearm.m_AmmoType },
            { "ammo_type_name", AmmoTypeName(p_Firearm.m_AmmoType) },
            { "infinite_ammo", p_Firearm.m_InfiniteAmmo }
        };
    }

    nlohmann::json HeldItemJson(const HeldItemState& p_State) {
        if (!p_State.m_HasItem) {
            return nullptr;
        }
        nlohmann::json s_Json = {
            { "id", std::to_string(p_State.m_EntityId) },
            { "title", p_State.m_Title },
            { "item_id", p_State.m_ItemId },
            { "item_type", p_State.m_ItemType },
            { "illegal", p_State.m_Illegal },
            { "holdable", p_State.m_Holdable },
            { "firearm", p_State.m_IsFirearm }
        };
        if (p_State.m_IsFirearm) {
            s_Json["ammo"] = AmmoJson(p_State.m_Firearm);
        }
        return s_Json;
    }

    // Auto-holster (ini: [general] auto_holster_illegal, opt-in, default false): when an
    // "Illegal Item" is in hand and not being used (not aiming/shooting/running a custom
    // sequence), tap H. Disabled by default so the mod never puts away a held gun by itself.
    std::atomic<bool> g_AutoHolsterIllegal{ false };
    uint64_t g_NextHandCheckMs = 0;
    uint64_t g_HolsterItemEntityId = 0;
    int g_HolsterAttempts = 0;
    uint64_t g_LastHolsterPressMs = 0;

    nlohmann::json ToolHolsterItem(const nlohmann::json&) {
        const HeldItemState s_Held = ReadHeldItem();
        if (!s_Held.m_FoundController) {
            throw ToolArgs::Error("The player's hands controller is not available right now (the game may still be loading).");
        }
        if (!s_Held.m_HasItem) {
            return { { "ok", true }, { "holstered", false }, { "reason", "nothing_in_hand" } };
        }
        if (!InputTools::EnsureForeground(true)) {
            return InputTools::NotForegroundResult({ { "action", "holster" }, { "item", HeldItemJson(s_Held) } });
        }
        g_LastHolsterPressMs = GetTickCount64();
        g_HolsterAttempts = 100; // no automatic retry right after a manual holster press
        const bool s_Sent = InputTools::InjectKeyTap("h", 120, true);
        return {
            { "ok", s_Sent },
            { "action", "holster" },
            { "key", "h" },
            { "pressed", s_Sent },
            { "item", HeldItemJson(s_Held) },
            { "note", "Pressed H to holster. The holster animation takes a moment; call get_player_inventory to confirm held_item is null." }
        };
    }

    nlohmann::json ToolGetPlayerInventory(const nlohmann::json&) {
        auto s_Local = SDK()->GetLocalPlayer();
        if (!s_Local || !s_Local.m_pInterfaceRef) {
            throw ToolArgs::Error("No local player is available right now.");
        }
        ZHitman5* s_Hitman = s_Local.m_pInterfaceRef;
        nlohmann::json s_Result = {
            { "ok", true },
            { "outfit", PlayerOutfitJson() }
        };
        if (s_Hitman->m_pHealth) {
            s_Result["hp"] = s_Hitman->m_pHealth->m_fHitPoints.Get();
            s_Result["max_hp"] = s_Hitman->m_pHealth->m_fMaxHitPoints.Get();
        }
        const HeldItemState s_Held = ReadHeldItem();
        s_Result["held_item"] = HeldItemJson(s_Held);
        s_Result["holding_illegal_item"] = s_Held.m_HasItem && s_Held.m_Illegal;
        s_Result["holding_firearm"] = s_Held.m_HasItem && s_Held.m_IsFirearm;
        s_Result["ammo"] = s_Held.m_IsFirearm ? AmmoJson(s_Held.m_Firearm) : nullptr;
        s_Result["auto_holster_illegal"] = g_AutoHolsterIllegal.load(std::memory_order_relaxed);
        if (s_Held.m_HasItem && s_Held.m_Firearm.m_Valid && s_Held.m_Firearm.m_BulletsInMagazine <= 0) {
            if (s_Held.m_Firearm.m_InfiniteAmmo || s_Held.m_Firearm.m_AmmoInPocket > 0) {
                s_Result["ammo_hint"] = "The firearm in hand is empty. Call reload (presses R) and wait ~2-3 seconds before shooting; shoot also reloads automatically when it has reserve ammo.";
            }
            else {
                s_Result["ammo_hint"] = "The firearm in hand is completely empty (0 in the magazine, 0 in reserve). Equip another weapon with equip_item.";
            }
        }
        if (s_Held.m_HasItem && s_Held.m_Illegal) {
            s_Result["hint"] = "You are holding an ILLEGAL item (red HUD badge). If you do not need it in hand right now, holster it with holster_item or press H - holding it visibly can get you spotted/trespassed. If auto_holster_illegal=true is enabled in hitmanmcp.ini the mod also holsters illegal items automatically when idle or walking (not while aiming/shooting/run_sequence); it is off by default.";
        }
        else if (s_Held.m_HasItem) {
            s_Result["hint"] = "The item in hand is not illegal. Use holster_item (or press H) to put it away.";
        }
        return s_Result;
    }

    nlohmann::json ToolReload(const nlohmann::json&) {
        const HeldItemState s_Held = ReadHeldItem();
        nlohmann::json s_Result = {
            { "ok", false },
            { "action", "reload" },
            { "item", HeldItemJson(s_Held) }
        };
        if (!s_Held.m_HasItem || !s_Held.m_Firearm.m_Valid) {
            s_Result["error"] = "no_firearm_in_hand";
            s_Result["hint"] = "No firearm is in hand. Equip a firearm first (equip_item with firearm=true, or just call shoot which auto-draws one).";
            return s_Result;
        }
        const GameplayTools::HeldFirearmInfo& s_Ammo = s_Held.m_Firearm;
        s_Result["ammo_before"] = AmmoJson(s_Ammo);
        if (s_Ammo.m_MagazineCapacity > 0 && s_Ammo.m_BulletsInMagazine >= s_Ammo.m_MagazineCapacity) {
            s_Result["ok"] = true;
            s_Result["reloaded"] = false;
            s_Result["reason"] = "magazine_full";
            s_Result["hint"] = "The magazine is already full; no reload is needed.";
            return s_Result;
        }
        if (!s_Ammo.m_InfiniteAmmo && s_Ammo.m_AmmoInPocket <= 0) {
            s_Result["error"] = "no_reserve_ammo";
            s_Result["hint"] = "No reserve ammo is left in the pocket for this weapon. Equip another weapon with equip_item.";
            return s_Result;
        }
        if (!InputTools::EnsureForeground(true)) {
            return InputTools::NotForegroundResult({ { "action", "reload" }, { "item", HeldItemJson(s_Held) }, { "ammo_before", AmmoJson(s_Ammo) } });
        }
        const bool s_Sent = InputTools::InjectKeyTap("r", 120, true);
        s_Result["ok"] = s_Sent;
        s_Result["reload_started"] = s_Sent;
        s_Result["key"] = "r";
        s_Result["hint"] = "Pressed R to reload. The reload animation takes a moment; wait about 2-3 seconds and call get_player_inventory (or get_situation) to confirm ammo.in_magazine increased before shooting.";
        return s_Result;
    }

    const char* StageNameSimple(const ESceneLoadingStage p_Stage) {
        switch (p_Stage) {
            case ESceneLoadingStage::eLoading_Start: return "start";
            case ESceneLoadingStage::eLoading_SceneStopped: return "scene_stopped";
            case ESceneLoadingStage::eLoading_SceneDeleted: return "scene_deleted";
            case ESceneLoadingStage::eLoading_AssetsLoaded: return "assets_loaded";
            case ESceneLoadingStage::eLoading_SceneAllocated: return "scene_allocated";
            case ESceneLoadingStage::eLoading_SceneStarted: return "scene_started";
            case ESceneLoadingStage::eLoading_ScenePrecaching: return "scene_precaching";
            case ESceneLoadingStage::eLoading_SceneActivated: return "scene_activated";
            case ESceneLoadingStage::eLoading_ScenePlaying: return "playing";
            default: return "unknown";
        }
    }

    // The SDK's ZAIGameState has fields for tension/attention floats, but on build 3.300.1.0
    // those read as stale/garbage values (tension stays 0 even while the HUD shows
    // SEARCHING/HUNTED). The boolean flags at +0xC0 and the alert actor counters do track the
    // live game, so the status below is derived from those instead of the float fields.
    const char* SituationStatus(const ZAIGameState& p_State) {
        const SActorCounts& s_Counts = p_State.m_actorCounts;
        if (s_Counts.m_nEnemiesIsEngaged >= 2 || s_Counts.m_nEnemiesInCombat >= 2) {
            return "hunted"; // guards are actively hunting/engaging (may include open combat)
        }
        if (s_Counts.m_nEnemiesIsAlerted > 0 || s_Counts.m_nEnemiesIsAlertedArmed > 0 ||
            s_Counts.m_nEnemiesIsEngaged > 0 || s_Counts.m_nEnemiesInCombat > 0) {
            return "searching"; // guards are alerted/searching
        }
        if (p_State.m_bHitmanInVision && (p_State.m_bDisguiseBroken || p_State.m_bDisguiseSuspicious || p_State.m_bDisguiseBeingInvestigated)) {
            return "compromised";
        }
        if (p_State.m_bTrespassing && p_State.m_bHitmanTrespassingSpotted) {
            return "trespassing_spotted";
        }
        if (p_State.m_bTrespassing) {
            return "trespassing";
        }
        if (p_State.m_bDisguiseBroken || p_State.m_bDisguiseSuspicious || p_State.m_bDisguiseBeingInvestigated) {
            return "suspicious";
        }
        return "clear";
    }

    nlohmann::json AiStateJson(const ZAIGameState& p_State) {
        return {
            { "status", SituationStatus(p_State) },
            { "trespassing", static_cast<bool>(p_State.m_bTrespassing) },
            { "trespassing_spotted", static_cast<bool>(p_State.m_bHitmanTrespassingSpotted) },
            { "in_disguise", static_cast<bool>(p_State.m_bInDisguise) },
            { "in_disguise_zone", static_cast<bool>(p_State.m_bInDisguiseZone) },
            { "disguise_compromised", static_cast<bool>(p_State.m_bDisguiseBroken || p_State.m_bDisguiseSuspicious || p_State.m_bDisguiseDirty || p_State.m_bDisguiseBeingInvestigated) },
            { "disguise_broken", static_cast<bool>(p_State.m_bDisguiseBroken) },
            { "disguise_suspicious", static_cast<bool>(p_State.m_bDisguiseSuspicious) },
            { "disguise_dirty", static_cast<bool>(p_State.m_bDisguiseDirty) },
            { "disguise_being_investigated", static_cast<bool>(p_State.m_bDisguiseBeingInvestigated) },
            { "disguise_health", p_State.m_fDisguiseHealth },
            { "holding_illegal_weapon", static_cast<bool>(p_State.m_bHoldingIllegalWeapon01 || p_State.m_bHoldingIllegalWeapon02) },
            { "body_found", static_cast<bool>(p_State.m_bBodyFound || p_State.m_bBodyFoundPacify || p_State.m_bBodyFoundMurder || p_State.m_bDeadBodySeen || p_State.m_bDeadBodySeenMurder) },
            { "dead_body_seen", static_cast<bool>(p_State.m_bDeadBodySeen || p_State.m_bDeadBodySeenMurder) },
            { "hitman_in_vision", static_cast<bool>(p_State.m_bHitmanInVision) },
            { "npc_question", static_cast<bool>(p_State.m_bNPCHasQuestionMark) },
            { "npc_exclamation", static_cast<bool>(p_State.m_bNPCHasExclamationMark) },
            { "npc_white_dot", static_cast<bool>(p_State.m_bNPCHasWhiteDot) },
            { "attention_osd_visible", static_cast<bool>(p_State.m_bAttentionOSDVisible) },
            { "being_frisked", static_cast<bool>(p_State.m_bBeingFrisked) },
            { "frisk_failed", static_cast<bool>(p_State.m_bFriskFailed) },
            { "counts", {
                { "enemies_alerted", p_State.m_actorCounts.m_nEnemiesIsAlerted },
                { "enemies_alerted_armed", p_State.m_actorCounts.m_nEnemiesIsAlertedArmed },
                { "enemies_engaged", p_State.m_actorCounts.m_nEnemiesIsEngaged },
                { "enemies_in_combat", p_State.m_actorCounts.m_nEnemiesInCombat },
                { "unconscious_witnesses", p_State.m_nUnconsciousWitnesses },
                { "alertable_actor_on_screen", p_State.m_actorCounts.m_nAlertableActorOnScreen },
                { "alertable_guard_on_screen", p_State.m_actorCounts.m_nAlertableGuardOnScreen }
            } },
            { "attention", {
                { "max", p_State.m_fAttentionMax },
                { "max_pan", p_State.m_fAttentionMaxPan },
                { "audible_max", p_State.m_fAudibleAttentionMax },
                { "audible_max_pan", p_State.m_fAudibleAttentionMaxPan },
                { "security_camera_max", p_State.m_fSecurityCameraAttentionMax },
                { "trespassing_max", p_State.m_fTrespassingAttentionMax },
                { "disguise_max", p_State.m_fDisguiseAttentionMax },
                { "note", "Raw live game attention meter values: max = general detection/curiosity, audible = noise, security_camera, trespassing, disguise. Scale is the game's internal one (not normalized); a rising max means someone is noticing you right now." }
            } }
        };
    }

    std::string DescribeClassType(const char* p_Name) {
        if (!Globals::TypeRegistry || !*Globals::TypeRegistry) {
            return "no type registry";
        }
        const STypeID* s_Id = (*Globals::TypeRegistry)->GetTypeID(ZString(std::string_view(p_Name)));
        if (!s_Id) {
            return "type not found";
        }
        const IType* s_Type = s_Id->GetTypeInfo();
        if (!s_Type) {
            return "no type info";
        }
        std::string s_Out = std::string("size=") + std::to_string(s_Type->m_nTypeSize) + " class=" + (s_Type->IsClass() ? "1" : "0");
        if (!s_Type->IsClass()) {
            return s_Out;
        }
        const auto* s_Class = reinterpret_cast<const IClassType*>(s_Type);
        s_Out += " props=" + std::to_string(s_Class->m_nProperties) + ": ";
        for (uint16 i = 0; i < s_Class->m_nProperties && i < 64; ++i) {
            const SNamedPropertyInfo& s_Prop = s_Class->m_pProperties[i];
            if (i > 0) s_Out += ", ";
            s_Out += s_Prop.m_pszPropertyName ? s_Prop.m_pszPropertyName : "?";
            const STypeID* s_PropType = s_Prop.m_propertyInfo.m_Type;
            const IType* s_PropInfo = s_PropType ? s_PropType->GetTypeInfo() : nullptr;
            s_Out += ":";
            s_Out += (s_PropInfo && s_PropInfo->pszTypeName) ? s_PropInfo->pszTypeName : "?";
        }
        return s_Out;
    }

    std::string HexWords(const void* p_Ptr, const size_t p_MaxBytes) {
        if (!p_Ptr || !IsReadableMemoryRange(p_Ptr, p_MaxBytes)) {
            return "unreadable";
        }
        const auto* s_Bytes = static_cast<const uint8_t*>(p_Ptr);
        std::string s_Out;
        char s_Buffer[16]{};
        for (size_t i = 0; i + 4 <= p_MaxBytes; i += 4) {
            uint32_t s_Word = 0;
            std::memcpy(&s_Word, s_Bytes + i, sizeof(s_Word));
            std::snprintf(s_Buffer, sizeof(s_Buffer), "%s%08x", i == 0 ? "" : " ", s_Word);
            s_Out += s_Buffer;
        }
        return s_Out;
    }

    // ZContractObjective (vtable index 11, sub_140953EC0) returns the live objective state:
    // 0 = IN_PROGRESS, 1 = COMPLETED, 2 = FAILED. Confirmed against HITMAN3.exe IDA database.
    int ReadObjectiveStateValue(const void* p_Ptr) {
        if (!p_Ptr || !IsReadableMemoryRange(p_Ptr, 0x1E8)) {
            return -1;
        }
        void* const* s_Vtable = nullptr;
        std::memcpy(&s_Vtable, p_Ptr, sizeof(s_Vtable));
        if (!s_Vtable || !IsReadableMemoryRange(s_Vtable, 12 * sizeof(void*))) {
            return -1;
        }
        using StateFn = int (*)(void*);
        StateFn s_Fn = nullptr;
        std::memcpy(&s_Fn, &s_Vtable[11], sizeof(s_Fn));
        if (!s_Fn) {
            return -1;
        }
        const int s_Value = s_Fn(const_cast<void*>(p_Ptr));
        return (s_Value >= 0 && s_Value <= 2) ? s_Value : -1;
    }

    std::string ReadZStringAt(const void* p_Base, const size_t p_Offset) {
        if (!p_Base || !IsReadableMemoryRange(p_Base, p_Offset + 16)) {
            return {};
        }
        const auto* s_Bytes = static_cast<const uint8_t*>(p_Base) + p_Offset;
        uint32_t s_LengthAndFlags = 0;
        uint64_t s_Chars = 0;
        std::memcpy(&s_LengthAndFlags, s_Bytes, sizeof(s_LengthAndFlags));
        std::memcpy(&s_Chars, s_Bytes + 8, sizeof(s_Chars));
        const size_t s_Length = s_LengthAndFlags & 0x3FFFFFFFu;
        if (s_Length == 0 || s_Length > 1024 || s_Chars == 0 || !IsReadableMemoryRange(reinterpret_cast<const void*>(s_Chars), s_Length)) {
            return {};
        }
        return std::string(reinterpret_cast<const char*>(s_Chars), s_Length);
    }

    nlohmann::json ToolGetSituation(const nlohmann::json& p_Args) {
        const bool s_IncludeActors = ToolArgs::Bool(p_Args, "include_actors", false, true);
        const bool s_IncludeItems = ToolArgs::Bool(p_Args, "include_items", false, true);
        const bool s_Debug = ToolArgs::Bool(p_Args, "debug", false, false);
        const double s_Radius = ToolArgs::Number(p_Args, "radius", false, 12.0);
        if (s_Radius < 1.0 || s_Radius > 50.0) {
            throw ToolArgs::Error("Argument 'radius' must be between 1 and 50 metres.");
        }
        const int s_ActorLimit = static_cast<int>(ToolArgs::ClampedInt(p_Args, "actor_limit", 6, 0, 30));
        const int s_ItemLimit = static_cast<int>(ToolArgs::ClampedInt(p_Args, "item_limit", 6, 0, 30));

        IModSDK* s_Sdk = SDK();
        const TEntityRef<ZHitman5> s_Local = s_Sdk ? s_Sdk->GetLocalPlayer() : TEntityRef<ZHitman5>{};
        if (!s_Local || !s_Local.m_pInterfaceRef) {
            return {
                { "ok", false },
                { "error", "no_local_player" },
                { "hint", "No local player is present right now (main menu, loading, or no mission). Call get_state and wait until player_present is true." }
            };
        }
        ZHitman5* s_Hitman = s_Local.m_pInterfaceRef;

        nlohmann::json s_Result = { { "ok", true } };

        nlohmann::json s_Scene = { { "loaded", false }, { "in_gameplay", false } };
        if (Globals::Hitman5Module && Globals::Hitman5Module->m_pEntitySceneContext) {
            ZEntitySceneContext* s_Context = Globals::Hitman5Module->m_pEntitySceneContext;
            const ESceneLoadingStage s_Stage = s_Context->m_LoadingStage;
            s_Scene["loaded"] = static_cast<bool>(s_Context->m_pScene);
            s_Scene["stage_name"] = StageNameSimple(s_Stage);
            s_Scene["in_gameplay"] = s_Stage == ESceneLoadingStage::eLoading_ScenePlaying;
            s_Scene["resource"] = ToStd(s_Context->m_SceneInitParameters.m_SceneResource);
        }
        if (Globals::GameTimeManager) {
            s_Scene["paused"] = Globals::GameTimeManager->m_bPaused;
        }
        s_Result["scene"] = std::move(s_Scene);

        nlohmann::json s_Player = { { "outfit", PlayerOutfitJson() } };
        if (const std::optional<SVector3> s_Pos = TryGetPlayerPosition()) {
            s_Player["position"] = Vec3Json(*s_Pos);
        }
        if (s_Hitman->m_pHealth) {
            s_Player["hp"] = s_Hitman->m_pHealth->m_fHitPoints.Get();
            s_Player["max_hp"] = s_Hitman->m_pHealth->m_fMaxHitPoints.Get();
        }
        const HeldItemState s_Held = ReadHeldItem();
        s_Player["held_item"] = HeldItemJson(s_Held);
        s_Player["holding_illegal_item"] = s_Held.m_HasItem && s_Held.m_Illegal;
        s_Player["holding_firearm"] = s_Held.m_HasItem && s_Held.m_IsFirearm;
        s_Player["ammo"] = s_Held.m_IsFirearm ? AmmoJson(s_Held.m_Firearm) : nullptr;
        s_Player["auto_holster_illegal"] = g_AutoHolsterIllegal.load(std::memory_order_relaxed);
        // Live player state (C-26): stance estimate, movement, dragging, current automation job.
        {
            nlohmann::json s_Live = nlohmann::json::object();
            const bool s_HasPlayerPos = TryGetPlayerPosition().has_value();
            const SVector3 s_PlayerPosLive = s_HasPlayerPos ? *TryGetPlayerPosition() : SVector3{};
            bool s_Crouched = false;
            bool s_StanceKnown = false;
            float s_CamPitch = 0.0f;
            if (Functions::GetCurrentCamera) {
                if (ZCameraEntity* s_Cam = Functions::GetCurrentCamera->Call()) {
                    const SMatrix s_CamM = s_Cam->GetObjectToWorldMatrix();
                    const SVector3 s_Fwd(-s_CamM.ZAxis.x, -s_CamM.ZAxis.y, -s_CamM.ZAxis.z);
                    const float s_FwdLen = std::sqrt(s_Fwd.x * s_Fwd.x + s_Fwd.y * s_Fwd.y + s_Fwd.z * s_Fwd.z);
                    if (s_FwdLen > 0.01f) {
                        const float s_Fz = s_Fwd.z / s_FwdLen;
                        s_CamPitch = std::asin((std::max)(-1.0f, (std::min)(1.0f, s_Fz))) * 57.2957795f;
                    }
                    if (s_HasPlayerPos) {
                        const float s_Sin = std::sin(-s_CamPitch * 0.017453292519943295f);
                        const float s_StandingCamHeight = 2.086f + 1.64f * (std::max)(-0.2f, (std::min)(1.0f, s_Sin));
                        const float s_ActualHeight = s_CamM.Trans.z - s_PlayerPosLive.z;
                        if (s_ActualHeight > 0.5f && s_ActualHeight < 4.5f) {
                            s_Crouched = (s_StandingCamHeight - s_ActualHeight) > 0.15f;
                            s_StanceKnown = true;
                        }
                    }
                }
            }
            if (s_StanceKnown) {
                s_Live["crouched"] = s_Crouched;
                s_Live["stance"] = s_Crouched ? "crouched" : "standing";
                s_Live["stance_heuristic"] = true;
            }
            else {
                s_Live["stance"] = nullptr;
                s_Live["stance_heuristic"] = true;
            }
            s_Live["camera_pitch_deg"] = s_CamPitch;
            s_Live["velocity"] = s_Hitman->m_fVelocity;
            s_Live["moving"] = s_Hitman->m_fVelocity > 0.25f;
            s_Live["movement_flags"] = std::to_string(s_Hitman->m_nMovementFlags);
            s_Live["locomotion_flag"] = std::to_string(s_Hitman->m_nLocomotionFlag);
            bool s_Dragging = false;
            std::string s_DraggingName;
            if (Globals::ActorManager) {
                for (const auto& s_Entry : Globals::ActorManager->m_activatedActors) {
                    ZActor* s_Actor = s_Entry.m_pInterfaceRef;
                    if (s_Actor && (s_Actor->m_bIsBeingDragged || s_Actor->m_bIsBeingDumped)) {
                        s_Dragging = true;
                        s_DraggingName = GetActorNameString(s_Actor);
                        break;
                    }
                }
            }
            s_Live["dragging_body"] = s_Dragging;
            if (s_Dragging) {
                s_Live["dragging_body_name"] = s_DraggingName;
            }
            const std::string s_JobName = Automation::ActiveJobName();
            s_Live["current_job"] = s_JobName.empty() ? nlohmann::json(nullptr) : nlohmann::json(s_JobName);
            s_Player["live"] = std::move(s_Live);
        }
        s_Result["player"] = std::move(s_Player);

        if (Globals::GameStatsManager) {
            const ZGameStatsManager* s_Stats = Globals::GameStatsManager;
            s_Result["alerts"] = AiStateJson(s_Stats->m_gameState);
            s_Result["alerts"]["hud_status"] = NativeState::GetHudStatusJson();
            if (s_Debug) {
                s_Result["alerts_debug"] = {
                    { "m_gameState", AiStateJson(s_Stats->m_gameState) },
                    { "m_gameState2", AiStateJson(s_Stats->m_gameState2) },
                    { "m_gameState3", AiStateJson(s_Stats->m_gameState3) },
                    { "m_oldGameState", AiStateJson(s_Stats->m_oldGameState) },
                    { "m_gameState5", AiStateJson(s_Stats->m_gameState5) }
                };
                nlohmann::json s_Types = nlohmann::json::object();
                for (const char* s_TypeName : { "IContractObjective", "ZContractObjective", "ZContractObjectiveStateMachine", "ZContractEvaluationContext", "ZGameStatsManager" }) {
                    s_Types[s_TypeName] = DescribeClassType(s_TypeName);
                }
                s_Result["debug_types"] = std::move(s_Types);
                nlohmann::json s_Objectives = nlohmann::json::array();
                if (Globals::ContractsManager) {
                    const auto& s_List = Globals::ContractsManager->m_contractContext.m_aObjectives;
                    for (size_t i = 0; i < s_List.size() && i < 16; ++i) {
                        const void* s_Ptr = s_List[i];
                        nlohmann::json s_ObjJson = {
                            { "index", static_cast<int>(i) },
                            { "ptr", reinterpret_cast<uintptr_t>(s_Ptr) },
                            { "words64", HexWords(s_Ptr, 0x40) }
                        };
                        if (s_Ptr && IsReadableMemoryRange(s_Ptr, 0x1E8)) {
                            const auto* s_ObjBytes = static_cast<const uint8_t*>(s_Ptr);
                            uint32_t s_Word204 = 0, s_Word240 = 0, s_Word472 = 0, s_Word476 = 0, s_Word484 = 0;
                            std::memcpy(&s_Word204, s_ObjBytes + 204, 4);
                            std::memcpy(&s_Word240, s_ObjBytes + 240, 4);
                            std::memcpy(&s_Word472, s_ObjBytes + 472, 4);
                            std::memcpy(&s_Word476, s_ObjBytes + 476, 4);
                            std::memcpy(&s_Word484, s_ObjBytes + 484, 4);
                            s_ObjJson["u32_204"] = s_Word204;
                            s_ObjJson["u32_240"] = s_Word240;
                            s_ObjJson["u32_472"] = s_Word472;
                            s_ObjJson["u32_476"] = s_Word476;
                            s_ObjJson["u32_484"] = s_Word484;
                            s_ObjJson["state_vtable11"] = ReadObjectiveStateValue(s_Ptr);
                            s_ObjJson["byte_296"] = static_cast<int>(s_ObjBytes[296]);
                            s_ObjJson["byte_297"] = static_cast<int>(s_ObjBytes[297]);
                            s_ObjJson["byte_298"] = static_cast<int>(s_ObjBytes[298]);
                            nlohmann::json s_Strings = nlohmann::json::object();
                            for (const size_t s_Off : { 128u, 248u, 264u, 280u, 304u, 320u, 336u, 352u, 368u, 384u, 424u }) {
                                const std::string s_Text = ReadZStringAt(s_Ptr, s_Off);
                                if (!s_Text.empty()) {
                                    s_Strings[std::to_string(s_Off)] = s_Text;
                                }
                            }
                            s_ObjJson["strings"] = std::move(s_Strings);
                        }
                        s_Objectives.push_back(std::move(s_ObjJson));
                    }
                }
                s_Result["debug_objectives"] = std::move(s_Objectives);
                s_Result["debug_ai_words"] = HexWords(&s_Stats->m_gameState, 0xD0);
            }
        }
        else {
            s_Result["alerts"] = nullptr;
        }

        {
            nlohmann::json s_List = nlohmann::json::array();
            int s_Total = 0;
            int s_Completed = 0;
            int s_Failed = 0;
            if (Globals::ContractsManager) {
                const auto& s_Objectives = Globals::ContractsManager->m_contractContext.m_aObjectives;
                for (size_t i = 0; i < s_Objectives.size() && i < 32; ++i) {
                    const void* s_Ptr = s_Objectives[i];
                    ++s_Total;
                    const int s_State = ReadObjectiveStateValue(s_Ptr);
                    if (s_State == 1) ++s_Completed;
                    else if (s_State == 2) ++s_Failed;
                    int s_CategoryValue = -1;
                    if (s_Ptr && IsReadableMemoryRange(s_Ptr, 0x130)) {
                        const auto* s_Bytes = static_cast<const uint8_t*>(s_Ptr);
                        std::memcpy(&s_CategoryValue, s_Bytes + 240, sizeof(s_CategoryValue));
                    }
                    const char* s_StateName = s_State == 1 ? "completed" : (s_State == 2 ? "failed" : (s_State == 0 ? "in_progress" : "unknown"));
                    const char* s_CategoryName = s_CategoryValue == 0 ? "primary" : (s_CategoryValue == 1 ? "secondary" : (s_CategoryValue == 2 ? "condition" : "unknown"));
                    nlohmann::json s_Obj = {
                        { "index", static_cast<int>(i) },
                        { "category", s_CategoryName },
                        { "state", s_StateName },
                        { "state_value", s_State },
                        { "completed", s_State == 1 },
                        { "failed", s_State == 2 }
                    };
                    const std::string s_Event = ReadZStringAt(s_Ptr, 304);
                    if (!s_Event.empty()) {
                        s_Obj["event"] = s_Event;
                    }
                    s_List.push_back(std::move(s_Obj));
                }
            }
            s_Result["objectives"] = {
                { "total", s_Total },
                { "completed", s_Completed },
                { "failed", s_Failed },
                { "all_completed", s_Total > 0 && s_Completed == s_Total },
                { "list", std::move(s_List) }
            };
        }

        const std::optional<SVector3> s_PlayerPos = TryGetPlayerPosition();
        nlohmann::json s_Nearby = {
            { "radius", s_Radius },
            { "actors", nlohmann::json::array() },
            { "items", nlohmann::json::array() }
        };
        int s_LivingActors = 0;
        int s_LivingGuards = 0;
        int s_LivingEnforcers = 0;
        int s_TargetsAlive = 0;
        double s_NearestEnforcerDistance = -1.0;
        std::string s_NearestEnforcerName;
        std::string s_NearestEnforcerOutfit;

        if (s_IncludeActors) {
            const std::vector<NearbyActor> s_Actors = CollectActiveActors(s_PlayerPos);
            ObserveMissionRun(s_Actors);
            struct ActorEntry { double m_Distance; size_t m_Index; };
            std::vector<ActorEntry> s_Near;
            for (size_t i = 0; i < s_Actors.size(); ++i) {
                const NearbyActor& s_Actor = s_Actors[i];
                if (s_Actor.m_IsTarget && s_Actor.m_Alive) {
                    ++s_TargetsAlive;
                }
                if (!s_Actor.m_Alive || !s_PlayerPos.has_value() || s_Actor.m_PlayerDistance > s_Radius) {
                    continue;
                }
                ++s_LivingActors;
                if (s_Actor.m_IsGuard) {
                    ++s_LivingGuards;
                }
                if (s_Actor.m_IsEnforcer) {
                    ++s_LivingEnforcers;
                    if (s_NearestEnforcerDistance < 0.0 || s_Actor.m_PlayerDistance < s_NearestEnforcerDistance) {
                        s_NearestEnforcerDistance = s_Actor.m_PlayerDistance;
                        s_NearestEnforcerName = s_Actor.m_Name;
                        s_NearestEnforcerOutfit = s_Actor.m_OutfitTitle;
                    }
                }
                s_Near.push_back({ s_Actor.m_PlayerDistance, i });
            }
            std::sort(s_Near.begin(), s_Near.end(), [](const ActorEntry& p_A, const ActorEntry& p_B) { return p_A.m_Distance < p_B.m_Distance; });
            for (const ActorEntry& s_Entry : s_Near) {
                if (static_cast<int>(s_Nearby["actors"].size()) >= s_ActorLimit) {
                    break;
                }
                const NearbyActor& s_Actor = s_Actors[s_Entry.m_Index];
                s_Nearby["actors"].push_back({
                    { "id", std::to_string(GetActorEntityId(s_Actor.m_Actor)) },
                    { "name", s_Actor.m_Name },
                    { "distance", s_Actor.m_PlayerDistance },
                    { "outfit", s_Actor.m_OutfitTitle },
                    { "is_guard", s_Actor.m_IsGuard },
                    { "is_target", s_Actor.m_IsTarget },
                    { "is_enforcer", s_Actor.m_IsEnforcer },
                    { "sees_through_disguise", s_Actor.m_IsEnforcer },
                    { "is_potential_enforcer", s_Actor.m_IsPotentialEnforcer },
                    { "pacified", s_Actor.m_Actor->IsPacified() }
                });
            }
        }
        s_Nearby["living_actors_within_radius"] = s_LivingActors;
        s_Nearby["living_guards_within_radius"] = s_LivingGuards;
        s_Nearby["living_enforcers_within_radius"] = s_LivingEnforcers;
        if (s_LivingEnforcers > 0) {
            s_Nearby["nearest_enforcer"] = {
                { "name", s_NearestEnforcerName },
                { "outfit", s_NearestEnforcerOutfit },
                { "distance", s_NearestEnforcerDistance }
            };
        }
        else {
            s_Nearby["nearest_enforcer"] = nullptr;
        }
        s_Nearby["targets_alive"] = s_TargetsAlive;

        if (s_IncludeItems && Globals::EntityManager && s_PlayerPos.has_value()) {
            struct ItemEntry { double m_Distance; nlohmann::json m_Json; };
            std::vector<ItemEntry> s_Items;
            for (const auto& s_Pair : Globals::EntityManager->m_Entities) {
                const ZEntityRef& s_Ref = s_Pair.second;
                if (!s_Ref) {
                    continue;
                }
                ZHM5Item* s_Item = s_Ref.QueryInterface<ZHM5Item>();
                if (!s_Item || s_Item->m_pOwner) {
                    continue;
                }
                SVector3 s_ItemPos{};
                if (!GetEntityPosition(s_Ref, s_ItemPos)) {
                    continue;
                }
                const double s_Distance = Distance3D(s_ItemPos, *s_PlayerPos);
                if (s_Distance > s_Radius) {
                    continue;
                }
                std::string s_TitleRaw;
                std::string s_ItemId;
                bool s_Illegal = false;
                if (const ZItemConfigDescriptor* s_Desc = s_Item->m_pItemConfigDescriptor) {
                    s_TitleRaw = ToStd(s_Desc->m_sTitle);
                    s_ItemId = GuidToString(s_Desc->m_ItemID);
                    s_Illegal = IsItemIllegal(s_Desc);
                }
                const std::string s_Title = PrettyItemTitle(s_TitleRaw);
                const bool s_InReach = s_Distance <= 1.6; // approximate F-prompt range
                nlohmann::json s_ItemJson = {
                    { "id", std::to_string(GetEntityId(s_Ref)) },
                    { "title", s_Title },
                    { "item_id", s_ItemId },
                    { "distance", s_Distance },
                    { "in_reach", s_InReach },
                    { "interaction_range_m", 1.6 },
                    { "position", Vec3Json(s_ItemPos) },
                    { "illegal", s_Illegal },
                    { "firearm", s_Ref.QueryInterface<IFirearm>() != nullptr }
                };
                if (s_Title != s_TitleRaw) {
                    s_ItemJson["title_raw"] = s_TitleRaw;
                }
                s_Items.push_back({ s_Distance, std::move(s_ItemJson) });
            }
            std::sort(s_Items.begin(), s_Items.end(), [](const ItemEntry& p_A, const ItemEntry& p_B) { return p_A.m_Distance < p_B.m_Distance; });
            for (const ItemEntry& s_Entry : s_Items) {
                if (static_cast<int>(s_Nearby["items"].size()) >= s_ItemLimit) {
                    break;
                }
                s_Nearby["items"].push_back(s_Entry.m_Json);
            }
        }
        s_Result["nearby"] = std::move(s_Nearby);

        // Learn restricted/legal nav nodes for the current outfit from the live trespass flag.
        const std::string s_TrespassOutfitKey = GameplayTools::GetPlayerOutfitKey();
        if (s_PlayerPos.has_value() && Globals::GameStatsManager != nullptr) {
            Pathfinding::LearnTrespassAt(*s_PlayerPos, GameplayTools::IsPlayerTrespassingNow(), s_TrespassOutfitKey, 2.5f);
        }
        const Pathfinding::TrespassSummary s_TrespassSummary = Pathfinding::GetTrespassSummary(s_TrespassOutfitKey);
        s_Result["trespass_memory"] = {
            { "outfit_key", s_TrespassSummary.m_OutfitKey },
            { "known_legal_nodes", s_TrespassSummary.m_KnownLegalNodes },
            { "known_restricted_nodes", s_TrespassSummary.m_KnownRestrictedNodes },
            { "total_nodes", s_TrespassSummary.m_TotalNodes },
            { "exact_available", s_TrespassSummary.m_ExactAvailable },
            { "exact_used", s_TrespassSummary.m_ExactUsed },
            { "exact_legal_nodes", s_TrespassSummary.m_ExactLegalNodes },
            { "exact_restricted_nodes", s_TrespassSummary.m_ExactRestrictedNodes },
            { "source", s_TrespassSummary.m_ExactUsed ? "exact_zones" : "learned" },
            { "note", s_TrespassSummary.m_ExactUsed
                ? "Nav nodes are labelled for the current outfit by the game's own ZTrespassingRuleEntity/disguise-zone evaluation (exact zone evaluation; same rules as the HUD trespass warning). plan_path/walk_to_xyz with avoid_trespass=true refuse to enter restricted nodes. Learned live observations are kept as fallback/diagnostics."
                : "Pathfinding learns which nav nodes are legal/restricted for each outfit from the live trespassing flag. plan_path/walk_to_xyz with avoid_trespass=true (default) refuse to enter nodes learned as restricted; unknown areas are still explored live." }
        };

        nlohmann::json s_Hints = nlohmann::json::array();
        if (s_Held.m_HasItem && s_Held.m_Illegal) {
            s_Hints.push_back("You are holding an ILLEGAL item (red HUD badge). Holster it with holster_item (H) unless you need it right now - holding it visibly can get you spotted or trespassed.");
        }
        if (s_Held.m_Firearm.m_Valid && s_Held.m_Firearm.m_BulletsInMagazine <= 0) {
            if (s_Held.m_Firearm.m_InfiniteAmmo || s_Held.m_Firearm.m_AmmoInPocket > 0) {
                s_Hints.push_back("Your firearm is empty: call reload (R) and wait ~2-3 s before shooting; shoot also reloads automatically.");
            }
            else {
                s_Hints.push_back("Your firearm is completely empty (no magazine, no reserve ammo). Equip another weapon with equip_item.");
            }
        }
        if (Globals::GameStatsManager) {
            const ZAIGameState& s_State = Globals::GameStatsManager->m_gameState;
            const NativeState::HudStatusInfo s_HudStatus = NativeState::GetHudStatus();
            const std::string s_Status = std::string(SituationStatus(s_State));
            const int s_HudState = s_HudStatus.m_Available ? s_HudStatus.m_State : -1;
            const bool s_HudHunted = s_HudState == 8 || s_HudState == 10 || s_HudState == 11 || s_HudState == 9 || s_HudState == 1 || s_HudState == 7;
            const bool s_HudSearching = s_HudState == 13 || s_HudState == 4 || s_HudState == 6 || s_HudState == 16 || s_HudState == 17 ||
                s_HudState == 18 || s_HudState == 19 || s_HudState == 20 || s_HudState == 21 || s_HudState == 22;
            const bool s_HudCompromised = s_HudState == 12 || s_HudState == 2 || s_HudState == 14 || s_HudState == 15;
            const bool s_HudHostileArea = s_HudState == 3;
            if (s_HudStatus.m_Available && s_HudState != 5) {
                s_Hints.push_back("Exact HUD status line: " + s_HudStatus.m_Text + " (" + s_HudStatus.m_Key + ").");
            }
            if (s_HudStatus.m_Available ? s_HudHunted : s_Status == "hunted") {
                s_Hints.push_back("HUNTED/COMBAT: guards are actively hunting or engaging you. Fight back (shoot), take cover, or break line of sight; staying in the open will get you killed.");
            }
            else if (s_HudStatus.m_Available ? s_HudSearching : s_Status == "searching") {
                s_Hints.push_back("Guards are alerted and searching for you. Leave the area, break line of sight, or change into a matching outfit before they confront you.");
            }
            else if (s_HudStatus.m_Available ? s_HudCompromised : s_Status == "compromised") {
                s_Hints.push_back("You are being seen doing something illegal / your disguise is compromised. Break line of sight or leave quickly before guards confront you.");
            }
            else if (s_HudHostileArea || s_Status == "trespassing_spotted" || s_Status == "trespassing") {
                // The HUD status line only covers the AI/search state (e.g. "Hostile Area"); simple
                // trespassing shows the separate TRESPASSING banner and leaves the status line at
                // "Clear", so the live trespassing flag must always be honoured here.
                s_Hints.push_back("TRESPASSING: your current outfit is not allowed here. Leave the restricted area or get an outfit people wear there (get_area_intel lists nearby outfits).");
            }
        }
        if (s_LivingEnforcers > 0) {
            s_Hints.push_back(
                "DISGUISE WARNING: " + std::to_string(s_LivingEnforcers) + " active enforcer(s) within " + std::to_string(static_cast<int>(s_Radius)) +
                " m can see through your current disguise (nearest: " + s_NearestEnforcerName + ", " + s_NearestEnforcerOutfit + ", " +
                std::to_string(s_NearestEnforcerDistance) + " m). Keep out of their sight, avoid them, or take them out before relying on this outfit."
            );
        }
        if (s_Result["objectives"]["all_completed"].get<bool>()) {
            s_Hints.push_back("All contract objectives are completed - leave the mission area / reach an exit to finish, unless you still want to explore for a better rating.");
        }
        // Prompt reader: nearest interaction candidates around the player (keyboard hint + target).
        const nlohmann::json s_Prompts = GameplayTools::GetInteractionPromptJson(3.0, 5, true);
        s_Result["prompts"] = {
            { "count", s_Prompts.value("count", 0) },
            { "primary", s_Prompts.contains("primary") ? s_Prompts["primary"] : nlohmann::json(nullptr) }
        };
        s_Result["silent_assassin"] = NativeState::GetSilentAssassinJson();
        if (!s_Hints.empty()) {
            s_Result["hints"] = std::move(s_Hints);
        }
        return s_Result;
    }

    // ---------------------------------------------------------------------
    // get_mission_status (v0.11): targets, objectives, alerts, run ledger + SA heuristic
    // ---------------------------------------------------------------------
    nlohmann::json BuildObjectivesJson() {
        nlohmann::json s_List = nlohmann::json::array();
        int s_Total = 0;
        int s_Completed = 0;
        int s_Failed = 0;
        if (Globals::ContractsManager) {
            const auto& s_Objectives = Globals::ContractsManager->m_contractContext.m_aObjectives;
            for (size_t i = 0; i < s_Objectives.size() && i < 32; ++i) {
                const void* s_Ptr = s_Objectives[i];
                ++s_Total;
                const int s_State = ReadObjectiveStateValue(s_Ptr);
                if (s_State == 1) {
                    ++s_Completed;
                }
                else if (s_State == 2) {
                    ++s_Failed;
                }
                int s_CategoryValue = -1;
                if (s_Ptr && IsReadableMemoryRange(s_Ptr, 0x130)) {
                    const auto* s_Bytes = static_cast<const uint8_t*>(s_Ptr);
                    std::memcpy(&s_CategoryValue, s_Bytes + 240, sizeof(s_CategoryValue));
                }
                const char* s_StateName = s_State == 1 ? "completed" : (s_State == 2 ? "failed" : (s_State == 0 ? "in_progress" : "unknown"));
                const char* s_CategoryName = s_CategoryValue == 0 ? "primary" : (s_CategoryValue == 1 ? "secondary" : (s_CategoryValue == 2 ? "condition" : "unknown"));
                nlohmann::json s_Obj = {
                    { "index", static_cast<int>(i) },
                    { "category", s_CategoryName },
                    { "state", s_StateName },
                    { "state_value", s_State },
                    { "completed", s_State == 1 },
                    { "failed", s_State == 2 }
                };
                const std::string s_Event = ReadZStringAt(s_Ptr, 304);
                if (!s_Event.empty()) {
                    s_Obj["event"] = s_Event;
                }
                s_List.push_back(std::move(s_Obj));
            }
        }
        return {
            { "total", s_Total },
            { "completed", s_Completed },
            { "failed", s_Failed },
            { "all_completed", s_Total > 0 && s_Completed == s_Total },
            { "list", std::move(s_List) }
        };
    }

    nlohmann::json RatingJson(const nlohmann::json& p_Objectives) {
        auto s_SawHud = [](std::initializer_list<int> p_States) {
            for (const int s_State : p_States) {
                if (g_Mission.m_HudStates.count(s_State) != 0) {
                    return true;
                }
            }
            return false;
        };
        nlohmann::json s_Violations = nlohmann::json::array();
        nlohmann::json s_Warnings = nlohmann::json::array();
        if (!g_Mission.m_NonTargetDead.empty()) {
            s_Violations.push_back("non_target_killed");
        }
        if (g_Mission.m_BodyFoundSeen || s_SawHud({ 16 })) {
            s_Violations.push_back("body_found");
        }
        // "Searching" alone (HUD state 13 or AI status searching) is ambiguous: guards/NPCs
        // investigating something does not by itself void Silent Assassin, so it is only a
        // warning. Hard alarm/combat evidence (hunted / combat / guards alerted / arresting /
        // engaging / hostile) is still a violation.
        if (g_Mission.m_HuntedSeen || g_Mission.m_CombatSeen || s_SawHud({ 7, 8, 9, 10, 11 })) {
            s_Violations.push_back("alarms_or_combat");
        }
        if (g_Mission.m_CompromisedSeen || g_Mission.m_TrespassingSpottedSeen || g_Mission.m_HuntedSeen || s_SawHud({ 1, 12 })) {
            s_Violations.push_back("spotted_or_compromised");
        }
        if (g_Mission.m_SearchingSeen || s_SawHud({ 4, 6, 13 })) {
            s_Warnings.push_back("searching_or_investigating_seen");
        }
        if (s_SawHud({ 17, 18, 19, 20, 21 })) {
            s_Warnings.push_back("noise_or_crime_noticed");
        }
        const bool s_AllDone = p_Objectives.value("all_completed", false);
        const NativeState::SilentAssassinInfo s_GameSa = NativeState::GetSilentAssassinStatus();
        std::string s_Rating;
        if (s_GameSa.m_Available) {
            // Use the game's own HUD Silent Assassin indicator as the authoritative rating.
            if (!s_GameSa.m_Eligible) {
                s_Rating = "silent_assassin_lost";
            }
            else if (s_AllDone) {
                s_Rating = "silent_assassin_likely";
            }
            else if (!s_Warnings.empty()) {
                s_Rating = "at_risk";
            }
            else {
                s_Rating = "clean_so_far";
            }
        }
        else if (!s_Violations.empty()) {
            s_Rating = "silent_assassin_lost";
        }
        else if (!s_Warnings.empty()) {
            s_Rating = "at_risk";
        }
        else if (s_AllDone) {
            s_Rating = "silent_assassin_likely";
        }
        else {
            s_Rating = "clean_so_far";
        }
        nlohmann::json s_GameJson = NativeState::GetSilentAssassinJson();
        nlohmann::json s_RatingJson = {
            { "rating", s_Rating },
            { "rating_source", s_GameSa.m_Available ? "game_hud_indicator" : "heuristic" },
            { "silent_assassin_possible", s_GameSa.m_Available ? s_GameSa.m_Eligible : s_Violations.empty() },
            { "violations", s_Violations },
            { "warnings", s_Warnings },
            { "game_indicator", s_GameJson },
            { "note", "When game_indicator.available is true the rating comes from the game's own HUD Silent Assassin eligibility flag (ZHUDSilentAssassinOptionController.eligible): eligible=false means Silent Assassin is lost right now. violations/warnings are the mod's observation ledger (a knockout is not a kill; 'searching' alone is only a warning). If the indicator is still scanning, the heuristic from this mission attempt is used until the next call. Finish the mission and read the results screen for the official score." }
        };
        return s_RatingJson;
    }

    nlohmann::json RunReportJson(const nlohmann::json& p_Objectives, const int p_TargetsAlive, const int p_TargetsPacified, const int p_TargetsDead) {
        nlohmann::json s_Hud = nlohmann::json::object();
        for (const auto& [s_State, s_Text] : g_Mission.m_HudStates) {
            s_Hud[std::to_string(s_State)] = s_Text;
        }
        const uint64_t s_Now = GetTickCount64();
        const uint64_t s_Elapsed = g_Mission.m_Active && s_Now >= g_Mission.m_StartedAt ? s_Now - g_Mission.m_StartedAt : 0;
        return {
            { "attempt_id", g_Mission.m_AttemptId },
            { "ledger_reset_reason", g_Mission.m_ResetReason },
            { "elapsed_ms", s_Elapsed },
            { "scene_resource", g_Mission.m_Resource },
            { "observations", g_Mission.m_Observations },
            { "objectives", {
                { "total", p_Objectives.value("total", 0) },
                { "completed", p_Objectives.value("completed", 0) },
                { "failed", p_Objectives.value("failed", 0) },
                { "all_completed", p_Objectives.value("all_completed", false) }
            } },
            { "targets", {
                { "alive", p_TargetsAlive }, { "unconscious", p_TargetsPacified }, { "dead", p_TargetsDead },
                { "down", p_TargetsPacified + p_TargetsDead }
            } },
            { "non_target_kills", static_cast<int>(g_Mission.m_NonTargetDead.size()) },
            { "non_target_knockouts", static_cast<int>(g_Mission.m_NonTargetPacified.size()) },
            { "non_target_killed_names", NameListJson(g_Mission.m_NonTargetDead) },
            { "non_target_knocked_out_names", NameListJson(g_Mission.m_NonTargetPacified) },
            { "targets_killed_names", NameListJson(g_Mission.m_TargetDead) },
            { "targets_pacified_names", NameListJson(g_Mission.m_TargetPacified) },
            { "bodies_found_seen", g_Mission.m_BodyFoundSeen },
            { "alerts_seen", {
                { "trespassing", g_Mission.m_TrespassingSeen },
                { "trespassing_spotted", g_Mission.m_TrespassingSpottedSeen },
                { "suspicious", g_Mission.m_SuspiciousSeen },
                { "compromised", g_Mission.m_CompromisedSeen },
                { "searching", g_Mission.m_SearchingSeen },
                { "hunted", g_Mission.m_HuntedSeen },
                { "combat", g_Mission.m_CombatSeen }
            } },
            { "max_alert", AlertLevelName(g_Mission.m_MaxAlertLevel) },
            { "hud_states_seen", s_Hud },
            { "rating", RatingJson(p_Objectives) }
        };
    }

    nlohmann::json ToolGetMissionStatus(const nlohmann::json&) {
        IModSDK* s_Sdk = SDK();
        const TEntityRef<ZHitman5> s_Local = s_Sdk ? s_Sdk->GetLocalPlayer() : TEntityRef<ZHitman5>{};
        if (!s_Local || !s_Local.m_pInterfaceRef) {
            return {
                { "ok", false },
                { "error", "no_local_player" },
                { "hint", "No local player is present right now (main menu, loading, or no mission). Call get_state and wait until player_present is true." }
            };
        }
        const std::optional<SVector3> s_PlayerPos = TryGetPlayerPosition();
        const std::vector<NearbyActor> s_Actors = CollectActiveActors(s_PlayerPos);
        if (!ObserveMissionRun(s_Actors)) {
            return { { "ok", false }, { "error", "not_playing" }, { "hint", "The gameplay scene is not playing right now." } };
        }
        nlohmann::json s_TargetList = nlohmann::json::array();
        int s_Alive = 0;
        int s_Pacified = 0;
        int s_Dead = 0;
        std::unordered_set<std::string> s_TargetsListed;
        for (const NearbyActor& s_A : s_Actors) {
            const std::string s_Id = std::to_string(GetActorEntityId(s_A.m_Actor));
            const bool s_IsTarget = s_A.m_IsTarget || g_Mission.m_ActorIsTarget[s_Id];
            if (!s_IsTarget) {
                continue;
            }
            s_TargetsListed.insert(s_Id);
            const int s_Life = ActorLifeStatus(s_A.m_Actor);
            const bool s_PacifiedNow = s_Life == 1;
            const bool s_DeadNow = s_Life == 2;
            const bool s_AliveNow = s_Life == 0;
            if (s_DeadNow) {
                ++s_Dead;
            }
            else if (s_PacifiedNow) {
                ++s_Pacified;
            }
            else {
                ++s_Alive;
            }
            s_TargetList.push_back({
                { "id", s_Id },
                { "name", s_A.m_Name },
                { "status", s_DeadNow ? "dead" : (s_PacifiedNow ? "unconscious" : "alive") },
                { "alive", s_AliveNow },
                { "unconscious", s_PacifiedNow },
                { "dead", s_DeadNow },
                { "outfit", s_A.m_OutfitTitle }
            });
        }
        // Targets remembered in the ledger that are not in the active actor list right now.
        for (const auto& [s_Id, s_WasTarget] : g_Mission.m_ActorIsTarget) {
            if (!s_WasTarget || s_TargetsListed.count(s_Id) != 0) {
                continue;
            }
            const auto s_StatusIt = g_Mission.m_ActorStatus.find(s_Id);
            const int s_Status = s_StatusIt != g_Mission.m_ActorStatus.end() ? s_StatusIt->second : 0;
            const bool s_DeadNow = s_Status == 2;
            const bool s_PacifiedNow = s_Status == 1;
            if (s_DeadNow) {
                ++s_Dead;
            }
            else if (s_PacifiedNow) {
                ++s_Pacified;
            }
            else {
                ++s_Alive;
            }
            const auto s_NameIt = g_Mission.m_Names.find(s_Id);
            s_TargetList.push_back({
                { "id", s_Id },
                { "name", s_NameIt != g_Mission.m_Names.end() ? s_NameIt->second : s_Id },
                { "status", s_DeadNow ? "dead" : (s_PacifiedNow ? "unconscious" : "not_active") },
                { "alive", !s_DeadNow && !s_PacifiedNow },
                { "unconscious", s_PacifiedNow },
                { "dead", s_DeadNow },
                { "in_active_actor_list", false }
            });
        }
        const int s_TargetTotal = s_Alive + s_Pacified + s_Dead;
        const nlohmann::json s_Objectives = BuildObjectivesJson();
        nlohmann::json s_Result = {
            { "ok", true },
            { "scene", { { "resource", CurrentSceneResourceString() } } },
            { "targets", std::move(s_TargetList) },
            { "targets_summary", {
                { "total", s_TargetTotal }, { "alive", s_Alive }, { "unconscious", s_Pacified }, { "dead", s_Dead },
                { "all_down", s_TargetTotal > 0 && s_Alive == 0 }
            } },
            { "objectives", s_Objectives }
        };
        if (Globals::GameStatsManager) {
            s_Result["alerts"] = AiStateJson(Globals::GameStatsManager->m_gameState);
            s_Result["alerts"]["hud_status"] = NativeState::GetHudStatusJson();
        }
        s_Result["run"] = RunReportJson(s_Objectives, s_Alive, s_Pacified, s_Dead);
        s_Result["rating"] = s_Result["run"]["rating"];
        nlohmann::json s_Hints = nlohmann::json::array();
        if (s_Objectives.value("all_completed", false)) {
            s_Hints.push_back("All contract objectives are completed - leave the mission area / reach an exit to finish, unless you still want to explore for a better rating.");
        }
        const std::string s_Rating = s_Result["rating"].value("rating", "");
        const std::string s_RatingSource = s_Result["rating"].value("rating_source", "");
        if (s_Rating == "silent_assassin_lost") {
            s_Hints.push_back(std::string(s_RatingSource == "game_hud_indicator" ? "The game's HUD Silent Assassin indicator is OFF (SA eligibility lost)" : "Silent Assassin looks lost for this run") +
                " (see rating.violations / rating.game_indicator). If the user asked for SA, consider restarting the mission; otherwise finish it.");
        }
        else if (s_Rating == "silent_assassin_likely") {
            s_Hints.push_back(std::string(s_RatingSource == "game_hud_indicator" ? "The game's HUD Silent Assassin indicator is still ON" : "No violations observed") +
                " and all objectives are done - Silent Assassin is likely if you exit now.");
        }
        if (!s_Hints.empty()) {
            s_Result["hints"] = std::move(s_Hints);
        }
        return s_Result;
    }

    using ToolFn = nlohmann::json(*)(const nlohmann::json&);
    struct ToolEntry {
        const char* m_Name;
        ToolFn m_Fn;
    };
    const ToolEntry c_Tools[] = {
        { "list_outfits", &ToolListOutfits },
        { "set_disguise", &ToolSetDisguise },
        { "find_subdue_targets", &ToolFindSubdueTargets },
        { "get_area_intel", &ToolGetAreaIntel },
        { "kill_actor", &ToolKillActor },
        { "subdue_actor", &ToolSubdueActor },
        { "interact_with_current_prompt", &ToolInteractWithCurrentPrompt },
        { "revive_actor", &ToolReviveActor },
        { "list_items", &ToolListItems },
        { "list_actions", &ToolListActions },
        { "get_situation", &ToolGetSituation },
        { "get_mission_status", &ToolGetMissionStatus },
        { "get_player_inventory", &ToolGetPlayerInventory },
        { "reload", &ToolReload },
        { "holster_item", &ToolHolsterItem }
    };
}

namespace GameplayTools {
    MissionAttemptInfo GetMissionAttemptInfo() {
        MissionAttemptInfo s_Info;
        s_Info.m_AttemptId = g_Mission.m_AttemptId;
        s_Info.m_ResetReason = g_Mission.m_ResetReason;
        return s_Info;
    }

    HeldItemInfo GetHeldItemInfo() {
        const HeldItemState s_Held = ReadHeldItem();
        HeldItemInfo s_Info;
        s_Info.m_HasItem = s_Held.m_HasItem;
        s_Info.m_IsFirearm = s_Held.m_IsFirearm;
        s_Info.m_Illegal = s_Held.m_Illegal;
        s_Info.m_Holdable = s_Held.m_Holdable;
        s_Info.m_EntityId = s_Held.m_EntityId;
        s_Info.m_Title = s_Held.m_Title;
        s_Info.m_ItemId = s_Held.m_ItemId;
        return s_Info;
    }

    HeldFirearmInfo GetHeldFirearmInfo() {
        return ReadHeldItem().m_Firearm;
    }

    nlohmann::json GetHeldItemJson() {
        return HeldItemJson(ReadHeldItem());
    }

    nlohmann::json GetHeldFirearmAmmoJson() {
        return AmmoJson(ReadHeldItem().m_Firearm);
    }

    std::string GetPlayerOutfitKey() {
        auto s_Local = SDK()->GetLocalPlayer();
        if (!s_Local || !s_Local.m_pInterfaceRef) {
            return {};
        }
        ZHitman5* s_Hitman = s_Local.m_pInterfaceRef;
        if (s_Hitman->m_rOutfitKit.m_pInterfaceRef) {
            const std::string s_KitId = GuidToString(s_Hitman->m_rOutfitKit.m_pInterfaceRef->m_sId);
            if (!s_KitId.empty()) {
                return s_KitId;
            }
        }
        return GuidToString(s_Hitman->m_InitialOutfitId);
    }

    bool IsPlayerTrespassingNow() {
        if (!Globals::GameStatsManager) {
            return false;
        }
        return static_cast<bool>(Globals::GameStatsManager->m_gameState.m_bTrespassing);
    }

    nlohmann::json GetPlayerOutfitJson() {
        return PlayerOutfitJson();
    }

    ItemTargetInfo FindItemTarget(const std::string& p_ItemId, const std::string& p_Query, const bool p_IncludeOwned) {
        ItemTargetInfo s_Info;
        if (!Globals::EntityManager) {
            s_Info.m_Error = "Entity manager is not available yet.";
            return s_Info;
        }
        const std::string s_QueryLower = ToLower(p_Query);
        const std::optional<SVector3> s_PlayerPos = TryGetPlayerPosition();
        double s_BestScore = (std::numeric_limits<double>::max)();
        for (const auto& s_Pair : Globals::EntityManager->m_Entities) {
            const ZEntityRef& s_Ref = s_Pair.second;
            if (!s_Ref) {
                continue;
            }
            ZHM5Item* s_Item = s_Ref.QueryInterface<ZHM5Item>();
            if (!s_Item) {
                continue;
            }
            const uint64_t s_Id = GetEntityId(s_Ref);
            const bool s_Owned = s_Item->m_pOwner != nullptr;
            if (!p_IncludeOwned && s_Owned) {
                continue;
            }
            std::string s_TitleRaw;
            std::string s_ItemId;
            if (const ZItemConfigDescriptor* s_Desc = s_Item->m_pItemConfigDescriptor) {
                s_TitleRaw = ToStd(s_Desc->m_sTitle);
                s_ItemId = GuidToString(s_Desc->m_ItemID);
            }
            const std::string s_Title = PrettyItemTitle(s_TitleRaw);
            if (!p_ItemId.empty()) {
                if (std::to_string(s_Id) != p_ItemId) {
                    continue;
                }
            }
            else if (!s_QueryLower.empty()) {
                if (ToLower(s_Title + "\n" + s_TitleRaw + "\n" + s_ItemId).find(s_QueryLower) == std::string::npos) {
                    continue;
                }
            }
            SVector3 s_Pos{};
            const bool s_HasPos = GetEntityPosition(s_Ref, s_Pos);
            double s_Score = s_HasPos ? 0.0 : 1e6;
            if (s_HasPos && s_PlayerPos.has_value()) {
                s_Score = Distance3D(s_Pos, *s_PlayerPos);
            }
            if (s_Score >= s_BestScore) {
                continue;
            }
            s_BestScore = s_Score;
            s_Info.m_Found = true;
            s_Info.m_EntityId = s_Id;
            s_Info.m_Title = s_Title;
            s_Info.m_ItemId = s_ItemId;
            s_Info.m_Owned = s_Owned;
            s_Info.m_HasPosition = s_HasPos;
            s_Info.m_Firearm = s_Ref.QueryInterface<IFirearm>() != nullptr;
            s_Info.m_Illegal = s_Item->m_pItemConfigDescriptor ? IsItemIllegal(s_Item->m_pItemConfigDescriptor) : false;
            if (s_HasPos) {
                s_Info.m_X = s_Pos.x;
                s_Info.m_Y = s_Pos.y;
                s_Info.m_Z = s_Pos.z;
            }
            if (!p_ItemId.empty()) {
                break;
            }
        }
        if (!s_Info.m_Found) {
            if (!p_ItemId.empty()) {
                s_Info.m_Error = "No item with entity id " + p_ItemId + " exists in the current scene (it may have been picked up/removed).";
            }
            else {
                s_Info.m_Error = "No unowned world item matches '" + p_Query + "'. Use list_items to see nearby items.";
            }
        }
        return s_Info;
    }

    nlohmann::json FindNearestItemWithItemIdJson(const std::string& p_ItemId) {
        if (!Globals::EntityManager || p_ItemId.empty()) {
            return nullptr;
        }
        const std::optional<SVector3> s_PlayerPos = TryGetPlayerPosition();
        nlohmann::json s_Best = nullptr;
        double s_BestDist = (std::numeric_limits<double>::max)();
        for (const auto& s_Pair : Globals::EntityManager->m_Entities) {
            const ZEntityRef& s_Ref = s_Pair.second;
            if (!s_Ref) {
                continue;
            }
            ZHM5Item* s_Item = s_Ref.QueryInterface<ZHM5Item>();
            if (!s_Item || !s_Item->m_pItemConfigDescriptor) {
                continue;
            }
            if (GuidToString(s_Item->m_pItemConfigDescriptor->m_ItemID) != p_ItemId) {
                continue;
            }
            SVector3 s_Pos{};
            if (!GetEntityPosition(s_Ref, s_Pos)) {
                continue;
            }
            const double s_Dist = s_PlayerPos.has_value() ? static_cast<double>(Distance3D(s_Pos, *s_PlayerPos)) : 0.0;
            if (s_Dist >= s_BestDist) {
                continue;
            }
            s_BestDist = s_Dist;
            s_Best = {
                { "found", true },
                { "id", std::to_string(GetEntityId(s_Ref)) },
                { "title", PrettyItemTitle(ToStd(s_Item->m_pItemConfigDescriptor->m_sTitle)) },
                { "item_id", p_ItemId },
                { "position", Vec3Json(s_Pos) },
                { "distance", s_Dist },
                { "has_owner", static_cast<bool>(s_Item->m_pOwner) }
            };
        }
        return s_Best;
    }

    std::vector<DoorActionInfo> GetDoorActions() {
        std::vector<DoorActionInfo> s_Doors;
        if (!Globals::HM5ActionManager) {
            return s_Doors;
        }
        for (ZHM5Action* s_Action : Globals::HM5ActionManager->m_Actions) {
            if (!s_Action) {
                continue;
            }
            const int32_t s_Type = static_cast<int32_t>(s_Action->m_eActionType);
            if ((s_Type & 1) == 0) {
                continue; // opendoor actions only
            }
            SVector3 s_Pos{};
            if (!s_Action->m_Object || !GetEntityPosition(s_Action->m_Object, s_Pos)) {
                continue;
            }
            bool s_Unlock = false;
            for (size_t j = 0; j < static_cast<size_t>(s_Action->m_aSubactions.size()); ++j) {
                const ZSubaction* s_Sub = s_Action->m_aSubactions[j].m_pInterfaceRef;
                if (!s_Sub) {
                    continue;
                }
                if (ToLower(ToStd(s_Sub->m_sPromptText)).find("unlock") != std::string::npos) {
                    s_Unlock = true;
                }
            }
            bool s_Dup = false;
            for (DoorActionInfo& s_Existing : s_Doors) {
                if (std::hypot(s_Existing.m_X - s_Pos.x, s_Existing.m_Y - s_Pos.y) < 0.35f && std::fabs(s_Existing.m_Z - s_Pos.z) < 0.5f) {
                    s_Existing.m_HasUnlockPrompt = s_Existing.m_HasUnlockPrompt || s_Unlock;
                    s_Dup = true;
                    break;
                }
            }
            if (!s_Dup) {
                s_Doors.push_back({ s_Pos.x, s_Pos.y, s_Pos.z, s_Unlock });
            }
        }
        return s_Doors;
    }

    std::vector<DumpSpotInfo> GetDumpBodySpots() {
        std::vector<DumpSpotInfo> s_Spots;
        if (!Globals::HM5ActionManager) {
            return s_Spots;
        }
        for (ZHM5Action* s_Action : Globals::HM5ActionManager->m_Actions) {
            if (!s_Action) {
                continue;
            }
            for (size_t j = 0; j < static_cast<size_t>(s_Action->m_aSubactions.size()); ++j) {
                const ZSubaction* s_Sub = s_Action->m_aSubactions[j].m_pInterfaceRef;
                if (!s_Sub) {
                    continue;
                }
                if ((static_cast<int32_t>(s_Sub->m_eActionType) & 4096) == 0) {
                    continue; // AT_DUMPBODY
                }
                SVector3 s_Pos{};
                if (!s_Sub->m_Object || !GetEntityPosition(s_Sub->m_Object, s_Pos)) {
                    continue;
                }
                bool s_Dup = false;
                for (const DumpSpotInfo& s_Existing : s_Spots) {
                    if (std::hypot(s_Existing.m_X - s_Pos.x, s_Existing.m_Y - s_Pos.y) < 0.35f && std::fabs(s_Existing.m_Z - s_Pos.z) < 0.5f) {
                        s_Dup = true;
                        break;
                    }
                }
                if (!s_Dup) {
                    s_Spots.push_back({ s_Pos.x, s_Pos.y, s_Pos.z });
                }
            }
        }
        return s_Spots;
    }

    static bool GetPromptCameraForward(SVector3& p_Forward) {
        if (!Functions::GetCurrentCamera) {
            return false;
        }
        ZCameraEntity* s_Camera = Functions::GetCurrentCamera->Call();
        if (!s_Camera) {
            return false;
        }
        const SMatrix s_Matrix = s_Camera->GetObjectToWorldMatrix();
        const float s_Fx = -s_Matrix.ZAxis.x;
        const float s_Fy = -s_Matrix.ZAxis.y;
        const float s_Len = std::hypot(s_Fx, s_Fy);
        if (!(s_Len > 0.01f)) {
            return false;
        }
        p_Forward = SVector3(s_Fx / s_Len, s_Fy / s_Len, 0.0f);
        return true;
    }

    static std::string SuggestedKeyForPrompt(const std::string& p_Prompt, const int32_t p_Type) {
        const std::string s_Lower = ToLower(p_Prompt);
        if (s_Lower.find("unlock") != std::string::npos) {
            return "g"; // lockpick: G opens the item use panel, then Enter = Use
        }
        if (s_Lower == "pick up" || s_Lower == "pickup" || (p_Type & 4)) return "f";
        if (s_Lower.find("disguise") != std::string::npos || (p_Type & 32)) return "t";
        if (s_Lower.find("drag") != std::string::npos || (p_Type & 128)) return "b";
        if (s_Lower == "subdue") return "q";
        if (s_Lower.find("dump") != std::string::npos || (p_Type & 4096)) return "g"; // [G] DUMP verified in-game
        return "e";
    }

    nlohmann::json GetInteractionPromptJson(const double p_MaxDistance, const int p_Limit, const bool p_IncludeItems) {
        nlohmann::json s_Prompts = nlohmann::json::array();
        const std::optional<SVector3> s_PlayerPos = TryGetPlayerPosition();
        if (!s_PlayerPos.has_value()) {
            return { { "ok", true }, { "count", 0 }, { "primary", nullptr }, { "prompts", s_Prompts }, { "note", "No local player is available right now." } };
        }
        SVector3 s_CamFwd{};
        const bool s_HasFwd = GetPromptCameraForward(s_CamFwd);

        struct Candidate {
            double m_Score = 1e9;
            int m_Order = 0;
            nlohmann::json m_Json;
        };
        std::vector<Candidate> s_Candidates;
        int s_Order = 0;
        auto s_Add = [&](const SVector3& p_Pos, const double p_Dist, const nlohmann::json& p_Json, const std::string& p_Prompt, const bool p_Heuristic) {
            double s_Angle = 0.0;
            bool s_InFront = true;
            if (s_HasFwd) {
                const float s_Dx = p_Pos.x - s_PlayerPos->x;
                const float s_Dy = p_Pos.y - s_PlayerPos->y;
                const float s_Len = std::hypot(s_Dx, s_Dy);
                if (s_Len > 0.05f) {
                    const float s_Dot = (s_Dx * s_CamFwd.x + s_Dy * s_CamFwd.y) / s_Len;
                    s_Angle = std::acos(std::max(-1.0f, std::min(1.0f, s_Dot))) * 57.2957795;
                    s_InFront = s_Angle <= 60.0;
                }
            }
            nlohmann::json s_Json = p_Json;
            s_Json["prompt"] = p_Prompt;
            s_Json["position"] = Vec3Json(p_Pos);
            s_Json["distance"] = p_Dist;
            s_Json["angle_deg"] = s_Angle;
            s_Json["in_front"] = s_InFront;
            if (p_Heuristic) {
                s_Json["heuristic"] = true;
            }
            s_Json["key"] = SuggestedKeyForPrompt(p_Prompt, s_Json.value("subaction_type_flags", 0));
            if (p_Prompt == "Subdue") {
                s_Json["key"] = "q";
            }
            if (ToLower(p_Prompt).find("unlock") != std::string::npos) {
                s_Json["key_sequence"] = "g, enter";
            }
            Candidate s_C;
            s_C.m_Score = p_Dist + s_Angle / 45.0 + (s_InFront ? 0.0 : 6.0);
            {
                const std::string s_PromptLower = ToLower(p_Prompt);
                if (s_PromptLower.find("unlock") != std::string::npos) {
                    s_C.m_Score += 1.5; // prefer Open/Close prompts over a stale Unlock at the same door
                }
            }
            s_C.m_Order = s_Order++;
            s_C.m_Json = std::move(s_Json);
            s_Candidates.push_back(std::move(s_C));
        };

        // 1) Action manager: doors, use/containers, dump/closet, outfits ...
        if (Globals::HM5ActionManager) {
            struct Seen { std::string m_Prompt; std::string m_Action; SVector3 m_Pos; };
            std::vector<Seen> s_Seen;
            for (ZHM5Action* s_Action : Globals::HM5ActionManager->m_Actions) {
                if (!s_Action) {
                    continue;
                }
                const std::string s_ActionName = ToStd(s_Action->m_sActionName);
                SVector3 s_ActionPos{};
                const bool s_HasActionPos = s_Action->m_Object && GetEntityPosition(s_Action->m_Object, s_ActionPos);
                // If this action also exposes an Open/Close subaction, the door is not locked:
                // an "Unlock" subaction listed alongside it is stale/inactive (HUD shows E OPEN),
                // so do not report it as locked.
                bool s_ActionHasOpenOrClose = false;
                for (size_t j = 0; j < static_cast<size_t>(s_Action->m_aSubactions.size()); ++j) {
                    const ZSubaction* s_Sub = s_Action->m_aSubactions[j].m_pInterfaceRef;
                    if (!s_Sub) {
                        continue;
                    }
                    const std::string s_OtherPrompt = ToLower(ToStd(s_Sub->m_sPromptText));
                    if (s_OtherPrompt == "open" || s_OtherPrompt == "close") {
                        s_ActionHasOpenOrClose = true;
                        break;
                    }
                }
                for (size_t j = 0; j < static_cast<size_t>(s_Action->m_aSubactions.size()); ++j) {
                    const ZSubaction* s_Sub = s_Action->m_aSubactions[j].m_pInterfaceRef;
                    if (!s_Sub) {
                        continue;
                    }
                    const std::string s_Prompt = ToStd(s_Sub->m_sPromptText);
                    if (s_Prompt.empty()) {
                        continue;
                    }
                    const std::string s_PromptLower = ToLower(s_Prompt);
                    if (s_PromptLower == "leave" || s_PromptLower == "close") {
                        continue; // exit-closet / close-door prompts are only relevant when already inside/at an open door
                    }
                    if (s_PromptLower.find("unlock") != std::string::npos && s_ActionHasOpenOrClose) {
                        continue;
                    }
                    // The subaction's usable condition entity exposes its cached boolean in
                    // the reflected property "m_bValue": skip subactions that are currently
                    // unusable (e.g. the Open prompt of a locked door, or the Unlock prompt of
                    // an unlocked one) so the prompt reader matches the HUD.
                    if (s_Sub->m_rUsableCondition.m_entityRef) {
                        bool s_UsableCondition = true;
                        if (ReflectionTools::TryReadBoolProperty(s_Sub->m_rUsableCondition.m_entityRef, "m_bValue", s_UsableCondition) && !s_UsableCondition) {
                            continue;
                        }
                    }
                    SVector3 s_Pos{};
                    bool s_HasPos = false;
                    if (s_Sub->m_rContextLocation.m_entityRef && GetEntityPosition(s_Sub->m_rContextLocation.m_entityRef, s_Pos)) {
                        s_HasPos = true;
                    }
                    else if (s_Sub->m_Object && GetEntityPosition(s_Sub->m_Object, s_Pos)) {
                        s_HasPos = true;
                    }
                    else if (s_HasActionPos) {
                        s_Pos = s_ActionPos;
                        s_HasPos = true;
                    }
                    if (!s_HasPos) {
                        continue;
                    }
                    const double s_Dist = Distance3D(s_Pos, *s_PlayerPos);
                    if (s_Dist > p_MaxDistance) {
                        continue;
                    }
                    bool s_Dup = false;
                    for (const Seen& s_Old : s_Seen) {
                        if (s_Old.m_Prompt == s_Prompt && s_Old.m_Action == s_ActionName &&
                            std::hypot(s_Old.m_Pos.x - s_Pos.x, s_Old.m_Pos.y - s_Pos.y) < 0.35f && std::fabs(s_Old.m_Pos.z - s_Pos.z) < 0.5f) {
                            s_Dup = true;
                            break;
                        }
                    }
                    if (s_Dup) {
                        continue;
                    }
                    s_Seen.push_back({ s_Prompt, s_ActionName, s_Pos });
                    const int32_t s_TypeFlags = static_cast<int32_t>(s_Sub->m_eActionType);
                    nlohmann::json s_Json = {
                        { "kind", "action" },
                        { "action", s_ActionName },
                        { "description", ToStd(s_Sub->m_sPromptDescriptionText) },
                        { "subaction_type", ActionTypeFlagsText(s_TypeFlags) },
                        { "subaction_type_flags", s_TypeFlags },
                        { "visible", static_cast<bool>(s_Action->m_bVisible) }
                    };
                    if (!s_Json["description"].get<std::string>().empty() && ToLower(s_Prompt) == "unlock") {
                        s_Json["description"] = s_Json["description"].get<std::string>() + " (locked - use the lockpick from the item panel or find a key)";
                    }
                    s_Add(s_Pos, s_Dist, s_Json, s_Prompt, false);
                }
            }
        }

        // 2) Unowned world items: pick up with F.
        if (p_IncludeItems && Globals::EntityManager) {
            for (const auto& s_Pair : Globals::EntityManager->m_Entities) {
                const ZEntityRef& s_Ref = s_Pair.second;
                if (!s_Ref) {
                    continue;
                }
                ZHM5Item* s_Item = s_Ref.QueryInterface<ZHM5Item>();
                if (!s_Item || s_Item->m_pOwner) {
                    continue;
                }
                SVector3 s_Pos{};
                if (!GetEntityPosition(s_Ref, s_Pos)) {
                    continue;
                }
                const double s_Dist = Distance3D(s_Pos, *s_PlayerPos);
                if (s_Dist > p_MaxDistance) {
                    continue;
                }
                std::string s_TitleRaw;
                std::string s_ItemId;
                bool s_Illegal = false;
                if (const ZItemConfigDescriptor* s_Desc = s_Item->m_pItemConfigDescriptor) {
                    s_TitleRaw = ToStd(s_Desc->m_sTitle);
                    s_ItemId = GuidToString(s_Desc->m_ItemID);
                    s_Illegal = IsItemIllegal(s_Desc);
                }
                const std::string s_Title = PrettyItemTitle(s_TitleRaw);
                nlohmann::json s_Json = {
                    { "kind", "item" },
                    { "id", std::to_string(GetEntityId(s_Ref)) },
                    { "description", s_Title },
                    { "title", s_Title },
                    { "item_id", s_ItemId },
                    { "in_interaction_reach", s_Dist <= 1.6 },
                    { "interaction_range_m", 1.6 },
                    { "illegal", s_Illegal },
                    { "firearm", s_Ref.QueryInterface<IFirearm>() != nullptr }
                };
                s_Add(s_Pos, s_Dist, s_Json, "Pick up", false);
            }
        }

        // 3) Nearby actors: bodies (take disguise T / drag body B) and very close living actors (subdue Q).
        if (Globals::ActorManager) {
            for (const auto& s_Entry : Globals::ActorManager->m_activatedActors) {
                ZActor* s_Actor = s_Entry.m_pInterfaceRef;
                if (!s_Actor) {
                    continue;
                }
                SVector3 s_Pos{};
                if (!GetActorPositionInWorld(s_Actor, s_Pos)) {
                    continue;
                }
                const double s_Dist = Distance3D(s_Pos, *s_PlayerPos);
                if (s_Dist > p_MaxDistance) {
                    continue;
                }
                if (s_Actor->IsAlive() && !s_Actor->IsPacified()) {
                    if (!static_cast<bool>(s_Actor->m_bCrowdCharacter) && s_Dist <= 1.8) {
                        nlohmann::json s_Json = {
                            { "kind", "actor" },
                            { "actor", ToStd(s_Actor->GetActorName()) },
                            { "runtime_id", s_Actor->m_nActorRuntimeId },
                            { "description", "conscious actor" }
                        };
                        s_Add(s_Pos, s_Dist, s_Json, "Subdue", true);
                    }
                    continue;
                }
                std::string s_Name = ToStd(s_Actor->GetActorName());
                if (s_Name.empty()) {
                    s_Name = ToStd(s_Actor->m_sActorName);
                }
                std::string s_Outfit;
                if (const ZGlobalOutfitKit* s_Kit = s_Actor->m_rOutfit.m_pInterfaceRef) {
                    s_Outfit = ToStd(s_Kit->m_sTitle);
                }
                if (!static_cast<bool>(s_Actor->m_bBlockDisguisePickup) && !static_cast<bool>(s_Actor->m_bNude)) {
                    nlohmann::json s_Json = {
                        { "kind", "actor" },
                        { "actor", s_Name },
                        { "outfit", s_Outfit },
                        { "description", "disguise: " + s_Outfit }
                    };
                    s_Add(s_Pos, s_Dist, s_Json, "Take disguise", false);
                }
                if (!static_cast<bool>(s_Actor->m_bBodyHidden) && !static_cast<bool>(s_Actor->m_bIsBeingDragged)) {
                    nlohmann::json s_Json = {
                        { "kind", "actor" },
                        { "actor", s_Name },
                        { "outfit", s_Outfit },
                        { "description", "body" }
                    };
                    s_Add(s_Pos, s_Dist, s_Json, "Drag body", false);
                }
            }
        }

        std::sort(s_Candidates.begin(), s_Candidates.end(), [](const Candidate& p_A, const Candidate& p_B) {
            if (p_A.m_Score != p_B.m_Score) {
                return p_A.m_Score < p_B.m_Score;
            }
            return p_A.m_Order < p_B.m_Order;
        });
        const int s_Limit = (std::max)(1, p_Limit);
        nlohmann::json s_Primary = nullptr;
        for (size_t i = 0; i < s_Candidates.size(); ++i) {
            if (static_cast<int>(i) >= s_Limit) {
                break;
            }
            if (s_Primary.is_null() && (s_Candidates[i].m_Json.value("in_front", true) || !s_HasFwd)) {
                s_Primary = s_Candidates[i].m_Json;
            }
            s_Prompts.push_back(s_Candidates[i].m_Json);
        }
        if (s_Primary.is_null() && !s_Prompts.empty()) {
            s_Primary = s_Prompts[0];
        }
        return {
            { "ok", true },
            { "count", s_Candidates.size() },
            { "max_distance", p_MaxDistance },
            { "primary", s_Primary },
            { "prompts", s_Prompts },
            { "note", "Heuristic prompt reader built from ZHM5ActionManager actions/subactions, unowned world items and nearby actors, filtered to max_distance and ranked by view angle + distance. It lists what you can interact with right now and the suggested key (e=open/close/use/closet, f=pick up, t=take disguise, b=drag body, q=subdue, g=dump body or lockpick on Unlock then Enter). The real HUD decides per-frame focus; some prompts (e.g. Vault/Climb, weapon draw) are not in this list. Confirm with a screenshot when a key does nothing." }
        };
    }

    bool IsHoldingFirearm() {
        const HeldItemState s_Held = ReadHeldItem();
        return s_Held.m_HasItem && s_Held.m_IsFirearm;
    }

    bool HasItemInHand() {
        return ReadHeldItem().m_HasItem;
    }

    void SetAutoHolsterIllegal(const bool p_Enable) {
        g_AutoHolsterIllegal.store(p_Enable, std::memory_order_relaxed);
    }

    bool IsAutoHolsterIllegal() {
        return g_AutoHolsterIllegal.load(std::memory_order_relaxed);
    }

    void Tick(const uint64_t p_NowMs) {
        TickMissionTracker();
        if (g_Mission.m_Active) {
            SampleActorMotion(p_NowMs);
        }
        // Pre-warm the background lookup for the game's HUD Silent Assassin indicator so
        // the first get_mission_status / get_situation after a load usually has it ready.
        {
            static uint64_t s_NextSaPollMs = 0;
            if (p_NowMs >= s_NextSaPollMs) {
                s_NextSaPollMs = p_NowMs + 500;
                NativeState::GetSilentAssassinStatus();
            }
        }
        for (auto s_It = g_PendingKeyTaps.begin(); s_It != g_PendingKeyTaps.end();) {
            if (p_NowMs >= s_It->m_AtMs) {
                InputTools::InjectKeyTap(s_It->m_Key.c_str(), s_It->m_HoldMs, true);
                s_It = g_PendingKeyTaps.erase(s_It);
            }
            else {
                ++s_It;
            }
        }
        if (g_SubduePending) {
            if (p_NowMs >= g_SubdueNextTapAtMs) {
                if (g_SubdueTapsRemaining > 0) {
                    InputTools::InjectKeyTap("q", g_SubdueHoldMs, true);
                    --g_SubdueTapsRemaining;
                    g_SubdueNextTapAtMs = p_NowMs + g_SubdueTapIntervalMs;
                    if (g_SubdueTapsRemaining == 0) {
                        g_SubduePending = false;
                    }
                }
                else {
                    g_SubduePending = false;
                }
            }
            return;
        }

        // Auto-holster illegal items that are merely being carried around. Skip while the game
        // is paused (popups/menus swallow H and would waste the retry attempts).
        if (Globals::GameTimeManager != nullptr && Globals::GameTimeManager->m_bPaused) {
            return;
        }
        if (p_NowMs < g_NextHandCheckMs) {
            return;
        }
        g_NextHandCheckMs = p_NowMs + 350;
        const HeldItemState s_Held = ReadHeldItem();
        if (!s_Held.m_HasItem) {
            g_HolsterItemEntityId = 0;
            g_HolsterAttempts = 0;
            return;
        }
        if (s_Held.m_EntityId != g_HolsterItemEntityId) {
            g_HolsterItemEntityId = s_Held.m_EntityId;
            g_HolsterAttempts = 0;
        }
        if (!g_AutoHolsterIllegal.load(std::memory_order_relaxed) || !s_Held.m_Illegal) {
            return;
        }
        if (g_HolsterAttempts >= 4) {
            return;
        }
        // A pickup/equip animation can swallow the first H press, so retry a few times.
        if (p_NowMs - g_LastHolsterPressMs < 1200) {
            return;
        }
        if (!InputTools::IsGameForeground() || InputTools::AnyInputHeld()) {
            return;
        }
        const std::string s_Job = Automation::ActiveJobName();
        if (s_Job == "shoot" || s_Job == "aim_at" || s_Job == "run_sequence" || s_Job == "equip_item") {
            return;
        }
        if (!InputTools::InjectKeyTap("h", 120, true)) {
            return;
        }
        g_LastHolsterPressMs = p_NowMs;
        ++g_HolsterAttempts;
    }

    void Shutdown() {
        g_SubduePending = false;
        g_PendingKeyTaps.clear();
        g_Mission = MissionLedger{};
        g_PendingResetReason = "start";
    }

    bool TryCall(const std::string& p_Name, const nlohmann::json& p_Arguments, nlohmann::json& p_Result) {
        for (const ToolEntry& s_Tool : c_Tools) {
            if (p_Name == s_Tool.m_Name) {
                p_Result = s_Tool.m_Fn(p_Arguments.is_object() ? p_Arguments : nlohmann::json::object());
                return true;
            }
        }
        return false;
    }

    nlohmann::json ListTools() {
        // Split into two parse calls: MSVC truncates a single string literal at 16380 chars.
        nlohmann::json s_Tools = nlohmann::json::parse(R"JSON([
            {
                "name": "list_outfits",
                "description": "List outfit/disguise kits loaded in the current scene (from the content kit manager). Filter by 'query' substring against common name, title, or GUID. Each entry reports id/name/title, whether it is available as a hero disguise, AI category (Guard/Crew/Waiter/Security/Bodyguard/...), outfit type, authority/weapons-allowed flags, a coarse 'access_hint' describing where the outfit is usually legal, and per-charset variation counts. The real legality is enforced by the game's trespass zones; get_area_intel tells you which outfits people wear around you. Use with set_disguise.",
                "inputSchema": {
                    "type": "object",
                    "properties": {
                        "query": { "type": "string", "description": "Case-insensitive substring filter on name/title/id, e.g. 'guard', 'Engineer', 'Chef'." },
                        "limit": { "type": "integer", "minimum": 1, "maximum": 1000, "description": "Default 60." }
                    },
                    "additionalProperties": false
                }
            },
            {
                "name": "set_disguise",
                "description": "Change the local player's (or an NPC's) outfit/disguise using the game's outfit kits and ZHitman5_SetOutfit / ZActor_SetOutfit. Choose the outfit by 'outfit' (name/title/id substring from list_outfits) or copy one from an NPC with 'from_actor'/'from_actor_id'. Select charset/variation with 'charset'/'variation'. Only outfits loaded for the current scene can be applied.",
                "inputSchema": {
                    "type": "object",
                    "properties": {
                        "outfit": { "type": "string", "description": "Outfit common name, title, GUID, or unique substring (as shown by list_outfits)." },
                        "from_actor": { "type": "string", "description": "Copy the outfit (and charset/variation, unless given) from this actor name/substring." },
                        "from_actor_id": { "type": [ "integer", "string" ], "description": "Copy the outfit from this actor entity id." },
                        "target": { "type": "string", "enum": [ "player", "actor" ], "description": "Whose outfit to change. Default 'player'." },
                        "actor_id": { "type": [ "integer", "string" ], "description": "Target actor entity id when target='actor'." },
                        "actor_name": { "type": "string", "description": "Target actor name/substring when target='actor'." },
                        "charset": { "type": "integer", "minimum": 0, "description": "Charset index. Default 0 (or copied from source actor)." },
                        "variation": { "type": "integer", "minimum": 0, "description": "Outfit variation index. Default 0 (or copied from source actor)." },
                        "enable_modifiers": { "type": "boolean", "description": "Enable outfit modifiers (NPC-only visual traits). Default false." }
                    },
                    "additionalProperties": false
                }
            },
            {
                "name": "kill_actor",
                "description": "Kill an NPC immediately via the game's ZActor_KillActor function. Choose the actor by 'actor_id'/'actor_name' (or 'id'/'name'). Optional 'damage_event' (undefined, subdue, shoot, poison, pushover, accident) and 'death_behavior' (impact_anim, no_impact_anim, no_velocity, no_ragdoll). Returns the actor's alive/dead/pacified/hp state right after the call.",
                "inputSchema": {
                    "type": "object",
                    "properties": {
                        "actor_id": { "type": [ "integer", "string" ] },
                        "actor_name": { "type": "string" },
                        "id": { "type": [ "integer", "string" ], "description": "Alias for actor_id." },
                        "name": { "type": "string", "description": "Alias for actor_name." },
                        "damage_event": { "type": "string", "description": "Default 'undefined' (same as SDK editor kill button)." },
                        "death_behavior": { "type": "string", "description": "Default 'impact_anim'." }
                    },
                    "additionalProperties": false
                }
            },
            {
                "name": "find_subdue_targets",
                "description": "Analyze active NPCs and rank the best (most isolated) knockout/disguise targets: for each living non-target actor it computes the distance to the nearest other living actor, distance to the nearest guard/authority outfit, and all living witnesses within witness_radius (default 8 m). 'isolated': true means nobody is within that radius, so a subdue is unlikely to be seen. Filter by 'outfit' (substring on outfit title/id), 'guards_only', 'max_player_distance', and sort order is most isolated first. Use the chosen actor's outfit with set_disguise from_actor to take their disguise (or subdue/kill them first for realism).",
                "inputSchema": {
                    "type": "object",
                    "properties": {
                        "outfit": { "type": "string", "description": "Only consider actors whose outfit title/id contains this substring (e.g. 'Yacht Security', 'Crew', 'Engineer')." },
                        "guards_only": { "type": "boolean", "description": "Only consider actors wearing guard/authority outfits. Default false." },
                        "witness_radius": { "type": "number", "minimum": 1, "maximum": 50, "description": "Radius used to count witnesses around each candidate. Default 8 m." },
                        "max_player_distance": { "type": "number", "minimum": 0, "description": "Only consider actors within this distance of the player." },
                        "include_targets": { "type": "boolean", "description": "Include contract targets as candidates. Default false." },
                        "limit": { "type": "integer", "minimum": 1, "maximum": 200, "description": "Default 25." }
                    },
                    "additionalProperties": false
                }
            },
            {
                "name": "get_area_intel",
                "description": "Area/disguise intel + live trespass risk + witnesses around the player: reports the player's current outfit (AI category/type/flags), all living actors within 'radius' (default 15 m) with outfits/distances, outfit groups, same-outfit count (strong hint the outfit is legal here), guards/enforcers, and a hint. Also returns: trespass_risk {trespassing_now (live flag), status, hud_status, exact_available, source (exact_zones/learned for the current outfit), legal_nodes/restricted_nodes, total_nodes}; witnesses {radius, count, listed (nearest 8 living actors with is_guard/is_enforcer/same_outfit), you_are_in_vision_cone, in_guard_cone, in_enforcer_cone, top_observer, nearest_observer_distance, exposure_risk} - whether you stand in someone's vision cone right now; suspicion {status, hitman_in_vision, npc_question, npc_exclamation, disguise_suspicious, disguise_compromised} (live game flags; per-actor suspicion is not exposed by the SDK). Change disguise with set_disguise (e.g. from_actor) when trespassing or exposed to enforcers.",
                "inputSchema": {
                    "type": "object",
                    "properties": {
                        "radius": { "type": "number", "minimum": 1, "maximum": 60, "description": "Search radius around the player in metres. Default 15." },
                        "witness_radius": { "type": "number", "minimum": 1, "maximum": 60, "description": "Radius for the witnesses list / count. Default 10 m." }
                    },
                    "additionalProperties": false
                }
            },
            {
                "name": "subdue_actor",
                "description": "Perform the game's own non-lethal subdue (knockout) on an NPC through input. LEGIT BY DEFAULT: it does not move the player - walk/stand close behind the NPC with walk_to_xyz first, then it MASHES Q 'taps' times (default 18, every tap_interval_ms; the first press grabs the NPC and further presses finish the knockout - a single Q press only starts the chokehold). Pass teleport=true (explicit cheat, never for a legit/no-cheat run) to be teleported directly behind the NPC first. This call returns immediately and the taps are paced from the frame tick; the subdue animation plays asynchronously, so wait a few seconds and call get_actor / get_mission_status to confirm 'pacified'/'unconscious': true (a knockout is NOT a kill). Every call (or dry_run=true, which moves nothing and presses nothing) reports 'analysis': whether the target is isolated, nearest other actor/guard distance and the list of living witnesses within 'witness_radius' (default 8 m) - if isolated is false the knockout will likely be noticed. If the NPC is alerted or a tutorial/help popup interrupts the animation, press enter and call subdue_actor again. ZActor_KillActor's eDE_Subdue event is lethal, so this input-driven path is the way to knock NPCs out without killing them.",
                "inputSchema": {
                    "type": "object",
                    "properties": {
                        "actor_id": { "type": [ "integer", "string" ] },
                        "actor_name": { "type": "string" },
                        "id": { "type": [ "integer", "string" ] },
                        "name": { "type": "string" },
                        "dry_run": { "type": "boolean", "description": "Only analyze the target/witnesses; do not move or press Q. Default false." },
                        "witness_radius": { "type": "number", "minimum": 1, "maximum": 50, "description": "Radius for counting witnesses around the target. Default 8 m." },
                        "teleport": { "type": "boolean", "description": "CHEAT: teleport directly behind the NPC before pressing Q. Default false (the player must already stand within ~1.2 m behind the NPC)." },
                        "distance": { "type": "number", "minimum": 0.3, "maximum": 2.0, "description": "Distance behind the NPC in metres. Default 0.85." },
                        "hold_ms": { "type": "integer", "minimum": 30, "maximum": 5000, "description": "How long each Q tap is held. Default 100." },
                        "taps": { "type": "integer", "minimum": 1, "maximum": 80, "description": "How many times to tap Q. Finishing a subdue needs repeated Q presses (first grabs, more knock out). Default 18." },
                        "tap_interval_ms": { "type": "integer", "minimum": 60, "maximum": 2000, "description": "Delay between repeated Q taps. Default 170." },
                        "delay_ms": { "type": "integer", "minimum": 0, "maximum": 5000, "description": "Delay before the first Q tap (after a teleport) so the in-game prompt can appear. Default 500." }
                    },
                    "additionalProperties": false
                }
            },
            {
                "name": "interact_with_current_prompt",
                "description": "Press the suggested key for the current interaction prompt candidate (from the heuristic prompt reader: pick up F, take disguise T, drag body B, subdue Q, open/use/closet E, dump G held ~1.9 s, unlock G then Enter ~0.4 s later). Fails with no_prompt_in_range when nothing is in front. Use this instead of guessing keys; verify with get_situation or a screenshot. For precise pickup/disguise/body handling prefer pick_up_item / take_disguise / hide_body which verify completion.",
                "inputSchema": {
                    "type": "object",
                    "properties": {
                        "max_distance": { "type": "number", "minimum": 0.3, "maximum": 12, "description": "Prompt candidate search radius in metres. Default 3.0." }
                    },
                    "additionalProperties": false
                }
            },
            {
                "name": "revive_actor",
                "description": "Revive (or wake up) an NPC via the game's ZActor_ReviveActor function. Works on dead or pacified actors; returns their state after the call.",
                "inputSchema": {
                    "type": "object",
                    "properties": {
                        "actor_id": { "type": [ "integer", "string" ] },
                        "actor_name": { "type": "string" },
                        "id": { "type": [ "integer", "string" ] },
                        "name": { "type": "string" }
                    },
                    "additionalProperties": false
                }
            },
            {
                "name": "list_items",
                "description": "List item entities (ZHM5Item) in the current scene with their display title, repository item id, position and distance to the player, nearest first. Each item also reports 'illegal' (it shows the red Illegal Item HUD badge when held visibly), 'holdable' (can be held in hand) and 'firearm' (it is a gun usable with shoot). Filter by 'query' substring on title/item id and 'max_distance' metres. Useful for locating weapons, keys, tools, disguises and objective items to walk to and pick up.",
                "inputSchema": {
                    "type": "object",
                    "properties": {
                        "query": { "type": "string", "description": "Case-insensitive substring filter on item title or item id." },
                        "max_distance": { "type": "number", "minimum": 0, "description": "Only include items within this many metres of the player." },
                        "limit": { "type": "integer", "minimum": 1, "maximum": 1000, "description": "Default 50." }
                    },
                    "additionalProperties": false
                }
            },
            {
                "name": "list_actions",
                "description": "List interaction actions registered in the scene's action manager (ZHM5ActionManager): action name (opendoor/closedoor/use/pickup/clothbundle/...), action_type_name flags, default item name, target object entity id, world position, distance to the player (nearest first), visible flag and subaction_count. With include_subactions=true each action also carries its ZSubaction list: prompt text, description, input_action_name (Pickup/Door/TakeDisguise/DragDropBody/DumpBody/...), action_type_name, context_position and object_position. Filter by 'query' substring (action name, default item name or prompt text) and 'max_distance'. This is also the data behind get_interaction_prompt.",
                "inputSchema": {
                    "type": "object",
                    "properties": {
                        "query": { "type": "string", "description": "Case-insensitive substring filter on action name, default item name or prompt text." },
                        "max_distance": { "type": "number", "minimum": 0, "description": "Only include actions within this many metres of the player." },
                        "limit": { "type": "integer", "minimum": 1, "maximum": 2000, "description": "Default 50." },
                        "include_subactions": { "type": "boolean", "description": "Include the subaction list (prompt text, input action, context position). Default false." }
                    },
                    "additionalProperties": false
                }
            }
        ])JSON");

        const nlohmann::json s_MoreTools = nlohmann::json::parse(R"JSON([
            {
                "name": "get_situation",
                "description": "Compact one-call situation snapshot for decision making - prefer this over calling get_state/get_player/get_player_inventory/get_actors separately. Returns: scene (stage_name, resource, paused); player (position, hp/max_hp, outfit, held_item with ammo, holding_illegal_item, holding_firearm, auto_holster_illegal); live 'alerts' from the game's AI state (status: clear/trespassing/suspicious/searching/alerted/compromised/hunted/arrest/combat, tension, trespassing_spotted, disguise_compromised, body_found, hitman_in_vision, npc question/exclamation marks, enemies alerted/engaged/in combat counts, and hud_status = the game's exact HUD status line: {available, source, state (1-22), text, text_key}, e.g. state 5 'Clear', 13 'Searching', 8 'Hunting', 3 'Hostile Area' - fills in a few seconds after load ('scanning'), and the status line stays 'Clear' while only the separate TRESPASSING banner shows, so trust alerts.trespassing for that); live 'objectives' (total/completed/failed/all_completed and a list with index, category primary/secondary/condition, state in_progress/completed/failed, event); nearby (nearest living actors with distance/outfit/is_guard/is_target/pacified, nearest unowned items with position/illegal/firearm, counts); trespass_memory (known_legal_nodes/known_restricted_nodes, exact_available/exact_used, exact_legal_nodes/exact_restricted_nodes, source 'exact_zones' or 'learned' - exact = the game's ZTrespassingRuleEntity/disguise-zone evaluation for your current outfit); prompts.primary (heuristic prompt reader, same as get_interaction_prompt); and short hints. 'alerts.status' is derived from live flags/counters (clear, trespassing, trespassing_spotted, suspicious, compromised, searching, hunted) - 'hunted' means guards are actively hunting/engaging, possibly open combat. Use a screenshot for geometry and exact on-screen prompt focus. For contract targets, the Silent Assassin rating heuristic and the run report use get_mission_status. Use radius/actor_limit/item_limit to keep output small.",
                "inputSchema": {
                    "type": "object",
                    "properties": {
                        "radius": { "type": "number", "minimum": 1, "maximum": 50, "description": "Radius in metres for nearby actors/items. Default 12." },
                        "actor_limit": { "type": "integer", "minimum": 0, "maximum": 30, "description": "Max nearby actors to list (nearest first). Default 6; 0 hides actors." },
                        "item_limit": { "type": "integer", "minimum": 0, "maximum": 30, "description": "Max nearby unowned items to list (nearest first). Default 6; 0 hides items." },
                        "include_actors": { "type": "boolean", "description": "Include nearby living actors. Default true." },
                        "include_items": { "type": "boolean", "description": "Include nearby unowned items. Default true." },
                        "debug": { "type": "boolean", "description": "Include all internal AI state snapshots for debugging. Default false." }
                    },
                    "additionalProperties": false
                }
            },
            {
                "name": "get_mission_status",
                "description": "Mission-aware status snapshot for decisions and the end-of-run report: targets (contract targets with status alive/unconscious/dead and targets_summary {total, alive, unconscious, dead, all_down}), live objectives (total/completed/failed/all_completed + list), alerts (same AI state as get_situation.alerts, incl. hud_status = exact HUD status line), rating = Silent Assassin heuristic {rating: clean_so_far | at_risk | silent_assassin_likely | silent_assassin_lost, silent_assassin_possible, violations [non_target_killed, body_found, alarms_or_combat, spotted_or_compromised], warnings [noise_or_crime_noticed], note}, and run = the run report: elapsed_ms, observations, objectives, targets, non_target_kills / non_target_knockouts (+ names), targets_killed/pacified names, bodies_found_seen, alerts_seen {trespassing, trespassing_spotted, suspicious, compromised, searching, hunted, combat}, max_alert, hud_states_seen, rating. The mod observes actor alive->dead/pacified transitions and alert flags on every get_situation / get_area_intel / get_mission_status call during the mission (the ledger resets when the mission scene (re)loads). The rating is a heuristic - the game's own rating / SA violation readout is not read on this build. Use it to check whether targets are down, whether SA is still possible, and for the end-of-mission summary.",
                "inputSchema": { "type": "object", "properties": {}, "additionalProperties": false }
            },
            {
                "name": "reload",
                "description": "Reload the firearm currently in the player's hand by pressing R. Reports the ammo before the reload (ammo_before: in_magazine, magazine_capacity, in_pocket, ammo_type, infinite_ammo). If the magazine is full it returns ok:true, reloaded:false, reason:'magazine_full'. If there is no firearm in hand it returns error:'no_firearm_in_hand' (equip one with equip_item or call shoot, which auto-draws); if there is no reserve ammo it returns error:'no_reserve_ammo'. The reload animation takes a moment - wait ~2-3 seconds and call get_player_inventory / get_situation to confirm ammo.in_magazine increased. Requires HITMAN in the foreground. shoot also reloads automatically when it runs empty and has reserve ammo.",
                "inputSchema": {
                    "type": "object",
                    "properties": {},
                    "additionalProperties": false
                }
            },
            {
                "name": "get_player_inventory",
                "description": "Get the local player's outfit/disguise (id, common name, title, kit id, charset, variation), health, and the item currently in hand: held_item {id, title, item_id, item_type, illegal, holdable, firearm, ammo?} or null, plus holding_illegal_item, holding_firearm, top-level ammo (null unless a firearm is held: in_magazine, magazine_capacity, in_pocket, ammo_type, ammo_type_name, infinite_ammo) and auto_holster_illegal. 'illegal' is the game's red Illegal Item HUD flag (e.g. ICA Remote Explosive, Flash Grenade, pistols): holding such an item visibly can get you spotted/trespassed, so holster it with holster_item (or H) when not needed. World items/actions are available through list_items and list_actions.",
                "inputSchema": {
                    "type": "object",
                    "properties": {},
                    "additionalProperties": false
                }
            },
            {
                "name": "holster_item",
                "description": "Put away (holster) the item currently in the player's hand by pressing H. Reports the item that was in hand. If nothing is held it returns ok with holstered:false. Illegal items (get_player_inventory.held_item.illegal / holding_illegal_item) should be holstered whenever you do not need them in hand. Requires HITMAN in the foreground (otherwise not_foreground). Auto-holster is OFF by default (opt-in via auto_holster_illegal = true in hitmanmcp.ini).",
                "inputSchema": {
                    "type": "object",
                    "properties": {},
                    "additionalProperties": false
                }
            }
        ])JSON");

        for (const auto& s_Tool : s_MoreTools) {
            s_Tools.push_back(s_Tool);
        }
        return s_Tools;
    }
}
