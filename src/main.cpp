#include <Geode/Geode.hpp>
#include <Geode/modify/EditorUI.hpp>
#include <algorithm>
#include <cmath>
#include <map>
#include <random>

using namespace geode::prelude;

namespace tools {

inline Ref<CCArray> s_decos;
inline Ref<CCArray> s_hidden;
inline Ref<CCArray> s_pulses;

void resetHistory() {
    s_decos = CCArray::create();
    s_hidden = CCArray::create();
    s_pulses = CCArray::create();
}

std::vector<GameObject*> selection() {
    std::vector<GameObject*> out;
    if (auto ui = EditorUI::get()) {
        if (auto array = ui->getSelectedObjects()) {
            for (auto obj : CCArrayExt<GameObject*>(array)) out.push_back(obj);
        }
    }
    return out;
}

int toInt(std::string_view text, int fallback = 0) {
    return utils::numFromString<int>(text).unwrapOr(fallback);
}

bool isType(GameObject* obj, std::initializer_list<GameObjectType> types) {
    return std::find(types.begin(), types.end(), obj->m_objectType) != types.end();
}

bool isCollidable(GameObject* obj) {
    return isType(obj, {
        GameObjectType::Solid, GameObjectType::Slope,
        GameObjectType::Hazard, GameObjectType::Breakable
    });
}

using Props = std::map<int, std::string>;

Props parse(std::string save) {
    if (save.ends_with(';')) save.pop_back();
    auto parts = utils::string::split(save, ",");
    Props props;
    for (size_t i = 0; i + 1 < parts.size(); i += 2) {
        if (int key = toInt(parts[i])) props[key] = parts[i + 1];
    }
    return props;
}

std::string serialize(Props const& props) {
    auto out = fmt::format("1,{}", props.at(1));
    for (auto const& [key, value] : props) {
        if (key != 1) out += fmt::format(",{},{}", key, value);
    }
    return out + ";";
}

GameObject* spawn(LevelEditorLayer* editor, std::string const& data) {
    auto array = editor->createObjectsFromString(data, true, false);
    if (!array || array->count() == 0) return nullptr;
    return static_cast<GameObject*>(array->objectAtIndex(0));
}

void fitToHitbox(Props& props, CCRect const& rect) {
    for (int key : {4, 5, 6, 32, 131, 132}) props.erase(key);
    props[2] = fmt::format("{}", rect.getMidX());
    props[3] = fmt::format("{}", rect.getMidY() - 90.f);
    props[128] = fmt::format("{}", rect.size.width / 30.f);
    props[129] = fmt::format("{}", rect.size.height / 30.f);
}

std::string convert(int channel) {
    auto editor = LevelEditorLayer::get();
    auto selected = selection();
    if (selected.empty()) return "Select some layout blocks first.";

    int steep = Mod::get()->getSavedValue<int>("slope45", 0);
    int gentle = Mod::get()->getSavedValue<int>("slope22", 0);
    int converted = 0, skipped = 0, failed = 0;

    for (auto obj : selected) {
        bool slope = obj->m_objectType == GameObjectType::Slope;
        bool block = isType(obj, {GameObjectType::Solid, GameObjectType::Breakable});
        if (obj->m_isHide || (!slope && !block)) continue;

        CCRect rect = obj->getObjectRect();
        auto props = parse(obj->getSaveString(editor));
        if (!props.contains(1)) {
            failed++;
            continue;
        }

        if (slope) {
            auto [shortSide, longSide] = std::minmax(rect.size.width, rect.size.height);
            int id = longSide > shortSide * 1.5f ? gentle : steep;
            if (id <= 0) {
                skipped++;
                continue;
            }
            props[1] = std::to_string(id);
        }
        else {
            props[1] = "211";
            float angle = std::fabs(std::fmod(obj->getRotation(), 90.f));
            if (angle < .5f || angle > 89.5f) fitToHitbox(props, rect);
        }

        for (int key : {22, 41, 42, 43, 44, 121, 135}) props.erase(key);
        props[21] = std::to_string(channel);

        auto deco = spawn(editor, serialize(props));
        if (!deco || isCollidable(deco)) {
            if (deco) editor->removeObject(deco, true);
            failed++;
            continue;
        }

        obj->m_isHide = true;
        s_decos->addObject(deco);
        s_hidden->addObject(obj);
        converted++;
    }

    auto message = fmt::format("Converted <cg>{}</c> object(s).", converted);
    if (skipped) message += fmt::format("\n{} slope(s) skipped: set a slope deco first.", skipped);
    if (failed) message += fmt::format("\n{} could not be converted.", failed);
    return message;
}

void removeBatch(CCArray* batch) {
    auto editor = LevelEditorLayer::get();
    if (auto ui = EditorUI::get()) ui->deselectAll();
    for (auto obj : CCArrayExt<GameObject*>(batch)) {
        if (editor->m_objects->containsObject(obj)) editor->removeObject(obj, true);
    }
    batch->removeAllObjects();
}

std::string revertConvert() {
    if (s_decos->count() == 0) return "Nothing to undo.";
    for (auto obj : CCArrayExt<GameObject*>(s_hidden)) obj->m_isHide = false;
    s_hidden->removeAllObjects();
    removeBatch(s_decos);
    return "Conversion undone.";
}

std::string setSlope(char const* key) {
    auto selected = selection();
    if (selected.size() != 1) return "Select exactly one white deco slope.";

    auto obj = selected.front();
    if (isCollidable(obj)) return "That one has a hitbox. Pick a <cy>deco</c> slope.";

    Mod::get()->setSavedValue<int>(key, obj->m_objectID);
    return fmt::format("Saved object {}.", obj->m_objectID);
}

struct PulseConfig {
    int groupFrom, groupTo;
    std::vector<int> channels;
    ccColor3B tint;
    float fadeIn, hold, fadeOut;
    float intensity, spacing;
    float startBlock, endBlock;
    bool randomize, addGroup;
    bool pulseChannels, pulseGroup;
};

bool inGroup(GameObject* obj, int group) {
    if (!obj->m_groups) return false;
    auto begin = obj->m_groups->begin();
    auto end = begin + std::min<int>(obj->m_groupCount, 10);
    return std::find(begin, end, group) != end;
}

void assignTargets(LevelEditorLayer* editor, std::vector<GameObject*> targets, PulseConfig const& config) {
    std::shuffle(targets.begin(), targets.end(), std::mt19937(std::random_device{}()));

    if (config.randomize && !config.channels.empty()) {
        auto changed = CCArray::create();
        for (size_t i = 0; i < targets.size(); i++) {
            auto obj = targets[i];
            if (!obj->m_baseColor) continue;
            obj->m_baseColor->m_colorID = config.channels[i % config.channels.size()];
            changed->addObject(obj);
        }
        editor->updateObjectColors(changed);
    }

    if (config.addGroup && config.groupFrom > 0) {
        int groups = std::max(1, config.groupTo - config.groupFrom + 1);
        for (size_t i = 0; i < targets.size(); i++) {
            auto obj = targets[i];
            int group = config.groupFrom + static_cast<int>(i % groups);
            if (inGroup(obj, group) || obj->m_groupCount >= 10) continue;
            obj->addToGroup(group);
            editor->addToGroup(obj, group, false);
        }
    }
}

std::string generate(PulseConfig const& config) {
    auto editor = LevelEditorLayer::get();
    bool useChannels = config.pulseChannels && !config.channels.empty();
    bool useGroups = config.pulseGroup && config.groupFrom > 0;
    if (!useChannels && !useGroups) return "Enter channels and/or a group to pulse.";

    auto selected = selection();
    float minX = 1e9f, maxX = -1e9f, maxY = 90.f;
    auto expand = [&](GameObject* obj) {
        minX = std::min(minX, obj->getPositionX());
        maxX = std::max(maxX, obj->getPositionX());
    };

    for (auto obj : CCArrayExt<GameObject*>(editor->m_objects)) {
        if (obj->m_objectID == 1006) continue;
        maxY = std::max(maxY, obj->getPositionY());
        if (selected.empty() && obj->m_objectType != GameObjectType::Modifier) expand(obj);
    }
    for (auto obj : selected) expand(obj);

    if (config.startBlock >= 0) minX = config.startBlock * 30.f + 15.f;
    if (config.endBlock >= 0) maxX = config.endBlock * 30.f + 15.f;
    if (minX > maxX) return "No valid X range. Select objects or type start/end.";

    float step = std::max(.5f, config.spacing) * 30.f;
    int count = static_cast<int>((maxX - minX) / step) + 1;
    if (count * (useChannels + useGroups) > 1000) return "Over 1000 triggers. Increase the spacing.";

    std::vector<GameObject*> targets;
    for (auto obj : selected) {
        if (obj->m_objectType != GameObjectType::Modifier && !obj->m_isHide) targets.push_back(obj);
    }
    assignTargets(editor, targets, config);

    float strength = std::clamp(config.intensity, 0.f, 100.f) / 100.f;
    auto mix = [strength](int value) {
        return static_cast<int>(std::lround(255 + (value - 255) * strength));
    };

    int placed = 0;
    auto place = [&](float x, float y, int target, int type) {
        auto data = fmt::format(
            "1,1006,2,{},3,{},36,1,7,{},8,{},9,{},45,{},46,{},47,{},48,0,51,{},52,{};",
            x, y, mix(config.tint.r), mix(config.tint.g), mix(config.tint.b),
            config.fadeIn, config.hold, config.fadeOut, target, type
        );
        if (auto trigger = spawn(editor, data)) {
            s_pulses->addObject(trigger);
            placed++;
        }
    };

    int groups = std::max(1, config.groupTo - config.groupFrom + 1);
    float baseY = maxY + 210.f;

    for (int i = 0; i < count; i++) {
        float x = minX + i * step;
        float y = baseY + (i % 3) * 45.f;
        if (useChannels) place(x, y, config.channels[i % config.channels.size()], 0);
        if (useGroups) place(x + step / 2.f, y + 165.f, config.groupFrom + i % groups, 1);
    }
    return fmt::format("Placed <cg>{}</c> pulse triggers.", placed);
}

std::string revertPulses() {
    if (s_pulses->count() == 0) return "No pulses to undo.";
    removeBatch(s_pulses);
    return "Pulse triggers removed (group/channel changes stay).";
}

}

