#pragma once

// Implementation of the dynamic favorites feature.
// Included by exactly one translation unit (GraphTableSetupNodes.cpp).

#include "Favorites/Favorites.h"

#include <algorithm>
#include <cctype>
#include <fstream>
#include <iomanip>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "Core/Thread.h"
#include "Core/ThreadManager.h"
#include "GameAPI/Game.h"
#include "Game/LocaleManager.h"
#include "Util/StringUtil.h"
#include "Util/LegacyUtil.h"
#include "Util/UIUtil.h"

namespace {
    constexpr const char* HUB_PREFIX = "AFavoritesHub_";
    constexpr int DEFAULT_TOGGLE_KEY = 81;  // numpad 3

    struct Family {
        std::string key = "";
        std::string label = "";
        Graph::Node* representative = nullptr;  // donor for actors / speeds / furniture
        Graph::Node* entryNode = nullptr;       // the single top level node we attach to
        Graph::Node* hub = nullptr;
        std::vector<Graph::Node*> pages;
        std::vector<Graph::Node*> intros;
        std::unordered_set<std::string> nodeIds;
    };

    struct FavoritesState {
        bool loaded = false;
        std::string pendingSelection = "";
        bool flowActive = false;
        Graph::Node* flowHub = nullptr;
        int toggleKey = DEFAULT_TOGGLE_KEY;
        std::unordered_map<std::string, Family> families;
        std::unordered_map<std::string, std::string> entryOverrides;
        std::vector<Graph::Node*> hubs;
    };

    FavoritesState& getState() {
        static FavoritesState instance;
        return instance;
    }

    std::string sexLetter(Graph::Node* node, size_t index) {
        if (!node || index >= node->actors.size()) {
            return "A";
        }
        switch (node->actors[index].condition.sex) {
            case GameAPI::GameSex::MALE:
                return "M";
            case GameAPI::GameSex::FEMALE:
                return "F";
            default:
                return "A";
        }
    }

    // furniture master type | actor count | sexes in actor order, e.g. "none|2|MF"
    std::string familyKey(Graph::Node* node) {
        std::string furniture = "none";
        if (node && node->furnitureType) {
            Furniture::FurnitureType* master = node->furnitureType->getMasterType();
            furniture = master ? master->id : node->furnitureType->id;
        }

        std::string sexes;
        if (node) {
            for (size_t i = 0; i < node->actors.size(); i++) {
                sexes += sexLetter(node, i);
            }
        }

        return furniture + "|" + std::to_string(node ? node->actors.size() : 0) + "|" + sexes;
    }

    std::string familyLabel(const std::string& key) {
        std::vector<std::string> parts = StringUtil::split(key, '|');
        std::string furniture = parts.size() > 0 ? parts[0] : "none";
        std::string sexes = parts.size() > 2 ? parts[2] : "";

        std::string label = "Favorites " + sexes;
        if (furniture != "none" && !furniture.empty()) {
            label += " (" + furniture + ")";
        }
        return label;
    }

    std::string sanitize(const std::string& key) {
        std::string out;
        for (char c : key) {
            out += (std::isalnum(static_cast<unsigned char>(c)) ? c : '_');
        }
        return out;
    }

    struct PatchedReturn {
        std::vector<Graph::Node*> original;
    };

    std::unordered_map<Graph::Node*, PatchedReturn>& returnPatches() {
        static std::unordered_map<Graph::Node*, PatchedReturn> map;
        return map;
    }

    std::unordered_map<Graph::Node*, std::string>& hubFamilies() {
        static std::unordered_map<Graph::Node*, std::string> map;
        return map;
    }

    bool isReturnNavigation(const Graph::Navigation& navigation) {
        return navigation.icon == UI::getIconTexture("OStim/symbols/return");
    }

