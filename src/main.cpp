#include <Geode/Geode.hpp>
#include <Geode/modify/EditorUI.hpp>
#include <algorithm>
#include <cmath>
#include <map>
#include <random>

using namespace geode::prelude;

namespace tools {

// Kept in memory so the last action can be reverted
inline Ref<CCArray> s_decos;
inline Ref<CCArray> s_hidden;
inline Ref<CCArray> s_pulses;

inline void resetHistory() {
    s_decos = CCArray::create();
    s_hidden = CCArray::create();
    s_pulses = CCArray::create();
}

inline std::vector<GameObject*> selection() {
    std::vector<GameObject*> out;
    auto ui = EditorUI::get();
    if (!ui) return out;
    if (auto arr = ui->getSelectedObjects()) {
        for (auto obj : CCArrayExt<GameObject*>(arr)) out.push_back(obj);
    }
    return out;
}

// ---------- object strings: "key,value,key,value;" ----------
using Props = std::map<int, std::string>;

inline Props parse(std::string save) {
    if (!save.empty() && save.back() == ';') save.pop_back();
    auto parts = utils::string::split(save, ",");
    Props p;
    for (size_t i = 0; i + 1 < parts.size(); i += 2) {
        int key = utils::numFromString<int>(parts[i]).unwrapOr(0);
        if (key) p[key] = parts[i + 1];
    }
    return p;
}

inline std::string build(Props const& p) {
    std::string out = fmt::format("1,{}", p.at(1));
    for (auto const& [k, v] : p) {
        if (k != 1) out += fmt::format(",{},{}", k, v);
    }
    return out + ";";
}

// Creates one object and returns it (nullptr on failure)
inline GameObject* spawn(LevelEditorLayer* lel, std::string const& str) {
    auto arr = lel->createObjectsFromString(str, true, false);
    if (!arr || arr->count() == 0) return nullptr;
    return static_cast<GameObject*>(arr->objectAtIndex(0));
}

inline bool isCollidable(GameObject* o) {
    auto t = o->m_objectType;
    return t == GameObjectType::Solid || t == GameObjectType::Slope ||
           t == GameObjectType::Hazard || t == GameObjectType::Breakable;
}

// ---------- Tool 1 ----------
inline std::string convert(int channel) {
    auto lel = LevelEditorLayer::get();
    auto sel = selection();
    if (sel.empty()) return "Select some layout blocks first.";

    auto mod = Mod::get();
    int blockID = 211;
    int steepID = mod->getSavedValue<int>("slope45", 0);
    int gentleID = mod->getSavedValue<int>("slope22", 0);

    s_decos->removeAllObjects();
    s_hidden->removeAllObjects();
    int noSlope = 0, failed = 0;

    for (auto obj : sel) {
        bool slope = obj->m_objectType == GameObjectType::Slope;
        bool solid = obj->m_objectType == GameObjectType::Solid ||
                     obj->m_objectType == GameObjectType::Breakable;
        if ((!slope && !solid) || obj->m_isHide) continue;

        CCRect rect = obj->getObjectRect();
        Props p = parse(obj->getSaveString(lel));
        if (!p.count(1)) { failed++; continue; }

        if (slope) {
            float longSide = std::max(rect.size.width, rect.size.height);
            float shortSide = std::max(1.f, std::min(rect.size.width, rect.size.height));
            int id = longSide / shortSide > 1.5f ? gentleID : steepID;
            if (id <= 0) { noSlope++; continue; }
            p[1] = std::to_string(id);  // rotation, flips and scale are kept
        }
        else {
            p[1] = std::to_string(blockID);
            float rot = std::fabs(std::fmod(obj->getRotation(), 90.f));
            if (rot < 0.5f || rot > 89.5f) {
                // Fit a full block to the hitbox: handles slabs and small blocks
                p[2] = fmt::format("{}", rect.getMidX());
                p[3] = fmt::format("{}", rect.getMidY() - 90.f); // save Y = world Y - 90
                for (int k : {4, 5, 6, 32, 131, 132}) p.erase(k);
                p[128] = fmt::format("{}", rect.size.width / 30.f);
                p[129] = fmt::format("{}", rect.size.height / 30.f);
            }
        }

        // drop old colours/HSV and collision flags
        for (int k : {22, 41, 42, 43, 44, 121, 135}) p.erase(k);
        p[21] = std::to_string(channel);

        auto deco = spawn(lel, build(p));
        if (!deco) { failed++; continue; }
        if (isCollidable(deco)) {  // never add a second hitbox
            lel->removeObject(deco, true);
            failed++;
            continue;
        }
        obj->m_isHide = true;
        s_decos->addObject(deco);
        s_hidden->addObject(obj);
    }

    auto msg = fmt::format("Converted <cg>{}</c> object(s).", s_decos->count());
    if (noSlope) msg += fmt::format("\n{} slope(s) skipped: set a slope deco first.", noSlope);
    if (failed) msg += fmt::format("\n{} could not be converted.", failed);
    return msg;
}

inline void removeBatch(CCArray* batch) {
    auto lel = LevelEditorLayer::get();
    if (auto ui = EditorUI::get()) ui->deselectAll();
    for (auto obj : CCArrayExt<GameObject*>(batch)) {
        if (lel->m_objects->containsObject(obj)) lel->removeObject(obj, true);
    }
    batch->removeAllObjects();
}

inline std::string revertConvert() {
    if (s_decos->count() == 0) return "Nothing to undo.";
    for (auto obj : CCArrayExt<GameObject*>(s_hidden)) obj->m_isHide = false;
    s_hidden->removeAllObjects();
    removeBatch(s_decos);
    return "Conversion undone.";
}

inline std::string setSlope(bool gentle) {
    auto sel = selection();
    if (sel.size() != 1) return "Select exactly one white deco slope.";
    if (isCollidable(sel[0])) return "That one has a hitbox. Pick a <cy>deco</c> slope.";
    Mod::get()->setSavedValue<int>(gentle ? "slope22" : "slope45", sel[0]->m_objectID);
    return fmt::format("Saved object {}.", sel[0]->m_objectID);
}

// ---------- Tool 2 ----------
struct PulseConfig {
    int groupFrom = 0, groupTo = 0;
    std::vector<int> channels;
    ccColor3B tint = {140, 210, 255};
    float fadeIn = .25f, hold = .1f, fadeOut = .45f;
    float intensity = 35.f, spacing = 4.f;
    float startBlock = -1.f, endBlock = -1.f;
    bool randomize = false, addGroup = false;
    bool pulseChannels = true, pulseGroup = true;
};

inline bool inGroup(GameObject* o, int g) {
    if (!o->m_groups) return false;
    for (int i = 0; i < o->m_groupCount && i < 10; i++) {
        if ((*o->m_groups)[i] == g) return true;
    }
    return false;
}

inline std::string generate(PulseConfig const& c) {
    auto lel = LevelEditorLayer::get();
    bool useCh = c.pulseChannels && !c.channels.empty();
    bool useGr = c.pulseGroup && c.groupFrom > 0;
    if (!useCh && !useGr) return "Enter channels and/or a group to pulse.";

    auto sel = selection();
    std::vector<GameObject*> targets;
    for (auto o : sel) {
        if (o->m_objectType != GameObjectType::Modifier && !o->m_isHide) targets.push_back(o);
    }
    std::mt19937 rng(std::random_device{}());
    std::shuffle(targets.begin(), targets.end(), rng);

    int groups = c.groupTo >= c.groupFrom ? c.groupTo - c.groupFrom + 1 : 1;

    // shuffled round-robin keeps the spread even
    if (c.randomize && !c.channels.empty()) {
        auto changed = CCArray::create();
        for (size_t i = 0; i < targets.size(); i++) {
            auto o = targets[i];
            if (!o->m_baseColor) continue;
            o->m_baseColor->m_colorID = c.channels[i % c.channels.size()];
            changed->addObject(o);
        }
        lel->updateObjectColors(changed);
    }
    if (c.addGroup && c.groupFrom > 0) {
        for (size_t i = 0; i < targets.size(); i++) {
            int g = c.groupFrom + static_cast<int>(i % groups);
            auto o = targets[i];
            if (inGroup(o, g) || o->m_groupCount >= 10) continue;
            o->addToGroup(g);
            lel->addToGroup(o, g, false);
        }
    }

    // X range: typed values, else selection, else whole level
    float minX = 1e9f, maxX = -1e9f, maxY = 90.f;
    for (auto o : CCArrayExt<GameObject*>(lel->m_objects)) {
        if (o->m_objectID == 1006) continue;
        maxY = std::max(maxY, o->getPositionY());
        if (sel.empty() && o->m_objectType != GameObjectType::Modifier) {
            minX = std::min(minX, o->getPositionX());
            maxX = std::max(maxX, o->getPositionX());
        }
    }
    for (auto o : sel) {
        minX = std::min(minX, o->getPositionX());
        maxX = std::max(maxX, o->getPositionX());
    }
    if (c.startBlock >= 0) minX = c.startBlock * 30.f + 15.f;
    if (c.endBlock >= 0) maxX = c.endBlock * 30.f + 15.f;
    if (minX > maxX) return "No valid X range. Select objects or type start/end.";

    float step = std::max(.5f, c.spacing) * 30.f;
    int count = static_cast<int>((maxX - minX) / step) + 1;
    int perStep = (useCh ? 1 : 0) + (useGr ? 1 : 0);
    if (count * perStep > 1000) return "Over 1000 triggers. Increase the spacing.";

    float k = std::clamp(c.intensity, 0.f, 100.f) / 100.f;
    auto mix = [k](int t) { return static_cast<int>(std::lround(255 + (t - 255) * k)); };
    float baseY = maxY - 90.f + 300.f; // 10 blocks above the highest object

    s_pulses->removeAllObjects();
    auto place = [&](float x, float y, int target, int type) {
        auto str = fmt::format(
            "1,1006,2,{},3,{},36,1,7,{},8,{},9,{},45,{},46,{},47,{},48,0,51,{},52,{};",
            x, y, mix(c.tint.r), mix(c.tint.g), mix(c.tint.b),
            c.fadeIn, c.hold, c.fadeOut, target, type
        );
        if (auto t = spawn(lel, str)) s_pulses->addObject(t);
    };

    for (int i = 0; i < count; i++) {
        float x = minX + i * step;
        if (useCh) place(x, baseY + (i % 3) * 45.f, c.channels[i % c.channels.size()], 0);
        if (useGr) place(x + step / 2.f, baseY + 165.f + (i % 3) * 45.f, c.groupFrom + i % groups, 1);
    }
    return fmt::format("Placed <cg>{}</c> pulse triggers.", s_pulses->count());
}

inline std::string revertPulses() {
    if (s_pulses->count() == 0) return "No pulses to undo.";
    removeBatch(s_pulses);
    return "Pulse triggers removed (group/channel changes stay).";
}

}

