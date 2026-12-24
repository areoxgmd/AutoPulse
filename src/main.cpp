#include <Geode/Geode.hpp>
#include <Geode/modify/EditorUI.hpp>
#include <algorithm>
#include <chrono>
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

// Normal spike -> recolourable deco spike with no hitbox.
int decoSpikeFor(int id) {
    switch (id) {
        case 8: return 1889;    // full
        case 39: return 1890;   // half
        case 103: return 1891;  // small
        case 392: return 1892;  // tiny
        default: return 0;
    }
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
    return (color->m_colorID ? color->m_colorID : color->m_defaultColorID) == BLACK;
}

// Grid of existing deco and black objects, so big levels stay fast.
using Cell = std::pair<int, int>;
using Grid = std::map<Cell, std::vector<GameObject*>>;

int cellOf(float value) {
    return static_cast<int>(std::floor(value / 30.f));
}

Grid buildGrid(CCArray* objects) {
    Grid grid;
    for (auto obj : CCArrayExt<GameObject*>(objects)) {
        if (obj->m_isHide) continue;
        bool black = isBlack(obj);
        if (!black && obj->m_objectType != GameObjectType::Decoration) continue;

        auto pos = obj->getPosition();
        CCRect area{pos.x, pos.y, 0.f, 0.f};
        if (black) area = obj->getObjectRect();

        int startX = cellOf(area.getMinX()), startY = cellOf(area.getMinY());
        int endX = std::min(cellOf(area.getMaxX()), startX + 100);
        int endY = std::min(cellOf(area.getMaxY()), startY + 100);
        for (int x = startX; x <= endX; ++x) {
            for (int y = startY; y <= endY; ++y) grid[{x, y}].push_back(obj);
        }
    }
    return grid;
}

bool isCovered(GameObject* target, Grid const& grid) {
    CCRect rect = target->getObjectRect();
    auto center = target->getPosition();

    for (int x = cellOf(rect.getMinX() - 8.f); x <= cellOf(rect.getMaxX() + 8.f); ++x) {
        for (int y = cellOf(rect.getMinY() - 8.f); y <= cellOf(rect.getMaxY() + 8.f); ++y) {
            auto found = grid.find({x, y});
            if (found == grid.end()) continue;

            for (auto other : found->second) {
                auto pos = other->getPosition();
                bool samePlace = std::fabs(pos.x - center.x) < 8.f && std::fabs(pos.y - center.y) < 8.f;
                bool inside = std::fabs(pos.x - rect.getMidX()) < rect.size.width * .4f &&
                              std::fabs(pos.y - rect.getMidY()) < rect.size.height * .4f;
                bool underBlack = isBlack(other) && other->getObjectRect().containsPoint(center);
                if (samePlace || inside || underBlack) return true;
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

std::string convertLevel() {
    auto editor = LevelEditorLayer::get();
    auto grid = buildGrid(editor->m_objects);
    std::vector<std::pair<GameObject*, std::string>> plan;

    for (auto obj : CCArrayExt<GameObject*>(editor->m_objects)) {
        int spike = decoSpikeFor(obj->m_objectID);
        if (obj->m_isHide || (!spike && !isBlock(obj))) continue;
        if (isBlack(obj) || isCovered(obj, grid)) continue;

        auto props = parse(obj->getSaveString(editor));
        if (!props.contains(1)) return "A block could not be read. Nothing was changed.";

        if (spike) {
            // Same position, rotation, flip and scale; only the ID changes.
            props[1] = std::to_string(spike);
        }
        else {
            props[1] = std::to_string(DECO_BLOCK);
            float angle = std::fabs(std::fmod(obj->getRotation(), 90.f));
            if (angle < .5f || angle > 89.5f) fitToHitbox(props, obj->getObjectRect());
        }

        // Drop HSV, hidden and old colour settings, then paint it white.
        for (int key : {41, 42, 43, 44, 121, 135}) props.erase(key);
        props[21] = std::to_string(WHITE);
        props[22] = std::to_string(WHITE);
        plan.emplace_back(obj, serialize(props));
    }

    if (plan.empty()) return "Nothing left to decorate.";

    std::vector<GameObject*> created;
    for (auto const& [obj, data] : plan) {
        auto array = editor->createObjectsFromString(data, true, false);
        GameObject* deco = nullptr;
        if (array && array->count() > 0) deco = static_cast<GameObject*>(array->objectAtIndex(0));

        if (!deco || isCollidable(deco)) {
            if (deco) editor->removeObject(deco, true);
            for (auto made : created) editor->removeObject(made, true);
            return "Could not place deco (object limit?). Nothing was changed.";
        }
        created.push_back(deco);
    }

    for (auto deco : created) s_decos->addObject(deco);
    for (auto const& [obj, data] : plan) {
        obj->m_isHide = true;
        s_hidden->addObject(obj);
    }
    return fmt::format("Decorated <cg>{}</c> object(s).", created.size());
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

class FloatingButton : public CCLayer {
protected:
    CCPoint m_touchStart;
    CCPoint m_origin;
    bool m_dragged = false;
    std::chrono::steady_clock::time_point m_pressed;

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
        m_pressed = std::chrono::steady_clock::now();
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

        if (auto ui = EditorUI::get()) ui->deselectAll();
        bool held = std::chrono::steady_clock::now() - m_pressed > std::chrono::milliseconds(600);
        auto message = held ? deco::undo() : deco::convertLevel();
        FLAlertLayer::create("Auto Deco", message, "OK")->show();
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
