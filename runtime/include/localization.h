#pragma once
#include <string>

// Russian text (#43, [General] Language=Russian): the string for package/section/key from
// game\Localization\RUS\<package>.int (localization.cpp). False when not Russian or not found.
bool RussianText(const std::u16string& package, const std::u16string& section, const std::u16string& key, std::u16string& out);
