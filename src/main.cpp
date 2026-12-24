#include <Geode/Geode.hpp>
#include <Geode/modify/EditorUI.hpp>
#include <Geode/ui/ColorPickPopup.hpp>
#include <algorithm>
#include <set>
#include <tuple>
#include <cmath>
#include <map>

using namespace geode::prelude;

namespace deco {

constexpr int WHITE = 1011;
constexpr int BLACK = 1010;
constexpr int DECO_BLOCK = 211;

inline Ref<CCArray> s_decos;
inline Ref<CCArray> s_hidden;

void resetHistory() {
    s_decos = CCArray::create();
    s_hidden = CCArray::create();
}

bool isBlock(GameObject* obj) {
    auto type = obj->m_objectType;
    return type == GameObjectType::Solid || type == GameObjectType::Breakable;
}

bool isCollidable(GameObject* obj) {
    return isBlock(obj) || obj->m_objectType == GameObjectType::Slope ||
           obj->m_objectType == GameObjectType::Hazard;
}

bool isBlack(GameObject* obj) {
    auto color = obj->m_baseColor;
    if (!color) return false;
    int id = color->m_colorID ? color->m_colorID : color->m_defaultColorID;
    if (id == BLACK) return true;

    // A normal colour channel that the creator set to black.
    auto editor = LevelEditorLayer::get();
    if (id < 1 || id > 999 || !editor || !editor->m_effectManager) return false;
    auto action = editor->m_effectManager->getColorAction(id);
    return action && action->m_color.r < 40 && action->m_color.g < 40 && action->m_color.b < 40;
}

// Grid of existing deco and black objects, so big levels stay fast.
using Cell = std::pair<int, int>;
using Grid = std::map<Cell, std::vector<GameObject*>>;

int cellOf(float value) {
    return static_cast<int>(std::floor(value / 30.f));
}

// The area an object visibly takes up (spike hitboxes are much smaller than the art).
CCRect artRect(GameObject* obj) {
    if (obj->m_objectType != GameObjectType::Hazard) return obj->getObjectRect();
    auto pos = obj->getPosition();
    return {pos.x - 12.f, pos.y - 12.f, 24.f, 24.f};
}

// Existing deco and black objects. `skip` leaves out deco this mod added.
Grid buildGrid(CCArray* objects, CCArray* skip = nullptr) {
    Grid grid;
    for (auto obj : CCArrayExt<GameObject*>(objects)) {
        if (obj->m_isHide || (skip && skip->containsObject(obj))) continue;
        bool black = isBlack(obj);
        if (!black && !obj->m_isNoTouch && obj->m_objectType != GameObjectType::Decoration) continue;

        auto area = artRect(obj);
        // Ignore huge background art, or nothing would ever get decorated.
        if (!black && (area.size.width > 120.f || area.size.height > 120.f)) continue;

        int startX = cellOf(area.getMinX()), startY = cellOf(area.getMinY());
        int endX = std::min(cellOf(area.getMaxX()), startX + 100);
        int endY = std::min(cellOf(area.getMaxY()), startY + 100);
        for (int x = startX; x <= endX; ++x) {
            for (int y = startY; y <= endY; ++y) grid[{x, y}].push_back(obj);
        }
    }
    return grid;
}

// True if any deco or black object overlaps the target at all.
bool isCovered(GameObject* target, Grid const& grid) {
    CCRect rect = artRect(target);
    float left = rect.getMinX() + 3.f, right = rect.getMaxX() - 3.f;
    float bottom = rect.getMinY() + 3.f, top = rect.getMaxY() - 3.f;

    for (int x = cellOf(left); x <= cellOf(right); ++x) {
        for (int y = cellOf(bottom); y <= cellOf(top); ++y) {
            auto found = grid.find({x, y});
            if (found == grid.end()) continue;

            for (auto other : found->second) {
                if (other == target) continue;
                auto area = artRect(other);
                if (area.getMinX() < right && area.getMaxX() > left &&
                    area.getMinY() < top && area.getMaxY() > bottom) return true;
            }
        }
    }
    return false;
}

int toInt(std::string_view text) {
    return utils::numFromString<int>(text).unwrapOr(0);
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

void fitToHitbox(Props& props, CCRect const& rect) {
    for (int key : {4, 5, 6, 32, 131, 132}) props.erase(key);
    props[2] = fmt::format("{}", rect.getMidX());
    props[3] = fmt::format("{}", rect.getMidY() - 90.f);
    props[128] = fmt::format("{}", rect.size.width / 30.f);
    props[129] = fmt::format("{}", rect.size.height / 30.f);
}

bool isSpike(int id) {
    return id == 8 || id == 39 || id == 103 || id == 392;
}

// Resize the chosen full-size spike to match half, small and tiny spikes.
void scaleSpike(Props& props, int originalId) {
    float wide = 1.f, tall = 1.f;
    if (originalId == 39) tall = .47f;
    if (originalId == 103) wide = tall = .67f;
    if (originalId == 392) wide = tall = .43f;

    auto read = [&](int key) {
        int from = props.contains(key) ? key : 32;
        return props.contains(from) ? utils::numFromString<float>(props[from]).unwrapOr(1.f) : 1.f;
    };
    float x = read(128) * wide, y = read(129) * tall;
    props.erase(32);
    props[128] = fmt::format("{:.4f}", x);
    props[129] = fmt::format("{:.4f}", y);
}

bool setting(char const* key, bool fallback) {
    return Mod::get()->getSavedValue<bool>(key, fallback);
}

int number(char const* key, int fallback) {
    return Mod::get()->getSavedValue<int>(key, fallback);
}

// Groups and editor layers, so added pieces move and hide with their block.
Props inherit(Props const& source) {
    Props props;
    for (int key : {20, 33, 57, 61}) {
        if (source.contains(key)) props[key] = source.at(key);
    }
    return props;
}

std::string piece(Props props, int id, float x, float y, int channel, int zLayer, int zOrder) {
    props[1] = std::to_string(id);
    props[2] = fmt::format("{:.3f}", x);
    props[3] = fmt::format("{:.3f}", y - 90.f);
    props[21] = std::to_string(channel);
    props[24] = std::to_string(zLayer);
    props[25] = std::to_string(zOrder);
    for (int key : {64, 67, 121}) props[key] = "1"; // no fade, no enter effect, no touch
    return serialize(props);
}

using Spot = std::tuple<int, int, int>;

Spot spot(int id, float x, float y) {
    return {id, static_cast<int>(std::lround(x)), static_cast<int>(std::lround(y))};
}

std::string decorate() {
    auto editor = LevelEditorLayer::get();
    auto ui = EditorUI::get();
    bool fill = setting("fill", true), spikes = setting("spikes", true);
    bool lines = setting("lines", false), glow = setting("glow", false);
    int glowId = number("glow-id", 0);
    int spikeId = number("spike-id", 0);
    if (spikes && !spikeId) return "Select your white spike and press <cy>Set Spike</c> first.";
    if (glow && !glowId) return "Select one glow piece and press <cy>Set Glow</c> first.";

    std::vector<GameObject*> targets;
    if (setting("selected", false)) {
        if (ui) {
            if (auto array = ui->getSelectedObjects()) {
                for (auto obj : CCArrayExt<GameObject*>(array)) targets.push_back(obj);
            }
        }
        if (targets.empty()) return "Select some objects first, or turn off <cy>Selected only</c>.";
    }
    else {
        for (auto obj : CCArrayExt<GameObject*>(editor->m_objects)) targets.push_back(obj);
    }

    auto covered = buildGrid(editor->m_objects);
    auto foreign = buildGrid(editor->m_objects, s_decos);
    Grid blocks;
    std::set<Spot> taken;
    for (auto obj : CCArrayExt<GameObject*>(editor->m_objects)) {
        auto pos = obj->getPosition();
        taken.insert(spot(obj->m_objectID, pos.x, pos.y));
        if (!isBlock(obj)) continue;
        auto rect = obj->getObjectRect();
        for (int x = cellOf(rect.getMinX()); x <= cellOf(rect.getMaxX()); ++x) {
            for (int y = cellOf(rect.getMinY()); y <= cellOf(rect.getMaxY()); ++y) blocks[{x, y}].push_back(obj);
        }
    }

    auto solidAt = [&](CCPoint point, GameObject* self) {
        auto found = blocks.find({cellOf(point.x), cellOf(point.y)});
        if (found == blocks.end()) return false;
        for (auto other : found->second) {
            if (other != self && other->getObjectRect().containsPoint(point)) return true;
        }
        return false;
    };

    std::vector<std::string> plan;
    std::vector<GameObject*> toHide;

    for (auto obj : targets) {
        bool spike = isSpike(obj->m_objectID);
        bool block = isBlock(obj);
        if ((!spike && !block) || obj->m_isNoTouch || isBlack(obj)) continue;

        auto source = parse(obj->getSaveString(editor));
        if (!source.contains(1)) return "An object could not be read. Nothing was changed.";

        CCRect rect = obj->getObjectRect();
        float angle = std::fabs(std::fmod(obj->getRotation(), 90.f));
        bool straight = angle < .5f || angle > 89.5f;

        if (!obj->m_isHide && ((spike && spikes) || (block && fill)) && !isCovered(obj, covered)) {
            auto props = source;
            if (spike) {
                props[1] = std::to_string(spikeId);
                scaleSpike(props, obj->m_objectID);
            }
            else {
                props[1] = std::to_string(DECO_BLOCK);
                if (straight) fitToHitbox(props, rect);
            }
            for (int key : {41, 42, 43, 44, 135}) props.erase(key);
            props[21] = props[22] = std::to_string(WHITE);
            props[24] = "1"; // B2, behind the creator's own deco
            props[25] = spike ? "-49" : "-50";
            for (int key : {64, 67, 96, 121}) props[key] = "1";
            plan.push_back(serialize(props));
            toHide.push_back(obj);
        }

        if (!block || !straight || (!lines && !glow) || isCovered(obj, foreign)) continue;

        // Sides in the order top, right, bottom, left.
        for (int side = 0; side < 4; ++side) {
            bool flat = side % 2 == 0;
            float nx = side == 1 ? 1.f : side == 3 ? -1.f : 0.f;
            float ny = side == 0 ? 1.f : side == 2 ? -1.f : 0.f;
            float ex = rect.getMidX() + nx * rect.size.width / 2;
            float ey = rect.getMidY() + ny * rect.size.height / 2;
            if (solidAt({ex + nx, ey + ny}, obj)) continue; // only outer surfaces

            float length = flat ? rect.size.width : rect.size.height;

            if (lines) {
                float thick = number("thickness", 2);
                float x = ex - nx * thick / 2, y = ey - ny * thick / 2;
                if (taken.insert(spot(DECO_BLOCK * 10 + side, x, y)).second && !taken.contains(spot(DECO_BLOCK, x, y))) {
                    auto props = inherit(source);
                    props[128] = fmt::format("{:.4f}", (flat ? length : thick) / 30.f);
                    props[129] = fmt::format("{:.4f}", (flat ? thick : length) / 30.f);
                    plan.push_back(piece(props, DECO_BLOCK, x, y, number("line-channel", 901), 1, -48));
                }
            }

            if (glow) {
                float height = Mod::get()->getSavedValue<float>("glow-height", 30.f);
                float x = ex + nx * height / 2, y = ey + ny * height / 2;
                if (taken.insert(spot(glowId, x, y)).second) {
                    auto props = inherit(source);
                    props[6] = std::to_string(side * 90);
                    props[128] = fmt::format("{:.4f}", length / 30.f);
                    plan.push_back(piece(props, glowId, x, y, number("glow-channel", 902), 1, -47));
                }
            }
        }
    }

    if (plan.empty()) return "Nothing left to decorate with these settings.";

    std::vector<GameObject*> created;
    for (auto const& data : plan) {
        auto array = editor->createObjectsFromString(data, true, false);
        GameObject* deco = nullptr;
        if (array && array->count() > 0) deco = static_cast<GameObject*>(array->objectAtIndex(0));

        bool safe = deco && (deco->m_isNoTouch || !isCollidable(deco));
        if (!safe) {
            if (deco) editor->removeObject(deco, true);
            for (auto made : created) editor->removeObject(made, true);
            return "Could not place deco (object limit or bad glow piece?). Nothing was changed.";
        }
        created.push_back(deco);
    }

    for (auto deco : created) s_decos->addObject(deco);
    for (auto obj : toHide) {
        obj->m_isHide = true;
        s_hidden->addObject(obj);
    }
    return fmt::format("Added <cg>{}</c> deco object(s).", created.size());
}

std::string setSpike() {
    auto ui = EditorUI::get();
    auto selected = ui ? ui->getSelectedObjects() : nullptr;
    if (!selected || selected->count() != 1) return "Select exactly one full-size white spike.";

    auto obj = static_cast<GameObject*>(selected->objectAtIndex(0));
    if (std::fabs(obj->getRotation()) > .5f) return "Set its rotation to 0 first.";

    Mod::get()->setSavedValue<int>("spike-id", obj->m_objectID);
    return fmt::format("Spike saved (object {}). You can delete that sample now.", obj->m_objectID);
}

std::string setGlow() {
    auto ui = EditorUI::get();
    auto selected = ui ? ui->getSelectedObjects() : nullptr;
    if (!selected || selected->count() != 1) return "Select exactly one glow piece that points <cy>up</c>.";

    auto obj = static_cast<GameObject*>(selected->objectAtIndex(0));
    if (isCollidable(obj)) return "That object has a hitbox. Pick a glow piece.";
    if (std::fabs(obj->getRotation()) > .5f) return "Set its rotation to 0 first.";

    Mod::get()->setSavedValue<int>("glow-id", obj->m_objectID);
    Mod::get()->setSavedValue<float>("glow-height", obj->getContentSize().height);
    return fmt::format("Glow piece saved (object {}).", obj->m_objectID);
}

void paintChannel(int channel, ccColor3B color) {
    auto editor = LevelEditorLayer::get();
    if (!editor || !editor->m_effectManager) return;
    if (auto action = editor->m_effectManager->getColorAction(channel)) {
        action->m_color = color;
        action->m_fromColor = color;
        editor->updateLevelColors();
    }
}

std::string undo() {
    if (s_decos->count() == 0) return "Nothing to undo.";

    auto editor = LevelEditorLayer::get();
    for (auto obj : CCArrayExt<GameObject*>(s_hidden)) obj->m_isHide = false;
    for (auto obj : CCArrayExt<GameObject*>(s_decos)) {
        if (editor->m_objects->containsObject(obj)) editor->removeObject(obj, true);
    }

    resetHistory();
    return "Deco removed.";
}

}

class DecoPopup : public geode::Popup {
protected:
    TextInput* m_lineChannel = nullptr;
    TextInput* m_glowChannel = nullptr;
    CCMenu* m_menu = nullptr;

