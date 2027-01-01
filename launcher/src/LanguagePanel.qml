import QtQuick

// The system language games read (b31, 2026-12-10): a game that has the language starts in it (one that doesn't picks its own
// nearest). For every game (Options; "Your desktop's" follows the Omarchy language) or, opened from a case (gameIndex >= 0), for
// that game alone ("Same as the shelf" drops its own). Saved at once; it applies at the game's next start (the ini's language=).
PanelFrame {
    id: panel
    property int gameIndex: -1
    readonly property bool forGame: gameIndex >= 0 && gameIndex < backend.games.length
    readonly property string gameTitle: forGame ? backend.games[gameIndex].title : ""
    title: forGame ? qsTr("Language for %1").arg(gameTitle) : qsTr("Game language")
    menuName: qsTr("Language"); menuHead: forGame ? shortTitle(gameTitle) : "Game Shelf"
    subtitle: qsTr("The language games are told the console is set to. A game that doesn't have it picks its own nearest. It applies the next time the game starts.")
    maxWidth: 900
    icon: "globe"

    // the runtime's codes (library.cpp gameLanguageCodes), in their own words; zh-CN / zh-TW are the older names of zh-Hans / zh-Hant
    readonly property var names: ({
        "ja": "日本語", "en-US": "English (US)", "en-GB": "English (UK)", "fr": "Français", "fr-CA": "Français (Canada)",
        "de": "Deutsch", "it": "Italiano", "es": "Español (España)", "es-419": "Español (Latinoamérica)", "nl": "Nederlands",
        "pt": "Português", "pt-BR": "Português (Brasil)", "ru": "Русский", "ko": "한국어", "zh-Hans": "简体中文", "zh-Hant": "繁體中文"
    })
    readonly property var order: ["en-US", "en-GB", "fr", "fr-CA", "de", "it", "es", "es-419", "nl", "pt", "pt-BR", "ru", "ja", "ko", "zh-Hans", "zh-Hant"]
    readonly property string shelfChoice: backend.options.language || "auto"
    readonly property string desktop: backend.options.desktopLanguage || "en-US"
    readonly property string shelfName: shelfChoice === "auto" ? names[desktop] : names[shelfChoice]
    // what this panel shows as chosen: for a game its own ("" = the shelf's), else the shelf's ("auto" = the desktop's)
    readonly property string current: forGame ? (backend.options, backend.gameLanguage(gameIndex)) : shelfChoice
    function choose(code) {
        if (forGame) backend.setGameLanguage(gameIndex, code === "shelf" ? "" : code)
        else backend.setOption("language", code)
    }
    readonly property real halfW: (bodyWidth - 12) / 2

    OptionChoice {
        width: parent.width
        label: panel.forGame ? qsTr("Same as the shelf") : qsTr("Your desktop's language"); badge: qsTr("Recommended")
        detail: panel.forGame ? qsTr("Now %1. Options, Settings, changes it for every game.").arg(panel.shelfName)
                              : qsTr("Now %1, as your desktop is set.").arg(panel.names[panel.desktop])
        chosen: panel.forGame ? panel.current === "" : panel.current === "auto"
        onPicked: panel.choose(panel.forGame ? "shelf" : "auto")
    }
    Flow {
        width: parent.width
        spacing: 12
        Repeater {
            model: panel.order
            OptionChoice {
                required property string modelData
                width: panel.halfW
                height: 54   // a name alone: no line of explanation under it
                label: panel.names[modelData]
                chosen: panel.current === modelData
                onPicked: panel.choose(modelData)
            }
        }
    }
}
