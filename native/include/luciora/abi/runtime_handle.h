#pragma once

#include <radray/types.h>
#include <luciora/runtime/runtime.h>

struct lc_runtime {
    radray::unique_ptr<luciora::Runtime> Instance;
};
