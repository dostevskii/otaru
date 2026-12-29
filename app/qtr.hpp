#pragma once
// The string table as a QString, for the Qt widgets. Separate from strings.hpp, which the render and loader threads
// include and which stays free of Qt widgets' types.
#include <QString>

#include "app/strings.hpp"

namespace otaru::app {

inline QString qtr(Str id) {
    const std::wstring_view s = tr(id);
    return QString::fromWCharArray(s.data(), qsizetype(s.size()));
}

}  // namespace otaru::app