    Graph::Navigation* findReturnNavigation(Graph::Node* node) {
        if (!node) {
            return nullptr;
        }
        for (auto& navigation : node->navigations) {
            if (isReturnNavigation(navigation)) {
                return &navigation;
            }
        }
        return nullptr;
    }

    // "ABillyyRcgsquatup-4" -> "ABillyyRcgsquatup": speed variants of one animation
    std::string baseName(const std::string& id) {
        size_t dash = id.rfind('-');
        if (dash == std::string::npos || dash + 1 >= id.size()) {
            return id;
        }
        for (size_t i = dash + 1; i < id.size(); i++) {
            if (!std::isdigit(static_cast<unsigned char>(id[i]))) {
                return id;
            }
        }
        return id.substr(0, dash);
    }

    int stageIndex(const std::string& id) {
        size_t dash = id.rfind('-');
        if (dash == std::string::npos || dash + 1 >= id.size()) {
            return 0;
        }
        int value = 0;
        for (size_t i = dash + 1; i < id.size(); i++) {
            if (!std::isdigit(static_cast<unsigned char>(id[i]))) {
                return 0;
            }
            value = value * 10 + (id[i] - '0');
        }
        return value;
    }

    void patchNodeReturn(Graph::Node* node, Graph::Node* hub) {
        Graph::Navigation* navigation = findReturnNavigation(node);
        if (!navigation) {
            return;
        }
        returnPatches()[node].original = navigation->nodes;
        navigation->nodes.clear();
        navigation->nodes.push_back(hub);
        logger::info("favorites: return of {} now points to {}", node->scene_id, hub->scene_id);
    }

    void restoreNodeReturn(Graph::Node* node) {
        auto iter = returnPatches().find(node);
        if (iter == returnPatches().end()) {
            return;
        }
        if (Graph::Navigation* navigation = findReturnNavigation(node)) {
            navigation->nodes = iter->second.original;
            logger::info("favorites: restored return navigation of {}", node->scene_id);
        }
        returnPatches().erase(iter);
    }

    bool isHubNode(Graph::Node* node) {
        return node && node->scene_id.rfind(HUB_PREFIX, 0) == 0;
    }

    // point the hub's own "Return" at whatever node the player came from
    void setHubReturn(Graph::Node* hub, Graph::Node* target) {
        if (!hub || !target || isHubNode(target) || target == hub) {
            return;
        }
        Graph::Navigation* navigation = findReturnNavigation(hub);
        if (!navigation) {
            return;
        }
        if (navigation->nodes.size() == 1 && navigation->nodes.front() == target) {
            return;
        }
        navigation->nodes.clear();
        navigation->nodes.push_back(target);
        logger::info("favorites: {} returns to {}", hub->scene_id, target->scene_id);
    }

    bool isFlowNode(Graph::Node* node, Graph::Node* hub) {
        if (!node || !hub || node->hasTag("intro") || isHubNode(node)) {
            return false;
        }

        auto hubFamily = hubFamilies().find(hub);
        if (hubFamily == hubFamilies().end()) {
            return false;
        }

        auto iter = getState().families.find(hubFamily->second);
        if (iter == getState().families.end()) {
            return false;
        }

        std::string nodeBase = baseName(node->scene_id);
        for (auto& id : iter->second.nodeIds) {
            if (Graph::Node* favorite = Graph::GraphTable::getNodeById(id)) {
                if (baseName(favorite->scene_id) == nodeBase) {
                    return true;
                }
            }
        }
        return false;
    }

    void restoreAllReturns() {
        while (!returnPatches().empty()) {
            Graph::Node* node = returnPatches().begin()->first;
            restoreNodeReturn(node);
        }
    }

    bool isSymbolNavIcon(const std::string& icon) {
        // navigation arrows are not animation entries; gender / climax / pack icons are
        static const char* navigationIcons[] = {"return", "symbols/previous", "symbols/next",
                                                "symbols/arrow_left", "symbols/arrow_right", "symbols/placeholder"};
        for (const char* name : navigationIcons) {
            if (icon.find(name) != std::string::npos) {
                return true;
            }
        }
        return false;
    }