class ToolsPopup : public geode::Popup {
protected:
    std::map<std::string, TextInput*> m_inputs;

    void addInput(CCNode* parent, std::string const& key, char const* label,
                  std::string const& fallback, std::string const& filter, CCPoint position, float width) {
        auto input = TextInput::create(width, "-", "bigFont.fnt");
        input->setFilter(filter);
        input->setMaxCharCount(20);
        input->setString(Mod::get()->getSavedValue<std::string>(key, fallback));
        input->setLabel(label);
        input->setPosition(position);
        input->setScale(.8f);
        parent->addChild(input);
        m_inputs[key] = input;
    }

    template <class F>
    void addButton(CCMenu* menu, char const* label, CCPoint position, F action) {
        auto sprite = ButtonSprite::create(label, "goldFont.fnt", "GJ_button_01.png", .8f);
        sprite->setScale(.75f);
        auto button = CCMenuItemExt::createSpriteExtra(sprite, [action](auto) { action(); });
        button->setPosition(position);
        menu->addChild(button);
    }

    void addToggle(CCNode* tab, CCMenu* menu, char const* key, char const* label, bool fallback, CCPoint position) {
        auto toggler = CCMenuItemExt::createTogglerWithStandardSprites(.6f, [key](CCMenuItemToggler* item) {
            Mod::get()->setSavedValue<bool>(key, !item->isToggled());
        });
        toggler->toggle(Mod::get()->getSavedValue<bool>(key, fallback));
        toggler->setPosition(position);
        menu->addChild(toggler);

        auto text = CCLabelBMFont::create(label, "bigFont.fnt");
        text->setScale(.3f);
        text->setAnchorPoint({0.f, .5f});
        text->setPosition(position + CCPoint{13.f, 0.f});
        tab->addChild(text);
    }

