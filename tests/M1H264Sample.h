#pragma once

#include "media/H264ProbeFrame.h"
#include <QByteArray>

namespace remote::test {

inline QByteArray redIdr320x180()
{
    return QByteArray(reinterpret_cast<const char *>(RedIdr320x180), sizeof(RedIdr320x180));
}

}
