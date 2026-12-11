// This file is part of Noggit3, licensed under GNU General Public License (version 3).
#pragma once

#if defined(NOGGIT_TEST_QT_KEYWORDS)
#include <QtCore/qobjectdefs.h>
#else
// Qt 5 default keyword expansions for builds without its development headers.
#define emit
#define slots
#define signals public
#define forever for (;;)
#endif

#if !defined(emit) || !defined(slots) || !defined(signals) || !defined(forever)
#error This regression must compile with Qt keywords enabled.
#endif
