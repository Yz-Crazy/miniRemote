#pragma once

#include <QByteArray>

namespace remote::test {

inline QByteArray redIdr320x180()
{
    return QByteArray::fromHex("000000010910000000016764002aacb202833f3e02200000030020000007"
        "81e306490000000168ebc3cb22c00000016588840afffed8e7f32c93977a"
        "b7e834da44b6a970eacbddc2a5034650ced3c97a99800049334d57f08d22"
        "7469580266000046c3b2c34121a5388eaf");
}

}