    // the icon / border the original list uses for this node, so favorites look the same
    std::string sourceIcon(Graph::Node* node) {
        for (Graph::Node* other : Graph::GraphTable::getNodes()) {
            if (!other) {
                continue;
            }
            for (auto& navigation : other->navigations) {
                if (navigation.nodes.empty() || navigation.nodes.back() != node || navigation.icon.empty()) {
                    continue;
                }
                if (isSymbolNavIcon(navigation.icon)) {
                    continue;
                }
                return navigation.icon;
            }
        }
        return UI::getIconTexture(LegacyUtil::getIcon(node));
    }

    std::string sourceBorder(Graph::Node* node) {
        for (Graph::Node* other : Graph::GraphTable::getNodes()) {
            if (!other) {
                continue;
            }
            for (auto& navigation : other->navigations) {
                if (navigation.nodes.empty() || navigation.nodes.back() != node || navigation.border.empty()) {
                    continue;
                }
                if (isSymbolNavIcon(navigation.icon)) {
                    continue;
                }
                return navigation.border;
            }
        }
        return "ffffff";
    }

    bool isCompatible(Graph::Node* hub, Graph::Node* other) {
        if (!hub || !other || !hub->furnitureType || !other->furnitureType) {
            return false;
        }
        if (hub->actors.size() != other->actors.size()) {
            return false;
        }
        if (!hub->hasSameActorTpyes(other)) {
            return false;
        }
        return hub->furnitureType->isChildOf(other->furnitureType) || other->furnitureType->isChildOf(hub->furnitureType);
    }

    // higher is a better "top level" entry: prefer the base game intro nodes,
    // then the standing variant, then the most connected one
    int entryScore(Graph::Node* node) {
        int score = static_cast<int>(node->navigations.size());

        if (node->scene_id.rfind("OStim", 0) == 0) {
            score += 1000;
        }
        if (node->scene_id.find("Standing") != std::string::npos) {
            score += 100;
        }
        if (node->scene_id.find("Apart") != std::string::npos) {
            score += 10;
        }
        return score;
    }

    Graph::Node* pickEntryNode(Family& family) {
        FavoritesState& s = getState();

        auto iter = s.entryOverrides.find(family.key);
        if (iter != s.entryOverrides.end()) {
            Graph::Node* node = Graph::GraphTable::getNodeById(iter->second);
            if (node && familyKey(node) == family.key) {
                return node;
            }
            logger::warn("favorites: entry override {} for {} is not usable", iter->second, family.key);
        }

        Graph::Node* best = nullptr;
        int bestScore = -1;
        for (Graph::Node* node : family.intros) {
            int score = entryScore(node);
            if (score > bestScore) {
                bestScore = score;
                best = node;
            }
        }
        return best;
    }

    void readFile() {
        FavoritesState& s = getState();
        s.loaded = true;
        s.families.clear();
        s.entryOverrides.clear();
        s.toggleKey = DEFAULT_TOGGLE_KEY;

        auto path = util::favorites_path();
        if (!path || !fs::exists(*path)) {
            logger::info("favorites: no file yet");
            return;
        }

        std::ifstream ifs(*path);
        json data = json::parse(ifs, nullptr, false);
        if (data.is_discarded()) {
            logger::warn("favorites: file is malformed");
            return;
        }

        if (data.contains("toggleKey") && data["toggleKey"].is_number_integer()) {
            s.toggleKey = data["toggleKey"];
        }

        if (data.contains("entryNodes") && data["entryNodes"].is_object()) {
            for (auto& [key, value] : data["entryNodes"].items()) {
                if (value.is_string()) {
                    s.entryOverrides[key] = value.get<std::string>();
                }
            }
        }

        auto addNodeById = [&s](const std::string& id) {
            Graph::Node* node = Graph::GraphTable::getNodeById(id);
            if (!node) {
                return;
            }
            std::string key = familyKey(node);
            Family& family = s.families[key];
            family.key = key;
            family.label = familyLabel(key);
            family.nodeIds.insert(node->lowercase_id);
        };

        if (data.contains("families") && data["families"].is_object()) {
            for (auto& [key, value] : data["families"].items()) {
                if (!value.is_array()) {
                    continue;
                }
                for (auto& entry : value) {
                    if (entry.is_string()) {
                        addNodeById(entry.get<std::string>());
                    }
                }
            }
        }

        // legacy single list from the first version
        if (data.contains("nodes") && data["nodes"].is_array()) {
            for (auto& entry : data["nodes"]) {
                if (entry.is_string()) {
                    addNodeById(entry.get<std::string>());
                }
            }
        }
    }

