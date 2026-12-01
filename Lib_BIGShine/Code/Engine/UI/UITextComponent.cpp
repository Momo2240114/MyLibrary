#include "PrecompiledHeader.h"

#include "UITextComponent.h"

#include "Engine/Debug/TracyProfiler.h"
#include "Engine/GamePlay/Core/Object/GameObject.h"
#include "Engine/Graphics/Core/GraphicsDeviceManager.h"
#include "Engine/Graphics/Resource/Sprite.h"
#include "Engine/Platform/WindowsDialogHelper.h"
#include "Engine/UI/ImGuiColorEditor.h"
#include "Engine/UI/UIWidgetComponent.h"
#include "imgui.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <gdiplus.h>
#include <vector>
#include <unordered_map>

#pragma comment(lib, "Gdiplus.lib")

// FontFamilyより後にPrivateFontCollectionが破棄されるよう、同じ所有単位で保持する。
struct UITextFontResource
{
    Gdiplus::PrivateFontCollection collection;
    Gdiplus::FontFamily family;
    bool loaded = false;
};

namespace
{
    // 文字Textureだけを更新する際に、同一フォントのファイル読込と解析を繰り返さない。
    std::shared_ptr<UITextFontResource> AcquireTextFontResource(const std::wstring& fontPath_, bool forceReload_ = false)
    {
        static std::unordered_map<std::wstring, std::weak_ptr<UITextFontResource>> fontResources_;
        const auto iterator_ = fontResources_.find(fontPath_);
        if (!forceReload_ && iterator_ != fontResources_.end())
        {
            if (const auto resource_ = iterator_->second.lock())
            {
                return resource_;
            }
        }

        BS_PROFILE_SCOPE("UITextComponent::LoadSharedFont");
        auto resource_ = std::make_shared<UITextFontResource>();
        if (!fontPath_.empty() && resource_->collection.AddFontFile(fontPath_.c_str()) == Gdiplus::Ok &&
            resource_->collection.GetFamilyCount() > 0)
        {
            int familyCount_ = 0;
            resource_->loaded = resource_->collection.GetFamilies(1, &resource_->family, &familyCount_) == Gdiplus::Ok && familyCount_ > 0;
        }
        fontResources_[fontPath_] = resource_;
        return resource_;
    }

    // Serialize文字列とEditor Combo表示をEnum順に合わせる。
    const char* UI_TEXT_HORIZONTAL_ALIGN_NAMES[] =
    {
        "LEFT",
        "CENTER",
        "RIGHT"
    };

    const char* UI_TEXT_VERTICAL_ALIGN_NAMES[] =
    {
        "TOP",
        "CENTER",
        "BOTTOM"
    };

    constexpr int UI_TEXT_HORIZONTAL_ALIGN_COUNT =
        static_cast<int>(sizeof(UI_TEXT_HORIZONTAL_ALIGN_NAMES) / sizeof(UI_TEXT_HORIZONTAL_ALIGN_NAMES[0]));
    constexpr int UI_TEXT_VERTICAL_ALIGN_COUNT =
        static_cast<int>(sizeof(UI_TEXT_VERTICAL_ALIGN_NAMES) / sizeof(UI_TEXT_VERTICAL_ALIGN_NAMES[0]));

    const char* ToString(UI_TEXT_HORIZONTAL_ALIGN align_)
    {
        const int index_ = static_cast<int>(align_);
        if (index_ < 0 || index_ >= UI_TEXT_HORIZONTAL_ALIGN_COUNT)
        {
            return UI_TEXT_HORIZONTAL_ALIGN_NAMES[0];
        }
        return UI_TEXT_HORIZONTAL_ALIGN_NAMES[index_];
    }

    const char* ToString(UI_TEXT_VERTICAL_ALIGN align_)
    {
        const int index_ = static_cast<int>(align_);
        if (index_ < 0 || index_ >= UI_TEXT_VERTICAL_ALIGN_COUNT)
        {
            return UI_TEXT_VERTICAL_ALIGN_NAMES[0];
        }
        return UI_TEXT_VERTICAL_ALIGN_NAMES[index_];
    }

