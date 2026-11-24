#pragma once

#include <string>
#include <vector>

namespace Favorites {
    // called once after the animation graph has been loaded
    void setup();

    // hotkey handler: add / remove the node the player is currently playing
    void toggleCurrent();

    bool isFavorite(std::string nodeId);

    bool isFavoritesHub(Graph::Node* node);

    // next / previous / return style navigations use an arrow icon
    bool isSymbolIcon(const std::string& icon);

    // tracks node changes so the favorites hub knows where the player came from
    void onNodeChanged(Graph::Node* node);

    // index of the option to highlight after the menu was rebuilt, -1 if none
    int consumePendingSelection(const std::vector<std::string>& nodeIds);

    // scan code read from favorites.json
    int getToggleKey();
}