// ================= Popup =================
class ToolsPopup : public geode::Popup {
protected:
    CCNode* m_layoutTab = nullptr;
    CCNode* m_pulseTab = nullptr;
    CCMenu* m_layoutMenu = nullptr;
    CCMenu* m_pulseMenu = nullptr;
    std::map<std::string, TextInput*> m_inputs;
    bool m_random = false, m_addGroup = false, m_channels = true, m_group = true;

    void input(CCNode* parent, std::string const& key, char const* label,
               std::string const& def, std::string const& filter, CCPoint pos, float width) {
        auto in = TextInput::create(width, "-", "bigFont.fnt");
        in->setFilter(filter);
        in->setMaxCharCount(20);
        in->setString(Mod::get()->getSavedValue<std::string>(key, def));
        in->setLabel(label);
        in->setPosition(pos);
        in->setScale(.8f);
        parent->addChild(in);
        m_inputs[key] = in;
    }

    template <class F>
    void button(CCMenu* menu, char const* text, CCPoint pos, F fn) {
        auto spr = ButtonSprite::create(text, "goldFont.fnt", "GJ_button_01.png", .8f);
        spr->setScale(.75f);
        auto btn = CCMenuItemExt::createSpriteExtra(spr, [fn](auto) { fn(); });
        btn->setPosition(pos);
        menu->addChild(btn);
    }