    UI_TEXT_HORIZONTAL_ALIGN HorizontalAlignFromString(const std::string& name_)
    {
        for (int index_ = 0; index_ < UI_TEXT_HORIZONTAL_ALIGN_COUNT; ++index_)
        {
            if (name_ == UI_TEXT_HORIZONTAL_ALIGN_NAMES[index_])
            {
                return static_cast<UI_TEXT_HORIZONTAL_ALIGN>(index_);
            }
        }
        return UI_TEXT_HORIZONTAL_ALIGN::LEFT;
    }

    UI_TEXT_VERTICAL_ALIGN VerticalAlignFromString(const std::string& name_)
    {
        for (int index_ = 0; index_ < UI_TEXT_VERTICAL_ALIGN_COUNT; ++index_)
        {
            if (name_ == UI_TEXT_VERTICAL_ALIGN_NAMES[index_])
            {
                return static_cast<UI_TEXT_VERTICAL_ALIGN>(index_);
            }
        }
        return UI_TEXT_VERTICAL_ALIGN::TOP;
    }

    Gdiplus::StringAlignment ToGdiHorizontalAlign(UI_TEXT_HORIZONTAL_ALIGN align_)
    {
        // Engine側のAlign EnumをGDI+のStringAlignmentへ変換する。
        switch (align_)
        {
        case UI_TEXT_HORIZONTAL_ALIGN::CENTER:
            return Gdiplus::StringAlignmentCenter;
        case UI_TEXT_HORIZONTAL_ALIGN::RIGHT:
            return Gdiplus::StringAlignmentFar;
        case UI_TEXT_HORIZONTAL_ALIGN::LEFT:
        default:
            return Gdiplus::StringAlignmentNear;
        }
    }

    Gdiplus::StringAlignment ToGdiVerticalAlign(UI_TEXT_VERTICAL_ALIGN align_)
    {
        switch (align_)
        {
        case UI_TEXT_VERTICAL_ALIGN::CENTER:
            return Gdiplus::StringAlignmentCenter;
        case UI_TEXT_VERTICAL_ALIGN::BOTTOM:
            return Gdiplus::StringAlignmentFar;
        case UI_TEXT_VERTICAL_ALIGN::TOP:
        default:
            return Gdiplus::StringAlignmentNear;
        }
    }

    void DrawTextInput(const char* label_, std::string& value_, bool& changed_)
    {
        // std::stringをImGuiで編集するため、一時Bufferへ移してから戻す。
        char buffer_[512]{};
        strncpy_s(buffer_, sizeof(buffer_), value_.c_str(), _TRUNCATE);
        if (ImGui::InputText(label_, buffer_, sizeof(buffer_)))
        {
            value_ = buffer_;
            changed_ = true;
        }
    }

    bool EnsureGdiplusStarted()
    {
        // GDI+はProcess内で一度だけ起動すればよいので、静的状態で管理する。
        static ULONG_PTR gdiplusToken_{};
        static bool started_ = false;
        static bool failed_ = false;

        if (started_)
        {
            return true;
        }
        if (failed_)
        {
            return false;
        }

        Gdiplus::GdiplusStartupInput startupInput_{};
        if (Gdiplus::GdiplusStartup(&gdiplusToken_, &startupInput_, nullptr) != Gdiplus::Ok)
        {
            failed_ = true;
            return false;
        }

        started_ = true;
        return true;
    }
}

void UITextComponent::Start()
{
    BS_PROFILE_SCOPE("UITextComponent::Start");
    // 起動時に描画先を確保し、現在Textから初回Textureを作る。
    ResolveTargets();
    NormalizeSettings();
    RebuildTextTexture();
}

