#include "PrecompiledHeader.h"
#include "UIAsset.h"

#include "Engine/Platform/WindowsDialogHelper.h"

#include <fstream>
#include <utility>

bool UIAsset::Load(const std::string& path_, const char* assetType_)
{
    std::ifstream file_(WindowsDialogHelper::Utf8ToPath(path_), std::ios::binary);
    if (!file_)
    {
        return false;
    }
    auto json_ = nlohmann::json::parse(file_, nullptr, false);
    if (!json_.is_object())
    {
        return false;
    }
    auto type_ = json_.find("AssetType");
    auto settings_ = json_.find("Settings");
    if (type_ == json_.end() || *type_ != assetType_ || settings_ == json_.end() || !settings_->is_object())
    {
        return false;
    }

    settings = std::move(*settings_);
    return true;
}
