// Copyright 2026 StevensND / nfsmw-nx contributors, Bánh Mì
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Port 1120 (nfsmw-nx's converter; see lsfg_dxbc.cpp): a Lossless.dll of 3.3.0 or later holds LSFG's compute shaders as
// DXBC only, at resources 255-302; lsfg-deko3d reads SPIR-V. Up to 3.2.2 the DLL has both.
#pragma once

#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace lsfg_dxbc {

enum class Form {
    kNone,       // no LSFG shaders in a form known here: the reason in err
    kHasSpirv,   // the DLL holds SPIR-V already: read it as it is (out_pe stays empty)
    kConverted,  // out_pe: a small PE file with the same shaders as SPIR-V 1.0, laid out as lsfg-deko3d expects them
};

Form with_spirv(std::span<const std::uint8_t> dll,
                std::vector<std::uint8_t>& out_pe,
                std::string& err);

}  // namespace lsfg_dxbc
