#pragma once

#include <nlohmann/json.hpp>
#include <string>

class UIAsset
{
public:
    bool Load(const std::string& path_, const char* assetType_);
    const nlohmann::json& GetSettings() const { return settings; }

private:
    nlohmann::json settings = nlohmann::json::object();
};
