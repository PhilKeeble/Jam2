#pragma once
#include <QtGlobal>
namespace jam2::application {
// v6 adds grouped clips, retained (inaudible) takes, and scheduled track seeks.
// Older renderers must not silently play retained takes as ordinary lanes.
inline constexpr quint8 kControlWireVersion=6;
}
