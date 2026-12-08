#include <Geode/Geode.hpp>
#include <Geode/modify/CCParticleSystem.hpp>
#include <Geode/modify/CCSprite.hpp>
#include <Geode/modify/CCNode.hpp>
#include <Geode/modify/EnhancedGameObject.hpp>
#include <Geode/modify/ParticleGameObject.hpp>
#include <Geode/modify/SpecialAnimGameObject.hpp>
#include <Geode/modify/PlayLayer.hpp>
#include <cmath>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

using namespace geode::prelude;

static bool g_noParticles = true;
static bool g_overdraw = false;
static bool g_noAnimations = false;
static bool g_cull = false;
static bool g_hideHighDetail = false;
static bool g_hideGlow = false;
static float g_cullMargin = 300.f;

$on_mod(Loaded) {
    auto mod = Mod::get();
    g_noParticles = mod->getSettingValue<bool>("disable-particles");
    g_overdraw = mod->getSettingValue<bool>("overdraw-view");
    g_noAnimations = mod->getSettingValue<bool>("disable-object-animations");
    g_cull = mod->getSettingValue<bool>("cull-hidden-deco");
    g_hideHighDetail = mod->getSettingValue<bool>("hide-high-detail");
    g_hideGlow = mod->getSettingValue<bool>("hide-glow");
    g_cullMargin = static_cast<float>(mod->getSettingValue<int64_t>("cull-margin"));

    listenForSettingChanges<bool>("disable-particles", [](bool v) {
        g_noParticles = v;
    });
    listenForSettingChanges<bool>("overdraw-view", [](bool v) {
        g_overdraw = v;
    });
    listenForSettingChanges<bool>("disable-object-animations", [](bool v) {
        g_noAnimations = v;
    });
    listenForSettingChanges<bool>("cull-hidden-deco", [](bool v) {
        g_cull = v;
    });
    listenForSettingChanges<bool>("hide-high-detail", [](bool v) {
        g_hideHighDetail = v;
    });
    listenForSettingChanges<bool>("hide-glow", [](bool v) {
        g_hideGlow = v;
    });
    listenForSettingChanges<int64_t>("cull-margin", [](int64_t v) {
        g_cullMargin = static_cast<float>(v);
    });
}

static bool isInsideGameObject(CCNode* node) {
    for (CCNode* n = node; n != nullptr; n = n->getParent()) {
        if (typeinfo_cast<GameObject*>(n)) return true;
    }
    return false;
}

class $modify(OptParticleSystem, CCParticleSystem) {
    void update(float dt) {
        if (g_noParticles) {
            this->setVisible(false);
            return;
        }
        CCParticleSystem::update(dt);
    }
};

class $modify(OverdrawSprite, CCSprite) {
    void draw() {
        if (!g_overdraw) {
            CCSprite::draw();
            return;
        }
        ccBlendFunc old = this->getBlendFunc();
        ccBlendFunc add;
        add.src = GL_ONE;
        add.dst = GL_ONE;
        this->setBlendFunc(add);
        CCSprite::draw();
        this->setBlendFunc(old);
    }
};

class $modify(OptNode, CCNode) {
    CCAction* runAction(CCAction* action) {
        if (!g_noAnimations || !isInsideGameObject(this)) {
            return CCNode::runAction(action);
        }

        // Looping actions never finish, so skip them entirely.
        if (typeinfo_cast<CCRepeatForever*>(action)) {
            return action;
        }

        auto result = CCNode::runAction(action);
        if (auto interval = typeinfo_cast<CCActionInterval*>(action)) {
            interval->step(0.f);
            interval->step(1000000.f);
        }
        return result;
    }
};

// GD's own synced animations (orbs, electricity, exploding deco, etc.)
class $modify(OptEnhancedObject, EnhancedGameObject) {
    void updateSyncedAnimation(float totalTime, int frameIndex) {
        if (g_noAnimations) return;
        EnhancedGameObject::updateSyncedAnimation(totalTime, frameIndex);
    }