void UITextComponent::Update(float deltaTime_)
{
    BS_PROFILE_SCOPE("UITextComponent::Update");
    (void)deltaTime_;

    if (spriteRenderer.expired() || widget.expired())
    {
        // RendererやWidgetが後から追加/削除された場合に再解決する。
        ResolveTargets();
    }

    if (dirty)
    {
        // TextやFont設定が変わったFrameだけTextureを作り直す。
        RebuildTextTexture();
    }
}

void UITextComponent::Gui()
{
    BS_PROFILE_SCOPE("UITextComponent::Gui");

    bool changed_ = false;
    // 文字列、Font、色、Layout設定をEditorから変更する。
    DrawTextInput("Text", text, changed_);
    DrawTextInput("Font Path", fontPath, changed_);
    changed_ |= ImGui::DragFloat(IM_U8("文字サイズ###Font Size"), &fontSize, 1.0f, 4.0f, 256.0f);
    changed_ |= ImGui::DragFloat(IM_U8("文字の太さ（px）###Text Weight (px)"), &fontStrokeWidth, 0.05f, 0.0f, 2.0f);
    changed_ |= ImGuiColorEditor::DrawColorEdit4(IM_U8("色###Color"), &color.x);
    changed_ |= ImGui::DragFloat(IM_U8("最大幅###Max Width"), &maxWidth, 1.0f, 0.0f, 4096.0f);
    changed_ |= ImGui::DragFloat(IM_U8("余白###Padding"), &padding, 1.0f, 0.0f, 256.0f);
    changed_ |= ImGui::Checkbox(IM_U8("一行に収める###Single Line"), &singleLine);
    changed_ |= ImGui::Checkbox(IM_U8("文字に合わせてサイズを調整###Auto Size Widget"), &autoSizeWidget);

    int horizontalAlignIndex_ = static_cast<int>(horizontalAlign);
    const char* UI_TEXT_HORIZONTAL_ALIGN_LABELS[] = { IM_U8("左揃え"), IM_U8("中央揃え"), IM_U8("右揃え") };
    if (ImGui::Combo(
        IM_U8("左右の揃え方###Horizontal Align"),
        &horizontalAlignIndex_,
        UI_TEXT_HORIZONTAL_ALIGN_LABELS,
        IM_ARRAYSIZE(UI_TEXT_HORIZONTAL_ALIGN_LABELS)))
    {
        horizontalAlign = static_cast<UI_TEXT_HORIZONTAL_ALIGN>(horizontalAlignIndex_);
        changed_ = true;
    }

    int verticalAlignIndex_ = static_cast<int>(verticalAlign);
    const char* UI_TEXT_VERTICAL_ALIGN_LABELS[] = { IM_U8("上揃え"), IM_U8("中央揃え"), IM_U8("下揃え") };
    if (ImGui::Combo(
        IM_U8("上下の揃え方###Vertical Align"),
        &verticalAlignIndex_,
        UI_TEXT_VERTICAL_ALIGN_LABELS,
        IM_ARRAYSIZE(UI_TEXT_VERTICAL_ALIGN_LABELS)))
    {
        verticalAlign = static_cast<UI_TEXT_VERTICAL_ALIGN>(verticalAlignIndex_);
        changed_ = true;
    }

    if (changed_)
    {
        // 入力値を安全な範囲へ丸め、Texture再生成を予約する。
        NormalizeSettings();
        MarkDirty();
    }

    if (ImGui::Button(IM_U8("文字テクスチャを再生成###Rebuild Text Texture")))
    {
        // Editorからの明示的な再生成では、差し替えたフォントファイルも読み直せるようにする。
        if (EnsureGdiplusStarted())
        {
            fontResource = AcquireTextFontResource(ResolveFontPath(),true);
        }
        MarkDirty();
        RebuildTextTexture();
    }
}