    void toggle(char const* text, bool* value, CCPoint pos) {
        auto t = CCMenuItemExt::createTogglerWithStandardSprites(.6f, [value](CCMenuItemToggler* item) {
            *value = !item->isToggled();
        });
        t->toggle(*value);
        t->setPosition(pos);
        m_pulseMenu->addChild(t);

        auto label = CCLabelBMFont::create(text, "bigFont.fnt");
        label->setScale(.3f);
        label->setAnchorPoint({0.f, .5f});
        label->setPosition(pos + CCPoint{13.f, 0.f});
        m_pulseTab->addChild(label);
    }

    void showTab(bool pulse) {
        m_layoutTab->setVisible(!pulse);
        m_pulseTab->setVisible(pulse);
    }

    static void report(std::string const& msg) {
        FLAlertLayer::create("Deco & Pulse", msg, "OK")->show();
    }

    std::string text(char const* key) { return m_inputs[key]->getString(); }
    float num(char const* key, float def) {
        return utils::numFromString<float>(text(key)).unwrapOr(def);
    }
    int whole(char const* key, int def) {
        return utils::numFromString<int>(text(key)).unwrapOr(def);
    }

    void save() {
        auto mod = Mod::get();
        for (auto const& [key, in] : m_inputs) mod->setSavedValue<std::string>(key, in->getString());
        mod->setSavedValue<bool>("t-random", m_random);
        mod->setSavedValue<bool>("t-addgroup", m_addGroup);
        mod->setSavedValue<bool>("t-channels", m_channels);
        mod->setSavedValue<bool>("t-group", m_group);
    }

