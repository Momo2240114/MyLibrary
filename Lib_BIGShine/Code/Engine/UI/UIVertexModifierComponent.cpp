#include "PrecompiledHeader.h"

#include "UIVertexModifierComponent.h"

#include "Engine/Debug/TracyProfiler.h"
#include "Engine/UI/ImGuiColorEditor.h"
#include "imgui.h"

namespace
{
    // Serialize KeyとEditor表示名をEnum順に合わせる。
    const char* UI_VERTEX_NAMES[] =
    {
        "LEFT_TOP",
        "RIGHT_TOP",
        "LEFT_BOTTOM",
        "RIGHT_BOTTOM"
    };

    size_t ToIndex(UI_VERTEX_INDEX vertexIndex_)
    {
        // 不正なEnum値で配列外参照にならないよう、0番へ丸める。
        const size_t index_ = static_cast<size_t>(vertexIndex_);
        if (index_ >= static_cast<size_t>(UI_VERTEX_INDEX::MAX))
        {
            return 0;
        }
        return index_;
    }

    void SerializeFloat2(nlohmann::json& json_, const char* key_, const DirectX::XMFLOAT2& value_)
    {
        // XMFLOAT2をJSON配列として保存する共通処理。
        json_[key_] = { value_.x, value_.y };
    }

    void SerializeFloat4(nlohmann::json& json_, const char* key_, const DirectX::XMFLOAT4& value_)
    {
        json_[key_] = { value_.x, value_.y, value_.z, value_.w };
    }

    void DeserializeFloat2(const nlohmann::json& json_, const char* key_, DirectX::XMFLOAT2& value_)
    {
        // Keyが無い古いデータでは現在値を保持する。
        if (!json_.contains(key_) || !json_[key_].is_array() || json_[key_].size() < 2)
        {
            return;
        }
        value_.x = json_[key_][0].get<float>();
        value_.y = json_[key_][1].get<float>();
    }

    void DeserializeFloat4(const nlohmann::json& json_, const char* key_, DirectX::XMFLOAT4& value_)
    {
        if (!json_.contains(key_) || !json_[key_].is_array() || json_[key_].size() < 4)
        {
            return;
        }
        value_.x = json_[key_][0].get<float>();
        value_.y = json_[key_][1].get<float>();
        value_.z = json_[key_][2].get<float>();
        value_.w = json_[key_][3].get<float>();
    }
}

void UIVertexModifierComponent::Gui()
{
    BS_PROFILE_SCOPE("UIVertexModifierComponent::Gui");

    const char* UI_VERTEX_LABELS[] = {
        IM_U8("左上###LEFT_TOP"), IM_U8("右上###RIGHT_TOP"),
        IM_U8("左下###LEFT_BOTTOM"), IM_U8("右下###RIGHT_BOTTOM")
    };
    for (int index_ = 0; index_ < static_cast<int>(UI_VERTEX_INDEX::MAX); ++index_)
    {
        // 頂点ごとのOffset/UV/Colorを折りたたみ表示で編集する。
        UIVertexModification& modification_ = vertexModifications[static_cast<size_t>(index_)];
        if (ImGui::TreeNode(UI_VERTEX_LABELS[index_]))
        {
            ImGui::DragFloat2(IM_U8("位置補正###Position Offset"), &modification_.positionOffset.x, 1.0f);
            ImGui::DragFloat2(IM_U8("UV位置補正###UV Offset"), &modification_.uvOffset.x, 0.001f);
            ImGuiColorEditor::DrawColorEdit4(IM_U8("色の倍率###Color Multiplier"), &modification_.colorMultiplier.x);
            ImGui::TreePop();
        }
    }

    if (ImGui::Button(IM_U8("頂点の変更をリセット###Reset Vertex Modifications")))
    {
        ResetAllModifications();
    }
}

void UIVertexModifierComponent::Serialize(nlohmann::json& json_) const
{
    BS_PROFILE_SCOPE("UIVertexModifierComponent::Serialize");

    json_["Version"] = 1;
    nlohmann::json verticesJson_;
    for (int index_ = 0; index_ < static_cast<int>(UI_VERTEX_INDEX::MAX); ++index_)
    {
        // 頂点名をKeyにすることで、保存後のJSONを直接見てもどの頂点か分かるようにする。
        const UIVertexModification& modification_ = vertexModifications[static_cast<size_t>(index_)];
        nlohmann::json vertexJson_;
        SerializeFloat2(vertexJson_, "PositionOffset", modification_.positionOffset);
        SerializeFloat2(vertexJson_, "UVOffset", modification_.uvOffset);
        SerializeFloat4(vertexJson_, "ColorMultiplier", modification_.colorMultiplier);
        verticesJson_[UI_VERTEX_NAMES[index_]] = vertexJson_;
    }
    json_["Vertices"] = verticesJson_;
}

void UIVertexModifierComponent::Deserialize(const nlohmann::json& json_)
{
    BS_PROFILE_SCOPE("UIVertexModifierComponent::Deserialize");

    if (!json_.contains("Vertices") || !json_["Vertices"].is_object())
    {
        return;
    }

    const nlohmann::json& verticesJson_ = json_["Vertices"];
    for (int index_ = 0; index_ < static_cast<int>(UI_VERTEX_INDEX::MAX); ++index_)
    {
        if (!verticesJson_.contains(UI_VERTEX_NAMES[index_]))
        {
            continue;
        }

        UIVertexModification& modification_ = vertexModifications[static_cast<size_t>(index_)];
        const nlohmann::json& vertexJson_ = verticesJson_[UI_VERTEX_NAMES[index_]];
        DeserializeFloat2(vertexJson_, "PositionOffset", modification_.positionOffset);
        DeserializeFloat2(vertexJson_, "UVOffset", modification_.uvOffset);
        DeserializeFloat4(vertexJson_, "ColorMultiplier", modification_.colorMultiplier);
    }
}

const UIVertexModification& UIVertexModifierComponent::GetVertexModification(UI_VERTEX_INDEX vertexIndex_) const
{
    return vertexModifications[ToIndex(vertexIndex_)];
}

UIVertexModification& UIVertexModifierComponent::GetMutableVertexModification(UI_VERTEX_INDEX vertexIndex_)
{
    return vertexModifications[ToIndex(vertexIndex_)];
}

void UIVertexModifierComponent::SetVertexPositionOffset(
    UI_VERTEX_INDEX vertexIndex_,
    const DirectX::XMFLOAT2& positionOffset_)
{
    vertexModifications[ToIndex(vertexIndex_)].positionOffset = positionOffset_;
}

void UIVertexModifierComponent::ResetAllModifications()
{
    // 既定値の構造体で上書きし、位置/UV/色を一括で無補正に戻す。
    for (UIVertexModification& modification_ : vertexModifications)
    {
        modification_ = UIVertexModification{};
    }
}