void UITextComponent::Serialize(nlohmann::json& json_) const
{
    BS_PROFILE_SCOPE("UITextComponent::Serialize");

    json_["Version"] = 1;
    json_["Text"] = text;
    json_["FontPath"] = fontPath;
    json_["FontSize"] = fontSize;
    json_["FontStrokeWidth"] = fontStrokeWidth;
    json_["Color"] = { color.x, color.y, color.z, color.w };
    json_["MaxWidth"] = maxWidth;
    if (singleLine)
    {
        json_["SingleLine"] = true;
    }
    json_["Padding"] = padding;
    json_["AutoSizeWidget"] = autoSizeWidget;
    json_["HorizontalAlign"] = ToString(horizontalAlign);
    json_["VerticalAlign"] = ToString(verticalAlign);
}

void UITextComponent::Deserialize(const nlohmann::json& json_)
{
    BS_PROFILE_SCOPE("UITextComponent::Deserialize");

    text = json_.value("Text", text);
    fontPath = json_.value("FontPath", fontPath);
    fontSize = json_.value("FontSize", fontSize);
    fontStrokeWidth = json_.value("FontStrokeWidth", 0.0f);
    if (json_.contains("Color") && json_["Color"].is_array() && json_["Color"].size() >= 4)
    {
        color.x = json_["Color"][0].get<float>();
        color.y = json_["Color"][1].get<float>();
        color.z = json_["Color"][2].get<float>();
        color.w = json_["Color"][3].get<float>();
    }
    maxWidth = json_.value("MaxWidth", maxWidth);
    singleLine = json_.value("SingleLine", false);
    runtimeHorizontalAlign.reset();
    padding = json_.value("Padding", padding);
    autoSizeWidget = json_.value("AutoSizeWidget", autoSizeWidget);
    horizontalAlign = HorizontalAlignFromString(json_.value("HorizontalAlign", std::string(ToString(horizontalAlign))));
    verticalAlign = VerticalAlignFromString(json_.value("VerticalAlign", std::string(ToString(verticalAlign))));
    // 読み込んだ設定でTextureを作り直すためDirtyにする。
    NormalizeSettings();
    MarkDirty();
}

void UITextComponent::SetText(const std::string& text_)
{
    if (text == text_)
    {
        return;
    }
    text = text_;
    MarkDirty();
}

void UITextComponent::MarkDirty()
{
    dirty = true;
}

void UITextComponent::SetRuntimeHorizontalAlign(UI_TEXT_HORIZONTAL_ALIGN align_)
{
    if (runtimeHorizontalAlign != align_)
    {
        runtimeHorizontalAlign = align_;
        MarkDirty();
    }
}

void UITextComponent::ResolveTargets()
{
    BS_PROFILE_SCOPE("UITextComponent::ResolveTargets");

    if (const std::shared_ptr<GameObject> gameObject_ = GetGameObject())
    {
        // Text表示にはSpriteRendererが必須なので、無ければ追加してTexture受け口を作る。
        spriteRenderer = gameObject_->GetOrAddComponent<SpriteRenderer>();
        widget = gameObject_->GetComponent<UIWidgetComponent>();
    }
}