    void writeFile() {
        FavoritesState& s = getState();
        auto path = util::favorites_path();
        if (!path) {
            return;
        }

        json data = json::object();
        data["toggleKey"] = s.toggleKey;

        json families = json::object();
        for (auto& [key, family] : s.families) {
            if (family.nodeIds.empty()) {
                continue;
            }
            std::vector<std::string> ids(family.nodeIds.begin(), family.nodeIds.end());
            StringUtil::sort(ids);
            json list = json::array();
            for (auto& id : ids) {
                if (Graph::Node* node = Graph::GraphTable::getNodeById(id)) {
                    list.push_back(node->scene_id);
                }
            }
            families[key] = list;
        }
        data["families"] = families;

        if (!s.entryOverrides.empty()) {
            json entries = json::object();
            for (auto& [key, id] : s.entryOverrides) {
                entries[key] = id;
            }
            data["entryNodes"] = entries;
        }

        std::ofstream ofs(*path);
        ofs << std::setw(2) << data << std::endl;
    }

    Graph::Node* createPage(Family& family, int pageIndex) {
        Graph::Node* origin = family.entryNode ? family.entryNode : family.representative;
        if (!origin) {
            return nullptr;
        }

        Graph::Node* page = new Graph::Node();
        page->scene_id = std::string(HUB_PREFIX) + sanitize(family.key) + "_p" + std::to_string(pageIndex + 1);
        page->lowercase_id = page->scene_id;
        StringUtil::toLower(&page->lowercase_id);
        page->numActors = origin->numActors;
        page->scene_name = pageIndex == 0 ? family.label : (family.label + " " + std::to_string(pageIndex + 1));
        page->lowercase_name = page->scene_name;
        StringUtil::toLower(&page->lowercase_name);
        page->speeds = origin->speeds;
        page->defaultSpeed = origin->defaultSpeed;
        page->animationLengthMs = origin->animationLengthMs;
        page->furnitureType = origin->furnitureType;
        page->actors = origin->actors;
        page->modpack = "AFavorites";
        page->noRandomSelection = true;
        page->tryAddTag("idle");

        Graph::GraphTable::addNode(page);
        getState().hubs.push_back(page);
        hubFamilies()[page] = family.key;
        family.pages.push_back(page);
        return page;
    }

    Graph::Node* ensurePage(Family& family, int pageIndex) {
        while (static_cast<int>(family.pages.size()) <= pageIndex) {
            Graph::Node* page = createPage(family, static_cast<int>(family.pages.size()));
            if (!page) {
                return nullptr;
            }
        }
        return family.pages[pageIndex];
    }