    void updateAnimateOnTrigger(bool animate) {
        if (g_noAnimations && animate) return;
        EnhancedGameObject::updateAnimateOnTrigger(animate);
    }
};

class $modify(OptParticleObject, ParticleGameObject) {
    void updateSyncedAnimation(float totalTime, int frameIndex) {
        if (g_noAnimations) return;
        ParticleGameObject::updateSyncedAnimation(totalTime, frameIndex);
    }

    void updateAnimateOnTrigger(bool animate) {
        if (g_noAnimations && animate) return;
        ParticleGameObject::updateAnimateOnTrigger(animate);
    }
};

class $modify(OptSpecialAnimObject, SpecialAnimGameObject) {
    void updateSyncedAnimation(float totalTime, int frameIndex) {
        if (g_noAnimations) return;
        SpecialAnimGameObject::updateSyncedAnimation(totalTime, frameIndex);
    }
};

class $modify(OptPlayLayer, PlayLayer) {
    struct Fields {
        std::vector<GameObject*> decoration;
        std::vector<GameObject*> highDetail;
        std::vector<GameObject*> glow;
        std::vector<GameObject*> limited;
        std::unordered_set<GameObject*> culled;
        int frame = 0;
    };

    void postUpdate(float dt) {
        PlayLayer::postUpdate(dt);

        auto fields = m_fields.self();
        bool hasLimited = !fields->limited.empty();

        if (!g_cull && !g_hideHighDetail && !g_hideGlow && !hasLimited) return;

        fields->frame++;
        if (fields->frame % 3 != 0) return;

        // Repeated deco over the limit: keep them hidden.
        if (hasLimited) {
            for (auto obj : fields->limited) {
                if (obj->isVisible()) obj->setVisible(false);
            }
        }

        // High detail decoration: hide, re-hide if GD shows it again.
        if (g_hideHighDetail) {
            for (auto obj : fields->highDetail) {
                if (obj->isVisible()) obj->setVisible(false);
            }
        }

        // Glow sprites.
        if (g_hideGlow) {
            for (auto obj : fields->glow) {
                if (obj->m_glowSprite && obj->m_glowSprite->isVisible()) {
                    obj->m_glowSprite->setVisible(false);
                }
            }
        }

        // Cheap camera-rect culling in object layer space (no matrix math per object).
        if (g_cull && m_objectLayer && std::abs(m_objectLayer->getRotation()) < 0.5f) {
            auto winSize = CCDirector::get()->getWinSize();
            CCPoint lp = m_objectLayer->getPosition();
            float s = m_objectLayer->getScale();
            if (s < 0.01f) s = 1.f;

            float minX = (-lp.x) / s - g_cullMargin;
            float maxX = (winSize.width - lp.x) / s + g_cullMargin;
            float minY = (-lp.y) / s - g_cullMargin;
            float maxY = (winSize.height - lp.y) / s + g_cullMargin;

            for (auto obj : fields->decoration) {
                CCPoint p = obj->getPosition();
                bool offscreen = p.x < minX || p.x > maxX || p.y < minY || p.y > maxY;
                bool transparent = obj->getOpacity() == 0;

                if (offscreen || transparent) {
                    if (obj->isVisible()) {
                        obj->setVisible(false);
                        fields->culled.insert(obj);
                    }
                } else if (!fields->culled.empty() && fields->culled.count(obj)) {
                    obj->setVisible(true);
                    fields->culled.erase(obj);
                }
            }
        }
    }