void UITextComponent::RebuildTextTexture()
{
    BS_PROFILE_SCOPE("UITextComponent::RebuildTextTexture");

    NormalizeSettings();
    ResolveTargets();

    const std::shared_ptr<SpriteRenderer> spriteRenderer_ = spriteRenderer.lock();
    if (!spriteRenderer_)
    {
        return;
    }

    if (!EnsureGdiplusStarted())
    {
        // GDI+を起動できない環境ではText Texture生成を諦める。
        return;
    }

    std::wstring text_ = ConvertUtf8ToWide(text);
    if (singleLine)
    {
        std::replace(text_.begin(),text_.end(),L'\r',L' ');
        std::replace(text_.begin(),text_.end(),L'\n',L' ');
    }
    const std::wstring fontPath_ = ResolveFontPath();

    // 同じFontを使うText間で解析結果を共有し、失敗時のArialへのフォールバックを維持する。
    fontResource = AcquireTextFontResource(fontPath_);
    Gdiplus::FontFamily fallbackFontFamily_(L"Arial");
    const Gdiplus::FontFamily* fontFamily_ = fontResource->loaded ? &fontResource->family : &fallbackFontFamily_;

    Gdiplus::Font font_(fontFamily_, fontSize, Gdiplus::FontStyleRegular, Gdiplus::UnitPixel);
    Gdiplus::StringFormat stringFormat_;
    if (singleLine)
    {
        stringFormat_.SetFormatFlags(Gdiplus::StringFormatFlagsNoWrap);
        stringFormat_.SetTrimming(Gdiplus::StringTrimmingNone);
    }
    else
    {
        stringFormat_.SetFormatFlags(Gdiplus::StringFormatFlagsNoClip);
    }
    stringFormat_.SetAlignment(ToGdiHorizontalAlign(runtimeHorizontalAlign.value_or(horizontalAlign)));
    stringFormat_.SetLineAlignment(ToGdiVerticalAlign(verticalAlign));

    Gdiplus::Bitmap measureBitmap_(1, 1, PixelFormat32bppARGB);
    Gdiplus::Graphics measureGraphics_(&measureBitmap_);
    measureGraphics_.SetTextRenderingHint(Gdiplus::TextRenderingHintAntiAliasGridFit);

    // 先に文字列を計測し、必要なTexture Sizeを決める。
    const float layoutWidth_ = maxWidth > 0.0f ? maxWidth : 4096.0f;
    Gdiplus::RectF measureLayout_(0.0f, 0.0f, singleLine ? 32768.0f : layoutWidth_, 4096.0f);
    Gdiplus::RectF measuredBounds_{};
    measureGraphics_.MeasureString(
        text_.c_str(),
        -1,
        &font_,
        measureLayout_,
        &stringFormat_,
        &measuredBounds_);

    // 固定幅のHUDでは末尾を省略せず、収まらない文字列だけ字の大きさを調整する。
    const float fittedSize_ = singleLine && maxWidth > 0.0f && measuredBounds_.Width > maxWidth ?
        (std::max)(1.0f,fontSize * (std::max)(1.0f,maxWidth - 2.0f) / measuredBounds_.Width) : fontSize;
    std::optional<Gdiplus::Font> fittedFont_;
    if (fittedSize_ < fontSize)
    {
        fittedFont_.emplace(fontFamily_, fittedSize_, Gdiplus::FontStyleRegular, Gdiplus::UnitPixel);
    }
    const int textureWidth_ = (std::max)(
        1,
        static_cast<int>(std::ceil((maxWidth > 0.0f ? maxWidth : measuredBounds_.Width) + padding * 2.0f)));
    const int textureHeight_ = (std::max)(
        1,
        static_cast<int>(std::ceil((singleLine ? font_.GetHeight(&measureGraphics_) : measuredBounds_.Height) + padding * 2.0f)));

    // 透明背景のBitmapへTextを描画する。
    Gdiplus::Bitmap bitmap_(textureWidth_, textureHeight_, PixelFormat32bppARGB);
    Gdiplus::Graphics graphics_(&bitmap_);
    graphics_.SetTextRenderingHint(Gdiplus::TextRenderingHintAntiAliasGridFit);
    graphics_.SetSmoothingMode(Gdiplus::SmoothingModeHighQuality);
    graphics_.Clear(Gdiplus::Color(0, 0, 0, 0));

    const BYTE alpha_ = static_cast<BYTE>(std::clamp(color.w, 0.0f, 1.0f) * 255.0f);
    const BYTE red_ = static_cast<BYTE>(std::clamp(color.x, 0.0f, 1.0f) * 255.0f);
    const BYTE green_ = static_cast<BYTE>(std::clamp(color.y, 0.0f, 1.0f) * 255.0f);
    const BYTE blue_ = static_cast<BYTE>(std::clamp(color.z, 0.0f, 1.0f) * 255.0f);
    Gdiplus::SolidBrush brush_(Gdiplus::Color(alpha_, red_, green_, blue_));
    Gdiplus::RectF drawLayout_(
        padding,
        padding,
        (std::max)(1.0f, static_cast<float>(textureWidth_) - padding * 2.0f),
        (std::max)(1.0f, static_cast<float>(textureHeight_) - padding * 2.0f));
    graphics_.DrawString(text_.c_str(), -1, fittedFont_ ? &*fittedFont_ : &font_, drawLayout_, &stringFormat_, &brush_);

    // GDI+ BitmapからBGRA Pixelを取り出し、D3D Texture作成用の連続配列へコピーする。
    Gdiplus::BitmapData bitmapData_{};
    Gdiplus::Rect lockRect_(0, 0, textureWidth_, textureHeight_);
    std::vector<unsigned char> pixels_(static_cast<size_t>(textureWidth_) * textureHeight_ * 4);
    if (bitmap_.LockBits(
        &lockRect_,
        Gdiplus::ImageLockModeRead,
        PixelFormat32bppARGB,
        &bitmapData_) == Gdiplus::Ok)
    {
        const unsigned char* sourcePixels_ = static_cast<const unsigned char*>(bitmapData_.Scan0);
        for (int row_ = 0; row_ < textureHeight_; ++row_)
        {
            const unsigned char* sourceRow_ = sourcePixels_ + static_cast<size_t>(row_) * bitmapData_.Stride;
            unsigned char* destinationRow_ = pixels_.data() + static_cast<size_t>(row_) * textureWidth_ * 4;
            memcpy(destinationRow_, sourceRow_, static_cast<size_t>(textureWidth_) * 4);
        }
        bitmap_.UnlockBits(&bitmapData_);
    }

    if (fontStrokeWidth > 0.0f)
    {
        BS_PROFILE_SCOPE("UITextComponent::ThickenGlyphs");
        // 描画済み字形のAlphaだけを補強し、既存の日本語フォールバックと字形を維持する。
        // Texture再生成時だけ実行するため、毎フレームの描画枚数やフォント読込は増えない。
        const auto originalPixels_ = pixels_;
        const float strength_ = fontStrokeWidth * 0.5f;
        for (int row_ = 0; row_ < textureHeight_; ++row_)
        {
            for (int column_ = 0; column_ < textureWidth_; ++column_)
            {
                const auto offset_ = (static_cast<std::size_t>(row_) * textureWidth_ + column_) * 4;
                auto expandedAlpha_ = originalPixels_[offset_ + 3];
                for (int offsetY_ = -1; offsetY_ <= 1; ++offsetY_)
                {
                    for (int offsetX_ = -1; offsetX_ <= 1; ++offsetX_)
                    {
                        const int sourceY_ = row_ + offsetY_;
                        const int sourceX_ = column_ + offsetX_;
                        if (sourceY_ < 0 || sourceY_ >= textureHeight_ || sourceX_ < 0 || sourceX_ >= textureWidth_)
                        {
                            continue;
                        }
                        const auto sourceOffset_ = (static_cast<std::size_t>(sourceY_) * textureWidth_ + sourceX_) * 4;
                        const auto neighborAlpha_ = static_cast<unsigned char>(std::round(originalPixels_[sourceOffset_ + 3] * strength_));
                        expandedAlpha_ = (std::max)(expandedAlpha_, neighborAlpha_);
                    }
                }
                if (expandedAlpha_ > originalPixels_[offset_ + 3])
                {
                    pixels_[offset_] = blue_;
                    pixels_[offset_ + 1] = green_;
                    pixels_[offset_ + 2] = red_;
                    pixels_[offset_ + 3] = expandedAlpha_;
                }
            }
        }
    }

    if (CreateTextureFromPixels(pixels_, textureWidth_, textureHeight_) && autoSizeWidget)
    {
        // Text Textureの大きさに合わせてWidgetのRectも更新する。
        if (const std::shared_ptr<UIWidgetComponent> widget_ = widget.lock())
        {
            UIRectTransform& rectTransform_ = widget_->GetRectTransform();
            rectTransform_.sizeDelta = { static_cast<float>(textureWidth_), static_cast<float>(textureHeight_) };
            widget_->MarkLayoutDirty();
        }
    }

    dirty = false;
}