    Graph::Node* ensureHub(Family& family) {
        if (family.hub) {
            return family.hub;
        }

        Graph::Node* first = ensurePage(family, 0);
        if (!first) {
            return nullptr;
        }
        family.hub = first;

        Graph::Node* entry = family.entryNode;
        if (!entry) {
            logger::info("favorites: {} has no entry node", family.key);
            return first;
        }

        bool alreadyLinked = false;
        for (auto& nav : entry->navigations) {
            if (!nav.nodes.empty() && nav.nodes.back() == first) {
                alreadyLinked = true;
                break;
            }
        }

        if (!alreadyLinked) {
            Graph::RawNavigation raw;
            raw.origin = entry->scene_id;
            raw.destination = first->scene_id;
            raw.description = family.label;
            raw.noWarnings = true;
            Graph::GraphTable::addNavigations({raw});

            // keep it in the first menu slot
            auto& navs = entry->navigations;
            if (navs.size() > 1) {
                std::rotate(navs.begin(), navs.end() - 1, navs.end());
            }
        }

        logger::info("favorites: hub {} attached to {}", first->scene_id, entry->scene_id);
        return first;
    }

    void addPageNavigation(Graph::Node* page, Graph::Node* target, const std::string& description, const std::string& icon, const std::string& border) {
        if (!page || !target) {
            return;
        }
        Graph::Navigation navigation;
        navigation.nodes.push_back(target);
        navigation.description = description;
        navigation.icon = icon;
        navigation.border = border;
        page->navigations.push_back(navigation);
    }

    void rebuildFamily(Family& family) {
        Graph::Node* first = ensureHub(family);
        if (!first) {
            return;
        }

        std::vector<std::string> ids(family.nodeIds.begin(), family.nodeIds.end());
        StringUtil::sort(ids);

        constexpr int PAGE_SIZE = 9;
        const int totalPages = std::max(1, (static_cast<int>(ids.size()) + PAGE_SIZE - 1) / PAGE_SIZE);

        for (auto* page : family.pages) {
            page->navigations.clear();
        }

        for (int pageIndex = 0; pageIndex < totalPages; pageIndex++) {
            Graph::Node* page = ensurePage(family, pageIndex);
            if (!page) {
                continue;
            }

            // bottom row first: index 0..2 is drawn at the bottom of the grid
            if (family.entryNode) {
                addPageNavigation(page, family.entryNode,
                                  LocaleManager::GetSingleton()->GetLocalization("Return"),
                                  UI::getIconTexture("OStim/symbols/return"), "ffffff");
            }

            if (totalPages > 1) {
                Graph::Node* nextPage = ensurePage(family, (pageIndex + 1) % totalPages);
                Graph::Node* previousPage = ensurePage(family, (pageIndex - 1 + totalPages) % totalPages);

                addPageNavigation(page, nextPage,
                                  std::to_string((pageIndex + 1) % totalPages + 1) + " / " + std::to_string(totalPages),
                                  UI::getIconTexture("OStim/symbols/arrow_right"), "ffffff");
                addPageNavigation(page, previousPage,
                                  std::to_string((pageIndex - 1 + totalPages) % totalPages + 1) + " / " + std::to_string(totalPages),
                                  UI::getIconTexture("OStim/symbols/arrow_left"), "ffffff");
            }

            int begin = pageIndex * PAGE_SIZE;
            int end = std::min(begin + PAGE_SIZE, static_cast<int>(ids.size()));
            for (int i = begin; i < end; i++) {
                Graph::Node* node = Graph::GraphTable::getNodeById(ids[i]);
                if (!node || node->scene_id == page->scene_id) {
                    continue;
                }
                if (!isCompatible(page, node)) {
                    logger::info("favorites: {} is not compatible with {}", node->scene_id, family.key);
                    continue;
                }
                addPageNavigation(page, node,
                                  node->scene_name.empty() ? node->scene_id : node->scene_name,
                                  sourceIcon(node), sourceBorder(node));
            }

        }

        // pages beyond the current count stay empty so they cannot be entered
        for (int i = totalPages; i < static_cast<int>(family.pages.size()); i++) {
            family.pages[i]->navigations.clear();
        }
    }

}  // namespace