    void setupHasCompleted() {
        PlayLayer::setupHasCompleted();

        auto mod = Mod::get();
        auto fields = m_fields.self();

        if (mod->getSettingValue<bool>("hide-background") && m_background) {
            m_background->setVisible(false);
        }
        if (mod->getSettingValue<bool>("hide-ground") && m_groundLayer) {
            m_groundLayer->setVisible(false);
        }

        if (mod->getSettingValue<bool>("move-counter") && m_objects) {
            int total = m_objects->count();
            int moves = 0;

            for (int i = 0; i < total; i++) {
                auto obj = static_cast<GameObject*>(m_objects->objectAtIndex(i));
                if (obj && obj->m_objectID == 901) {
                    moves++;
                }
            }

            std::string text = "Objects: " + std::to_string(total)
                + " | Move triggers: " + std::to_string(moves);

            auto label = CCLabelBMFont::create(text.c_str(), "bigFont.fnt");
            label->setScale(0.35f);
            auto winSize = CCDirector::get()->getWinSize();
            label->setPosition({ winSize.width / 2, winSize.height - 12.f });
            label->setOpacity(150);
            this->addChild(label, 100);
        }

        if (mod->getSettingValue<bool>("hide-stacked-deco") && m_objects) {
            std::unordered_set<std::string> seen;
            int count = m_objects->count();

            for (int i = 0; i < count; i++) {
                auto obj = static_cast<GameObject*>(m_objects->objectAtIndex(i));
                if (!obj) continue;
                if (obj->m_objectType != GameObjectType::Decoration) continue;
                if (obj->m_groups) continue;

                auto pos = obj->getPosition();
                std::string key =
                    std::to_string(obj->m_objectID) + "|" +
                    std::to_string(static_cast<int>(pos.x * 2.f)) + "|" +
                    std::to_string(static_cast<int>(pos.y * 2.f)) + "|" +
                    std::to_string(static_cast<int>(obj->getRotation())) + "|" +
                    std::to_string(static_cast<int>(obj->getScaleX() * 100.f)) + "|" +
                    std::to_string(static_cast<int>(obj->getScaleY() * 100.f));

                if (!seen.insert(key).second) {
                    obj->setVisible(false);
                }
            }
        }

        // Repeated deco limit: per object ID, per area, keep the first N and hide the rest.
        std::unordered_set<GameObject*> limitedSet;
        int limit = static_cast<int>(mod->getSettingValue<int64_t>("repeat-deco-limit"));
        if (limit > 0 && m_objects) {
            float area = static_cast<float>(mod->getSettingValue<int64_t>("repeat-deco-area"));
            if (area < 50.f) area = 50.f;

            std::unordered_map<uint64_t, int> counts;
            int count = m_objects->count();

            for (int i = 0; i < count; i++) {
                auto obj = static_cast<GameObject*>(m_objects->objectAtIndex(i));
                if (!obj) continue;
                if (obj->m_objectType != GameObjectType::Decoration) continue;
                if (obj->m_groups) continue;

                auto pos = obj->getPosition();
                int cx = static_cast<int>(std::floor(pos.x / area));
                int cy = static_cast<int>(std::floor(pos.y / area));

                uint64_t key =
                    (static_cast<uint64_t>(static_cast<uint32_t>(obj->m_objectID)) << 44) ^
                    (static_cast<uint64_t>(static_cast<uint32_t>(cx) & 0x3FFFFF) << 22) ^
                    static_cast<uint64_t>(static_cast<uint32_t>(cy) & 0x3FFFFF);

                int n = ++counts[key];
                if (n > limit) {
                    obj->setVisible(false);
                    fields->limited.push_back(obj);
                    limitedSet.insert(obj);
                }
            }
        }

        // Build object lists once so the per-frame work stays cheap.
        if (m_objects) {
            int count = m_objects->count();
            for (int i = 0; i < count; i++) {
                auto obj = static_cast<GameObject*>(m_objects->objectAtIndex(i));
                if (!obj) continue;

                if (obj->m_objectType == GameObjectType::Decoration &&
                    !limitedSet.count(obj)) {
                    if (obj->m_isHighDetail) {
                        fields->highDetail.push_back(obj);
                    } else {
                        fields->decoration.push_back(obj);
                    }
                }
                if (obj->m_glowSprite) {
                    fields->glow.push_back(obj);
                }
            }
        }
    }
};