bool UITextComponent::CreateTextureFromPixels(
    const std::vector<unsigned char>& pixels_,
    int width_,
    int height_)
{
    BS_PROFILE_SCOPE("UITextComponent::CreateTextureFromPixels");

    ID3D11Device* device_ = GraphicsDeviceManager::Instance().GetDevice();
    if (!device_ || pixels_.empty() || width_ <= 0 || height_ <= 0)
    {
        return false;
    }

    D3D11_TEXTURE2D_DESC textureDesc_{};
    // Text Textureは生成後にCPUから更新しないためImmutableで作る。
    textureDesc_.Width = static_cast<UINT>(width_);
    textureDesc_.Height = static_cast<UINT>(height_);
    textureDesc_.MipLevels = 1;
    textureDesc_.ArraySize = 1;
    textureDesc_.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    textureDesc_.SampleDesc.Count = 1;
    textureDesc_.Usage = D3D11_USAGE_IMMUTABLE;
    textureDesc_.BindFlags = D3D11_BIND_SHADER_RESOURCE;

    D3D11_SUBRESOURCE_DATA subresourceData_{};
    subresourceData_.pSysMem = pixels_.data();
    subresourceData_.SysMemPitch = static_cast<UINT>(width_) * 4;

    Microsoft::WRL::ComPtr<ID3D11Texture2D> texture_;
    if (FAILED(device_->CreateTexture2D(&textureDesc_, &subresourceData_, texture_.GetAddressOf())))
    {
        return false;
    }

    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> shaderResourceView_;
    if (FAILED(device_->CreateShaderResourceView(texture_.Get(), nullptr, shaderResourceView_.GetAddressOf())))
    {
        return false;
    }

    if (const std::shared_ptr<SpriteRenderer> spriteRenderer_ = spriteRenderer.lock())
    {
        // 作成したSRVをSpriteRendererへ渡し、Textを通常Spriteと同じ描画経路へ乗せる。
        spriteRenderer_->SetTextureResource(shaderResourceView_, textureDesc_);
        // 演出の透明度はRuntime側で維持し、保存用の色へ書き戻さない。
        spriteRenderer_->SetColor({ 1.0f, 1.0f, 1.0f, spriteRenderer_->GetConfiguredColor().w });
    }
    return true;
}

