#include <Geode/Geode.hpp>
#include <Geode/modify/EditorUI.hpp>
#include <algorithm>
#include <cmath>
#include <map>

using namespace geode::prelude;

namespace deco {

inline Ref<CCArray> s_decos;
inline Ref<CCArray> s_hidden;

void resetHistory() {
    s_decos = CCArray::create();
    s_hidden = CCArray::create();
}

std::vector<GameObject*> toVector(CCArray* array) {
    std::vector<GameObject*> out;
    if (array) {
        for (auto obj : CCArrayExt<GameObject*>(array)) out.push_back(obj);
    }
    return out;
}

std::vector<GameObject*> selection() {
    auto ui = EditorUI::get();
    return ui ? toVector(ui->getSelectedObjects()) : std::vector<GameObject*>{};
}

int toInt(std::string_view text, int fallback = 0) {
    return utils::numFromString<int>(text).unwrapOr(fallback);
}

bool isBlock(GameObject* obj) {
    auto type = obj->m_objectType;
    return type == GameObjectType::Solid || type == GameObjectType::Slope ||
           type == GameObjectType::Breakable;
}

bool isCollidable(GameObject* obj) {
    return isBlock(obj) || obj->m_objectType == GameObjectType::Hazard;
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

std::string error(std::string const& reason) {
    return fmt::format("<cr>Error:</c> {}\nNothing was changed.", reason);
}

std::string convert(std::vector<GameObject*> const& source, int channel) {
    auto editor = LevelEditorLayer::get();
    int steep = Mod::get()->getSavedValue<int>("slope45", 0);
    int gentle = Mod::get()->getSavedValue<int>("slope22", 0);
    std::vector<std::pair<GameObject*, std::string>> plan;

    for (auto obj : source) {
        if (obj->m_isHide || !isBlock(obj)) continue;

        CCRect rect = obj->getObjectRect();
        auto props = parse(obj->getSaveString(editor));
        if (!props.contains(1)) return error("A block could not be read.");

        if (obj->m_objectType == GameObjectType::Slope) {
            auto [shortSide, longSide] = std::minmax(rect.size.width, rect.size.height);
            bool isGentle = longSide > shortSide * 1.5f;
            int id = isGentle ? gentle : steep;
            if (id <= 0) return error(isGentle ? "Set the 22 slope deco first." : "Set the 45 slope deco first.");
            props[1] = std::to_string(id);
        }
        else {
            props[1] = "211";
            float angle = std::fabs(std::fmod(obj->getRotation(), 90.f));
            if (angle < .5f || angle > 89.5f) fitToHitbox(props, rect);
        }

        for (int key : {22, 41, 42, 43, 44, 121, 135}) props.erase(key);
        props[21] = std::to_string(channel);
        plan.emplace_back(obj, serialize(props));
    }

    if (plan.empty()) return error("No visible blocks found.");

    std::vector<GameObject*> created;
    for (auto const& [obj, data] : plan) {
        auto array = editor->createObjectsFromString(data, true, false);
        GameObject* deco = nullptr;
        if (array && array->count() > 0) deco = static_cast<GameObject*>(array->objectAtIndex(0));

        if (!deco || isCollidable(deco)) {
            if (deco) editor->removeObject(deco, true);
            for (auto made : created) editor->removeObject(made, true);
            return error("A deco block could not be placed. Check the object limit and slope decos.");
        }
        created.push_back(deco);
    }

    for (auto deco : created) s_decos->addObject(deco);
    for (auto const& [obj, data] : plan) {
        obj->m_isHide = true;
        s_hidden->addObject(obj);
    }
    return fmt::format("Converted <cg>{}</c> block(s).", created.size());
}

std::string convertSelected(int channel) {
    auto selected = selection();
    if (selected.empty()) return error("Select some blocks first.");
    return convert(selected, channel);
}

std::string convertLevel(int channel) {
    return convert(toVector(LevelEditorLayer::get()->m_objects), channel);
}

std::string undo() {
    if (s_decos->count() == 0) return "Nothing to undo.";

    auto editor = LevelEditorLayer::get();
    if (auto ui = EditorUI::get()) ui->deselectAll();

    for (auto obj : CCArrayExt<GameObject*>(s_hidden)) obj->m_isHide = false;
    for (auto obj : CCArrayExt<GameObject*>(s_decos)) {
        if (editor->m_objects->containsObject(obj)) editor->removeObject(obj, true);
    }

    resetHistory();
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

}

class DecoPopup : public geode::Popup {
protected:
    TextInput* m_channel = nullptr;

    template <class F>
    void addButton(CCMenu* menu, char const* label, CCPoint position, F action) {
        auto sprite = ButtonSprite::create(label, "goldFont.fnt", "GJ_button_01.png", .8f);
        sprite->setScale(.75f);
        auto button = CCMenuItemExt::createSpriteExtra(sprite, [action](auto) { action(); });
        button->setPosition(position);
        menu->addChild(button);
    }

    static void report(std::string const& message) {
        FLAlertLayer::create("Auto Deco", message, "OK")->show();
    }

    void saveChannel() {
        Mod::get()->setSavedValue<std::string>("decochannel", std::string(m_channel->getString()));
    }

    int channel() {
        saveChannel();
        return std::clamp(deco::toInt(m_channel->getString(), 1), 1, 999);
    }

    bool init() {
        if (!Popup::init(360.f, 250.f)) return false;
        this->setTitle("Auto Deco");

        m_channel = TextInput::create(110.f, "-", "bigFont.fnt");
        m_channel->setFilter("0123456789");
        m_channel->setMaxCharCount(3);
        m_channel->setString(Mod::get()->getSavedValue<std::string>("decochannel", "1"));
        m_channel->setLabel("Colour Channel");
        m_channel->setPosition({180.f, 175.f});
        m_mainLayer->addChild(m_channel);

        auto menu = CCMenu::create();
        menu->setPosition({0.f, 0.f});
        m_mainLayer->addChild(menu);

        addButton(menu, "Selected", {100.f, 125.f}, [this] { report(deco::convertSelected(channel())); });
        addButton(menu, "Whole Level", {255.f, 125.f}, [this] { report(deco::convertLevel(channel())); });
        addButton(menu, "Set 45 Slope", {100.f, 80.f}, [] { report(deco::setSlope("slope45")); });
        addButton(menu, "Set 22 Slope", {260.f, 80.f}, [] { report(deco::setSlope("slope22")); });
        addButton(menu, "Undo", {180.f, 35.f}, [] { report(deco::undo()); });

        handleTouchPriority(this);
        return true;
    }

public:
    void onClose(CCObject* sender) override {
        saveChannel();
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
            Mod::get()->setSavedValue<float>("btn-x", this->getPositionX());
            Mod::get()->setSavedValue<float>("btn-y", this->getPositionY());
        }
        else if (auto popup = DecoPopup::create()) {
            popup->show();
        }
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