    std::pair<CCNode*, CCMenu*> addTab() {
        auto tab = CCNode::create();
        auto menu = CCMenu::create();
        menu->setPosition({0.f, 0.f});
        tab->addChild(menu);
        m_mainLayer->addChild(tab);
        return {tab, menu};
    }

    static void report(std::string const& message) {
        FLAlertLayer::create("Deco & Pulse", message, "OK")->show();
    }

    std::string read(std::string const& key) {
        return m_inputs[key]->getString();
    }

    int readInt(std::string const& key, int fallback) {
        return tools::toInt(read(key), fallback);
    }

    float readFloat(std::string const& key, float fallback) {
        return utils::numFromString<float>(read(key)).unwrapOr(fallback);
    }

    std::vector<int> readChannels() {
        std::vector<int> channels;
        for (auto const& part : utils::string::split(read("channels"), ",")) {
            int channel = tools::toInt(part);
            if (channel >= 1 && channel <= 999) channels.push_back(channel);
        }
        return channels;
    }

    void saveInputs() {
        for (auto const& [key, input] : m_inputs) {
            Mod::get()->setSavedValue<std::string>(key, input->getString());
        }
    }

    void onGenerate() {
        saveInputs();

        auto hex = read("tint");
        auto parsed = utils::numFromString<unsigned int>(hex, 16);
        if (hex.size() != 6 || !parsed) return report("Tint must be 6 hex digits, like 8CD2FF.");
        unsigned int rgb = parsed.unwrap();

        auto mod = Mod::get();
        int groupFrom = std::clamp(readInt("gfrom", 0), 0, 9999);

        report(tools::generate({
            .groupFrom = groupFrom,
            .groupTo = std::clamp(readInt("gto", groupFrom), 0, 9999),
            .channels = readChannels(),
            .tint = ccc3((rgb >> 16) & 255, (rgb >> 8) & 255, rgb & 255),
            .fadeIn = readFloat("fadein", .25f),
            .hold = readFloat("hold", .1f),
            .fadeOut = readFloat("fadeout", .45f),
            .intensity = readFloat("intensity", 35.f),
            .spacing = readFloat("spacing", 4.f),
            .startBlock = readFloat("start", -1.f),
            .endBlock = readFloat("end", -1.f),
            .randomize = mod->getSavedValue<bool>("t-random", false),
            .addGroup = mod->getSavedValue<bool>("t-addgroup", false),
            .pulseChannels = mod->getSavedValue<bool>("t-channels", true),
            .pulseGroup = mod->getSavedValue<bool>("t-group", true)
        }));
    }