    bool parseChannels(std::vector<int>& out, char const* key) {
        for (auto const& s : utils::string::split(text(key), ",")) {
            int v = utils::numFromString<int>(s).unwrapOr(0);
            if (v >= 1 && v <= 999) out.push_back(v);
        }
        return !out.empty();
    }

    void onGenerate() {
        save();
        tools::PulseConfig c;
        c.groupFrom = std::clamp(whole("gfrom", 0), 0, 9999);
        c.groupTo = std::clamp(whole("gto", c.groupFrom), 0, 9999);
        parseChannels(c.channels, "channels");

        auto hex = text("tint");
        auto rgb = utils::numFromString<unsigned int>(hex, 16);
        if (hex.size() != 6 || !rgb) return report("Tint must be 6 hex digits, like 8CD2FF.");
        unsigned int v = rgb.unwrap();
        c.tint = ccc3((v >> 16) & 255, (v >> 8) & 255, v & 255);

        c.fadeIn = num("fadein", .25f);
        c.hold = num("hold", .1f);
        c.fadeOut = num("fadeout", .45f);
        c.intensity = num("intensity", 35.f);
        c.spacing = num("spacing", 4.f);
        c.startBlock = num("start", -1.f);
        c.endBlock = num("end", -1.f);
        c.randomize = m_random;
        c.addGroup = m_addGroup;
        c.pulseChannels = m_channels;
        c.pulseGroup = m_group;
        report(tools::generate(c));
    }

    bool init() {
        if (!Popup::init(440.f, 290.f)) return false;
        this->setTitle("Deco & Pulse Tools");

        auto mod = Mod::get();
        m_random = mod->getSavedValue<bool>("t-random", false);
        m_addGroup = mod->getSavedValue<bool>("t-addgroup", false);
        m_channels = mod->getSavedValue<bool>("t-channels", true);
        m_group = mod->getSavedValue<bool>("t-group", true);

        auto tabs = CCMenu::create();
        tabs->setPosition({0.f, 0.f});
        m_mainLayer->addChild(tabs);
        button(tabs, "Layout", {150.f, 245.f}, [this] { showTab(false); });
        button(tabs, "Pulse", {290.f, 245.f}, [this] { showTab(true); });

        auto makeTab = [this](CCNode*& tab, CCMenu*& menu) {
            tab = CCNode::create();
            menu = CCMenu::create();
            menu->setPosition({0.f, 0.f});
            tab->addChild(menu);
            m_mainLayer->addChild(tab);
        };
        makeTab(m_layoutTab, m_layoutMenu);
        makeTab(m_pulseTab, m_pulseMenu);

        // Layout tab
        input(m_layoutTab, "decochannel", "Deco Colour Channel", "1", "0123456789", {220.f, 190.f}, 110.f);
        button(m_layoutMenu, "Convert Selected", {220.f, 140.f}, [this] {
            save();
            report(tools::convert(std::clamp(whole("decochannel", 1), 1, 999)));
        });
        button(m_layoutMenu, "Set 45 Slope", {140.f, 90.f}, [] { report(tools::setSlope(false)); });
        button(m_layoutMenu, "Set 22 Slope", {300.f, 90.f}, [] { report(tools::setSlope(true)); });
        button(m_layoutMenu, "Undo Convert", {220.f, 40.f}, [] { report(tools::revertConvert()); });

        // Pulse tab
        std::string const u = "0123456789", f = "0123456789.";
        input(m_pulseTab, "gfrom", "Group From", "", u, {60.f, 200.f}, 90.f);
        input(m_pulseTab, "gto", "Group To", "", u, {150.f, 200.f}, 90.f);
        input(m_pulseTab, "channels", "Channels", "1,2,3,4", u + ",", {265.f, 200.f}, 140.f);
        input(m_pulseTab, "tint", "Tint Hex", "8CD2FF", u + "abcdefABCDEF", {380.f, 200.f}, 100.f);
        input(m_pulseTab, "fadein", "Fade In", "0.25", f, {60.f, 154.f}, 90.f);
        input(m_pulseTab, "hold", "Hold", "0.1", f, {165.f, 154.f}, 90.f);
        input(m_pulseTab, "fadeout", "Fade Out", "0.45", f, {270.f, 154.f}, 90.f);
        input(m_pulseTab, "intensity", "Intensity %", "35", f, {375.f, 154.f}, 90.f);
        input(m_pulseTab, "spacing", "Spacing (blocks)", "4", f, {100.f, 108.f}, 100.f);
        input(m_pulseTab, "start", "Start (blank=auto)", "", f, {220.f, 108.f}, 100.f);
        input(m_pulseTab, "end", "End (blank=auto)", "", f, {340.f, 108.f}, 100.f);

        toggle("Random channels", &m_random, {30.f, 70.f});
        toggle("Add to group", &m_addGroup, {145.f, 70.f});
        toggle("Pulse channels", &m_channels, {240.f, 70.f});
        toggle("Pulse group", &m_group, {350.f, 70.f});

        button(m_pulseMenu, "Generate", {150.f, 30.f}, [this] { onGenerate(); });
        button(m_pulseMenu, "Undo Pulses", {300.f, 30.f}, [] { report(tools::revertPulses()); });

        showTab(false);
        handleTouchPriority(this);
        return true;
    }

public:
    void onClose(CCObject* sender) override {
        save();
        Popup::onClose(sender);
    }

