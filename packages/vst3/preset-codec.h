#pragma once
#include <string>
#include <string_view>
#include <cstddef>

namespace Steinberg::Vst { class EditController; }
namespace BroKodr {
inline constexpr std::size_t maxPresetBytes = 1024 * 1024;
// Empty error means success; validation never mutates the rack on failure.
std::string importPreset(Steinberg::Vst::EditController&, std::string_view);
std::string exportPreset(Steinberg::Vst::EditController&, std::string_view name);
} // namespace BroKodr