    bool init() {
        if (!Popup::init(440.f, 290.f)) return false;
        this->setTitle("Deco & Pulse Tools");

        auto [layout, layoutMenu] = addTab();
        auto [pulse, pulseMenu] = addTab();
        auto showTab = [layout, pulse](bool showPulse) {
            layout->setVisible(!showPulse);
            pulse->setVisible(showPulse);
        };

        auto tabs = CCMenu::create();
        tabs->setPosition({0.f, 0.f});
        m_mainLayer->addChild(tabs);
        addButton(tabs, "Layout", {150.f, 245.f}, [showTab] { showTab(false); });
        addButton(tabs, "Pulse", {290.f, 245.f}, [showTab] { showTab(true); });

        addInput(layout, "decochannel", "Deco Colour Channel", "1", "0123456789", {220.f, 190.f}, 110.f);
        addButton(layoutMenu, "Convert Selected", {220.f, 140.f}, [this] {
            saveInputs();
            report(tools::convert(std::clamp(readInt("decochannel", 1), 1, 999)));
        });
        addButton(layoutMenu, "Set 45 Slope", {140.f, 90.f}, [] { report(tools::setSlope("slope45")); });
        addButton(layoutMenu, "Set 22 Slope", {300.f, 90.f}, [] { report(tools::setSlope("slope22")); });
        addButton(layoutMenu, "Undo Convert", {220.f, 40.f}, [] { report(tools::revertConvert()); });

        std::string const digits = "0123456789";
        std::string const decimal = digits + ".";

        addInput(pulse, "gfrom", "Group From", "", digits, {60.f, 200.f}, 90.f);
        addInput(pulse, "gto", "Group To", "", digits, {150.f, 200.f}, 90.f);
        addInput(pulse, "channels", "Channels", "1,2,3,4", digits + ",", {265.f, 200.f}, 140.f);
        addInput(pulse, "tint", "Tint Hex", "8CD2FF", digits + "abcdefABCDEF", {380.f, 200.f}, 100.f);
        addInput(pulse, "fadein", "Fade In", "0.25", decimal, {60.f, 154.f}, 90.f);
        addInput(pulse, "hold", "Hold", "0.1", decimal, {165.f, 154.f}, 90.f);
        addInput(pulse, "fadeout", "Fade Out", "0.45", decimal, {270.f, 154.f}, 90.f);
        addInput(pulse, "intensity", "Intensity %", "35", decimal, {375.f, 154.f}, 90.f);
        addInput(pulse, "spacing", "Spacing (blocks)", "4", decimal, {100.f, 108.f}, 100.f);
        addInput(pulse, "start", "Start (blank=auto)", "", decimal, {220.f, 108.f}, 100.f);
        addInput(pulse, "end", "End (blank=auto)", "", decimal, {340.f, 108.f}, 100.f);

        addToggle(pulse, pulseMenu, "t-random", "Random channels", false, {30.f, 70.f});
        addToggle(pulse, pulseMenu, "t-addgroup", "Add to group", false, {145.f, 70.f});
        addToggle(pulse, pulseMenu, "t-channels", "Pulse channels", true, {240.f, 70.f});
        addToggle(pulse, pulseMenu, "t-group", "Pulse group", true, {350.f, 70.f});

        addButton(pulseMenu, "Generate", {150.f, 30.f}, [this] { onGenerate(); });
        addButton(pulseMenu, "Undo Pulses", {300.f, 30.f}, [] { report(tools::revertPulses()); });

        showTab(false);
        handleTouchPriority(this);
        return true;
    }

public:
    void onClose(CCObject* sender) override {
        saveInputs();
        Popup::onClose(sender);
    }

