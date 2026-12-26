#pragma once

#include "media/PreviewSource.h"

namespace remote {

PreviewSource::Stream openDxgiDesktop(PreviewSource::Ready ready, bool hardware);

}
