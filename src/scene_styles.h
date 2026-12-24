// scene_styles.h —— 四款程序化风格壁纸场景（极光雪原 / 樱色黄昏 / 赛博霓虹 / 萤火森林）
// 与海底世界同一套模式：Scene 注册进场景表即可在「壁纸」菜单切换；交互全部在着色器里按鼠标位置响应。
#pragma once
#include "scene.h"

class Renderer;

#define DW_STYLE_SCENE_CLASS(Cls, DisplayName, TipText)            \
class Cls : public Scene {                                         \
public:                                                            \
    const wchar_t* Name() const override { return DisplayName; }   \
    const wchar_t* Hint() const override { return TipText; }       \
    void Resize(Renderer& r, int w, int h) override { (void)r; m_w = w; m_h = h; } \
    void Update(const SceneInput& in) override { (void)in; }       \
    void Render(Renderer& r, const SceneInput& in) override;       \
    void SetDensity(float d) override { m_density = d; }           \
private:                                                           \
    int   m_w = 1920, m_h = 1080;                                  \
    float m_density = 1.0f;                                        \
};

// 极光雪原：深空极光帘幕 + 三层雪山 + 冰湖倒影 + 飘雪
DW_STYLE_SCENE_CLASS(AuroraScene, L"极光雪原", L"移动鼠标：极光与雪光会跟着你")

// 樱色黄昏：落日、鸟居剪影、水面倒影 + 三层飘落樱花瓣
DW_STYLE_SCENE_CLASS(SakuraScene, L"樱色黄昏", L"移动鼠标：花瓣会被轻轻拨开打旋")

// 赛博霓虹：雨夜霓虹都市、飞车光轨、湿街倒影 + 斜雨涟漪
DW_STYLE_SCENE_CLASS(CyberScene, L"赛博霓虹", L"移动鼠标：霓虹光晕照亮雨夜")

// 萤火森林：墨绿夜林、月光光柱、雾气 + 三层萤火虫
DW_STYLE_SCENE_CLASS(ForestScene, L"萤火森林", L"移动鼠标：萤火虫会被你吸引过来")

// 星球日出：轨道视角深空星野、行星弧线地平线、太阳升起 + 云海与蓝色大气
DW_STYLE_SCENE_CLASS(SpaceSunriseScene, L"星球日出", L"自动循环：行星弧线破晓、钻石环日出与云海大气")

// 狼啸月：深蓝夜空、满月星野、蓝色云雾、黑色山崖，狼始终立在山洞崖顶对月狂啸（不再奔跑）
DW_STYLE_SCENE_CLASS(WolfHowlScene, L"狼啸月", L"自动循环：狼立于崖顶，对月狂啸")

#undef DW_STYLE_SCENE_CLASS
