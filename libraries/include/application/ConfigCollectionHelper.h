#pragma once

#include "application/ConfigCollection.h"
#include "core/Enum.h"
#include "core/GuiHelper.h"
#include "core/Logger.h"
#include "core/math/Utilities.h"

namespace sparkle
{
struct ConfigCollectionHelper
{
    template <EnumType T> static void AddConfigToUi(ConfigValue<std::string> &config)
    {
        // only dynamic config can be changed at runtime
        if (!config.IsDynamic())
        {
            return;
        }

        auto old_value = config.Get();
        if (ImGui::BeginCombo(gui_helper::LabelPrefix(config.GetName()).c_str(), old_value.c_str()))
        {
            constexpr auto OutputModes = magic_enum::enum_entries<T>();
            for (auto mode : OutputModes)
            {
                bool is_selected = old_value == mode.second;
                std::string mode_name{mode.second};
                if (ImGui::Selectable(mode_name.c_str(), is_selected))
                {
                    config.SetValueAs(mode_name, "ui");
                }

                if (is_selected)
                {
                    ImGui::SetItemDefaultFocus();
                }
            }

            ImGui::EndCombo();
        }
    }

    static void AddConfigToUi(ConfigValueBase &config)
    {
        // only dynamic config can be changed at runtime
        if (!config.IsDynamic())
        {
            return;
        }

        switch (config.GetType())
        {
        case ConfigValueBase::Bool: {
            bool on = config.GetValueAs<bool>();

            ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 1.0f);

            if (ImGui::Checkbox(gui_helper::LabelPrefix(config.GetName()).c_str(), &on))
            {
                if (on != config.GetValueAs<bool>())
                {
                    config.SetValueAs(on, "ui");
                }
            }
            ImGui::PopStyleVar();
        }
        break;
        case ConfigValueBase::Float: {
            auto value = config.GetValueAs<float>();
            if (ImGui::DragFloat(gui_helper::LabelPrefix(config.GetName()).c_str(), &value, 0.01f))
            {
                config.SetValueAs(value, "ui");
            }
        }
        break;
        case ConfigValueBase::Int: {
            auto value = static_cast<int>(config.GetValueAs<uint32_t>());
            // AlwaysClamp: CTRL+click keyboard entry ignores the drag bounds otherwise
            if (ImGui::DragInt(gui_helper::LabelPrefix(config.GetName()).c_str(), &value, 0.1f, 0, 1 << 16, "%d",
                               ImGuiSliderFlags_AlwaysClamp))
            {
                config.SetValueAs(static_cast<uint32_t>(value), "ui");
            }
        }
        break;
        default:
            break;
        }
    }

    template <class T> static void RegisterConfig(ConfigCollection *collection, ConfigValue<T> &config, T &value)
    {
        value = config.Get();

        config.SetOnChangeCallback([&value, collection](ConfigValue<T> &cfg) {
            if (utilities::IsSame(cfg.Get(), value))
            {
                return;
            }

            value = cfg.Get();

            collection->Validate();
        });

        collection->registered_configs_.push_back(&config);

        collection->config_ui_generators_.emplace_back([&config]() { AddConfigToUi(config); });
    }

    template <EnumType T>
    static void RegisterConfig(ConfigCollection *collection, ConfigValue<std::string> &config, T &value)
    {
        if (!Str2Enum(config.Get(), value))
        {
            return;
        }

        config.SetOnChangeCallback([&value, collection](ConfigValue<std::string> &cfg) {
            T new_value;

            if (!Str2Enum(cfg.Get(), new_value))
            {
                Log(Error, "invalid enum value. {}: {}.", cfg.GetName(), cfg.Get());
                return;
            }

            if (new_value == value)
            {
                return;
            }

            value = new_value;

            collection->Validate();
        });

        collection->registered_enum_configs_.emplace_back(&config);

        collection->config_ui_generators_.emplace_back([&config]() { AddConfigToUi<T>(config); });
    }
};
} // namespace sparkle
