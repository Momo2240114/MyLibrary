#include "PrecompiledHeader.h"
#include "TextureMaskTransition.h"
#include "UIPresentationPresets.h"
#include <imgui.h>

namespace {
const bool REGISTERED = TransitionEffectFactory::Register("TEXTURE_MASK", []()
    {
        return std::make_unique<TextureMaskTransition>();
    });
}

TextureMaskTransition::TextureMaskTransition() : ShaderTransitionEffect("Data/Shader/TextureMaskTransitionPS.cso")
{
}

// 固有パラメータだけを編集し、共通の時間と色はComponent側で管理する。
void TextureMaskTransition::Gui(TransitionParameters& parameters_)
{
    DrawEdges(parameters_);
    DrawDirection(parameters_);
    const char* MODES[] = { IM_U8("しきい値マスク"), IM_U8("方向マスク"), IM_U8("放射状マスク"), IM_U8("連番マスク") };
    const char* CHANNELS[] = { IM_U8("赤"), IM_U8("緑"), IM_U8("青"), IM_U8("アルファ"), IM_U8("輝度") };
    int mode_ = static_cast<int>(UIPresentationPresets::Number(parameters_.effectSettings,"MaskMode",0,0,3));
    int channel_ = static_cast<int>(UIPresentationPresets::Number(parameters_.effectSettings,"Channel",0,0,4));
    if (ImGui::Combo(IM_U8("マスクの適用方式###Mask Mode"),&mode_,MODES,4))
    {
        parameters_.effectSettings["MaskMode"] = mode_;
    }
    if (ImGui::Combo(IM_U8("マスクに使うチャンネル###Mask Channel"),&channel_,CHANNELS,5))
    {
        parameters_.effectSettings["Channel"] = channel_;
    }
    const char* const SCROLL_OPTIONS[][2] = {
        { "ScrollX", IM_U8("横方向のスクロール速度###ScrollX") },
        { "ScrollY", IM_U8("縦方向のスクロール速度###ScrollY") },
    };
    for (const auto& [key_, label_] : SCROLL_OPTIONS)
    {
        float speed_ = UIPresentationPresets::Number(parameters_.effectSettings,key_,0,-5,5);
        if (ImGui::DragFloat(label_,&speed_,.01f,-5,5))
        {
            parameters_.effectSettings[key_] = speed_;
        }
    }
    DrawTexture(parameters_,"Texture",IM_U8("マスクテクスチャ###Mask Texture"));
    DrawMaskUV(parameters_);
    const char* const FLIPBOOK_OPTIONS[][2] = {
        { "Columns", IM_U8("画像の列数###Columns") },
        { "Rows", IM_U8("画像の行数###Rows") },
        { "FrameCount", IM_U8("使用するフレーム数###FrameCount") },
    };
    for (const auto& [key_, label_] : FLIPBOOK_OPTIONS)
    {
        int count_ = static_cast<int>(UIPresentationPresets::Number(parameters_.effectSettings,key_,1,1,256));
        if (ImGui::SliderInt(label_,&count_,1,std::string(key_) == "FrameCount" ? 256 : 16))
        {
            parameters_.effectSettings[key_] = count_;
        }
    }
    bool invert_ = UIPresentationPresets::Boolean(parameters_.effectSettings,"Invert",false);
    if (ImGui::Checkbox(IM_U8("白から適用・反転###White First / Invert"), &invert_))
    {
        parameters_.effectSettings["Invert"] = invert_;
    }
}