    void label(char const* text, CCPoint position) {
        auto node = CCLabelBMFont::create(text, "bigFont.fnt");
        node->setScale(.4f);
        node->setAnchorPoint({0.f, .5f});
        node->setPosition(position);
        m_mainLayer->addChild(node);
    }

    template <class F>
    CCMenuItemSpriteExtra* button(char const* text, CCPoint position, F action) {
        auto sprite = ButtonSprite::create(text, "goldFont.fnt", "GJ_button_01.png", .8f);
        sprite->setScale(.6f);
        auto item = CCMenuItemExt::createSpriteExtra(sprite, [action](auto) { action(); });
        item->setPosition(position);
        m_menu->addChild(item);
        return item;
    }

    void toggle(char const* key, bool fallback, char const* text, CCPoint position) {
        auto item = CCMenuItemExt::createTogglerWithStandardSprites(.65f, [key](CCMenuItemToggler* t) {
            Mod::get()->setSavedValue<bool>(key, !t->isToggled());
        });
        item->toggle(deco::setting(key, fallback));
        item->setPosition(position);
        m_menu->addChild(item);
        label(text, {position.x + 18.f, position.y});
    }

    TextInput* channelInput(char const* key, int fallback, CCPoint position) {
        auto input = TextInput::create(60.f, "ID", "bigFont.fnt");
        input->setFilter("0123456789");
        input->setMaxCharCount(3);
        input->setString(std::to_string(deco::number(key, fallback)));
        input->setScale(.8f);
        input->setPosition(position);
        m_mainLayer->addChild(input);
        return input;
    }