    static ToolsPopup* create() {
        auto ret = new ToolsPopup();
        if (ret->init()) {
            ret->autorelease();
            return ret;
        }
        delete ret;
        return nullptr;
    }
};

// ================= Draggable button =================
class FloatingButton : public CCLayer {
protected:
    CCPoint m_touchStart;
    CCPoint m_origin;
    bool m_dragged = false;

    bool init() override {
        if (!CCLayer::init()) return false;

        auto spr = ButtonSprite::create("DP", "goldFont.fnt", "GJ_button_01.png", .8f);
        auto size = spr->getContentSize();
        this->ignoreAnchorPointForPosition(false);
        this->setAnchorPoint({.5f, .5f});
        this->setContentSize(size);
        spr->setPosition({size.width / 2, size.height / 2});
        this->addChild(spr);

        auto win = CCDirector::get()->getWinSize();
        this->setPosition(clamp({
            Mod::get()->getSavedValue<float>("btn-x", win.width - 40.f),
            Mod::get()->getSavedValue<float>("btn-y", win.height / 2)
        }));
        this->setTouchEnabled(true);
        return true;
    }

    CCPoint clamp(CCPoint p) {
        auto win = CCDirector::get()->getWinSize();
        auto half = this->getContentSize() / 2;
        p.x = std::clamp(p.x, half.width, win.width - half.width);
        p.y = std::clamp(p.y, half.height, win.height - half.height);
        return p;
    }

    // true while a popup or the pause menu is open
    static bool blocked() {
        for (auto root : {static_cast<CCNode*>(CCDirector::get()->getRunningScene()),
                          static_cast<CCNode*>(LevelEditorLayer::get())}) {
            if (!root) continue;
            for (auto child : CCArrayExt<CCNode*>(root->getChildren())) {
                if (typeinfo_cast<FLAlertLayer*>(child) || typeinfo_cast<CCBlockLayer*>(child))
                    return true;
            }
        }
        return false;
    }

    void registerWithTouchDispatcher() override {
        CCTouchDispatcher::get()->addTargetedDelegate(this, -500, true);
    }

    bool ccTouchBegan(CCTouch* touch, CCEvent*) override {
        if (!this->isVisible() || !this->getParent() || !this->getParent()->isVisible() || blocked())
            return false;
        auto local = this->convertTouchToNodeSpace(touch);
        CCRect box{{0, 0}, this->getContentSize()};
        if (!box.containsPoint(local)) return false;

        m_touchStart = touch->getLocation();
        m_origin = this->getPosition();
        m_dragged = false;
        return true;
    }

    void ccTouchMoved(CCTouch* touch, CCEvent*) override {
        auto delta = touch->getLocation() - m_touchStart;
        if (delta.getLength() > 8.f) m_dragged = true;
        if (m_drag