namespace Favorites {
    void setup() {
        FavoritesState& s = getState();
        readFile();

        for (Graph::Node* node : Graph::GraphTable::getNodes()) {
            if (!node->hasTag("intro")) {
                continue;
            }
            std::string key = familyKey(node);
            Family& family = s.families[key];
            family.key = key;
            family.label = familyLabel(key);
            if (!family.representative) {
                family.representative = node;
            }
            family.intros.push_back(node);
        }

        int hubCount = 0;
        int entryCount = 0;
        for (auto& [key, family] : s.families) {
            entryCount += static_cast<int>(family.nodeIds.size());
            family.entryNode = pickEntryNode(family);
            if (family.nodeIds.empty() || !family.entryNode) {
                continue;
            }
            rebuildFamily(family);
            hubCount++;
        }

        logger::info("favorites: setup done, {} families, {} hubs, {} entries", s.families.size(), hubCount, entryCount);
    }

    void onNodeChanged(Graph::Node* node) {
        static Graph::Node* lastNode = nullptr;

        FavoritesState& s = getState();
        if (!s.loaded) {
            readFile();
        }

        if (node && isHubNode(node)) {
            if (lastNode && lastNode->hasTag("intro")) {
                setHubReturn(node, lastNode);
            } else if (lastNode && !isHubNode(lastNode)) {
                // coming back from an animation: put the cursor on that entry again
                s.pendingSelection = lastNode->lowercase_id;
                logger::info("favorites: pending selection {}", lastNode->scene_id);
            }

        } else if (node) {
            s.pendingSelection.clear();

            if (lastNode && isHubNode(lastNode) && isFlowNode(node, lastNode)) {
                // entered a favorite from this very page: its return goes back to that page
                s.flowActive = true;
                s.flowHub = lastNode;
                patchNodeReturn(node, lastNode);
            } else if (s.flowActive && s.flowHub) {
                if (isFlowNode(node, s.flowHub)) {
                    patchNodeReturn(node, s.flowHub);
                } else {
                    // left the favorites flow: give every animation its own return back
                    restoreAllReturns();
                    logger::info("favorites: left the favorites flow at {}", node->scene_id);
                    s.flowActive = false;
                    s.flowHub = nullptr;
                }
            }
        }

        lastNode = node;
    }

    void toggleCurrent() {
        FavoritesState& s = getState();
        if (!s.loaded) {
            readFile();
        }

        auto* manager = Threading::ThreadManager::GetSingleton();
        Threading::Thread* thread = manager ? manager->getPlayerThread() : nullptr;
        if (!thread) {
            return;
        }

        Graph::Node* node = thread->getCurrentNodeInternal();
        if (!node) {
            return;
        }
        if (node->scene_id.rfind(HUB_PREFIX, 0) == 0) {
            return;
        }

        std::string key = familyKey(node);
        Family& family = s.families[key];
        family.key = key;
        family.label = familyLabel(key);

        // toggle the whole animation: all stage variants share one base name
        std::string base = baseName(node->scene_id);
        std::vector<std::string> sameBase;
        for (Graph::Node* other : Graph::GraphTable::getNodes()) {
            if (!other || other->hasTag("intro") || isHubNode(other)) {
                continue;
            }
            if (familyKey(other) != key) {
                continue;
            }
            if (baseName(other->scene_id) != base) {
                continue;
            }
            sameBase.push_back(other->lowercase_id);
        }

        // duplicates of the same animation in other modpacks count as the same entry
        std::vector<std::string> nameTwins;
        for (auto& id : family.nodeIds) {
            Graph::Node* favorite = Graph::GraphTable::getNodeById(id);
            if (favorite && !node->lowercase_name.empty() && favorite->lowercase_name == node->lowercase_name) {
                nameTwins.push_back(id);
            }
        }

        bool favorited = false;
        for (auto& id : sameBase) {
            if (family.nodeIds.contains(id)) {
                favorited = true;
                break;
            }
        }
        if (!favorited && !nameTwins.empty()) {
            favorited = true;
        }

        bool added = !favorited;
        Graph::Node* favoriteNode = node;
        if (favorited) {
            for (auto& id : sameBase) {
                family.nodeIds.erase(id);
            }
            for (auto& id : nameTwins) {
                family.nodeIds.erase(id);
            }
        } else {
            // always store the first stage of the animation
            int bestStage = stageIndex(node->scene_id);
            for (auto& id : sameBase) {
                Graph::Node* other = Graph::GraphTable::getNodeById(id);
                if (!other) {
                    continue;
                }
                int stage = stageIndex(other->scene_id);
                if (stage < bestStage) {
                    bestStage = stage;
                    favoriteNode = other;
                }
            }
            family.nodeIds.insert(favoriteNode->lowercase_id);
        }

        writeFile();
        rebuildFamily(family);

        std::string name = base;
        if (added && favoriteNode) {
            name = favoriteNode->scene_name.empty() ? favoriteNode->scene_id : favoriteNode->scene_name;
        }
        GameAPI::Game::notification(std::string("Favorites [") + family.label + "] " + (added ? "+ " : "- ") + name);
        logger::info("favorites: {} {} in {}", added ? "added" : "removed", node->scene_id, key);
    }