    void save() {
        auto store = [](char const* key, TextInput* input, int fallback) {
            int value = deco::toInt(input->getString());
            Mod::get()->setSavedValue<int>(key, value >= 1 && value <= 999 ? value : fallback);
        };
        store("line-channel", m_lineChannel, 901);
        store("glow-channel", m_glowChannel, 902);
    }

    void pickColor(char const* key, int fallback) {
        save();
        int channel = deco::number(key, fallback);
        auto picker = geode::ColorPickPopup::create(ccColor3B{255, 255, 255});
        picker->setCallback([channel](ccColor4B const& c) {
            deco::paintChannel(channel, {c.r, c.g, c.b});
        });
        picker->show();
    }

    static void report(std::string const& message) {
        FLAlertLayer::create("Auto Deco", message, "OK")->show();
    }

    bool init() override {
        if (!Popup::init(380.f, 270.f)) return false;
        this->setTitle("Auto Deco");

        m_menu = CCMenu::create();
        m_menu->setPosition({0.f, 0.f});
        m_mainLayer->addChild(m_menu);

        toggle("fill", true, "White blocks", {35.f, 220.f});
        toggle("spikes", true, "White spikes", {210.f, 220.f});
        toggle("lines", false, "Edge lines", {35.f, 188.f});
        toggle("glow", false, "Auto glow", {210.f, 188.f});
        toggle("selected", false, "Selected only", {35.f, 156.f});

        label("Line colour", {25.f, 120.f});
        m_lineChannel = channelInput("line-channel", 901, {165.f, 120.f});
        button("Pick", {230.f, 120.f}, [this] { pickColor("line-channel", 901); });

        label("Glow colour", {25.f, 86.f});
        m_glowChannel = channelInput("glow-channel", 902, {165.f, 86.f});
        button("Pick", {230.f, 86.f}, [this] { pickColor("glow-channel", 902); });
        button("Set Glow", {320.f, 86.f}, [] { report(deco::setGlow()); });

        button("Line size", {320.f, 120.f}, [] {
            int next = deco::number("thickness", 2) % 4 + 1;
            Mod::get()->setSavedValue<int>("thickness", next);
            report(fmt::format("Line thickness: <cg>{}</c> of 4", next));
        });

        button("Set Spike", {65.f, 35.f}, [] { report(deco::setSpike()); });
        button("Undo", {190.f, 35.f}, [] { report(deco::undo()); });
        button("Decorate", {310.f, 35.f}, [this] {
            save();
            if (auto ui = EditorUI::get()) {
                if (!deco::setting("selected", false)) ui->deselectAll();
            }
            report(deco::decorate());
        });
        return true;
    }

public:
    void onClose(CCObject* sender) override {
        save();
        Popup::onClose(sender);
    }

