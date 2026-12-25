#pragma once

#include <QtGlobal>

namespace remote {

// Travels with the selected frame. Repeated desktop frames have no fresh acquisition.
struct CaptureTiming {
    qint64 acquireUs = -1;
    qint64 readbackUs = -1;
    qint64 queueUs = -1;
    int replaced = 0;
};

}