std::wstring UITextComponent::ConvertUtf8ToWide(const std::string& text_) const
{
    if (text_.empty())
    {
        return {};
    }

    const int length_ = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text_.c_str(), -1, nullptr, 0);
    if (length_ <= 0)
    {
        // 不正UTF-8の場合でも空になりすぎないよう、byte列をそのままWideへ変換する。
        return std::wstring(text_.begin(), text_.end());
    }

    std::wstring result_(static_cast<size_t>(length_), L'\0');
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text_.c_str(), -1, result_.data(), length_);
    result_.pop_back();
    return result_;
}

std::wstring UITextComponent::ResolveFontPath() const
{
    if (fontPath.empty())
    {
        return {};
    }
    return WindowsDialogHelper::Utf8ToPath(fontPath).wstring();
}

void UITextComponent::NormalizeSettings()
{
    // GDI+やTexture生成で極端な値にならないよう、Editor入力を制限する。
    fontSize = std::clamp(fontSize, 4.0f, 256.0f);
    fontStrokeWidth = std::isfinite(fontStrokeWidth) ? std::clamp(fontStrokeWidth, 0.0f, 2.0f) : 0.0f;
    maxWidth = (std::max)(0.0f, maxWidth);
    padding = std::clamp(padding, 0.0f, 256.0f);
}