    bool isSymbolIcon(const std::string& icon) {
        return isSymbolNavIcon(icon);
    }

    bool isFavorite(std::string nodeId) {
        FavoritesState& s = getState();
        if (!s.loaded) {
            readFile();
        }
        Graph::Node* node = Graph::GraphTable::getNodeById(nodeId);
        if (!node) {
            return false;
        }
        auto iter = s.families.find(familyKey(node));
        if (iter == s.families.end()) {
            return false;
        }
        if (iter->second.nodeIds.contains(node->lowercase_id) != 0) {
            return true;
        }

        // animation packs sometimes ship duplicates of the same animation under another
        // modpack (e.g. AFavorite copies), so fall back to the display name
        if (!node->lowercase_name.empty()) {
            for (auto& id : iter->second.nodeIds) {
                Graph::Node* favorite = Graph::GraphTable::getNodeById(id);
                if (favorite && favorite->lowercase_name == node->lowercase_name) {
                    return true;
                }
            }
        }
        return false;
    }

    bool isFavoritesHub(Graph::Node* node) {
        return isHubNode(node);
    }

    int consumePendingSelection(const std::vector<std::string>& nodeIds) {
        FavoritesState& s = getState();
        if (s.pendingSelection.empty()) {
            return -1;
        }

        auto* manager = Threading::ThreadManager::GetSingleton();
        Threading::Thread* thread = manager ? manager->getPlayerThread() : nullptr;
        Graph::Node* current = thread ? thread->getCurrentNodeInternal() : nullptr;
        if (!current || !isHubNode(current)) {
            return -1;
        }

        int result = -1;

        // exact match first
        for (size_t i = 0; i < nodeIds.size(); i++) {
            std::string id = nodeIds[i];
            StringUtil::toLower(&id);
            if (id == s.pendingSelection) {
                result = static_cast<int>(i);
                break;
            }
        }

        // the list stores the first stage only, so fall back to the animation's base name
        if (result < 0) {
            std::string pendingBase = baseName(s.pendingSelection);
            for (size_t i = 0; i < nodeIds.size(); i++) {
                std::string id = nodeIds[i];
                StringUtil::toLower(&id);
                if (baseName(id) == pendingBase) {
                    result = static_cast<int>(i);
                    break;
                }
            }
        }

        if (result < 0) {
            logger::warn("favorites: pending selection {} not found in menu", s.pendingSelection);
        }
        return result;
    }

    int getToggleKey() {
        FavoritesState& s = getState();
        if (!s.loaded) {
            readFile();
        }
        return s.toggleKey;
    }
}  // namespace Favorites