    static ToolsPopup* create() {
        auto popup = new ToolsPopup();
        if (popup->init()) {
            popup->autorelease();
            return popup;
        }
        delete popup;
        return nullptr;
    }
};

class FloatingButton : public CCLayer {
protected:
    CCPoint m_touchStart;
    CCPoint m_origin;
    bool m_dragged = false;

    bool init() override {
        if (!CCLayer::init()) return false;

        auto sprite = ButtonSprite::create("DP", "goldFont.fnt", "GJ_button_01.png", .8f);
        auto size = sprite->getContentSize();
        this->ignoreAnchorPointForPosition(false);
        this->setAnchorPoint({.5f, .5f});
        this->setContentSize(size);
        sprite->setPosition({size.width / 2, size.height / 2});
        this->addChild(sprite);

        auto window = CCDirector::get()->getWinSize();
        this->setPosition(keepOnScreen({
            Mod::get()->getSavedValue<float>("btn-x", window.width - 40.f),
            Mod::get()->getSavedValue<float>("btn-y", window.height / 2)
        }));
        this->setTouchEnabled(true);
        return true;
    }

    CCPoint keepOnScreen(CCPoint point) {
        auto window = CCDirector::get()->getWinSize();
        auto size = this->getContentSize();
        return {
            std::clamp(point.x, size.width / 2, window.width - size.width / 2),
            std::clamp(point.y, size.height / 2, window.height - size.height / 2)
        };
    }

    static bool isBlocked() {
        CCNode* roots[] = {CCDirector::get()->getRunningScene(), LevelEditorLayer::get()};
        for (auto root : roots) {
            if (!root) continue;
            for (auto child : CCArrayExt<CCNode*>(root->getChildren())) {
                if (typeinfo_cast<FLAlertLayer*>(child) || typeinfo_cast<CCBlockLayer*>(child)) return true;
            }
        }
        return false;
    }

    void registerWithTouchDispatcher() override {
        CCTouchDispatcher::get()->addTargetedDelegate(this, -500, true);
    }

    bool ccTouchBegan(CCTouch* touch, CCEvent*) override {
        if (!this->isVisible() || !this->getParent() || !this->getParent()->isVisible() || isBlocked()) {
            return false;
        }
        CCRect bounds{{0.f, 0.f}, this->getContentSize()};
        if (!bounds.containsPoint(this->convertTouchToNodeSpace(touch))) return false;

        m_touchStart = touch->getLocation();
        m_origin = this->getPosition();
        m_dragged = false;
        return true;
    }

    void ccTouchMoved(CCTouch* touch, CCEvent*) override {
        auto delta = touch->getLocation() - m_touchStart;
        m_dragged = m_dragged || delta.getLength() > 8.f;
        if (m_dragged) this->setPosition(keepOnScreen(m_origin + delta));
    }

    void ccTouchEnded(CCTouch*, CCEvent*) override {
        if (m_dragged) {
            Mod::get()->setSa