    static DecoPopup* create() {
        auto popup = new DecoPopup();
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

        auto sprite = ButtonSprite::create("AD", "goldFont.fnt", "GJ_button_01.png", .8f);
        auto size = sprite->getContentSize();
        this->ignoreAnchorPointForPosition(false);
        this->setAnchorPoint({.5f, .5f});
        this->setContentSize(size);
        sprite->setPosition({size.width / 2, size.height / 2});
        this->addChild(sprite);

        auto window = CCDirector::get()->getWinSize();
        this->setPosition(keepOnSMod::get()->getSavedValue<float>("btn-x", window.width - 40.f),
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
            Mod::get()->setSavedValue<float>("btn-x", this->getPositionX());
            Mod::get()->setSavedValue<float>("btn-y", this->getPositionY());
            return;
        }

        if (auto popup = DecoPopup::create()) popup->show();
    }

public:
    static FloatingButton* create() {
        auto button = new FloatingButton();
        if (button->init()) {
            button->autorelease();
            return button;
        }
        delete button;
        return nullptr;
    }
};

class $modify(AutoDecoEditorUI, EditorUI) {
    struct Fields {
        FloatingButton* button = nullptr;
    };

    bool init(LevelEditorLayer* editor) {
        if (!EditorUI::init(editor)) return false;
        deco::resetHistory();
        m_fields->button = FloatingButton::create();
        m_fields->button->setID("floating-button"_spr);
        this->addChild(m_fields->button, 100);
        return true;
    }

    void setButtonShown(bool shown) {
        if (m_fields->button) m_fields->button->setVisible(shown);
    }

    void showUI(bool show) {
        EditorUI::showUI(show);
        setButtonShown(show);
    }

    void onPlaytest(CCObject* sender) {
        EditorUI::onPlaytest(sender);
        setButtonShown(false);
    }

    void onStopPlaytest(CCObject* sender) {
        EditorUI::onStopPlaytest(sender);
        setButtonShown(true);
    }
};
